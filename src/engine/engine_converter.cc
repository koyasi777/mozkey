// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

// A class handling the converter on the session layer.

#include "engine/engine_converter.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/strings/japanese.h"
#include "base/text_normalizer.h"
#include "base/util.h"
#include "base/vlog.h"
#include "composer/composer.h"
#include "composer/english_input_exceptions.h"
#include "config/config_handler.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/converter_interface.h"
#include "converter/segments.h"
#include "dictionary/ordinary_lexicon.h"
#include "dictionary/pos_matcher.h"
#include "engine/candidate_deletion.h"
#include "engine/candidate_list.h"
#include "engine/contextual_candidate_reranker.h"
#include "engine/engine_converter_interface.h"
#include "engine/engine_output.h"
#include "engine/mitsume_ranking.h"
#include "engine/pinned_candidate_store.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "transliteration/transliteration.h"

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
#include <windows.h>
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

namespace mozc {
namespace engine {
namespace {

using ::mozc::commands::Request;
using ::mozc::config::Config;

// This is a read-only fallback. Only the persistent personal pin is
// annotated as editable in the candidate window.
std::optional<std::string> FilePin(
    absl::string_view key, const std::shared_ptr<const LocalLexiconScope>& scope) {
  if (scope) {
    if (const auto index = scope->external.lock()) {
      const auto value = index->Pinned(key);
      if (!value.empty()) return std::string(value);
    }
  }
  return std::nullopt;
}

std::optional<std::string> EffectivePin(
    absl::string_view key, const std::shared_ptr<const LocalLexiconScope>& scope) {
  auto pin = PinnedCandidateStore::Instance().Lookup(key);
  return pin ? pin : FilePin(key, scope);
}

bool MatchesPin(const converter::Candidate& candidate, absl::string_view key,
                absl::string_view value) {
  return candidate.key == key && candidate.value == value &&
         !(candidate.attributes & converter::Attribute::COMMAND_CANDIDATE) &&
         candidate.effective_converted_segment_count() == 1;
}

// A saved preference is actionable only for a whole, single segment.
// Missing dictionary entries must not disable automatic correction.
std::optional<size_t> FindApplicablePin(
    const Segments& segments,
    const std::shared_ptr<const LocalLexiconScope>& scope) {
  if (segments.conversion_segments_size() != 1) return std::nullopt;
  const Segment& segment = segments.conversion_segment(0);
  const auto pinned = EffectivePin(segment.key(), scope);
  if (!pinned) return std::nullopt;
  for (size_t i = 0; i < segment.candidates_size(); ++i) {
    if (MatchesPin(segment.candidate(i), segment.key(), *pinned)) return i;
  }
  return std::nullopt;
}

bool IsAsciiDigit(char c) { return c >= '0' && c <= '9'; }

bool IsStandalonePostalCode(absl::string_view key) {
  if (key.size() == 7) {
    return std::all_of(key.begin(), key.end(), IsAsciiDigit);
  }
  if (key.size() != 8 || key[3] != '-') {
    return false;
  }
  for (size_t i = 0; i < key.size(); ++i) {
    if (i != 3 && !IsAsciiDigit(key[i])) {
      return false;
    }
  }
  return true;
}

// This runs after all converter and contextual reranking. Keep a literal
// numeral top-ranked within each postal-code segment, including in sentences.
// Never manufacture a candidate using an address candidate's POS IDs.
void PreferStandalonePostalLiteral(const composer::Composer& composer,
                                   Segments* segments) {
  const std::string full_query = composer.GetQueryForConversion();
  for (Segment& segment : segments->conversion_segments()) {
    const std::string key(segment.key());
    if (!IsStandalonePostalCode(key) || segment.candidates_size() == 0) {
      continue;
    }
    const bool whole_input =
        segments->conversion_segments_size() == 1 && key == full_query;
    const std::string preedit = whole_input ? composer.GetStringForPreedit()
                                           : std::string();
    const std::string fullwidth =
        japanese::HalfWidthAsciiToFullWidthAscii(key);
    bool promoted = false;
    for (const std::string& value : {preedit, key, fullwidth}) {
      if (value.empty()) {
        continue;
      }
      for (int i = 0; i < segment.candidates_size(); ++i) {
        if (segment.candidate(i).value == value) {
          segment.move_candidate(i, 0);
          promoted = true;
          break;
        }
      }
      if (promoted) {
        break;
      }
      for (size_t i = 0; i < segment.meta_candidates_size(); ++i) {
        if (segment.meta_candidate(i).value == value) {
          segment.move_candidate(-static_cast<int>(i) - 1, 0);
          promoted = true;
          break;
        }
      }
      if (promoted) {
        break;
      }
    }
  }
}

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
std::wstring Utf8ToWideForDebug(absl::string_view s) {
  if (s.empty()) {
    return std::wstring();
  }

  const int input_size = static_cast<int>(s.size());
  const int wide_size =
      ::MultiByteToWideChar(CP_UTF8, 0, s.data(), input_size, nullptr, 0);
  if (wide_size <= 0) {
    return L"<invalid utf8>";
  }

  std::wstring w(wide_size, L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), input_size, w.data(), wide_size);
  return w;
}

void MozcLeftContextDebugOutput(absl::string_view message) {
  std::wstring w = Utf8ToWideForDebug(message);
  w.push_back(L'\n');
  ::OutputDebugStringW(w.c_str());
}
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

absl::string_view GetCandidateShortcuts(
    config::Config::SelectionShortcut selection_shortcut) {
  // Keyboard shortcut for candidates.
  constexpr absl::string_view kShortcut123456789 = "123456789";
  constexpr absl::string_view kShortcutASDFGHJKL = "asdfghjkl";
  constexpr absl::string_view kNoShortcut = "";

  absl::string_view shortcut = kNoShortcut;
  switch (selection_shortcut) {
    case config::Config::SHORTCUT_123456789:
      shortcut = kShortcut123456789;
      break;
    case config::Config::SHORTCUT_ASDFGHJKL:
      shortcut = kShortcutASDFGHJKL;
      break;
    case config::Config::NO_SHORTCUT:
      break;
    default:
      LOG(WARNING) << "Unknown shortcuts type: " << selection_shortcut;
      break;
  }
  return shortcut;
}

// Candidate-only exceptions describe the *whole typed token*. The normal
// suggestion key may trim its final unresolved Roman consonant; that turns
// "chatgpt" into a partial Japanese query and loses the spelling candidate.
const composer::EnglishInputExceptions::Entry* ExactCandidateOnlyRule(
    const composer::Composer& composer, const config::Config& config,
    const commands::Request& request) {
  if (!config.enable_english_input_exceptions() ||
      config.preedit_method() != config::Config::ROMAN ||
      request.special_romanji_table() != commands::Request::DEFAULT_TABLE ||
      composer.suppress_language_aware_raw_input() ||
      composer.GetInputMode() != transliteration::HIRAGANA ||
      composer.GetInputFieldType() == commands::Context::PASSWORD ||
      composer.GetCursor() != composer.GetLength()) {
    return nullptr;
  }
  const auto* rule = composer::EnglishInputExceptions::Find(
      config, composer.GetRawString());
  return rule != nullptr &&
                 rule->behavior() ==
                     composer::EnglishInputExceptions::Entry::CANDIDATE_ONLY
             ? rule
             : nullptr;
}

// Only the *automatic live presentation* is forbidden from choosing the
// English preferred spelling. Keep the converter running and preserve its
// best available Japanese candidate. Explicit Space conversion is unchanged.
bool PreferJapaneseOverCandidateOnlyEnglish(
    const composer::Composer& composer, const config::Config& config,
    const commands::Request& request, Segments* segments) {
  const auto* rule = ExactCandidateOnlyRule(composer, config, request);
  if (rule == nullptr || segments->conversion_segments_size() == 0) {
    return true;
  }
  Segment* first = segments->mutable_conversion_segment(0);
  if (first->candidates_size() == 0 ||
      first->candidate(0).value != rule->preferred()) {
    return true;
  }
  for (int i = 1; i < first->candidates_size(); ++i) {
    const auto& candidate = first->candidate(i);
    const Util::ScriptType script = Util::GetFirstScriptType(candidate.value);
    if (candidate.value != rule->preferred() &&
        (script == Util::HIRAGANA || script == Util::KATAKANA ||
         script == Util::KANJI) &&
        candidate.effective_converted_segment_count() == 1) {
      first->move_candidate(i, 0);
      return true;
    }
  }
  // No Japanese candidate: let Session retain the unconverted composition,
  // rather than displaying an English spelling the user did not select.
  return false;
}

// Check the final ranked path, including history candidates that cover
// multiple segments. Keep alternatives for an explicit selection via Space.
// The same selected candidates drive both FillConversion and Commit.
bool ProtectShiftAscii(const ConversionRequest& request, Segments* segments) {
  const auto& spans = request.shift_ascii_spans();
  if (spans.empty()) return true;
  auto next = spans.begin();
  absl::string_view rest = request.key();
  const auto parts = segments->conversion_segments();
  const size_t size = parts.size();
  size_t offset = 0;
  for (size_t i = 0; i < size; ++i) {
    Segment& part = parts[i];
    if (part.key().empty() || !rest.starts_with(part.key())) return false;
    const bool literal = next != spans.end() && offset == next->start;
    if (literal && part.key() != next->key) return false;
    if (!literal && next != spans.end() &&
        offset + part.key_len() > next->start) {
      return false;
    }

    size_t id = 0;
    for (; id < part.candidates_size(); ++id) {
      const auto& c = part.candidate(id);
      if (c.value.empty() ||
          (c.ranking_constraints & converter::RankingConstraint::NO_TOP) ||
          (c.attributes & (converter::Attribute::COMMAND_CANDIDATE |
                           converter::Attribute::PARTIALLY_KEY_CONSUMED))) {
        continue;
      }
      const size_t count = c.effective_converted_segment_count();
      if (literal) {
        if (count == 1 && c.key == next->key && c.value == next->value) break;
        continue;
      }
      if (count == 1) break;
      if (count > size - i || !rest.starts_with(c.key)) continue;
      size_t bytes = 0;
      for (size_t j = i; j < i + count; ++j) bytes += parts[j].key().size();
      if (bytes == c.key.size() &&
          (next == spans.end() ||
           offset + Util::CharsLen(c.key) <= next->start)) {
        break;
      }
    }
    if (id < part.candidates_size()) {
      if (id != 0) part.move_candidate(id, 0);
    } else {
      if (!literal) return false;
      // A width rewriter or dictionary may have eliminated the literal.
      // Do not reuse a different candidate's POS, inner tokens or provenance.
      auto* c = part.push_front_candidate();
      c->key = c->content_key = next->key;
      c->value = c->content_value = next->value;
    }
    if (literal || id != 0) {
      // Segment history uses the default candidates of adjacent clauses as
      // context. Never learn a hidden spelling or a phrase spanning a literal
      // as that default. This is not a user-driven rerank.
      for (size_t j = 1; j < part.candidates_size(); ++j) {
        part.mutable_candidate(j)->attributes &=
            ~converter::Attribute::BEST_CANDIDATE;
      }
      part.mutable_candidate(0)->attributes |=
          converter::Attribute::BEST_CANDIDATE;
    }
    if (literal) {
      part.mutable_candidate(0)->attributes |= converter::Attribute::NO_LEARNING;
      part.set_segment_type(Segment::FREE);
      ++next;
    }
    offset += part.key_len();
    rest.remove_prefix(part.key().size());
  }
  return next == spans.end() && rest.empty();
}

// Calculate cursor offset for committed text.
int32_t CalculateCursorOffset(absl::string_view committed_text) {
  // If committed_text is a bracket pair, set the cursor in the middle.
  return Util::IsBracketPairText(committed_text) ? -1 : 0;
}
}  // namespace

EngineConverter::EngineConverter(
    std::shared_ptr<const ConverterInterface> converter,
    std::optional<dictionary::PosMatcher> pos_matcher)
    : EngineConverter(std::move(converter), composer::GetSharedDefaultRequest(),
                      config::ConfigHandler::GetSharedDefaultConfig()) {
  pos_matcher_ = pos_matcher;
}

EngineConverter::EngineConverter(
    std::shared_ptr<const ConverterInterface> converter,
    std::shared_ptr<const commands::Request> request,
    std::shared_ptr<const Config> config)
    : EngineConverterInterface(),
      converter_(std::move(converter)),
      segments_(),
      incognito_segments_(),
      segment_index_(0),
      result_(),
      candidate_list_(true),
      request_(std::move(request)),
      state_(COMPOSITION),
      request_type_(ConversionRequest::CONVERSION),
      client_revision_(0),
      candidate_list_visible_(false) {
  DCHECK(request_);
  DCHECK(converter_);
  DCHECK(config);
  conversion_preferences_.use_history = true;
  conversion_preferences_.request_suggestion = true;
  candidate_list_.set_page_size(request_->candidate_page_size());
  SetConfig(std::move(config));
}

bool EngineConverter::CheckState(
    EngineConverterInterface::States states) const {
  return ((state_ & states) != NO_STATE);
}

bool EngineConverter::IsActive() const {
  return CheckState(SUGGESTION | PREDICTION | CONVERSION);
}

const ConversionPreferences& EngineConverter::conversion_preferences() const {
  return conversion_preferences_;
}

std::shared_ptr<MitsumeRanking> EngineConverter::PrepareMitsume(
    const composer::Composer& composer, const commands::Context& context) const {
  if (!config_->use_mitsume_unified_ranking() || config_->incognito_mode() ||
      !conversion_preferences_.use_history || request_->is_incognito_mode() ||
      context.is_private_input() ||
      context.input_field_type() != commands::Context::NORMAL ||
      composer.GetInputFieldType() != commands::Context::NORMAL ||
      (composer.HasShiftAscii() &&
       (!config_->use_live_conversion() ||
        config_->commit_live_conversion_on_shift_ascii_input())) ||
      ExactCandidateOnlyRule(composer, *config_, *request_)) {
    return nullptr;
  }
  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;
  auto base_request = ConversionRequestBuilder()
                           .SetComposer(composer)
                           .SetRequestView(*request_)
                           .SetContextView(context)
                           .SetConfigView(*config_)
                           .SetOptions(options)
                           .Build();
  const auto scope = converter_->CaptureLocalScope(base_request);
  const auto request =
      std::move(base_request)
          .WithShiftAsciiSpans(composer.HasShiftAscii()
                                   ? composer.GetShiftAsciiSpans()
                                   : mitsume::Literals{})
          .WithLocalScope(scope);
  if (request.incognito_mode() ||
      !mitsume::ValidReading(request.key(), request.shift_ascii_spans()) ||
      EffectivePin(request.key(), scope).has_value()) {
    return nullptr;
  }
  // Keep provisional segments separate from suggestion, selection and Undo.
  auto native = std::make_unique<Segments>();
  for (const auto& segment : segments_.history_segments()) {
    *native->add_segment() = segment;
  }
  native->set_revert_id(segments_.revert_id());
  auto graph = converter_->StartConversionWithAlternatives(request, native.get());
  if (!graph) return nullptr;
  ContextualCandidateReranker().Rerank(native.get(), context.preceding_text());
  if (config_->use_live_conversion() && request.options().use_zip_code_conversion) {
    PreferStandalonePostalLiteral(composer, native.get());
  }
  // Score the exact protected baseline the live view would display.
  // The foreground segments and their learning state remain untouched.
  if (!ProtectShiftAscii(request, native.get())) return nullptr;
  return MitsumeRanking::Prepare(converter_, request, segments_,
                                std::move(native),
                                std::move(graph));
}

bool EngineConverter::Convert(const composer::Composer& composer,
                              const commands::Context& context,
                              const ConversionPreferences& preferences) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | CONVERSION));
  focused_suggestion_for_learning_ = false;

  DCHECK(request_);
  DCHECK(config_);
  ConversionRequest::Options options;
  options.enable_user_history_for_conversion = preferences.use_history;
  options.deadline = preferences.deadline;
  SetRequestType(ConversionRequest::CONVERSION, options);
  // Keep this override request-local. Do not mutate the shared config or
  // disable native Mozc user history while bypassing Zenz feedback.
  config::Config request_config;
  const config::Config* effective_config = config_.get();
  if (preferences.ignore_zenz_feedback) {
    request_config = *config_;
    request_config.set_use_zenz_feedback_reuse(false);
    effective_config = &request_config;
  }
  ConversionRequest base_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*effective_config)
          .SetOptions(std::move(options))
          .Build();
  const bool local = preferences.local_lexicon && preferences.use_history &&
                     !preferences.ignore_zenz_feedback &&
                     !ExactCandidateOnlyRule(composer, *effective_config, *request_);
  auto scope = local ? converter_->CaptureLocalScope(base_request) : nullptr;
  std::vector<composer::ShiftAsciiSpan> literals;
  if (preferences.protect_shift_ascii && composer.HasShiftAscii()) {
    literals = composer.GetShiftAsciiSpans();
    if (literals.empty()) {
      ResetState();
      return false;
    }
  }
  const auto conversion_request = std::move(base_request)
                                      .WithShiftAsciiSpans(std::move(literals))
                                      .WithLocalScope(scope);

  // The first presentation is the only point at which a response can win.
  // A stale/missing score, a changed pin or an invalid layout always runs
  // the ordinary conversion path. Never wait for or retry a model result.
  local_scope_.reset();
  retained_local_suggestion_ = false;
  local_view_ = false;
  const bool prepared =
      (!composer.HasShiftAscii() || preferences.protect_shift_ascii) &&
      preferences.mitsume_ranking && preferences.mitsume_evidence &&
      preferences.use_history && !preferences.ignore_zenz_feedback &&
      effective_config->use_mitsume_unified_ranking() &&
      !conversion_request.incognito_mode() && !context.is_private_input() &&
      context.input_field_type() == commands::Context::NORMAL &&
      composer.GetInputFieldType() == commands::Context::NORMAL &&
      !EffectivePin(conversion_request.key(), scope) &&
      preferences.mitsume_ranking->Finish(*converter_, conversion_request,
                                         *preferences.mitsume_evidence, segments_);
  if (prepared) {
    local_view_ = preferences.mitsume_ranking->matched_local();
    if (local_view_) local_scope_ = scope;
  } else {
    bool adopted = false;
    if (scope) {
      adopted = converter_->TryStartLocalConversion(
          conversion_request, &segments_, &local_view_);
      // Publication can invalidate the private draft while Space is being
      // solved. Retry once with the new external index only. Never replay
      // model evidence, resize fixed segments or reuse a revoked scope.
      if (!adopted && !converter_->LocalScopeCurrent(*scope, *effective_config)) {
        auto next = converter_->CaptureLocalScope(conversion_request);
        if (LocalLexiconScope::SameContext(scope, next) &&
            !next->external.expired() &&
            (scope->external.owner_before(next->external) ||
             next->external.owner_before(scope->external))) {
          const auto retry = ConversionRequest(conversion_request)
                                 .WithLocalScope(next);
          adopted = converter_->TryStartLocalConversion(
              retry, &segments_, &local_view_);
          if (adopted) scope = std::move(next);
        }
      }
    }
    if (local_view_) local_scope_ = scope;
    if (!adopted &&
        !converter_->StartConversion(conversion_request, &segments_)) {
      if (!preferences.deadline.Expired()) {
        LOG(WARNING) << "StartConversion() failed";
      }
      ResetState();
      return false;
    }

    ContextualCandidateReranker contextual_candidate_reranker;
    contextual_candidate_reranker.Rerank(&segments_, context.preceding_text());
    if (preferences.prevent_candidate_only_english_auto_selection &&
        !PreferJapaneseOverCandidateOnlyEnglish(
            composer, *effective_config, *request_, &segments_)) {
      ResetState();
      return false;
    }
    // The numeric TOP1 override belongs to the ZIP feature. When that feature
    // is disabled, retain the converter's original ranking even in live mode.
    if (preferences.prefer_zipcode_literal_top &&
        conversion_request.options().use_zip_code_conversion) {
      PreferStandalonePostalLiteral(composer, &segments_);
    }

    // An explicit preference takes priority over automatic reranking.
    if (!conversion_request.incognito_mode()) {
      if (const auto index = FindApplicablePin(segments_, local_scope_)) {
        segments_.mutable_conversion_segment(0)->move_candidate(*index, 0);
      }
    }
  }

  if (!ProtectShiftAscii(conversion_request, &segments_)) {
    segments_.clear_conversion_segments();
    ResetState();
    return false;
  }

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
  MozcLeftContextDebugOutput(absl::StrCat(
      "[mozc-left-context] after contextual rerank segments=",
      segments_.DebugString()));
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

  segment_index_ = 0;
  state_ = CONVERSION;
  // If TalkBack is enabled, the candidate list should be always visible to
  // propagate the candidate words to TalkBack. Otherwise, the candidate list
  // is not visible on the first conversion.
  candidate_list_visible_ = request_->is_a11y_talkback_enabled();
  UpdateCandidateList();
  InitializeSelectedCandidateIndices();
  return true;
}

bool EngineConverter::HasApplicablePin() const {
  return CheckState(CONVERSION) &&
         request_type_ == ConversionRequest::CONVERSION &&
         !config_->incognito_mode() && !request_->is_incognito_mode() &&
         FindApplicablePin(segments_, local_scope_).has_value();
}

bool EngineConverter::HasLocalPin(absl::string_view key) const {
  return local_view_ && FilePin(key, local_scope_).has_value();
}

bool EngineConverter::IsSuppressedPair(absl::string_view key,
                                       absl::string_view value) const {
  if (local_view_ && local_scope_) {
    if (const auto index = local_scope_->external.lock();
        index && index->Suppresses(key, value)) return true;
  }
  return converter_->IsSuppressedPair(key, value);
}

bool EngineConverter::GetReadingText(absl::string_view source_text,
                                     std::string* reading,
                                     ConversionDeadline deadline) {
  DCHECK(reading);
  reading->clear();
  Segments reverse_segments;
  if (!converter_->StartReverseConversionUntil(&reverse_segments, source_text,
                                                deadline)) {
    return false;
  }
  if (reverse_segments.segments_size() == 0) {
    LOG(WARNING) << "no segments from reverse conversion";
    return false;
  }
  for (const Segment& segment : reverse_segments) {
    if (segment.candidates_size() == 0) {
      LOG(WARNING) << "got an empty segment from reverse conversion";
      return false;
    }
    reading->append(segment.candidate(0).value);
  }
  return true;
}

namespace {
Attributes GetT13nAttributes(const transliteration::TransliterationType type) {
  Attributes attributes = NO_ATTRIBUTES;
  switch (type) {
    case transliteration::HIRAGANA:  // "ひらがな"
      attributes = HIRAGANA;
      break;
    case transliteration::FULL_KATAKANA:  // "カタカナ"
      attributes = (FULL_WIDTH | KATAKANA);
      break;
    case transliteration::HALF_ASCII:  // "ascII"
      attributes = (HALF_WIDTH | ASCII | ASIS);
      break;
    case transliteration::HALF_ASCII_UPPER:  // "ASCII"
      attributes = (HALF_WIDTH | ASCII | UPPER);
      break;
    case transliteration::HALF_ASCII_LOWER:  // "ascii"
      attributes = (HALF_WIDTH | ASCII | LOWER);
      break;
    case transliteration::HALF_ASCII_CAPITALIZED:  // "Ascii"
      attributes = (HALF_WIDTH | ASCII | CAPITALIZED);
      break;
    case transliteration::FULL_ASCII:  // "ａｓｃＩＩ"
      attributes = (FULL_WIDTH | ASCII | ASIS);
      break;
    case transliteration::FULL_ASCII_UPPER:  // "ＡＳＣＩＩ"
      attributes = (FULL_WIDTH | ASCII | UPPER);
      break;
    case transliteration::FULL_ASCII_LOWER:  // "ａｓｃｉｉ"
      attributes = (FULL_WIDTH | ASCII | LOWER);
      break;
    case transliteration::FULL_ASCII_CAPITALIZED:  // "Ａｓｃｉｉ"
      attributes = (FULL_WIDTH | ASCII | CAPITALIZED);
      break;
    case transliteration::HALF_KATAKANA:  // "ｶﾀｶﾅ"
      attributes = (HALF_WIDTH | KATAKANA);
      break;
    default:
      LOG(ERROR) << "Unknown type: " << type;
      break;
  }
  return attributes;
}

// Cycles ASCII (= Alphanumeric) cases to ASIS → UPPER → LOWER → CAPITALIZED.
// example:
//   "moZc": moZc (ASIS) → MOZC (UPPER) → mozc (LOWER) → Mozc (CAPITALIZED) →
//           moZc (ASIS) → ...
//
// If UPPER, LOWER, or CAPITALIZED is the same as ASIS, skip it and cycle to the
// next case.
// example:
//   "mozc": mozc (ASIS | LOWER) → MOZC (UPPER) → Mozc (CAPITALIZED) →
//           mozc (ASIS | LOWER) →
//   "MOZC": MOZC (ASIS | UPPER) → mozc (LOWER) → Mozc (CAPITALIZED) →
//           MOZC (ASIS | UPPER) →
//   "m": m (ASIS | LOWER) → M (UPPER | CAPACALIZED) → m (ASIS | LOWER) →
//   "M": M (ASIS | UPPER | CAPACALIZED) → m (LOWER) →
//        M (ASIS | UPPER | CAPACALIZED) →
void CycleAlphaCase(Attributes query_attr, CandidateList& candidate_list) {
  Attributes current_attr =
      candidate_list.GetDeepestFocusedCandidate().attributes();

  // If the current case is same as the user typed, move to the next case.
  if (current_attr & ASIS) {
    // The next case is basically UPPER.
    // However, if the ASIS is also UPPER, skip it and move to the LOWER case.
    query_attr |= ((current_attr & UPPER) ? LOWER : UPPER);
    candidate_list.MoveNextAttributes(query_attr);
    return;
  }

  // Move to the next case. If the next case is also ASIS, skip it as it's
  // already cycled before.
  // Try up to 3 times as there are 4 cases and avoid infinite loop.
  const Attributes base_query_attr = query_attr;
  for (int i = 0; i < 3; ++i) {
    // Set query_attr to the next case and move it.
    if (current_attr & UPPER) {
      query_attr = base_query_attr | LOWER;
    } else if (current_attr & LOWER) {
      query_attr = base_query_attr | CAPITALIZED;
    } else if (current_attr & CAPITALIZED) {
      query_attr = base_query_attr | ASIS;
    } else {  // nothing.
      query_attr = base_query_attr | UPPER;
    }
    candidate_list.MoveNextAttributes(query_attr);

    // If the next case is intentional ASIS, no need to skip it.
    if (query_attr & ASIS) {
      break;
    }

    const Attributes new_attr =
        candidate_list.GetDeepestFocusedCandidate().attributes();

    // If the next case is not ASIS, no need to skip it.
    if (!(new_attr & ASIS)) {
      break;
    }

    // This checks an edge case. Even if the next case is also ASIS,
    // but the next case is only available case, we should not skip it.
    // If all possible attributes are covered by the current and next cases,
    // it means the next case is only available case.
    const Attributes sum_attr = new_attr | current_attr;
    if ((sum_attr & ASIS) && (sum_attr & UPPER) && (sum_attr & LOWER) &&
        (sum_attr & CAPITALIZED)) {
      break;
    }

    // The new case also contains ASIS, skip it and get the next case.
    current_attr = new_attr;
  }
}
}  // namespace

bool EngineConverter::ConvertToTransliteration(
    const composer::Composer& composer,
    const transliteration::TransliterationType type) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION | CONVERSION));
  if (CheckState(PREDICTION)) {
    // TODO(komatsu): A better way is to transliterate the key of the
    // focused candidate.  However it takes a long time.
    Cancel();
    DCHECK(CheckState(COMPOSITION));
  }

  Attributes query_attr =
      (GetT13nAttributes(type) &
       (HALF_WIDTH | FULL_WIDTH | ASCII | HIRAGANA | KATAKANA));

  if (CheckState(COMPOSITION | SUGGESTION)) {
    if (!Convert(composer)) {
      LOG(ERROR) << "Conversion failed";
      return false;
    }

    // TODO(komatsu): This is a workaround to transliterate the whole
    // preedit as a single segment.  We should modify
    // converter/converter.cc to enable to accept mozc::Segment::FIXED
    // from the session layer.
    if (segment_index_ + 1 != segments_.conversion_segments_size()) {
      size_t offset = 0;
      for (const Segment& segment :
           segments_.conversion_segments().drop(segment_index_ + 1)) {
        offset += segment.key_len();
      }
      ResizeSegmentWidth(composer, offset);
    }

    DCHECK(CheckState(CONVERSION));

    // The initial transliteration to ASCII is always as-is case.
    // e.g. もZc → moZc
    if (query_attr & ASCII) {
      query_attr |= ASIS;
    }
    candidate_list_.MoveToAttributes(query_attr);
  } else {
    DCHECK(CheckState(CONVERSION));
    Attributes current_attr =
        candidate_list_.GetDeepestFocusedCandidate().attributes();
    const Attributes common_attr = current_attr & query_attr;

    // Transliterations among half-width and full-width will keep the case.
    // e.g. Mozc → Ｍｏｚｃ
    if ((common_attr & ASCII) &&
        ((((query_attr & HALF_WIDTH) && (current_attr & FULL_WIDTH))) ||
         (((query_attr & FULL_WIDTH) && (current_attr & HALF_WIDTH))))) {
      query_attr |= (current_attr & (UPPER | LOWER | CAPITALIZED | ASIS));
    }

    if ((common_attr & ASCII) &&
        ((common_attr & HALF_WIDTH) || (common_attr & FULL_WIDTH))) {
      CycleAlphaCase(query_attr, candidate_list_);
    } else {
      candidate_list_.MoveNextAttributes(query_attr);
    }
  }
  candidate_list_visible_ = false;
  // Treat as top conversion candidate on usage stats.
  selected_candidate_indices_[segment_index_] = 0;
  SegmentFocus();
  return true;
}

bool EngineConverter::ConvertToHalfWidth(const composer::Composer& composer) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION | CONVERSION));
  if (CheckState(PREDICTION)) {
    // TODO(komatsu): A better way is to transliterate the key of the
    // focused candidate.  However it takes a long time.
    Cancel();
    DCHECK(CheckState(COMPOSITION));
  }

  std::string composition;
  if (CheckState(COMPOSITION | SUGGESTION)) {
    composition = composer.GetStringForPreedit();
  } else {
    composition = GetSelectedCandidate(segment_index_).value;
  }

  // TODO(komatsu): make a function to return a logical sum of ScriptType.
  // If composition_ is "あｂｃ", it should be treated as Katakana.
  if (Util::ContainsScriptType(composition, Util::KATAKANA) ||
      Util::ContainsScriptType(composition, Util::HIRAGANA) ||
      Util::ContainsScriptType(composition, Util::KANJI) ||
      Util::IsKanaSymbolContained(composition)) {
    return ConvertToTransliteration(composer, transliteration::HALF_KATAKANA);
  } else {
    return ConvertToTransliteration(composer, transliteration::HALF_ASCII);
  }
}

bool EngineConverter::SwitchKanaType(const composer::Composer& composer) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION | CONVERSION));
  if (CheckState(PREDICTION)) {
    // TODO(komatsu): A better way is to transliterate the key of the
    // focused candidate.  However it takes a long time.
    Cancel();
    DCHECK(CheckState(COMPOSITION));
  }

  Attributes attributes = NO_ATTRIBUTES;
  if (CheckState(COMPOSITION | SUGGESTION)) {
    if (!Convert(composer)) {
      LOG(ERROR) << "Conversion failed";
      return false;
    }

    // TODO(komatsu): This is a workaround to transliterate the whole
    // preedit as a single segment.  We should modify
    // converter/converter.cc to enable to accept mozc::Segment::FIXED
    // from the session layer.
    if (segments_.conversion_segments_size() != 1) {
      uint8_t offset = 0;
      for (size_t i = 0; i < segments_.conversion_segments_size(); ++i) {
        offset += segments_.conversion_segment(i).key_len();
      }
      DCHECK(request_);
      DCHECK(config_);
      const ConversionRequest conversion_request =
          ConversionRequestBuilder()
              .SetComposer(composer)
              .SetRequestView(*request_)
              .SetConfigView(*config_)
              .SetRequestType(ConversionRequest::CONVERSION)
              .Build();
      if (!converter_->ResizeSegments(&segments_, conversion_request, 0,
                                      {offset})) {
        LOG(WARNING) << "ResizeSegment failed for segments.";
        DLOG(WARNING) << segments_.DebugString();
      }
      UpdateCandidateList();
    }

    attributes = (FULL_WIDTH | KATAKANA);
  } else {
    const Attributes current_attributes =
        candidate_list_.GetDeepestFocusedCandidate().attributes();
    // "漢字" -> "かんじ" -> "カンジ" -> "ｶﾝｼﾞ" -> "かんじ" -> ...
    if (current_attributes & HIRAGANA) {
      attributes = (FULL_WIDTH | KATAKANA);
    } else if ((current_attributes & KATAKANA) &&
               (current_attributes & FULL_WIDTH)) {
      attributes = (HALF_WIDTH | KATAKANA);
    } else {
      attributes = HIRAGANA;
    }
  }

  DCHECK(CheckState(CONVERSION));
  candidate_list_.MoveNextAttributes(attributes);
  candidate_list_visible_ = false;
  // Treat as top conversion candidate on usage stats.
  selected_candidate_indices_[segment_index_] = 0;
  SegmentFocus();
  return true;
}

bool EngineConverter::Suggest(const composer::Composer& composer,
                              const commands::Context& context,
                              const ConversionPreferences& preferences) {
  DCHECK(CheckState(COMPOSITION | SUGGESTION));
  candidate_list_visible_ = false;

  // Normalize the current state by resetting the previous state.
  ResetState();

  // If we are on a password field, suppress suggestion.
  if (!preferences.request_suggestion ||
      composer.GetInputFieldType() == commands::Context::PASSWORD) {
    return false;
  }

  // Initialize the conversion request and segments for suggestion.
  ConversionRequest::Options options;
  options.enable_user_history_for_conversion = preferences.use_history;
  segments_.clear_conversion_segments();

  const size_t cursor = composer.GetCursor();

  // We have four (2x2) conditions for
  // (use_prediction_candidate, use_partial_composition):
  // - (false, false): Original suggestion behavior on desktop.
  // - (false, true): Never happens.
  // - (true, false): Mobile suggestion with richer candidates through
  //                  prediction API.
  // - (true, true): Mobile suggestion with richer candidates through
  //                  prediction API, using partial composition text.
  const bool use_prediction_candidate = request_->mixed_conversion();
  const bool use_partial_composition =
      (cursor != composer.GetLength() && cursor != 0 &&
       request_->mixed_conversion());

  // Setup request based on the above two flags.
  options.use_actual_converter_for_realtime_conversion = true;
  if (use_partial_composition) {
    // Auto partial suggestion should be activated only when we use all the
    // composition.
    // Note: For now, use_partial_composition is only for mobile typing.
    SetRequestType(ConversionRequest::PARTIAL_PREDICTION, options);
  } else {
    options.create_partial_candidates = request_->auto_partial_suggestion();
    if (use_prediction_candidate) {
      SetRequestType(ConversionRequest::PREDICTION, options);
    } else {
      SetRequestType(ConversionRequest::SUGGESTION, options);
    }
  }

  DCHECK(config_);
  ConversionRequestBuilder suggestion_builder;
  suggestion_builder.SetComposer(composer)
      .SetRequestView(*request_)
      .SetContextView(context)
      .SetConfigView(*config_)
      .SetOptions(std::move(options));
  if (!use_partial_composition && !use_prediction_candidate &&
      ExactCandidateOnlyRule(composer, *config_, *request_) != nullptr) {
    // The full conversion key includes the unresolved final Roman suffix.
    // Other suggestions must retain their original predictive trimming.
    suggestion_builder.SetKey(composer.GetQueryForConversion());
  }
  auto base_request = suggestion_builder.Build();
  const bool local = preferences.local_lexicon && preferences.use_history &&
                     !ExactCandidateOnlyRule(composer, *config_, *request_);
  const auto scope = local
                         ? converter_->CaptureLocalScope(base_request)
                         : nullptr;
  const auto conversion_request = std::move(base_request).WithLocalScope(scope);

  // Start actual suggestion/prediction.
  bool result = converter_->StartPrediction(conversion_request, &segments_);
  if (!result) {
    MOZC_VLOG(1)
        << "Start(Partial?)(Suggestion|Prediction)ForRequest() returns no "
           "suggestions.";
    // Clear segments and keep the context
    converter_->CancelConversion(&segments_);
    return false;
  }

  // Fill incognito candidates if required.
  // The candidates are always from suggestion API
  // as richer results are not needed.
  if (request_->fill_incognito_candidate_words()) {
    ConversionRequest::Options incognito_options = conversion_request.options();
    incognito_options.enable_user_history_for_conversion = false;
    incognito_options.request_type = use_partial_composition
                                         ? ConversionRequest::PARTIAL_SUGGESTION
                                         : ConversionRequest::SUGGESTION;
    incognito_options.incognito_mode = true;
    const ConversionRequest incognito_conversion_request =
        ConversionRequestBuilder()
            .SetConversionRequestView(conversion_request)
            .SetConfigView(*config_)
            .SetOptions(std::move(incognito_options))
            .Build();
    incognito_segments_.Clear();
    result = converter_->StartPrediction(incognito_conversion_request,
                                         &incognito_segments_);
    if (!result) {
      MOZC_VLOG(1)
          << "Start(Partial?)SuggestionForRequest() for incognito request "
             "returned no suggestions.";
      // TODO(noriyukit): Check if fall through here is ok.
    }
  }
  DCHECK_EQ(segments_.conversion_segments_size(), 1);

  // Copy current suggestions so that we can merge
  // prediction/suggestions later
  local_view_ = scope && scope->completion_hit.load();
  if (local_view_) local_scope_ = scope;
  if (!LocalLexiconCurrent()) {
    converter_->CancelConversion(&segments_);
    ResetState();
    return false;
  }
  previous_suggestions_ = segments_.conversion_segment(0);

  // Overwrite the request type to SUGGESTION.
  // Without this logic, a candidate gets focused that is unexpected behavior.
  request_type_ = ConversionRequest::SUGGESTION;

  // TODO(komatsu): the next line can be deleted.
  segment_index_ = 0;
  state_ = SUGGESTION;
  UpdateCandidateList();
  candidate_list_visible_ = true;
  InitializeSelectedCandidateIndices();
  return true;
}

bool EngineConverter::IsEmptySegment(const Segment& segment) const {
  return ((segment.candidates_size() == 0) &&
          (segment.meta_candidates_size() == 0));
}

bool EngineConverter::Predict(const composer::Composer& composer,
                              const commands::Context& context,
                              const ConversionPreferences& preferences) {
  // TODO(komatsu): DCHECK should be
  // DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION));
  DCHECK(CheckState(COMPOSITION | SUGGESTION | CONVERSION | PREDICTION));
  ResetResult();

  // Keep the focused suggestion's provenance until a replacement candidate
  // list has actually been built. A failed expansion must not turn the held
  // suggestion into an unrelated prediction.
  // Initialize the segments and conversion_request for prediction
  ConversionRequest::Options options;
  options.enable_user_history_for_conversion = preferences.use_history;
  DCHECK(request_);
  DCHECK(config_);
  SetRequestType(ConversionRequest::PREDICTION, options);
  options.use_actual_converter_for_realtime_conversion = true;
  ConversionRequest base_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .Build();
  const bool local = preferences.local_lexicon && preferences.use_history &&
                     !ExactCandidateOnlyRule(composer, *config_, *request_);
  const auto scope = local
                         ? converter_->CaptureLocalScope(base_request)
                         : nullptr;
  const auto conversion_request = std::move(base_request).WithLocalScope(scope);

  // Never prepend a previous local suggestion to an unauthorized expansion.
  // A focused list must retain its IDs until replacement succeeds.
  const bool stale = local_view_ &&
      (!LocalLexiconCurrent() ||
       previous_suggestions_.key() != conversion_request.key());
  if (stale && CheckState(PREDICTION)) return false;
  const bool discard_previous = stale || (local_view_ && !scope);
  if (discard_previous && !CheckState(PREDICTION)) {
    previous_suggestions_.clear();
    local_scope_.reset();
    retained_local_suggestion_ = false;
    local_view_ = false;
  }

  const bool predict_first =
      !CheckState(PREDICTION) && IsEmptySegment(previous_suggestions_);

  const bool predict_expand =
      (CheckState(PREDICTION) && !IsEmptySegment(previous_suggestions_) &&
       candidate_list_.size() > 0 && candidate_list_.focused() &&
       candidate_list_.focused_index() == candidate_list_.last_index());

  if (discard_previous && CheckState(PREDICTION) && !predict_expand) {
    return false;
  }
  if (predict_expand) {
    // Expansion is speculative: preserve the held suggestion and its focused
    // candidate if the predictor fails or produces no usable candidates.
    // In particular, never rebuild CandidateList from an empty Segments.
    Segments expanded = segments_;
    expanded.clear_conversion_segments();
    const bool started = discard_previous
        ? converter_->StartPrediction(conversion_request, &expanded)
        : converter_->StartPredictionWithPreviousSuggestion(
              conversion_request, previous_suggestions_, &expanded);
    if (!started || expanded.conversion_segments_size() != 1 ||
        expanded.conversion_segment(0).candidates_size() == 0 ||
        (local_view_ && !LocalLexiconCurrent()) ||
        (scope && !converter_->LocalScopeCurrent(*scope, *config_))) {
      return false;
    }
    if (discard_previous) {
      previous_suggestions_.clear();
      local_scope_.reset();
      retained_local_suggestion_ = false;
      local_view_ = false;
    }
    segments_ = std::move(expanded);
  } else {
    segments_.clear_conversion_segments();
    if (predict_first) {
      if (!converter_->StartPredictionWithPreviousSuggestion(
              conversion_request, previous_suggestions_, &segments_)) {
        ResetState();
        return false;
      }
    } else {
      converter_->PrependCandidates(conversion_request, previous_suggestions_,
                                    &segments_);
    }
  }

  if (scope && scope->completion_hit.load()) {
    retained_local_suggestion_ |= local_view_ && local_scope_ &&
        local_scope_->type == RequestType::SUGGESTION;
    local_view_ = true;
    local_scope_ = scope;
  }
  // This marker refers to the old displayed suggestion IDs. It must only be
  // invalidated after successfully replacing that list.
  focused_suggestion_for_learning_ = false;
  segment_index_ = 0;
  state_ = PREDICTION;
  UpdateCandidateList();
  candidate_list_visible_ = true;
  InitializeSelectedCandidateIndices();
  return true;
}

void EngineConverter::MaybeExpandPrediction(
    const composer::Composer& composer, const commands::Context* current) {
  DCHECK(CheckState(PREDICTION | CONVERSION));

  // Expand the current suggestions and fill with Prediction results.
  if (!CheckState(PREDICTION) || IsEmptySegment(previous_suggestions_) ||
      !candidate_list_.focused() ||
      candidate_list_.focused_index() != candidate_list_.last_index()) {
    return;
  }
  // A displayed suggestion can be held while a trailing romaji is pending.
  // Do not merge that stale list into a prediction for a different key.
  // On a matching key the original end-of-list expansion remains available.
  if (focused_suggestion_for_learning_ &&
      previous_suggestions_.key() != composer.GetQueryForPrediction()) {
    return;
  }

  DCHECK(CheckState(PREDICTION));
  ResetResult();

  // Candidate indices and integer IDs are local to one prediction result.
  // Preserve the focused candidate by its reading and surface, rather than
  // interpreting an old index as a candidate in a newly generated list.
  if (segments_.conversion_segments_size() != 1) {
    return;
  }
  const Segment& previous_segment = segments_.conversion_segment(0);
  const int previous_id = candidate_list_.focused_id();
  const size_t previous_row = candidate_list_.focused_index() -
                              candidate_list_.GetVisibleRange().first;
  if (!previous_segment.is_valid_index(previous_id)) {
    return;
  }
  const converter::Candidate& previous_candidate =
      previous_segment.candidate(previous_id);
  const std::string previous_key = previous_candidate.key;
  const std::string previous_value = previous_candidate.value;
  commands::Context expansion;
  auto preferences = conversion_preferences_;
  // No surrounding text is needed here. Do not infer a new grant from a
  // held suggestion, even if it came from the same reading.
  preferences.local_lexicon =
      current && current->local_lexicon_normal_input() &&
      !current->is_private_input() &&
      current->input_field_type() == commands::Context::NORMAL;
  if (preferences.local_lexicon) {
    expansion.set_local_lexicon_normal_input(current->local_lexicon_normal_input());
    if (current->has_revision()) expansion.set_revision(current->revision());
  }
  if (!Predict(composer, expansion, preferences)) {
    return;
  }

  // Successful expansion always has a nonempty regular candidate list (the
  // speculative Predict path rejects empty results). The old candidate may
  // have moved, disappeared, or received a different numeric candidate ID.
  const Segment& expanded_segment = segments_.conversion_segment(0);
  bool restored = false;
  for (size_t i = 0; i < candidate_list_.size(); ++i) {
    const Candidate& item = candidate_list_.candidate(i);
    if (item.HasSubcandidateList() ||
        !expanded_segment.is_valid_index(item.id())) {
      continue;
    }
    const converter::Candidate& candidate =
        expanded_segment.candidate(item.id());
    if (candidate.key == previous_key && candidate.value == previous_value) {
      restored = candidate_list_.MoveToId(item.id());
      break;
    }
  }
  if (restored) {
    candidate_list_.SetFocusedVisibleRow(previous_row);
  } else {
    // No equivalent candidate survived: do not select an unrelated result at
    // the old integer index. CandidateNext() will wrap from here to the new
    // first candidate. This also works when the expanded list shrinks.
    candidate_list_.MoveLast();
  }
  UpdateSelectedCandidateIndex();
}

void EngineConverter::Cancel() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  ResetResult();

  // Clear segments and keep the context
  converter_->CancelConversion(&segments_);
  ResetState();
}

void EngineConverter::Reset() {
  DCHECK(CheckState(COMPOSITION | SUGGESTION | PREDICTION | CONVERSION));

  // Even if composition mode, call ResetConversion
  // in order to clear history segments.
  converter_->ResetConversion(&segments_);

  // Reset() must also clear the pending output result.  In COMPOSITION state,
  // callers such as Session::CommitStringDirectly() may reset the converter
  // before setting their own direct-commit result.  If a previous CommitPreedit
  // left result_ populated, PopOutput() would otherwise emit that stale result
  // instead of the direct-commit string.
  ResetResult();

  if (CheckState(COMPOSITION)) {
    return;
  }

  // Reset segments (and its internal context)
  ResetState();
}

void EngineConverter::Commit(const composer::Composer& composer,
                             const commands::Context& context) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  if (!UpdateResult(0, segments_.conversion_segments_size(), nullptr)) {
    Cancel();
    ResetState();
    return;
  }

  for (size_t i = 0; i < segments_.conversion_segments_size();
       i += GetSegmentSpan(i)) {
    const int cand_idx = GetCandidateIndexForConverter(i);
    if (!converter_->CommitSegmentValue(&segments_, i, cand_idx)) {
      LOG(WARNING) << "Failed to commit segment " << i;
    }
  }
  CommitSegmentsSize(state_, context);
  DCHECK(request_);
  DCHECK(config_);
  // A suggestion promoted to a focused prediction still represents the
  // original explicitly selected suggestion.  Do not lose that provenance
  // when Session switches to CONVERSION and uses the ordinary Commit path.
  // This marker is set only by successful suggestion-list focus and cleared
  // on a fresh conversion, prediction, cancellation, or completed commit.
  ConversionRequest::Options options;
  options.enable_verified_suggestion_segment_learning =
      focused_suggestion_for_learning_ && !request_->mixed_conversion() &&
      !request_->zero_query_suggestion() && conversion_preferences_.use_history;
  const ConversionRequest conversion_request = ConversionRequestBuilder()
                                                   .SetComposer(composer)
                                                   .SetRequestView(*request_)
                                                   .SetContextView(context)
                                                   .SetConfigView(*config_)
                                                   .SetOptions(options)
                                                   .Build();
  converter_->FinishConversion(conversion_request, &segments_);
  ResetState();
}

void EngineConverter::CommitContext(const composer::Composer& composer,
                                    const commands::Context& context) {
  const ConversionRequest conversion_request = ConversionRequestBuilder()
                                                   .SetComposer(composer)
                                                   .SetRequestView(*request_)
                                                   .SetContextView(context)
                                                   .SetConfigView(*config_)
                                                   .Build();
  converter_->CommitContext(conversion_request);
}

bool EngineConverter::LearnExternalConversionResult(
    absl::string_view key,
    absl::string_view value,
    const commands::Context& context) {
  if (key.empty() || value.empty()) {
    return false;
  }

  DCHECK(request_);
  DCHECK(config_);

  if (!conversion_preferences_.use_history) {
    return false;
  }

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;

  // This path intentionally learns exactly one external full-sequence
  // conversion result.  It must not write Zenz feedback TSV records or infer
  // segment-local evidence.
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .SetKey(key)
          .Build();

  return converter_->LearnExternalConversionResult(
      conversion_request, key, value);
}

bool EngineConverter::LearnExternalConversionSegments(
    absl::Span<const ExternalConversionSegment> segments,
    const commands::Context& context) {
  if (segments.empty()) {
    return false;
  }

  DCHECK(request_);
  DCHECK(config_);

  if (!conversion_preferences_.use_history) {
    return false;
  }

  std::string full_key;
  for (const ExternalConversionSegment& segment : segments) {
    if (segment.key.empty() || segment.value.empty()) {
      return false;
    }
    absl::StrAppend(&full_key, segment.key);
  }

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;

  // Learn one externally committed segmented result.  The segment list is
  // already projected by session code and represents a virtual normal
  // conversion commit, not segment-local Zenz feedback-store records.
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .SetKey(full_key)
          .Build();

  return converter_->LearnExternalConversionSegments(
      conversion_request, segments);
}

uint64_t EngineConverter::LearnExternalConversionResultReversibly(
    absl::string_view key,
    absl::string_view value,
    const commands::Context& context) {
  if (key.empty() || value.empty() ||
      external_learning_revert_segments_.size() >=
          kMaxExternalLearningRevertEntries) {
    return 0;
  }

  DCHECK(request_);
  DCHECK(config_);
  if (!conversion_preferences_.use_history) {
    return 0;
  }

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;
  options.reversible_external_learning = true;
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .SetKey(key)
          .Build();

  Segments revert_segments;
  if (!converter_->LearnExternalConversionResultReversibly(
          conversion_request, key, value, &revert_segments)) {
    return 0;
  }
  const uint64_t revert_id = revert_segments.revert_id();
  if (revert_id == 0) {
    LOG(ERROR) << "Reversible external learning returned no revert_id";
    return 0;
  }
  external_learning_revert_segments_.push_back(revert_segments);
  return revert_id;
}

uint64_t EngineConverter::LearnExternalConversionSegmentsReversibly(
    absl::Span<const ExternalConversionSegment> segments,
    const commands::Context& context) {
  if (segments.empty() ||
      external_learning_revert_segments_.size() >=
          kMaxExternalLearningRevertEntries) {
    return 0;
  }

  DCHECK(request_);
  DCHECK(config_);
  if (!conversion_preferences_.use_history) {
    return 0;
  }

  std::string full_key;
  for (const ExternalConversionSegment& segment : segments) {
    if (segment.key.empty() || segment.value.empty()) {
      return 0;
    }
    absl::StrAppend(&full_key, segment.key);
  }

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;
  options.reversible_external_learning = true;
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .SetKey(full_key)
          .Build();

  Segments revert_segments;
  if (!converter_->LearnExternalConversionSegmentsReversibly(
          conversion_request, segments, &revert_segments)) {
    return 0;
  }
  const uint64_t revert_id = revert_segments.revert_id();
  if (revert_id == 0) {
    LOG(ERROR) << "Reversible external segment learning returned no revert_id";
    return 0;
  }
  external_learning_revert_segments_.push_back(revert_segments);
  return revert_id;
}

bool EngineConverter::RevertExternalConversionLearning(uint64_t revert_id) {
  const auto it = std::find_if(
      external_learning_revert_segments_.begin(),
      external_learning_revert_segments_.end(),
      [revert_id](const Segments& segments) {
        return segments.revert_id() == revert_id;
      });
  if (it == external_learning_revert_segments_.end()) {
    return false;
  }

  converter_->RevertConversion(&*it);
  external_learning_revert_segments_.erase(it);
  return true;
}

bool EngineConverter::ConfirmExternalConversionLearning(uint64_t revert_id) {
  const auto it = std::find_if(
      external_learning_revert_segments_.begin(),
      external_learning_revert_segments_.end(),
      [revert_id](const Segments& segments) {
        return segments.revert_id() == revert_id;
      });
  if (it == external_learning_revert_segments_.end()) {
    return false;
  }

  converter_->DiscardConversionRevertState(&*it);
  external_learning_revert_segments_.erase(it);
  return true;
}

// The successful successor and the old owner share the same backing
// converter. Move opaque rollback tokens exactly once; Clone() must
// continue to drop ownership in ordinary snapshots/Undo contexts.
bool EngineConverter::TransferExternalConversionLearningOwnershipTo(
    EngineConverterInterface* successor) {
  if (successor == nullptr || successor == this) {
    return false;
  }
  return successor->ReceiveExternalConversionLearningOwnership(
      converter_.get(), &external_learning_revert_segments_);
}

bool EngineConverter::ReceiveExternalConversionLearningOwnership(
    const ConverterInterface* source_backend,
    std::vector<Segments>* handles) {
  if (source_backend == nullptr || source_backend != converter_.get() ||
      handles == nullptr || !external_learning_revert_segments_.empty()) {
    return false;
  }
  external_learning_revert_segments_ = std::move(*handles);
  return true;
}

bool EngineConverter::ResolveExternalConversionSegments(
    absl::string_view key, absl::string_view value,
    const commands::Context& context,
    std::vector<ExternalConversionSegment>* segments) {
  if (segments == nullptr) {
    return false;
  }
  segments->clear();
  if (key.empty() || value.empty()) {
    return false;
  }

  DCHECK(request_);
  DCHECK(config_);

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = false;

  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .SetKey(key)
          .Build();

  return converter_->ResolveExternalConversionSegments(
      conversion_request, key, value, segments);
}

bool EngineConverter::EvaluateExternalConversionSegments(
    absl::Span<const ExternalConversionSegment> segments,
    const commands::Context& context,
    std::vector<ExternalConversionSegment>* evaluated_segments) {
  if (evaluated_segments == nullptr) {
    return false;
  }
  evaluated_segments->clear();
  if (segments.empty()) {
    return false;
  }

  DCHECK(request_);
  DCHECK(config_);

  std::string full_key;
  for (const ExternalConversionSegment& segment : segments) {
    if (segment.key.empty() || segment.value.empty()) {
      return false;
    }
    absl::StrAppend(&full_key, segment.key);
  }

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = false;

  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .SetKey(full_key)
          .Build();

  return converter_->EvaluateExternalConversionSegments(
      conversion_request, segments, evaluated_segments);
}

void EngineConverter::LookupUserDictionaryPrefixEntries(
    absl::string_view key,
    std::vector<UserDictionaryLookupResult>* results) const {
  if (results == nullptr) {
    return;
  }
  results->clear();
  if (!converter_) {
    return;
  }
  converter_->LookupUserDictionaryPrefixEntries(key, results);
}

bool EngineConverter::CommitSuggestionInternal(
    const composer::Composer& composer, const commands::Context& context,
    size_t* consumed_key_size) {
  DCHECK(consumed_key_size);
  DCHECK(CheckState(SUGGESTION));
  if (!LocalLexiconCurrent() ||
      (local_view_ && (context.is_private_input() ||
                       context.input_field_type() != commands::Context::NORMAL ||
                       composer.GetInputFieldType() != commands::Context::NORMAL)))
    return false;
  ResetResult();
  const std::string preedit = composer.GetStringForPreedit();

  if (!UpdateResult(0, segments_.conversion_segments_size(),
                    consumed_key_size)) {
    // Do not need to call Cancel like Commit because the current
    // state is SUGGESTION.
    ResetState();
    return false;
  }

  const size_t preedit_length = Util::CharsLen(preedit);

  // TODO(horo): When we will support hardware keyboard and introduce
  // shift+enter keymap in Android, this if condition may be insufficient.
  if (request_->zero_query_suggestion() &&
      *consumed_key_size < composer.GetLength()) {
    // A candidate was chosen from partial suggestion.
    if (!converter_->CommitPartialSuggestionSegmentValue(
            &segments_, 0, GetCandidateIndexForConverter(0),
            Util::Utf8SubString(preedit, 0, *consumed_key_size),
            Util::Utf8SubString(preedit, *consumed_key_size,
                                preedit_length - *consumed_key_size))) {
      LOG(WARNING) << "CommitPartialSuggestionSegmentValue failed";
      return false;
    }
    CommitSegmentsSize(EngineConverterInterface::SUGGESTION, context);
    InitializeSelectedCandidateIndices();
    // One or more segments must exist because new segment is inserted
    // just after the committed segment.
    DCHECK_GT(segments_.conversion_segments_size(), 0);
  } else {
    // Not partial suggestion so let's reset the state.
    if (!converter_->CommitSegmentValue(&segments_, 0,
                                        GetCandidateIndexForConverter(0))) {
      LOG(WARNING) << "CommitSegmentValue failed";
      return false;
    }
    CommitSegmentsSize(EngineConverterInterface::SUGGESTION, context);
    DCHECK(config_);
    // Only a complete desktop suggestion commit may request a separate
    // learning view. The ordinary commit, output, and undo ownership stay
    // unchanged; mobile/mixed and zero-query commits retain their old path.
    ConversionRequest::Options options;
    options.enable_verified_suggestion_segment_learning =
        !request_->mixed_conversion() && !request_->zero_query_suggestion() &&
        conversion_preferences_.use_history;
    const ConversionRequest conversion_request = ConversionRequestBuilder()
                                                     .SetComposer(composer)
                                                     .SetRequestView(*request_)
                                                     .SetContextView(context)
                                                     .SetConfigView(*config_)
                                                     .SetOptions(options)
                                                     .Build();
    converter_->FinishConversion(conversion_request, &segments_);
    DCHECK_EQ(0, segments_.conversion_segments_size());
    ResetState();
  }
  return true;
}

bool EngineConverter::CommitSuggestionByIndex(
    const size_t index, const composer::Composer& composer,
    const commands::Context& context, size_t* consumed_key_size) {
  DCHECK(CheckState(SUGGESTION));
  if (!candidate_list_.MoveToVisibleIndex(index)) {
    LOG(ERROR) << "index is out of the visible range: " << index;
    return false;
  }
  UpdateSelectedCandidateIndex();
  return CommitSuggestionInternal(composer, context, consumed_key_size);
}

bool EngineConverter::CommitSuggestionById(const int id,
                                           const composer::Composer& composer,
                                           const commands::Context& context,
                                           size_t* consumed_key_size) {
  DCHECK(CheckState(SUGGESTION));
  if (!candidate_list_.MoveToId(id)) {
    // Don't use CandidateMoveToId() method, which overwrites candidates.
    // This is harmful for EXPAND_SUGGESTION session command.
    LOG(ERROR) << "No id found";
    return false;
  }
  UpdateSelectedCandidateIndex();
  return CommitSuggestionInternal(composer, context, consumed_key_size);
}

void EngineConverter::CommitHeadToFocusedSegments(
    const composer::Composer& composer, const commands::Context& context,
    size_t* consumed_key_size) {
  CommitSegmentsInternal(composer, context,
                         segment_index_ + GetSegmentSpan(segment_index_),
                         consumed_key_size);
}

void EngineConverter::CommitFirstSegment(const composer::Composer& composer,
                                         const commands::Context& context,
                                         size_t* consumed_key_size) {
  CommitSegmentsInternal(composer, context, GetSegmentSpan(0),
                         consumed_key_size);
}

void EngineConverter::CommitSegmentsInternal(const composer::Composer& composer,
                                             const commands::Context& context,
                                             size_t segments_to_commit,
                                             size_t* consumed_key_size) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  DCHECK(segments_.conversion_segments_size() >= segments_to_commit);
  ResetResult();
  candidate_list_visible_ = false;
  *consumed_key_size = 0;

  // If the selected candidate on the first segment covers all conversion
  // segments (e.g. full-sentence candidate), commit the entire conversion
  // rather than partially committing only the first segment.
  if (IsFullSentenceCandidateSelected()) {
    Commit(composer, context);
    return;
  }

  // If commit all segments, just call Commit.
  if (segments_.conversion_segments_size() <= segments_to_commit) {
    Commit(composer, context);
    return;
  }

  // Store the first conversion segment to the result.
  if (!UpdateResult(0, segments_to_commit, nullptr)) {
    // If the selected candidate of the first segment has the command
    // attribute, Cancel is performed instead of Commit.
    Cancel();
    ResetState();
    return;
  }

  for (size_t i = 0; i < segments_to_commit; ++i) {
    // Accumulate the size of every covered raw segment's key so that the
    // composer consumes the entire reading of multi-segment candidates.
    *consumed_key_size += segments_.conversion_segment(i).key_len();
  }

  std::vector<size_t> candidate_ids;
  for (size_t i = 0; i < segments_to_commit; i += GetSegmentSpan(i)) {
    // Select one candidate per logical segment, skipping covered segments.
    candidate_ids.push_back(GetCandidateIndexForConverter(i));
  }
  if (!converter_->CommitSegments(&segments_, candidate_ids)) {
    LOG(WARNING) << "CommitSegments failed";
  }

  // Commit the [0, segments_to_commit - 1] conversion segment.
  CommitSegmentsSize(segments_to_commit);

  // Adjust the segment_index, since the [0, segment_to_commit - 1] segments
  // disappeared.
  // Note that segment_index_ is unsigned.
  segment_index_ = segment_index_ > segments_to_commit
                       ? segment_index_ - segments_to_commit
                       : 0;
  UpdateCandidateList();
}

namespace {

bool InitRerankedPreeditCommitSegmentsWithSegmentKeys(
    absl::string_view key,
    absl::string_view value,
    const std::vector<std::string>& segment_keys,
    Segments* segments) {
  if (segment_keys.empty()) {
    return false;
  }

  std::string joined_key;
  joined_key.reserve(key.size());
  for (const std::string& segment_key : segment_keys) {
    if (segment_key.empty()) {
      return false;
    }
    joined_key.append(segment_key);
  }

  // This segmented path is intentionally narrow.  It is used only for raw
  // hiragana commits after ConvertCancel, where key and value are identical.
  // If normalization changed the committed value or the saved segment keys no
  // longer match the restored preedit, fall back to the regular single-segment
  // CommitPreedit path.
  if (joined_key != key || joined_key != value) {
    return false;
  }

  segments->clear_conversion_segments();
  for (const std::string& segment_key : segment_keys) {
    Segment* segment = segments->add_segment();
    segment->set_key(segment_key);
    segment->set_segment_type(Segment::FIXED_VALUE);

    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = segment_key;
    candidate->content_key = segment_key;
    candidate->value = segment_key;
    candidate->content_value = segment_key;
    candidate->attributes |= converter::Attribute::RERANKED;
  }
  return true;
}

}  // namespace

void EngineConverter::CommitPreedit(const composer::Composer& composer,
                                    const commands::Context& context) {
  CommitPreedit(composer, context, false);
}

void EngineConverter::CommitPreedit(const composer::Composer& composer,
                                    const commands::Context& context,
                                    bool mark_preedit_as_reranked) {
  CommitPreedit(composer, context, mark_preedit_as_reranked,
                std::vector<std::string>());
}

void EngineConverter::CommitPreedit(
    const composer::Composer& composer,
    const commands::Context& context,
    bool mark_preedit_as_reranked,
    const std::vector<std::string>& segment_keys) {
  const std::string key = composer.GetQueryForConversion();
  const std::string preedit =
      composer.PreferredEnglishSurface(composer.GetStringForSubmission());
  std::string normalized_preedit = TextNormalizer::NormalizeText(preedit);
  output::FillPreeditResult(preedit, &result_);

  // Add ResultToken
  commands::ResultToken* token = result_.add_tokens();
  token->set_key(preedit);
  token->set_value(preedit);
  if (config_->use_nagamochi_history() && conversion_preferences_.use_history) {
    result_.set_selected_alternative(mark_preedit_as_reranked);
  }

  // Cursor offset needs to be calculated based on normalized text.
  output::FillCursorOffsetResult(CalculateCursorOffset(normalized_preedit),
                                 &result_);
  if (!mark_preedit_as_reranked ||
      !InitRerankedPreeditCommitSegmentsWithSegmentKeys(
          key, normalized_preedit, segment_keys, &segments_)) {
    segments_.InitForCommit(key, normalized_preedit);
  }
  if (mark_preedit_as_reranked && segments_.conversion_segments_size() == 1 &&
      segments_.conversion_segment(0).candidates_size() == 1) {
    segments_.mutable_conversion_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
  }
  CommitSegmentsSize(EngineConverterInterface::COMPOSITION, context);
  DCHECK(request_);
  DCHECK(config_);
  // the request mode is CONVERSION, as the user experience
  // is similar to conversion. UserHistoryPredictor distinguishes
  // CONVERSION from SUGGESTION now.
  ConversionRequest::Options options;
  SetRequestType(ConversionRequest::CONVERSION, options);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetContextView(context)
          .SetConfigView(*config_)
          .SetOptions(std::move(options))
          .Build();
  converter_->FinishConversion(conversion_request, &segments_);
  ResetState();
}

void EngineConverter::CommitHead(size_t count,
                                 const composer::Composer& composer,
                                 size_t* consumed_key_size) {
  std::string preedit = composer.GetStringForSubmission();
  if (count > preedit.length()) {
    *consumed_key_size = preedit.length();
  } else {
    *consumed_key_size = count;
  }
  Util::Utf8SubString(preedit, 0, *consumed_key_size, &preedit);
  const std::string composition = TextNormalizer::NormalizeText(preedit);
  output::FillPreeditResult(composition, &result_);
  output::FillCursorOffsetResult(CalculateCursorOffset(composition), &result_);
}

void EngineConverter::Revert() { converter_->RevertConversion(&segments_); }

void EngineConverter::RevertCommit() {
  converter_->RevertCommittedConversion(&segments_);
}

void EngineConverter::ConfirmLastCommitLearning() {
  converter_->DiscardConversionRevertState(&segments_);
}

bool EngineConverter::DeleteCandidateFromHistory(std::optional<int> id) {
  if (id == std::nullopt) {
    if (!candidate_list_.focused()) {
      return false;
    }
    const Candidate& cand = candidate_list_.focused_candidate();
    id = cand.id();
  } else {
    if (segment_index_ >= segments_.conversion_segments_size()) {
      return false;
    }
    const Segment& segment = segments_.conversion_segment(segment_index_);
    if (!segment.is_valid_index(*id)) {
      return false;
    }
  }
  DCHECK(id.has_value());
  return converter_->DeleteCandidateFromHistory(
      segments_, segments_.history_segments_size() + segment_index_, *id);
}

bool EngineConverter::DeleteOrSuppressCandidate(std::optional<int> id,
                                                CandidateRemoval mode) {
  if (segment_index_ >= segments_.conversion_segments_size()) {
    return false;
  }

  if (id == std::nullopt) {
    if (mode != CandidateRemoval::kFromKeymap || !candidate_list_.focused()) {
      return false;
    }
    id = candidate_list_.focused_candidate().id();
  }

  const Segment& segment = segments_.conversion_segment(segment_index_);
  switch (GetCandidateDeletionAction(segment, *id,
                                     AllowsLastCandidateSuppression())) {
    case CandidateDeletionAction::kDeleteHistory:
      if (mode != CandidateRemoval::kFromKeymap) return false;
      return converter_->DeleteCandidateFromHistory(
          segments_, segments_.history_segments_size() + segment_index_, *id);
    case CandidateDeletionAction::kSuppress: {
      const converter::Candidate& candidate = segment.candidate(*id);
      return converter_->AddSuppressionEntry(candidate.key, candidate.value);
    }
    case CandidateDeletionAction::kNone:
      return false;
  }
  return false;
}

void EngineConverter::SegmentFocusInternal(size_t index) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  candidate_list_visible_ = false;
  if (CheckState(PREDICTION)) {
    return;  // Do nothing.
  }
  ResetResult();

  if (segment_index_ == index) {
    return;
  }

  SegmentFix();
  segment_index_ = index;
  UpdateCandidateList();
}

void EngineConverter::SegmentFocusRight() {
  DCHECK_LT(segment_index_, segments_.conversion_segments_size());
  const size_t span =
      GetSelectedCandidate(segment_index_).effective_converted_segment_count();
  if (segment_index_ + span >= segments_.conversion_segments_size()) {
    // If the next segment position reaches or exceeds the tail of the
    // segments, focus on the head.
    SegmentFocusLeftEdge();
  } else {
    SegmentFocusInternal(segment_index_ + span);
  }
}

void EngineConverter::SegmentFocusLast() {
  const size_t r_edge = segments_.conversion_segments_size() - 1;
  SegmentFocusInternal(r_edge);
}

void EngineConverter::SegmentFocusLeft() {
  if (segment_index_ <= 0) {
    // If |segment_index_| is at the head of the segments,
    // focus on the tail.
    SegmentFocusLast();
  } else {
    // With multi-segment candidates, the previous segment's start index is not
    // necessarily `segment_index_ - 1`. Traverse from the beginning using
    // segment spans to find the start index of the segment immediately
    // preceding `segment_index_`.
    size_t prev = 0;
    for (size_t i = 0; i < segment_index_; i += GetSegmentSpan(i)) {
      prev = i;
    }
    SegmentFocusInternal(prev);
  }
}

void EngineConverter::SegmentFocusLeftEdge() { SegmentFocusInternal(0); }

void EngineConverter::ResizeAtKey(const composer::Composer& composer, bool expand,
                                  bool eligible) {
  ResizeSegmentWidth(composer, expand ? 1 : -1, eligible);
}

void EngineConverter::ResizeSegmentWidth(const composer::Composer& composer,
                                         int delta, bool eligible) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  candidate_list_visible_ = false;
  if (CheckState(PREDICTION)) {
    return;  // Do nothing.
  }
  ResetResult();

  DCHECK(request_);
  DCHECK(config_);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetComposer(composer)
          .SetRequestView(*request_)
          .SetConfigView(*config_)
          .SetRequestType(ConversionRequest::CONVERSION)
          .Build();
  const Segment& segment = segments_.conversion_segment(segment_index_);
  const converter::Candidate& candidate = GetSelectedCandidate(segment_index_);

  // For multi-segment candidates with step resize (+/-1), resize based on
  // the full candidate key length.
  // e.g. For 2-segment candidate "私の名前は" (key: "わたしのなまえは", 8
  // chars) when segment(0).key_len() is 4, delta=+1 should target 9 chars
  // (offset = 9 - 4 = +5) rather than 5 chars (4 + 1).
  const size_t current_len =
      (std::abs(delta) == 1 &&
       candidate.effective_converted_segment_count() > 1 &&
       !candidate.key.empty())
          ? Util::CharsLen(candidate.key)
          : segment.key_len();

  // target_len: The desired absolute key length after resizing (+/- delta).
  const int target_len = static_cast<int>(current_len) + delta;
  // offset_length: The relative offset from segment.key_len() passed to
  // ResizeSegment.
  const int offset_length = target_len - static_cast<int>(segment.key_len());

  if (target_len <= 0 || target_len > std::numeric_limits<uint8_t>::max() ||
      offset_length == 0) {
    return;
  }

  bool adopted = false;
  if (eligible && local_view_ && LocalLexiconCurrent() &&
      conversion_preferences_.use_history &&
      !ExactCandidateOnlyRule(composer, *config_, *request_)) {
    // Only carry the decision, never the new key's surrounding text.
    commands::Context scope;
    scope.set_local_lexicon_normal_input(true);
    const auto foreground = ConversionRequestBuilder()
                                .SetComposer(composer)
                                .SetRequestView(*request_)
                                .SetContextView(scope)
                                .SetConfigView(*config_)
                                .SetRequestType(ConversionRequest::CONVERSION)
                                .Build()
                                .WithLocalScope(local_scope_);
    adopted = converter_->TryStartLocalConversion(
        foreground, &segments_, nullptr, segment_index_, offset_length);
  }
  // A fixed segment can survive resize. Preserve the protective flag until
  // a fresh full conversion, including when fallback used no new tokens.
  if (!adopted &&
      !converter_->ResizeSegment(&segments_, conversion_request, segment_index_,
                                 offset_length)) {
    return;
  }

  UpdateCandidateList();
  // Clears selected index of a focused segment and trailing segments.
  // TODO(hsumita): Keep the indices if the segment type is FIXED_VALUE.
  selected_candidate_indices_.resize(segments_.conversion_segments_size());
  std::fill(selected_candidate_indices_.begin() + segment_index_ + 1,
            selected_candidate_indices_.end(), 0);
  UpdateSelectedCandidateIndex();
}

void EngineConverter::SegmentWidthExpand(const composer::Composer& composer) {
  ResizeSegmentWidth(composer, 1);
}

void EngineConverter::SegmentWidthShrink(const composer::Composer& composer) {
  ResizeSegmentWidth(composer, -1);
}

bool EngineConverter::FocusSuggestionCandidateWithoutPrediction(const int id) {
  if (!CheckState(SUGGESTION) ||
      segments_.conversion_segments_size() == 0) {
    return false;
  }

  ResetResult();
  if (!candidate_list_.MoveToId(id)) {
    return false;
  }

  // Keep the exact displayed suggestion segments/candidate IDs.  Transition
  // only the state needed for focused candidate navigation.
  focused_suggestion_for_learning_ = true;
  state_ = PREDICTION;
  request_type_ = ConversionRequest::PREDICTION;
  segment_index_ = 0;

  // MoveToId() changes only the candidate index.  SUGGESTION deliberately
  // keeps CandidateList::focused_ false, so explicitly mark this exact held
  // list as focused when promoting it to PREDICTION.
  candidate_list_.set_focused(true);
  candidate_list_visible_ = true;

  // Keep the displayed suggestion snapshot for normal end-of-list
  // expansion. MaybeExpandPrediction refuses stale composer keys; an actual
  // Predict() resets focused_suggestion_for_learning_ because the list
  // changes and the original suggestion provenance no longer applies.

  UpdateSelectedCandidateIndex();
  SegmentFocus();
  return true;
}

void EngineConverter::CandidateNext(const composer::Composer& composer) {
  CandidateNextAtKey(composer, nullptr);
}

void EngineConverter::CandidateNextAtKey(
    const composer::Composer& composer, const commands::Context* current) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  MaybeExpandPrediction(composer, current);
  candidate_list_.MoveNext();
  candidate_list_visible_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidateNextPage() {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  candidate_list_.MoveNextPage();
  candidate_list_visible_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidatePrev() {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  candidate_list_.MovePrev();
  candidate_list_visible_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidatePrevPage() {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  candidate_list_.MovePrevPage();
  candidate_list_visible_ = true;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidateMoveToId(const int id,
                                        const composer::Composer& composer) {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  ResetResult();

  if (CheckState(SUGGESTION)) {
    // The candidate ID belongs to the displayed suggestion list, not to a
    // regenerated prediction list. Preserve the exact selected candidate and
    // its provenance across Session's later CONVERSION-state commit.
    // Invalid/stale IDs fail closed instead of being reinterpreted.
    (void)FocusSuggestionCandidateWithoutPrediction(id);
    return;
  }
  DCHECK(CheckState(PREDICTION | CONVERSION));

  const bool from_child = ShowingChildPanel();
  candidate_list_.MoveToId(id);
  // A click on the group is navigation. A second click on a leaf uses
  // the normal candidate selection policy.
  candidate_list_visible_ = !from_child && ShowingChildPanel();
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

void EngineConverter::CandidateMoveToPageIndex(const size_t index) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  ResetResult();

  candidate_list_.MoveToPageIndex(index);
  candidate_list_visible_ = false;
  UpdateSelectedCandidateIndex();
  SegmentFocus();
}

std::optional<size_t> EngineConverter::CandidateShortcutIndex(
    char shortcut) const {
  if (!candidate_list_visible_) {
    return std::nullopt;
  }
  const size_t row = GetCandidateShortcuts(selection_shortcut_).find(shortcut);
  if (row == absl::string_view::npos) {
    return std::nullopt;
  }
  return row;
}

bool EngineConverter::ShowingChildPanel() const {
  return list_mode_ == PanelMode::kSingle && candidate_list_.size() != 0 &&
         candidate_list_.focused_candidate().HasSubcandidateList();
}

bool EngineConverter::CanCommitShortcutSelection(
    size_t app_owned_page_size, bool from_child_panel) const {
  // App-owned pages expose individual transliterations, not their parent.
  if (!CheckState(CONVERSION) || candidate_list_.size() == 0 ||
      (app_owned_page_size == 0 &&
       candidate_list_.focused_candidate().HasSubcandidateList() &&
       !(from_child_panel && ShowingChildPanel()))) {
    return false;
  }
  // A command in an earlier segment must not run as a side effect either.
  const size_t end = segment_index_ + GetSegmentSpan(segment_index_);
  return end <= segments_.conversion_segments_size() &&
         !FindCommandCandidate(0, end).has_value();
}

bool EngineConverter::CandidateMoveToShortcut(char shortcut,
                                               size_t app_owned_page_size) {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  const auto index = CandidateShortcutIndex(shortcut);
  if (!index.has_value()) {
    return false;
  }
  bool moved;
  if (app_owned_page_size != 0) {
    moved = candidate_list_.MoveToFlattenedPageIndex(*index, app_owned_page_size);
  } else if (ShowingChildPanel()) {
    moved = candidate_list_.MoveToChildVisibleIndex(*index);
  } else {
    moved = candidate_list_.MoveToVisibleIndex(*index);
  }
  if (!moved) {
    MOZC_VLOG(1) << "shortcut is out of the range.";
    return false;
  }
  UpdateSelectedCandidateIndex();
  ResetResult();
  SegmentFocus();
  return true;
}

void EngineConverter::SetCandidateListVisible(bool visible) {
  candidate_list_visible_ = visible;
}

void EngineConverter::PopOutput(const composer::Composer& composer,
                                commands::Output* output) {
  FillOutput(composer, output);
  updated_command_ = converter::Candidate::DEFAULT_COMMAND;
  ResetResult();
}

namespace {
void MaybeFillConfig(converter::Candidate::Command command,
                     const config::Config& base_config,
                     commands::Output* output) {
  if (command == converter::Candidate::DEFAULT_COMMAND) {
    return;
  }

  *output->mutable_config() = base_config;
  switch (command) {
    case converter::Candidate::ENABLE_INCOGNITO_MODE:
      output->mutable_config()->set_incognito_mode(true);
      break;
    case converter::Candidate::DISABLE_INCOGNITO_MODE:
      output->mutable_config()->set_incognito_mode(false);
      break;
    case converter::Candidate::ENABLE_PRESENTATION_MODE:
      output->mutable_config()->set_presentation_mode(true);
      break;
    case converter::Candidate::DISABLE_PRESENTATION_MODE:
      output->mutable_config()->set_presentation_mode(false);
      break;
    case converter::Candidate::ENABLE_LIVE_CONVERSION:
      output->mutable_config()->set_use_live_conversion(true);
      break;
    case converter::Candidate::DISABLE_LIVE_CONVERSION:
      output->mutable_config()->set_use_live_conversion(false);
      break;
    case converter::Candidate::ENABLE_ZENZ_LIVE_CORRECTION:
      output->mutable_config()->set_use_zenz_live_correction(true);
      break;
    case converter::Candidate::DISABLE_ZENZ_LIVE_CORRECTION:
      output->mutable_config()->set_use_zenz_live_correction(false);
      break;
    default:
      LOG(WARNING) << "Unknown command: " << command;
      break;
  }
}
}  // namespace

void EngineConverter::FillPreedit(const composer::Composer& composer,
                                  commands::Preedit* preedit) const {
  output::FillPreedit(composer, preedit);
}

bool EngineConverter::HasExactConversionAlternative(
    absl::string_view reading, absl::string_view value) const {
  if (!CheckState(CONVERSION) ||
      request_type_ != ConversionRequest::CONVERSION ||
      segments_.conversion_segments_size() != 1 || segment_index_ != 0 ||
      reading.empty() || value.empty()) {
    return false;
  }
  const Segment& segment = segments_.conversion_segment(0);
  if (segment.key() != reading) return false;
  // The segment also contains meta, hidden and de-duplicated entries.
  // Use the same rows as FillCandidateWindow, without paging to a match.
  using A = converter::Attribute;
  constexpr uint32_t kInexact =
      A::COMMAND_CANDIDATE | A::PARTIALLY_KEY_CONSUMED |
      A::AUTO_PARTIAL_SUGGESTION | A::TYPING_CORRECTION |
      A::SPELLING_CORRECTION | A::TYPING_COMPLETION | A::POST_CORRECTION |
      A::KEY_EXPANDED_IN_DICTIONARY | A::USER_HISTORY_PREDICTION;
  for (const auto& row : candidate_list_.visible_candidates()) {
    const int id = row.id();
    if (row.HasSubcandidateList() || id < 0 ||
        id == candidate_list_.focused_id() || !segment.is_valid_index(id)) {
      continue;
    }
    const converter::Candidate& c = segment.candidate(id);
    if (c.key == reading && c.value == value && !(c.attributes & kInexact) &&
        c.command == converter::Candidate::DEFAULT_COMMAND &&
        c.effective_converted_segment_count() == 1) {
      return true;
    }
  }
  return false;
}

bool EngineConverter::PreferOrdinaryAlternative(absl::string_view reading,
                                                absl::string_view baseline,
                                                absl::string_view value) {
  if (baseline == value || local_view_ || config_->incognito_mode() ||
      request_->is_incognito_mode() || config_->presentation_mode() ||
      config_->history_learning_level() != config::Config::DEFAULT_HISTORY ||
      !HasExactConversionAlternative(reading, value) ||
      candidate_list_.focused_id() != 0 ||
      EffectivePin(reading, local_scope_) || IsSuppressedPair(reading, value)) {
    return false;
  }
  Segment* segment = segments_.mutable_conversion_segment(0);
  if (segment->segment_type() != Segment::FREE ||
      segment->candidate(0).value != baseline) {
    return false;
  }

  // Moving a candidate to the front shifts the whole prefix. Respect native
  // history (including runner-up placements), dictionaries and fixed spans.
  // Reject ambiguous aliases even when the displayed row itself is ordinary.
  using A = converter::Attribute;
  constexpr uint32_t allowed =
      A::BEST_CANDIDATE | A::NO_VARIANTS_EXPANSION | A::NO_EXTRA_DESCRIPTION |
      A::CONTEXT_SENSITIVE | A::SUFFIX_DICTIONARY;
  int target = -1;
  for (size_t i = 0; i < segment->candidates_size(); ++i) {
    const auto& c = segment->candidate(i);
    if ((c.ranking_constraints & (converter::RankingConstraint::HISTORY_PLACEMENT |
                                  converter::RankingConstraint::GENERAL_HISTORY)) ||
        (c.attributes & (A::USER_DICTIONARY | A::USER_SEGMENT_HISTORY_REWRITER |
                         A::RERANKED | A::USER_HISTORY_PREDICTION)) ||
        !c.user_dictionary_spans.empty()) {
      return false;
    }
    if (target >= 0 && c.value != baseline && c.value != value) continue;
    if (c.key != reading || c.effective_converted_segment_count() != 1 ||
        c.ranking_constraints != converter::RankingConstraint::NONE ||
        c.category != converter::Candidate::DEFAULT_CATEGORY ||
        c.command != converter::Candidate::DEFAULT_COMMAND ||
        (c.attributes & ~allowed) ||
        (i != 0 && (c.attributes & A::BEST_CANDIDATE))) {
      return false;
    }
    if (c.value == value) {
      if (target >= 0) return false;
      target = static_cast<int>(i);
    }
  }
  if (target <= 0) return false;

  // No cost or attribute changes. RERANKED belongs to an actual selection
  // and BEST_CANDIDATE is the original reference used by history learning.
  segment->move_candidate(target, 0);
  UpdateCandidateList();
  InitializeSelectedCandidateIndices();
  return true;
}

bool EngineConverter::CanPinCandidate(int candidate_id,
                                      absl::string_view reading,
                                      absl::string_view value) const {
  // This predicate is shared by the renderer annotation and the Session
  // write guard. Do not persist an entry the converter cannot promote.
  if (!CheckState(CONVERSION) ||
      request_type_ != ConversionRequest::CONVERSION ||
      config_->incognito_mode() || request_->is_incognito_mode() ||
      segments_.conversion_segments_size() != 1 || segment_index_ != 0 ||
      !candidate_list_visible_ || candidate_id < 0) {
    return false;
  }
  const Segment& segment = segments_.conversion_segment(0);
  if (segment.key() != reading || !segment.is_valid_index(candidate_id)) {
    return false;
  }
  const converter::Candidate& candidate = segment.candidate(candidate_id);
  if (!MatchesPin(candidate, reading, value)) return false;
  // A valid segment ID need not be present in the currently displayed list
  // (e.g. de-duplicated or not yet appended candidates).
  for (size_t i = 0; i < candidate_list_.size(); ++i) {
    const Candidate& visible = candidate_list_.candidate(i);
    if (!visible.HasSubcandidateList() && visible.id() == candidate_id) {
      return true;
    }
  }
  return false;
}

bool EngineConverter::PromotePinnedCandidate(int candidate_id,
                                             absl::string_view reading,
                                             absl::string_view value) {
  // Preserve the exact candidate identity: two entries may have the same
  // surface with different attributes. Never fall back to a value-only match.
  if (!CanPinCandidate(candidate_id, reading, value)) return false;
  Segment* segment = segments_.mutable_conversion_segment(0);
  if (candidate_id != 0) segment->move_candidate(candidate_id, 0);
  // Recreate integer IDs and highlight the newly pinned top row. No second
  // converter invocation, history update, or Zenz inference is necessary.
  UpdateCandidateList();
  if (!candidate_list_.MoveToId(0)) return false;
  UpdateSelectedCandidateIndex();
  ResetResult();
  return true;
}

bool EngineConverter::GetConversionSegmentKeys(
    std::vector<std::string>* segment_keys) const {
  if (segment_keys == nullptr) {
    return false;
  }

  segment_keys->clear();
  if (!CheckState(CONVERSION) || segments_.conversion_segments_size() == 0) {
    return false;
  }

  segment_keys->reserve(segments_.conversion_segments_size());
  for (const Segment& segment : segments_.conversion_segments()) {
    if (segment.key().empty()) {
      segment_keys->clear();
      return false;
    }
    segment_keys->push_back(std::string(segment.key()));
  }

  return !segment_keys->empty();
}

namespace {

// The whole trailing kana run must match. Never cut the last three characters
// off a longer run, split a code point, or infer a reading from a kanji.
size_t LiteralKanaTailBytes(absl::string_view key, absl::string_view value) {
  absl::string_view stem = value;
  for (int n = 0; n <= 3; ++n) {
    char32_t ch;
    absl::string_view rest;
    if (!Util::SplitLastChar32(stem, &rest, &ch)) return 0;
    if (ch < U'ぁ' || ch > U'ゖ') {
      const absl::string_view tail = value.substr(stem.size());
      return n > 0 && Util::GetScriptType(ch) == Util::KANJI &&
                     key.size() > tail.size() && key.ends_with(tail)
                 ? tail.size()
                 : 0;
    }
    stem = rest;
  }
  return 0;
}

// These are display-only units for repeated deletion. They are never installed
// in Segments, submitted to FinishConversion, or used as learning boundaries.
bool AppendBackspaceUnits(const converter::Candidate& c,
                          dictionary::PosMatcher pos, bool last,
                          commands::Preedit* out) {
  auto append = [out](absl::string_view key, absl::string_view value) {
    auto* s = out->add_segment();
    s->set_key(std::string(key));
    s->set_value(std::string(value));
    s->set_value_length(Util::CharsLen(value));
    s->set_annotation(commands::Preedit::Segment::UNDERLINE);
    s->set_is_stable_mozc_clause(key != value);
  };
  const absl::string_view key = c.key, value = c.value;
  const absl::string_view ck = c.content_key, cv = c.content_value;
  const bool nominal = pos.IsContentNoun(c.lid) || pos.IsPronoun(c.lid);
  if (!ck.empty() && !cv.empty() && key.starts_with(ck) &&
      value.starts_with(cv) && pos.IsFunctional(c.rid) &&
      pos.IsSuffixWord(c.rid) && !pos.IsVerbSuffix(c.rid)) {
    const absl::string_view suffix = key.substr(ck.size());
    if ((nominal || pos.IsKanjiNumber(c.lid)) && !suffix.empty() &&
        suffix == value.substr(cv.size()) &&
        Util::IsScriptType(suffix, Util::HIRAGANA)) {
      append(ck, cv);
      append(suffix, suffix);
      return true;
    }
    const size_t n = LiteralKanaTailBytes(key, value);
    if (n != 0) {
      const auto k = key.substr(0, key.size() - n);
      const auto v = value.substr(0, value.size() - n);
      if (nominal && ck.size() < k.size() && cv.size() < v.size()) {
        // 東京 | 駅 | まで. Once a deletion reaches 駅, retain only 東京.
        append(ck, cv);
        append(k.substr(ck.size()), v.substr(cv.size()));
      } else if (ck == key && cv == value) {
        // A separate counter can include a particle in its content (人で).
        // For unclassified suffixes (発で, 先生に), leave the original
        // end-of-input conversion path in charge instead of guessing.
        if (!pos.IsCounterSuffixWord(c.lid)) {
          if (last && pos.IsFunctional(c.lid)) return false;
          append(key, value);
          return true;
        }
        append(k, v);
      } else {
        append(key, value);
        return true;
      }
      const auto tail = key.substr(k.size());
      append(tail, tail);
      return true;
    }
  }
  append(key, value);
  return true;
}

}  // namespace

bool EngineConverter::BuildLiveBackspacePreedit(
    const commands::Preedit& shown, commands::Preedit* out) const {
  const size_t count = segments_.conversion_segments_size();
  if (!pos_matcher_ || !CheckState(CONVERSION) || count == 0 ||
      count != static_cast<size_t>(shown.segment_size())) {
    return false;
  }
  using A = converter::Attribute;
  constexpr uint32_t kUnsafe =
      A::SPELLING_CORRECTION | A::USER_DICTIONARY | A::COMMAND_CANDIDATE |
      A::PARTIALLY_KEY_CONSUMED | A::TYPING_CORRECTION |
      A::KEY_EXPANDED_IN_DICTIONARY | A::AUTO_PARTIAL_SUGGESTION |
      A::TYPING_COMPLETION | A::POST_CORRECTION;
  out->Clear();
  for (size_t i = 0; i < count; ++i) {
    const auto& p = shown.segment(i);
    const auto& c = GetSelectedCandidate(i);
    if (GetSegmentSpan(i) != 1 || c.effective_converted_segment_count() != 1 ||
        (c.attributes & kUnsafe) != 0 || !c.user_dictionary_spans.empty() ||
        c.key.empty() || c.value.empty() || p.is_pending_roman() ||
        c.key != segments_.conversion_segment(i).key() ||
        c.key != p.key() || c.value != p.value() ||
        !AppendBackspaceUnits(c, *pos_matcher_, i + 1 == count, out)) {
      return false;
    }
  }
  out->set_cursor(shown.cursor());
  return true;
}

bool EngineConverter::HasSelectedContextualHistory() const {
  if (!CheckState(CONVERSION)) return false;
  for (size_t i = 0; i < segments_.conversion_segments_size();
       i += GetSegmentSpan(i)) {
    if (GetSelectedCandidate(i).ranking_constraints &
        converter::RankingConstraint::HISTORY_PLACEMENT) {
      return true;
    }
  }
  return false;
}

// The conversion may have ended already. Use only aligned tokens of the
// committed result, never the current selection or another dictionary lookup.
std::string EngineConverter::CommittedPersonalName(
    const commands::Result& result) const {
  if (!pos_matcher_) return {};
  const auto pos = *pos_matcher_;
  absl::string_view key = result.key();
  absl::string_view value = result.value();
  std::string name;
  bool after_surname = false;
  for (int i = 0; i < result.tokens_size(); ++i) {
    const auto& token = result.tokens(i);
    if (token.key().empty() || token.value().empty() ||
        !key.starts_with(token.key()) || !value.starts_with(token.value()) ||
        token.lid() < -1 || token.rid() < -1 ||
        token.lid() > 65535 || token.rid() > 65535) {
      return {};
    }
    key.remove_prefix(token.key().size());
    value.remove_prefix(token.value().size());
    const bool given = token.lid() >= 0 && pos.IsFirstName(token.lid());
    const bool surname = token.lid() >= 0 && pos.IsLastName(token.lid());
    if (given || surname) {
      // A content token without a right ID is usable only when the paired
      // functional token carries that ID. Never swallow a fused "さん".
      if (token.rid() == -1) {
        if (i + 1 == result.tokens_size()) return {};
        const auto& suffix = result.tokens(i + 1);
        if (suffix.lid() != -1 || suffix.rid() < 0 || suffix.rid() > 65535 ||
            !pos.IsFunctional(suffix.rid())) return {};
      } else if (!pos.IsFirstName(token.rid()) &&
                 !(surname && pos.IsLastName(token.rid()))) {
        return {};
      }
      if ((!name.empty() && !(after_surname && given)) ||
          !Util::IsScriptType(token.key(), Util::HIRAGANA) ||
          !Util::IsScriptType(token.value(), Util::KANJI)) {
        return {};
      }
      name.append(token.value());
    }
    after_surname = surname && token.rid() >= 0 && pos.IsLastName(token.rid());
  }
  if (!key.empty() || !value.empty() || name.empty() ||
      result.value().find(name) != result.value().rfind(name)) {
    return {};
  }
  return name;
}

SelectedHistoryReadings EngineConverter::GetSelectedHistoryReadings(
    absl::string_view reading) const {
  if (!CheckState(CONVERSION) || !pos_matcher_) return {};
  SelectedHistoryReadings result;
  for (size_t i = 0; i < segments_.conversion_segments_size();
       i += GetSegmentSpan(i)) {
    const auto& c = GetSelectedCandidate(i);
    if (GetSegmentSpan(i) != 1 || c.effective_converted_segment_count() != 1 ||
        c.key.empty() || c.key != segments_.conversion_segment(i).key() ||
        !reading.starts_with(c.key)) {
      return {};
    }
    if (!c.content_key.empty() && c.key.starts_with(c.content_key)) {
      if (pos_matcher_->IsContentWordWithConjugation(c.lid)) {
        result.conjugating.push_back(c.content_key);
      }
      // A homophone can be ranked as a plain noun (夏 vs 奈津).
      // Mixed spelling such as 望み is not evidence for a kanji name.
      if (pos_matcher_->IsFirstName(c.lid) || pos_matcher_->IsLastName(c.lid) ||
          (pos_matcher_->IsGeneralNoun(c.lid) && !c.content_value.empty() &&
           c.value.starts_with(c.content_value) &&
           (Util::IsScriptType(c.content_value, Util::KANJI) ||
            Util::IsScriptType(c.content_value, Util::HIRAGANA) ||
            Util::IsScriptType(c.content_value, Util::KATAKANA)))) {
        result.nouns.push_back(c.content_key);
      }
    }
    reading.remove_prefix(c.key.size());
  }
  if (!reading.empty()) return {};
  return result;
}

bool EngineConverter::GetSelectedProperNounSpans(
    std::vector<converter::ProperNounSpan>* spans) const {
  if (spans == nullptr) {
    return false;
  }
  spans->clear();
  if (!CheckState(CONVERSION) || segments_.conversion_segments_size() == 0) {
    return false;
  }

  size_t key_offset = 0;
  size_t value_offset = 0;
  for (size_t i = 0; i < segments_.conversion_segments_size();
       i += GetSegmentSpan(i)) {
    const converter::Candidate& candidate = GetSelectedCandidate(i);
    if (candidate.key.empty() || candidate.value.empty()) {
      spans->clear();
      return false;
    }
    for (const converter::ProperNounSpan& span : candidate.proper_noun_spans) {
      // Rewriters can change a candidate after N-best generation.  Stale
      // lexical metadata must never become a protection instruction.
      if (span.key.empty() || span.value.empty() ||
          span.key_offset > candidate.key.size() ||
          span.value_offset > candidate.value.size() ||
          candidate.key.compare(span.key_offset, span.key.size(), span.key) != 0 ||
          candidate.value.compare(span.value_offset, span.value.size(),
                                  span.value) != 0) {
        continue;
      }
      converter::ProperNounSpan selected = span;
      selected.key_offset += key_offset;
      selected.value_offset += value_offset;
      spans->push_back(std::move(selected));
    }
    key_offset += candidate.key.size();
    value_offset += candidate.value.size();
  }
  return !spans->empty();
}

bool EngineConverter::GetSelectedUserDictionarySpans(
    std::vector<converter::UserDictionarySpan>* spans) const {
  if (spans == nullptr) {
    return false;
  }
  spans->clear();
  if (!CheckState(CONVERSION) || segments_.conversion_segments_size() == 0) {
    return false;
  }

  size_t key_offset = 0;
  size_t value_offset = 0;
  for (size_t i = 0; i < segments_.conversion_segments_size();
       i += GetSegmentSpan(i)) {
    const converter::Candidate& candidate = GetSelectedCandidate(i);
    if (candidate.key.empty() || candidate.value.empty()) {
      spans->clear();
      return false;
    }
    if (candidate.attributes & converter::Attribute::USER_DICTIONARY) {
      for (const converter::UserDictionarySpan& span :
           candidate.user_dictionary_spans) {
        // Rewriters can invalidate offsets. Verify both strings at the
        // original offsets; never relocate a stale span by substring search.
        if (span.key.empty() || span.value.empty() ||
            span.key_offset > candidate.key.size() ||
            span.value_offset > candidate.value.size() ||
            candidate.key.compare(span.key_offset, span.key.size(),
                                  span.key) != 0 ||
            candidate.value.compare(span.value_offset, span.value.size(),
                                    span.value) != 0) {
          continue;
        }
        converter::UserDictionarySpan selected = span;
        selected.key_offset += key_offset;
        selected.value_offset += value_offset;
        spans->push_back(std::move(selected));
      }
    }
    key_offset += candidate.key.size();
    value_offset += candidate.value.size();
  }
  return !spans->empty();
}

void EngineConverter::FillOutput(const composer::Composer& composer,
                                 commands::Output* output) const {
  if (!output) {
    LOG(ERROR) << "output is nullptr.";
    return;
  }
  if (result_.has_value()) {
    FillResult(output->mutable_result());
  }
  if (CheckState(COMPOSITION)) {
    if (!composer.Empty()) {
      output::FillPreedit(composer, output->mutable_preedit());
    }
  }

  MaybeFillConfig(updated_command_, *config_, output);

  if (!IsActive()) {
    return;
  }

  // Composition on Suggestion
  if (CheckState(SUGGESTION)) {
    // When the suggestion comes from zero query suggestion, the
    // composer is empty.  In that case, preedit is not rendered.
    if (!composer.Empty()) {
      output::FillPreedit(composer, output->mutable_preedit());
    }
  } else if (CheckState(PREDICTION | CONVERSION)) {
    // Conversion on Prediction or Conversion
    FillConversion(output->mutable_preedit());
  }
  // Candidate list
  if (CheckState(SUGGESTION | PREDICTION | CONVERSION) &&
      candidate_list_visible_) {
    FillCandidateWindow(output->mutable_candidate_window());
  }

  // All candidate words
  if (CheckState(SUGGESTION | PREDICTION | CONVERSION)) {
    FillAllCandidateWords(output->mutable_all_candidate_words());
    // The bounds check must happen before mutable_incognito_candidate_words()
    // so that the field is not materialized (and hence
    // has_incognito_candidate_words() stays false) when the incognito
    // prediction produced no segments.
    if (request_->fill_incognito_candidate_words() &&
        segment_index_ < incognito_segments_.conversion_segments_size()) {
      FillIncognitoCandidateWords(output->mutable_incognito_candidate_words());
    }
  }

  // For debug. Removed candidate words through the conversion process.
  if (CheckState(SUGGESTION | PREDICTION | CONVERSION)) {
    output::FillRemovedCandidates(
        segments_.conversion_segment(segment_index_),
        output->mutable_removed_candidate_words_for_debug());
  }
}

EngineConverter* EngineConverter::Clone() const {
  EngineConverter* engine_converter =
      new EngineConverter(converter_, request_, config_);
  *engine_converter = *this;

  // Reversible external-learning handles are transaction ownership tokens, not
  // ordinary converter state. Snapshot clones must never duplicate ownership.
  engine_converter->external_learning_revert_segments_.clear();

  if (engine_converter->CheckState(SUGGESTION | PREDICTION | CONVERSION)) {
    // Rebuild with the original mode. A preference change during conversion
    // must not alter the row selected by a shortcut in the restored viewport.
    engine_converter->candidate_list_.Clear();
    engine_converter->AppendCandidateList(/*restore_mode=*/true);
    if (engine_converter->candidate_list_.MoveToId(candidate_list_.focused_id())) {
      engine_converter->candidate_list_.RestoreFocusedViewportFrom(
          candidate_list_);
    }
    engine_converter->SetCandidateListVisible(candidate_list_visible_);
  }

  return engine_converter;
}

void EngineConverter::ResetResult() { result_.Clear(); }

void EngineConverter::ResetState() {
  local_scope_.reset();
  retained_local_suggestion_ = false;
  local_view_ = false;
  focused_suggestion_for_learning_ = false;
  state_ = COMPOSITION;
  segment_index_ = 0;
  previous_suggestions_.clear();
  candidate_list_visible_ = false;
  candidate_list_.Clear();
  selected_candidate_indices_.clear();
  incognito_segments_.Clear();
}

void EngineConverter::SegmentFocus() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  if (!converter_->FocusSegmentValue(
          &segments_, segment_index_,
          GetCandidateIndexForConverter(segment_index_))) {
    LOG(ERROR) << "FocusSegmentValue failed";
  }
}

void EngineConverter::SegmentFix() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  if (!converter_->CommitSegmentValue(
          &segments_, segment_index_,
          GetCandidateIndexForConverter(segment_index_))) {
    LOG(WARNING) << "CommitSegmentValue failed";
    return;
  }
  // CommitSegmentValue moves the selected candidate to candidate(0),
  // so reset the selected index for this segment to 0.
  if (segment_index_ < selected_candidate_indices_.size()) {
    selected_candidate_indices_[segment_index_] = 0;
  }
}

void EngineConverter::GetPreedit(const size_t index, const size_t size,
                                 std::string* preedit) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  DCHECK(index + size <= segments_.conversion_segments_size());
  DCHECK(preedit);

  preedit->clear();
  if (CheckState(CONVERSION)) {
    const size_t end = index + size;
    for (size_t i = index; i < end; i += GetSegmentSpan(i)) {
      const Segment& segment = segments_.conversion_segment(i);
      const converter::Candidate& candidate = GetSelectedCandidate(i);
      if (candidate.effective_converted_segment_count() > 1 &&
          !candidate.key.empty()) {
        preedit->append(candidate.key);
      } else {
        preedit->append(segment.key());
      }
    }
  } else {
    DCHECK(CheckState(SUGGESTION | PREDICTION));
    // In suggestion or prediction modes, each key may have
    // different keys, so content_key is used although it is
    // possibly dropped the conjugational word (ex. the content_key
    // of "はしる" is "はし").
    for (size_t i = index; i < size; ++i) {
      preedit->append(GetSelectedCandidate(i).content_key);
    }
  }
}

void EngineConverter::GetConversion(const size_t index, const size_t size,
                                    std::string* conversion) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  DCHECK(index + size <= segments_.conversion_segments_size());
  DCHECK(conversion);

  conversion->clear();
  const size_t end = index + size;
  for (size_t i = index; i < end; i += GetSegmentSpan(i)) {
    conversion->append(GetSelectedCandidateValue(i));
  }
}

void EngineConverter::UpdateResultTokens(const size_t index,
                                         const size_t size) {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  DCHECK(index + size <= segments_.conversion_segments_size());

  auto add_tokens = [this](absl::string_view content_key,
                           absl::string_view content_value,
                           absl::string_view functional_key,
                           absl::string_view functional_value) {
    commands::ResultToken* token1 = result_.add_tokens();
    token1->set_key(content_key);
    token1->set_value(content_value);
    if (!functional_key.empty() || !functional_value.empty()) {
      commands::ResultToken* token2 = result_.add_tokens();
      token2->set_key(functional_key);
      token2->set_value(functional_value);
    }
  };

  // Nagamochi stores one record for the committed text. A single selected
  // candidate with NO_HISTORY_LEARNING (including NO_LEARNING) vetoes it.
  bool learnable = size != 0 && CheckState(CONVERSION) &&
                   config_->use_nagamochi_history() &&
                   conversion_preferences_.use_history;
  bool selected_alternative = false;
  const size_t end = index + size;
  for (size_t i = index; i < end; i += GetSegmentSpan(i)) {
    const int cand_idx = GetCandidateIndexForConverter(i);
    const converter::Candidate& candidate =
        segments_.conversion_segment(i).candidate(cand_idx);
    if (learnable) {
      learnable =
          (candidate.attributes & converter::Attribute::NO_HISTORY_LEARNING) == 0;
      // CommitSegmentValue may subsequently promote the selection to slot zero.
      selected_alternative =
          selected_alternative || cand_idx != 0 ||
          (candidate.attributes & converter::Attribute::RERANKED) != 0;
    }
    const int first_token_idx = result_.tokens_size();

    for (const auto& it : candidate.inner_segments()) {
      add_tokens(it.GetContentKey(), it.GetContentValue(),
                 it.GetFunctionalKey(), it.GetFunctionalValue());
    }
    // Set lid and rid to the first and last tokens respectively.
    // Other lids and rids are filled with the default POS (i.e. -1 as unknown).
    const int last_token_idx = result_.tokens_size() - 1;
    DCHECK_GE(last_token_idx, first_token_idx);
    result_.mutable_tokens(first_token_idx)->set_lid(candidate.lid);
    result_.mutable_tokens(last_token_idx)->set_rid(candidate.rid);
  }
  if (learnable) {
    result_.set_selected_alternative(selected_alternative);
  }
}

size_t EngineConverter::GetConsumedPreeditSize(const size_t index,
                                               const size_t size) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  DCHECK(index + size <= segments_.conversion_segments_size());

  if (CheckState(SUGGESTION | PREDICTION)) {
    DCHECK_EQ(1, size);
    const Segment& segment = segments_.conversion_segment(0);
    const int id = GetCandidateIndexForConverter(0);
    const converter::Candidate& candidate = segment.candidate(id);
    return (candidate.attributes & converter::Attribute::PARTIALLY_KEY_CONSUMED)
               ? candidate.consumed_key_size
               : kConsumedAllCharacters;
  }

  DCHECK(CheckState(CONVERSION));
  // If the selected candidate on the first segment covers all conversion
  // segments, all characters are considered consumed.
  if (IsFullSentenceCandidateSelected()) {
    return kConsumedAllCharacters;
  }
  size_t result = 0;
  for (size_t i = index; i < size; ++i) {
    const int id = GetCandidateIndexForConverter(i);
    const converter::Candidate& candidate =
        segments_.conversion_segment(i).candidate(id);
    DCHECK(
        !(candidate.attributes & converter::Attribute::PARTIALLY_KEY_CONSUMED));
    result += segments_.conversion_segment(i).key_len();
  }
  return result;
}

std::optional<converter::Candidate::Command>
EngineConverter::FindCommandCandidate(size_t begin, size_t end) const {
  for (size_t i = begin; i < end; ++i) {
    const auto& candidate = GetSelectedCandidate(i);
    if (candidate.attributes & converter::Attribute::COMMAND_CANDIDATE) {
      return candidate.command;
    }
  }
  return std::nullopt;
}

bool EngineConverter::MaybePerformCommandCandidate(const size_t index,
                                                   const size_t size) {
  const auto command = FindCommandCandidate(index, size);
  if (!command.has_value()) {
    return false;
  }
  // Cancel instead of committing text, even for a no-op command.
  switch (*command) {
    case converter::Candidate::DEFAULT_COMMAND:
      // Do nothing
      break;
    case converter::Candidate::ENABLE_INCOGNITO_MODE:
    case converter::Candidate::DISABLE_INCOGNITO_MODE:
    case converter::Candidate::ENABLE_PRESENTATION_MODE:
    case converter::Candidate::DISABLE_PRESENTATION_MODE:
    case converter::Candidate::ENABLE_LIVE_CONVERSION:
    case converter::Candidate::DISABLE_LIVE_CONVERSION:
    case converter::Candidate::ENABLE_ZENZ_LIVE_CORRECTION:
    case converter::Candidate::DISABLE_ZENZ_LIVE_CORRECTION:
      updated_command_ = *command;
      break;
    default:
      LOG(WARNING) << "Unknown command: " << *command;
      break;
  }
  return true;
}

bool EngineConverter::UpdateResult(size_t index, size_t size,
                                   size_t* consumed_key_size) {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));

  // If command candidate is performed, result is not updated and
  // returns false.
  if (MaybePerformCommandCandidate(index, size)) {
    return false;
  }

  std::string preedit, conversion;
  GetPreedit(index, size, &preedit);
  GetConversion(index, size, &conversion);
  if (consumed_key_size) {
    *consumed_key_size = GetConsumedPreeditSize(index, size);
  }
  output::FillConversionResult(preedit, conversion, &result_);
  output::FillCursorOffsetResult(CalculateCursorOffset(conversion), &result_);
  UpdateResultTokens(index, size);
  return true;
}

namespace {
// Convert transliteration::TransliterationType to id used in the
// converter.  The id number are negative values, and 0 of
// transliteration::TransliterationType is bound for -1 of the id.
int GetT13nId(const transliteration::TransliterationType type) {
  return -(type + 1);
}
}  // namespace

void EngineConverter::AppendCandidateList(bool restore_mode) {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));

  // Meta candidates are added iff |candidate_list_| is empty.
  // This is because if |candidate_list_| is not empty we cannot decide
  // where to add meta candidates, especially use_cascading_window flag
  // is true (If there are two or more sub candidate lists, and existent
  // meta candidates are not located in the same list (distributed over
  // some lists), the most appropriate location to be added new meta candidates
  // cannot be decided).
  const bool add_meta_candidates = (candidate_list_.size() == 0);
  if (add_meta_candidates && !restore_mode) {
    list_mode_ = panel_mode_;
    // Passive suggestions and predictions keep their original flat identity.
    if (list_mode_ == PanelMode::kSingle &&
        (!CheckState(CONVERSION) ||
         request_type_ != ConversionRequest::CONVERSION)) {
      list_mode_ = PanelMode::kFlat;
    }
  }

  DCHECK_LT(segment_index_, segments_.conversion_segments_size());
  const Segment& segment = segments_.conversion_segment(segment_index_);

  auto get_candidate_dedup_key =
      [](const converter::Candidate& c) -> absl::string_view {
    return c.value;
  };

  for (size_t i = candidate_list_.next_available_id();
       i < segment.candidates_size(); ++i) {
    const converter::Candidate& c = segment.candidate(i);
    candidate_list_.AddCandidate(i, get_candidate_dedup_key(c));
    // if candidate has spelling correction attribute,
    // always display the candidate to let user know the
    // miss spelled candidate.
    if (i < 10 && (segment.candidate(i).attributes &
                   converter::Attribute::SPELLING_CORRECTION)) {
      candidate_list_visible_ = true;
    }
  }

  const bool focused =
      (request_type_ != ConversionRequest::SUGGESTION &&
       request_type_ != ConversionRequest::PARTIAL_SUGGESTION &&
       request_type_ != ConversionRequest::PARTIAL_PREDICTION);
  candidate_list_.set_focused(focused);

  if (segment.meta_candidates_size() == 0) {
    // For suggestion mode, it is natural that T13N is not initialized.
    if (CheckState(SUGGESTION)) {
      return;
    }
    // For other modes, records |segment| just in case.
    MOZC_VLOG(1) << "T13N is not initialized: " << segment.key();
    return;
  }

  if (!add_meta_candidates) {
    return;
  }

  // Set transliteration candidates
  CandidateList* transliterations;
  if (list_mode_ != PanelMode::kFlat) {
    transliterations = candidate_list_.AddSubCandidateList();
    if (list_mode_ == PanelMode::kSingle) {
      transliterations->set_page_size(candidate_list_.page_size());
    }
    transliterations->set_rotate(false);
    transliterations->set_focused(true);

    constexpr char kT13nLabel[] = "そのほかの文字種";
    transliterations->set_name(kT13nLabel);
  } else {
    transliterations = &candidate_list_;
  }

  // Add transliterations.
  for (size_t i = 0; i < transliteration::NUM_T13N_TYPES; ++i) {
    const transliteration::TransliterationType type =
        transliteration::TransliterationTypeArray[i];
    transliterations->AddCandidateWithAttributes(
        GetT13nId(type), get_candidate_dedup_key(segment.meta_candidate(i)),
        GetT13nAttributes(type));
  }
}

void EngineConverter::UpdateCandidateList() {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  candidate_list_.Clear();
  AppendCandidateList();
}

int EngineConverter::GetCandidateIndexForConverter(
    const size_t segment_index) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  // If segment_index does not point to the focused segment, the value
  // should be always zero.
  if (segment_index != segment_index_) {
    return 0;
  }
  return candidate_list_.focused_id();
}

std::string EngineConverter::GetSelectedCandidateValue(
    const size_t segment_index) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  const int id = GetCandidateIndexForConverter(segment_index);
  const converter::Candidate& candidate =
      segments_.conversion_segment(segment_index).candidate(id);
  if (candidate.attributes & converter::Attribute::COMMAND_CANDIDATE) {
    // Return an empty string, however this path should not be reached.
    return "";
  }
  return candidate.value;
}

const converter::Candidate& EngineConverter::GetSelectedCandidate(
    const size_t segment_index) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  const int id = GetCandidateIndexForConverter(segment_index);
  return segments_.conversion_segment(segment_index).candidate(id);
}

size_t EngineConverter::GetSegmentSpan(const size_t segment_index) const {
  const converter::Candidate& candidate = GetSelectedCandidate(segment_index);
  const size_t count = candidate.effective_converted_segment_count();
  if (segment_index < segment_index_ &&
      segment_index + count > segment_index_) {
    return segment_index_ - segment_index;
  }
  return count;
}

bool EngineConverter::IsFullSentenceCandidateSelected() const {
  if (segment_index_ != 0) {
    return false;
  }
  return GetSelectedCandidate(0).effective_converted_segment_count() >=
         segments_.conversion_segments_size();
}

void EngineConverter::FillConversion(commands::Preedit* preedit) const {
  DCHECK(CheckState(PREDICTION | CONVERSION));
  output::FillConversion(segments_, segment_index_,
                         candidate_list_.focused_id(), preedit);
}

void EngineConverter::FillResult(commands::Result* result) const {
  *result = result_;
}

void EngineConverter::FillCandidateWindow(
    commands::CandidateWindow* candidate_window) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  if (!candidate_list_visible_) {
    return;
  }

  // The position to display the candidate window.
  size_t position = 0;
  std::string conversion;
  for (size_t i = 0; i < segment_index_; i += GetSegmentSpan(i)) {
    position += Util::CharsLen(GetSelectedCandidate(i).value);
  }

  // Temporarily added to see if this condition is really satisfied in the
  // real world or not.
#ifdef CHANNEL_DEV
  CHECK_LT(0, segments_.conversion_segments_size());
#endif  // CHANNEL_DEV
  if (segment_index_ >= segments_.conversion_segments_size()) {
    LOG(WARNING) << "Invalid segment_index_: " << segment_index_
                 << ", segments_size: " << segments_.conversion_segments_size();
    return;
  }

  const Segment& segment = segments_.conversion_segment(segment_index_);
  if (ShowingChildPanel()) {
    // Both standard panels have one list. Expose only its active level,
    // with the original composition anchor and the child's own indices.
    const CandidateList& child =
        candidate_list_.focused_candidate().subcandidate_list();
    output::FillCandidateWindow(segment, child, position, candidate_window,
                                /*allow_last_candidate_suppression=*/false);
    output::FillShortcuts(GetCandidateShortcuts(selection_shortcut_),
                          candidate_window);
    candidate_window->set_category(commands::TRANSLITERATION);
    candidate_window->set_display_type(commands::MAIN);
    output::FillFooter(commands::CONVERSION, candidate_window, child.fixed_pages());
    candidate_window->mutable_footer()->set_label(child.name());
    return;
  }
  output::FillCandidateWindow(segment, candidate_list_, position,
                              candidate_window,
                              AllowsLastCandidateSuppression());
  if (list_mode_ == PanelMode::kSingle) {
    // The parent row opens a group. Its ID must be stable even when moving
    // back out of the first child has left the hidden cursor at the end.
    // Number shortcuts also enter at the first row (MoveToRangeIndex).
    for (auto& row : *candidate_window->mutable_candidate()) {
      const auto& item = candidate_list_.candidate(row.index());
      if (item.HasSubcandidateList()) {
        row.set_id(item.subcandidate_list().candidate(0).id());
      }
    }
  }
  // The renderer owns only presentation. The server annotates which visible
  // candidate matches the persisted pin for the exact single-segment reading.
  if (CheckState(CONVERSION) && request_type_ == ConversionRequest::CONVERSION &&
      segments_.conversion_segments_size() == 1 && !config_->incognito_mode() &&
      !request_->is_incognito_mode()) {
    candidate_window->set_pin_reading(std::string(segment.key()));
    const auto pinned = PinnedCandidateStore::Instance().Lookup(segment.key());
    for (auto& c : *candidate_window->mutable_candidate()) {
      if (!c.has_id() ||
          candidate_list_.candidate(c.index()).HasSubcandidateList()) {
        continue;
      }
      c.set_pin_eligible(CanPinCandidate(c.id(), segment.key(), c.value()));
      if (pinned.has_value()) c.set_pinned(c.value() == *pinned);
    }
  }

  // Shortcut keys
  if (CheckState(PREDICTION | CONVERSION)) {
    output::FillShortcuts(GetCandidateShortcuts(selection_shortcut_),
                          candidate_window);
  }

  // Store category
  switch (request_type_) {
    case ConversionRequest::CONVERSION:
      candidate_window->set_category(commands::CONVERSION);
      break;
    case ConversionRequest::PREDICTION:
      candidate_window->set_category(commands::PREDICTION);
      break;
    case ConversionRequest::SUGGESTION:
      candidate_window->set_category(commands::SUGGESTION);
      break;
    case ConversionRequest::PARTIAL_PREDICTION:
      // Not PREDICTION because we do not want to get focused candidate.
      candidate_window->set_category(commands::SUGGESTION);
      break;
    case ConversionRequest::PARTIAL_SUGGESTION:
      candidate_window->set_category(commands::SUGGESTION);
      break;
    default:
      LOG(WARNING) << "Unknown request type: " << request_type_;
      candidate_window->set_category(commands::CONVERSION);
      break;
  }

  if (candidate_window->has_usages()) {
    candidate_window->mutable_usages()->set_category(commands::USAGE);
  }
  if (candidate_window->has_sub_candidate_window()) {
    // TODO(komatsu): Subcandidate is not always for transliterations.
    // The category of the sub candidate window should be checked.
    candidate_window->mutable_sub_candidate_window()->set_category(
        commands::TRANSLITERATION);
  }

  // Store display type
  candidate_window->set_display_type(commands::MAIN);
  if (candidate_window->has_usages()) {
    candidate_window->mutable_usages()->set_display_type(commands::CASCADE);
  }
  if (candidate_window->has_sub_candidate_window()) {
    // TODO(komatsu): Sub candidate window is not always for transliterations.
    // The category of the sub candidate window should be checked.
    candidate_window->mutable_sub_candidate_window()->set_display_type(
        commands::CASCADE);
  }

  // Store footer.
  output::FillFooter(candidate_window->category(), candidate_window,
                     candidate_list_.fixed_pages());
}

void EngineConverter::FillAllCandidateWords(
    commands::CandidateList* candidates) const {
  DCHECK(CheckState(SUGGESTION | PREDICTION | CONVERSION));
  commands::Category category;
  switch (request_type_) {
    case ConversionRequest::CONVERSION:
      category = commands::CONVERSION;
      break;
    case ConversionRequest::PREDICTION:
      category = commands::PREDICTION;
      break;
    case ConversionRequest::SUGGESTION:
      category = commands::SUGGESTION;
      break;
    case ConversionRequest::PARTIAL_PREDICTION:
      // Not PREDICTION because we do not want to get focused candidate.
      category = commands::SUGGESTION;
      break;
    case ConversionRequest::PARTIAL_SUGGESTION:
      category = commands::SUGGESTION;
      break;
    default:
      LOG(WARNING) << "Unknown request type: " << request_type_;
      category = commands::CONVERSION;
      break;
  }

  if (segment_index_ >= segments_.conversion_segments_size()) {
    LOG(WARNING) << "Invalid segment_index_: " << segment_index_
                 << ", segments_size: " << segments_.conversion_segments_size();
    return;
  }
  const Segment& segment = segments_.conversion_segment(segment_index_);
  output::FillAllCandidateWords(segment, candidate_list_, category, candidates,
                                AllowsLastCandidateSuppression());
}

void EngineConverter::FillIncognitoCandidateWords(
    commands::CandidateList* candidates) const {
  // |incognito_segments_| can be empty when the incognito prediction failed
  // to produce suggestions (e.g. no user history in incognito mode).  The
  // caller (FillOutput) checks the size before materializing the output field,
  // so this precondition is guaranteed to hold here.
  DCHECK_LT(segment_index_, incognito_segments_.conversion_segments_size());
  const Segment& segment =
      incognito_segments_.conversion_segment(segment_index_);
  for (size_t i = 0; i < segment.candidates_size(); ++i) {
    commands::CandidateWord* candidate_word_proto =
        candidates->add_candidates();
    const converter::Candidate cand = segment.candidate(i);

    candidate_word_proto->set_id(i);
    candidate_word_proto->set_index(i);
    candidate_word_proto->set_key(cand.key);
    candidate_word_proto->set_value(cand.value);
  }
}

void EngineConverter::SetRequest(
    std::shared_ptr<const commands::Request> request) {
  DCHECK(request);
  request_ = std::move(request);
  candidate_list_.set_page_size(request_->candidate_page_size());
}

void EngineConverter::SetConfig(std::shared_ptr<const config::Config> config) {
  DCHECK(config);
  config_ = std::move(config);
  updated_command_ = converter::Candidate::DEFAULT_COMMAND;
  selection_shortcut_ = config_->selection_shortcut();
  set_use_cascading_window(config_->use_cascading_window());
  const auto& presentation = config_->candidate_window_presentation();
  candidate_list_.SetScrolling(presentation.fixed_pages(),
                               presentation.scroll_margin());
}

void EngineConverter::OnStartComposition(const commands::Context& context) {
  bool revision_changed = false;
  if (context.has_revision()) {
    revision_changed = (context.revision() != client_revision_);
    client_revision_ = context.revision();
  }

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
  if (context.has_preceding_text()) {
    MozcLeftContextDebugOutput(absl::StrCat(
        "[mozc-left-context] engine preceding_text=[",
        context.preceding_text(), "]"));
  } else {
    MozcLeftContextDebugOutput(
        "[mozc-left-context] engine context has no preceding_text");
  }
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

  if (!context.has_preceding_text()) {
    // In this case, reset history segments when the revision is mismatched.
    if (revision_changed) {
      converter_->ResetConversion(&segments_);
    }
    return;
  }

  absl::string_view preceding_text = context.preceding_text();
  // If preceding text is empty, it is OK to reset the history segments by
  // calling ResetConversion.
  if (preceding_text.empty()) {
    converter_->ResetConversion(&segments_);

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
    MozcLeftContextDebugOutput(
        "[mozc-left-context] engine preceding_text is empty; reset history");
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

    return;
  }

  // Hereafter, we keep the existing history segments as long as it is
  // consistent with the preceding text even when revision_changed is true.
  std::string history_text;
  for (const Segment& segment : segments_) {
    if (segment.segment_type() != Segment::HISTORY) {
      break;
    }
    if (segment.candidates_size() == 0) {
      break;
    }
    history_text.append(segment.candidate(0).value);
  }

  if (!history_text.empty()) {
    // Compare |preceding_text| with |history_text| to check if the history
    // segments are still valid or not.
    DCHECK(!preceding_text.empty());
    DCHECK(!history_text.empty());
    if (preceding_text.size() > history_text.size()) {
      if (preceding_text.ends_with(history_text)) {
        // History segments seem to be consistent with preceding text.
#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
        MozcLeftContextDebugOutput(absl::StrCat(
            "[mozc-left-context] engine keep existing history=[",
            history_text, "]"));
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
        return;
      }
    } else {
      if (history_text.ends_with(preceding_text)) {
        // History segments seem to be consistent with preceding text.
#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
        MozcLeftContextDebugOutput(absl::StrCat(
            "[mozc-left-context] engine keep existing history=[",
            history_text, "]"));
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
        return;
      }
    }
  }

  // Here we reconstruct history segments from |preceding_text| regardless
  // of revision mismatch. If it fails the history segments is cleared anyway.
  if (!converter_->ReconstructHistory(&segments_, preceding_text)) {
    LOG(WARNING) << "ReconstructHistory failed.";
    DLOG(WARNING) << "preceding_text: " << preceding_text
                  << ", segments: " << segments_.DebugString();

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
    MozcLeftContextDebugOutput(absl::StrCat(
        "[mozc-left-context] engine reconstruct failed preceding_text=[",
        preceding_text, "]"));
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

    return;
  }

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
  std::string reconstructed_history;
  for (const Segment& segment : segments_) {
    if (segment.segment_type() != Segment::HISTORY) {
      break;
    }
    if (segment.candidates_size() == 0) {
      break;
    }
    reconstructed_history.append(segment.candidate(0).value);
  }
  MozcLeftContextDebugOutput(absl::StrCat(
      "[mozc-left-context] engine reconstructed history=[",
      reconstructed_history, "]"));
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
}

void EngineConverter::UpdateSelectedCandidateIndex() {
  int index;
  const Candidate& focused_candidate = candidate_list_.focused_candidate();
  if (focused_candidate.HasSubcandidateList()) {
    const int t13n_index =
        focused_candidate.subcandidate_list().focused_index();
    index = -1 - t13n_index;
  } else {
    // TODO(hsumita): Use id instead of focused index.
    index = candidate_list_.focused_index();
  }
  selected_candidate_indices_[segment_index_] = index;
}

void EngineConverter::InitializeSelectedCandidateIndices() {
  selected_candidate_indices_.clear();
  selected_candidate_indices_.resize(segments_.conversion_segments_size());
}

void EngineConverter::UpdateCandidateStats(absl::string_view base_name,
                                           int32_t index) {
  std::string name;
  if (index < 0) {
    name = "TransliterationCandidates";
    index = -1 - index;
  } else {
    absl::StrAppend(&name, base_name, "Candidates");
  }

  if (index <= 9) {
    absl::StrAppend(&name, index);
  } else {
    name += "GE10";
  }
}

void EngineConverter::CommitSegmentsSize(
    EngineConverterInterface::State commit_state,
    const commands::Context& context) {
  size_t commit_segment_size = 0;
  switch (commit_state) {
    case COMPOSITION:
      commit_segment_size = 0;
      break;
    case SUGGESTION:
    case PREDICTION:
      commit_segment_size = 1;
      break;
    case CONVERSION:
      commit_segment_size = segments_.conversion_segments_size();
      break;
    default:
      LOG(DFATAL) << "Unexpected state: " << commit_state;
  }
  CommitSegmentsSize(commit_segment_size);
}

void EngineConverter::CommitSegmentsSize(size_t commit_segments_size) {
  CHECK_LE(commit_segments_size, selected_candidate_indices_.size());
  const auto it = selected_candidate_indices_.begin();
  selected_candidate_indices_.erase(it, it + commit_segments_size);
}

// Sets request type and update the engine_converter's state
void EngineConverter::SetRequestType(
    ConversionRequest::RequestType request_type,
    ConversionRequest::Options& options) {
  request_type_ = request_type;
  options.request_type = request_type;
}

}  // namespace engine
}  // namespace mozc

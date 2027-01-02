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

// Session class of Mozc server.

#include "session/session.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "base/clock.h"
#include "base/japanese_util.h"
#include "base/util.h"
#include "composer/composer.h"
#include "composer/english_input_exceptions.h"
#include "composer/key_display.h"
#include "composer/key_event_util.h"
#include "composer/table.h"
#include "config/linux_preedit.h"
#include "engine/engine_converter_interface.h"
#include "engine/engine_interface.h"
#include "engine/engine_output.h"
#include "engine/mitsume_ranking.h"
#include "engine/pinned_candidate_store.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "session/ime_context.h"
#include "session/key_event_transformer.h"
#include "session/keymap.h"
#include "session/vertical_writing_key_transform.h"
#include "session/zenz_client_context.h"
#include "session/zenz_client_factory.h"
#include "session/zenz_context_assembler.h"
#include "session/zenz_prompt_builder.h"
#include "session/zenz_text_privacy_analyzer.h"
#include "transliteration/transliteration.h"
#include "zenz/nagamochi.h"

#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
#include <sys/random.h>
#endif

#ifdef __APPLE__
#include <TargetConditionals.h>  // for TARGET_OS_IPHONE
#endif                           // __APPLE__

#if defined(_WIN32)
#include <windows.h>
#endif

namespace mozc {
namespace session {
namespace {

using ::mozc::engine::ConversionPreferences;
using ::mozc::engine::EngineConverterInterface;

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

#if defined(_WIN32)
std::wstring Utf8ToWideForZenzDebug(absl::string_view s) {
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

void ZenzDebugOutput(absl::string_view message) {
  std::wstring w = Utf8ToWideForZenzDebug(message);
  w.push_back(L'\n');
  ::OutputDebugStringW(w.c_str());
}
#else
void ZenzDebugOutput(absl::string_view) {}
#endif

bool ShouldDirectCommitPunctuation(const config::Config& config,
                                   const composer::Composer& composer,
                                   const commands::KeyEvent& key);
std::string ZenzRedactedTextStats(absl::string_view label,
                                  absl::string_view text) {
  return absl::StrCat(
      label, "_bytes=", text.size(),
      " ", label, "_chars=", Util::CharsLen(text));
}

std::string ZenzBool(bool value) {
  return value ? "true" : "false";
}

std::string ZenzSafeDebugReason(absl::string_view debug) {
  if (debug.empty()) {
    return "";
  }

  // The scorer is a local helper process, but the response still crosses a
  // process boundary.  Never propagate arbitrary scorer-provided debug text to
  // DebugView or client-visible Output fields.  Keep only short symbolic ASCII
  // reason strings.  Anything else is collapsed to a generic marker.
  constexpr size_t kMaxSafeDebugReasonBytes = 80;

  if (debug.size() > kMaxSafeDebugReasonBytes) {
    return "external_debug";
  }

  for (const unsigned char c : debug) {
    const bool safe =
        ('a' <= c && c <= 'z') ||
        ('A' <= c && c <= 'Z') ||
        ('0' <= c && c <= '9') ||
        c == '_' ||
        c == '-' ||
        c == '.';

    if (!safe) {
      return "external_debug";
    }
  }

  return std::string(debug);
}

// Reverse-conversion anchors are cached per Zenz request when multiple
// feedback candidates are inspected.  Nothing calls this on the OFF path.
struct ZenzStrictReadingCache {
  std::optional<std::string> normalized_key_reading;
};

ZenzValidationResult ValidateZenzStrictReading(
    EngineConverterInterface* converter, absl::string_view key,
    absl::string_view candidate_value,
    ZenzStrictReadingCache* shared_cache = nullptr) {
  if (candidate_value == key) {
    return ZenzOutputValidator::ValidateReadingPreservation(key, "", key);
  }

  std::string candidate_reading;
  if (converter == nullptr ||
      !converter->GetReadingText(candidate_value, &candidate_reading)) {
    return ZenzOutputValidator::ValidateReadingPreservation(key, "", "");
  }
  if (candidate_reading == key) {
    return ZenzOutputValidator::ValidateReadingPreservation(
        key, "", candidate_reading);
  }

  ZenzStrictReadingCache local_cache;
  ZenzStrictReadingCache* cache =
      shared_cache != nullptr ? shared_cache : &local_cache;
  if (!cache->normalized_key_reading.has_value()) {
    std::string reading;
    if (!converter->GetReadingText(key, &reading)) {
      reading.clear();
    }
    cache->normalized_key_reading = std::move(reading);
  }
  if (candidate_reading == *cache->normalized_key_reading &&
      !candidate_reading.empty()) {
    return ZenzOutputValidator::ValidateReadingPreservation(
        key, *cache->normalized_key_reading, candidate_reading);
  }

  // The Mozc baseline is a safe display fallback, not a reading authority:
  // it may itself omit part of the typed text.  Accepting its reverse reading
  // as an independent anchor would defeat the purpose of strict mode.
  return ZenzOutputValidator::ValidateReadingPreservation(
      key, *cache->normalized_key_reading, candidate_reading);
}

// Maximum size of multiple undo stack.
const size_t kMultipleUndoMaxSize = 10;

// Avoid teaching one-character particles or accidental raw commits as strong
// user segment history when the user cancels a conversion and immediately
// commits the restored hiragana preedit.
constexpr size_t kMinRerankedPreeditCommitCharsAfterConvertCancel = 2;

// The keymap uses integer milliseconds, like the normal live conversion UI.
// Delay(0) is a no-op; all positive delays suspend the command sequence.
std::optional<uint32_t> ParseKeymapDelay(absl::string_view command) {
  if (!command.starts_with("Delay(") || !command.ends_with(")")) {
    return std::nullopt;
  }
  const absl::string_view digits = command.substr(6, command.size() - 7);
  if (digits.empty() || digits.size() > 4 ||
      !std::all_of(digits.begin(), digits.end(),
                   [](char c) { return c >= '0' && c <= '9'; })) {
    return std::nullopt;
  }
  uint32_t delay = 0;
  if (!absl::SimpleAtoi(digits, &delay) || delay > 5000) {
    return std::nullopt;
  }
  return delay;
}

constexpr uint32_t kMaxLiveConversionDelayMillisec = 3000;

// Default minimum composition length before live conversion is allowed.
// Single-character input is often a particle such as 「に」「を」「が」,
// and converting it to a kanji such as 「二」 too eagerly is noisy.
// The value is user-configurable via Config::live_conversion_min_key_length.
constexpr uint32_t kDefaultLiveConversionMinKeyLength = 2;
constexpr uint32_t kMinLiveConversionMinKeyLength = 1;
constexpr uint32_t kMaxLiveConversionMinKeyLength = 20;

constexpr uint32_t kDefaultZenzLiveCorrectionDelayMsec = 700;
constexpr uint32_t kDefaultZenzLiveCorrectionTimeoutMsec = 180;
constexpr uint32_t kDefaultZenzLiveCorrectionPollMsec = 24;
constexpr uint32_t kDefaultZenzLiveCorrectionMinKeyLength = 2;
constexpr uint32_t kMinZenzDeferredPresentationTimeoutMsec = 50;
constexpr uint32_t kMaxZenzDeferredPresentationTimeoutMsec = 3000;
constexpr uint32_t kMaxZenzLiveCorrectionRightContextLength = 128;
constexpr uint32_t kMaxZenzLiveCorrectionDelayMsec = 5000;
constexpr uint32_t kMaxZenzLiveCorrectionTimeoutMsec = 1000;

// This is not the model inference timeout.  It is the maximum time the session
// keeps polling the async worker after the request has been submitted.  Cold
// start may include scorer process launch, pipe creation, llama-server startup,
// ready probing, and then the actual completion request.  Since this path is
// async, a longer poll window does not block the IME thread.
constexpr uint32_t kZenzLiveCorrectionAsyncWaitMsec = 3000;

bool IsLiveConversionTrailingDecorativeSymbol(char32_t c) {
  switch (c) {
    case 0x007E:  // ~
    case 0xFF5E:  // ～
    case 0x301C:  // 〜
    case 0x30FC:  // ー
    case 0x2015:  // ―
    case 0x2025:  // ‥
    case 0x2026:  // …
    case 0x0021:  // !
    case 0xFF01:  // ！
    case 0x003F:  // ?
    case 0xFF1F:  // ？
    case 0x3002:  // 。
    case 0x3001:  // 、
    case 0x002C:  // ,
    case 0xFF0C:  // ，
    case 0x002E:  // .
    case 0xFF0E:  // ．
      return true;
    default:
      return false;
  }
}

bool ContainsStringView(std::initializer_list<absl::string_view> values,
                        absl::string_view target) {
  for (absl::string_view value : values) {
    if (value == target) {
      return true;
    }
  }
  return false;
}

// Identify a standalone postal-code token when deciding whether to expose
// the initial candidate window. ZIP-enabled live conversion already retains
// the same converter candidate set, so no Space-triggered rebuild is needed.
// ASCII-alphanumeric boundaries prevent matches inside longer IDs.
bool HasExplicitPostalCodeToken(absl::string_view key) {
  const auto ascii_digit = [](char c) { return c >= '0' && c <= '9'; };
  const auto ascii_alnum = [&](char c) {
    return ascii_digit(c) || (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z');
  };
  for (size_t i = 0; i < key.size(); ++i) {
    if (!ascii_digit(key[i]) || (i > 0 && ascii_alnum(key[i - 1]))) {
      continue;
    }
    const auto valid_end = [&](size_t n) {
      return i + n == key.size() || !ascii_alnum(key[i + n]);
    };
    if (key.size() - i >= 7 && valid_end(7) &&
        std::all_of(key.begin() + i, key.begin() + i + 7, ascii_digit)) {
      return true;
    }
    if (key.size() - i >= 8 && key[i + 3] == '-' && valid_end(8)) {
      bool formatted = true;
      for (size_t j = 0; j < 8; ++j) {
        if (j != 3 && !ascii_digit(key[i + j])) {
          formatted = false;
          break;
        }
      }
      if (formatted) {
        return true;
      }
    }
  }
  return false;
}

// A CANDIDATE_ONLY English surface is an explicit choice, even if an
// asynchronous Zenz reply or automatically reused Zenz feedback proposes it.
// Unlike the former guard, this does not prevent Japanese live conversion.
bool IsCandidateOnlyAutomaticEnglishValue(
    const ImeContext& context, absl::string_view automatic_value) {
  const config::Config& config = context.GetConfig();
  const composer::Composer& composer = context.composer();
  if (!config.enable_english_input_exceptions() ||
      config.preedit_method() != config::Config::ROMAN ||
      context.GetRequest().special_romanji_table() !=
          commands::Request::DEFAULT_TABLE ||
      composer.GetInputMode() != transliteration::HIRAGANA ||
      composer.suppress_language_aware_raw_input() ||
      composer.GetInputFieldType() == commands::Context::PASSWORD ||
      composer.GetCursor() != composer.GetLength()) {
    return false;
  }
  const auto* rule = composer::EnglishInputExceptions::Find(
      config, composer.GetRawString());
  return rule != nullptr &&
         rule->behavior() ==
             composer::EnglishInputExceptions::Entry::CANDIDATE_ONLY &&
         rule->preferred() == automatic_value;
}

bool ShouldSkipLiveConversionForCompositionKey(
    absl::string_view key, size_t min_key_length) {
  if (Util::CharsLen(key) < min_key_length) {
    return true;
  }

  absl::string_view core = key;
  bool has_decorative_tail = false;

  while (!core.empty()) {
    absl::string_view rest;
    char32_t last = 0;
    if (!Util::SplitLastChar32(core, &rest, &last)) {
      break;
    }
    if (!IsLiveConversionTrailingDecorativeSymbol(last)) {
      break;
    }
    has_decorative_tail = true;
    core = rest;
  }

  if (!has_decorative_tail) {
    return false;
  }

  // Pure symbol sequences such as "~~" do not need live conversion.
  if (core.empty()) {
    return true;
  }

  // "え~", "へー", "ん？" should stay as kana while typing.
  // But longer readings such as "きょう~" may still be live-converted.
  if (Util::CharsLen(core) >= min_key_length) {
    return false;
  }

  return Util::IsScriptType(core, Util::HIRAGANA);
}

bool ShouldKeepPendingLiveConversionForTransientSokuon(absl::string_view key) {
  if (key.empty() || !Util::IsScriptType(key, Util::HIRAGANA)) {
    return false;
  }

  absl::string_view rest;
  char32_t last = 0;
  if (!Util::SplitLastChar32(key, &rest, &last) || last != U'っ') {
    return false;
  }

  if (Util::CharsLen(rest) < 2) {
    return false;
  }

  absl::string_view before_rest;
  char32_t previous = 0;
  if (Util::SplitLastChar32(rest, &before_rest, &previous) &&
      previous == U'っ') {
    return false;
  }

  // This is aimed at transient sokuon forms that commonly recover on the
  // next kana, e.g. 「おもっ」→「おもって」 and 「くさっ」→「くさって」.
  // Keep this list narrow so expressive atoms such as 「やっっ」 and 「ふんっ」
  // continue to use the existing composition-only behavior.
  const auto has_transient_stem_suffix = [&](absl::string_view stem) {
    if (!absl::EndsWith(rest, stem)) {
      return false;
    }

    const absl::string_view prefix = rest.substr(0, rest.size() - stem.size());
    if (prefix.empty()) {
      return true;
    }

    // Allow common short functional prefixes within the same composition,
    // e.g. 「とおもっ」→「と思って」 and 「をさわっ」→「を触って」.
    return ContainsStringView({
        "と", "を", "に", "が", "は", "も", "で", "へ",
        "から", "まで", "より",
    }, prefix);
  };

  return has_transient_stem_suffix("おも") ||  // 思っ...
         has_transient_stem_suffix("くさ") ||  // 腐っ...
         has_transient_stem_suffix("さわ") ||  // 触っ...
         has_transient_stem_suffix("かえ") ||  // 帰っ...
         has_transient_stem_suffix("わら") ||  // 笑っ...
         has_transient_stem_suffix("おこ") ||  // 怒っ...
         has_transient_stem_suffix("まよ") ||  // 迷っ...
         has_transient_stem_suffix("のこ") ||  // 残っ...
         has_transient_stem_suffix("ひろ") ||  // 拾っ...
         has_transient_stem_suffix("ふと") ||  // 太っ...
         has_transient_stem_suffix("あた") ||  // 当たっ...
         has_transient_stem_suffix("あら") ||  // 洗っ...
         has_transient_stem_suffix("うつ") ||  // 打っ...
         has_transient_stem_suffix("うた") ||  // 歌っ...
         has_transient_stem_suffix("けず") ||  // 削っ...
         has_transient_stem_suffix("しぼ") ||  // 絞っ...
         has_transient_stem_suffix("すわ") ||  // 座っ...
         has_transient_stem_suffix("とま") ||  // 止まっ...
         has_transient_stem_suffix("なお") ||  // 直っ...
         has_transient_stem_suffix("のぼ") ||  // 登っ...
         has_transient_stem_suffix("はし") ||  // 走っ...
         has_transient_stem_suffix("まわ");    // 回っ...
}

bool CandidateWordHasAttribute(const commands::CandidateWord& candidate,
                               commands::CandidateAttribute attribute) {
  for (int i = 0; i < candidate.attributes_size(); ++i) {
    if (candidate.attributes(i) == attribute) {
      return true;
    }
  }
  return false;
}

bool IsAsciiIdentityChar(const unsigned char c) {
  return (('0' <= c) && (c <= '9')) || (('A' <= c) && (c <= 'Z')) ||
         (('a' <= c) && (c <= 'z')) || c == '_' || c == '-' || c == '.' ||
         c == '+' || c == '#';
}

bool HasAsciiLetterOrDigit(absl::string_view value) {
  for (const unsigned char c : value) {
    if ((('0' <= c) && (c <= '9')) || (('A' <= c) && (c <= 'Z')) ||
        (('a' <= c) && (c <= 'z'))) {
      return true;
    }
  }
  return false;
}

std::vector<std::string> ExtractAsciiIdentitySurfaces(
    absl::string_view value) {
  std::vector<std::string> surfaces;
  size_t start = absl::string_view::npos;

  auto flush = [&](size_t end) {
    if (start == absl::string_view::npos || end <= start) {
      start = absl::string_view::npos;
      return;
    }
    const absl::string_view surface = value.substr(start, end - start);
    if (HasAsciiLetterOrDigit(surface)) {
      surfaces.emplace_back(surface);
    }
    start = absl::string_view::npos;
  };

  for (size_t i = 0; i < value.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(value[i]);
    if (IsAsciiIdentityChar(c)) {
      if (start == absl::string_view::npos) {
        start = i;
      }
    } else {
      flush(i);
    }
  }
  flush(value.size());

  return surfaces;
}

std::string FindPreeditKeyForValue(const commands::Preedit& preedit,
                                   absl::string_view value) {
  for (int i = 0; i < preedit.segment_size(); ++i) {
    const commands::Preedit::Segment& segment = preedit.segment(i);
    if (segment.value() == value) {
      return segment.key();
    }
  }
  return std::string();
}

ProtectedConversionSpan* FindProtectedSurface(
    std::vector<ProtectedConversionSpan>* protected_spans,
    absl::string_view value) {
  if (protected_spans == nullptr) {
    return nullptr;
  }
  for (ProtectedConversionSpan& span : *protected_spans) {
    if (span.value == value) {
      return &span;
    }
  }
  return nullptr;
}

size_t CountSurfaceOccurrences(absl::string_view value,
                               absl::string_view surface) {
  if (surface.empty()) {
    return 0;
  }

  size_t count = 0;
  size_t pos = 0;
  while ((pos = value.find(surface, pos)) != absl::string_view::npos) {
    ++count;
    pos += surface.size();
  }
  return count;
}

std::vector<ZenzBaselineSegment> BuildZenzBaselineSegmentsFromPreedit(
    const commands::Preedit& preedit) {
  std::vector<ZenzBaselineSegment> result;
  result.reserve(preedit.segment_size());
  for (int i = 0; i < preedit.segment_size(); ++i) {
    const commands::Preedit::Segment& segment = preedit.segment(i);
    if (segment.key().empty() || segment.value().empty()) {
      return {};
    }
    result.push_back({segment.key(), segment.value()});
  }
  return result;
}

std::vector<ZenzBaselineSegment> BuildZenzAdoptionBaselineSegments(
    const commands::Preedit& preedit, absl::string_view full_key,
    absl::string_view full_value) {
  const std::vector<ZenzBaselineSegment> segments =
      BuildZenzBaselineSegmentsFromPreedit(preedit);

  std::vector<ZenzBaselineSegment> reconciled_segments;
  if (ReconcileZenzBaselineKeysForRequest(
          segments, full_key, &reconciled_segments)) {
    std::string concatenated_value;
    for (const ZenzBaselineSegment& segment : reconciled_segments) {
      concatenated_value.append(segment.value);
    }
    if (concatenated_value == full_value) {
      return reconciled_segments;
    }
  }

  if (full_key.empty() || full_value.empty()) {
    return {};
  }
  return {{std::string(full_key), std::string(full_value)}};
}

struct ZenzReverseLearningProjection {
  std::vector<std::pair<std::string, std::string>> changed_segments;
  std::vector<ZenzProjectedLearningSegment> projected_segments;
};

ZenzReverseLearningProjection BuildZenzReverseLearningSegmentsFromPreedit(
    const commands::Preedit& preedit,
    absl::string_view full_key,
    absl::string_view full_value) {
  const std::vector<ZenzBaselineSegment> baseline_segments =
      BuildZenzBaselineSegmentsFromPreedit(preedit);
  const ZenzSegmentProjection projection = ProjectZenzValueToMozcSegments(
      baseline_segments, full_key, full_value);
  if (!projection.success) {
    return {};
  }

  ZenzReverseLearningProjection result;
  result.projected_segments.reserve(projection.segments.size());
  for (const ZenzProjectedSegment& segment : projection.segments) {
    result.projected_segments.push_back(
        {segment.key, segment.zenz_value, segment.changed, false,
         !segment.boundary_known, segment.baseline_keys});

    // If structured projected learning later fails, the full-sequence fallback
    // still covers the accepted result. Local synthetic fallback is allowed
    // only when projection proved an exact original Mozc boundary. Ambiguous
    // aggregate gaps must be converter-resolved instead of being generalized
    // merely because they fit under an arbitrary count cap.
    if (!segment.changed || !segment.boundary_known) {
      continue;
    }
    if (segment.key == full_key && segment.zenz_value == full_value) {
      continue;
    }
    result.changed_segments.push_back({segment.key, segment.zenz_value});
  }

  // Keep the projected sequence even when the full-context Mozc surfaces are
  // already identical to the accepted Zenz result. A later context-loss probe
  // may still find that a segment (for example "げんしょう" -> "現象") stops
  // being the top candidate when a following punctuation separator has not yet
  // been typed. No learning happens merely because this projection is kept.
  return result;
}


std::string InferProtectedKeyForEmbeddedSurface(absl::string_view segment_key,
                                                absl::string_view segment_value,
                                                absl::string_view surface) {
  if (segment_key.empty() || segment_value.empty() || surface.empty()) {
    return std::string();
  }

  if (segment_value == surface) {
    return std::string(segment_key);
  }

  // Keep this inference deliberately narrow.  It is safe to infer the protected
  // reading when the protected surface starts the segment and the remaining
  // value suffix appears literally at the end of the segment key, e.g.
  //   key:   もずきーを
  //   value: Mozkeyを
  //   span:  もずきー -> Mozkey
  // For converted suffixes such as "Mozkeyを使用しています" vs
  // "もずきーをしようしています", this returns empty and leaves the span
  // reject-only instead of guessing a boundary.
  if (!absl::StartsWith(segment_value, surface)) {
    return std::string();
  }

  const absl::string_view suffix = segment_value.substr(surface.size());
  if (suffix.empty() || suffix.size() >= segment_key.size()) {
    return std::string();
  }
  if (!absl::EndsWith(segment_key, suffix)) {
    return std::string();
  }

  return std::string(segment_key.substr(0, segment_key.size() - suffix.size()));
}

std::string FindPreeditKeyForProtectedSurface(
    const commands::Preedit& preedit, absl::string_view surface,
    absl::string_view candidate_key) {
  if (surface.empty()) {
    return std::string();
  }

  for (int i = 0; i < preedit.segment_size(); ++i) {
    const commands::Preedit::Segment& segment = preedit.segment(i);
    if (segment.value().empty()) {
      continue;
    }

    const std::string segment_key =
        segment.has_key() ? segment.key() : std::string();
    const std::string protected_key = InferProtectedKeyForEmbeddedSurface(
        segment_key, segment.value(), surface);
    if (!protected_key.empty()) {
      return protected_key;
    }

    // Some live-conversion preedit segments can be larger than the protected
    // word, e.g. "じしょごのてんてきです" -> "辞書語の点滴です".
    // In that case the visible suffix is converted, so literal suffix matching
    // cannot infer the boundary.  If the user-dictionary key and value both
    // start the same preedit segment, use the candidate key as the protected
    // reading.
    if (!candidate_key.empty() && absl::StartsWith(segment.value(), surface) &&
        absl::StartsWith(segment_key, candidate_key)) {
      return std::string(candidate_key);
    }
  }
  return std::string();
}

void AddOrUpdateProtectedSpan(
    absl::string_view key, absl::string_view value,
    ProtectedConversionSpan::Tier tier, bool repairable,
    absl::string_view mozc_value,
    std::vector<ProtectedConversionSpan>* protected_spans) {
  if (protected_spans == nullptr || value.empty() ||
      !absl::StrContains(mozc_value, value)) {
    return;
  }

  size_t required_occurrences = CountSurfaceOccurrences(mozc_value, value);
  if (required_occurrences == 0) {
    required_occurrences = 1;
  }

  if (ProtectedConversionSpan* existing =
          FindProtectedSurface(protected_spans, value)) {
    // Direct user-dictionary evidence is never a preedit-only numeric anchor.
    if (tier == ProtectedConversionSpan::Tier::kUserPreferred) {
      existing->numeric_preedit_only = false;
    }
    if (existing->required_occurrences < required_occurrences) {
      existing->required_occurrences = required_occurrences;
    }
    if (existing->key.empty() && !key.empty()) {
      existing->key = std::string(key);
    }
    if (tier == ProtectedConversionSpan::Tier::kIdentityCritical ||
        (tier == ProtectedConversionSpan::Tier::kNumericLiteral &&
         existing->tier == ProtectedConversionSpan::Tier::kUserPreferred)) {
      existing->tier = tier;
    }
    if (!existing->repairable && repairable && !key.empty()) {
      existing->repairable = true;
    }
    return;
  }

  ProtectedConversionSpan span;
  span.key = !key.empty() ? std::string(key) : std::string();
  span.value = std::string(value);
  span.tier = tier;
  span.repairable = repairable && !span.key.empty();
  span.required_occurrences = required_occurrences;
  protected_spans->push_back(std::move(span));
}

void AddPreeditIdentityProtectedSpans(
    const commands::Preedit& preedit, absl::string_view live_key,
    absl::string_view mozc_value,
    std::vector<ProtectedConversionSpan>* protected_spans) {
  for (int i = 0; i < preedit.segment_size(); ++i) {
    const commands::Preedit::Segment& segment = preedit.segment(i);
    if (segment.value().empty()) {
      continue;
    }

    const std::string segment_key =
        segment.has_key() ? segment.key() : std::string();
    const std::vector<std::string> identity_surfaces =
        ExtractAsciiIdentitySurfaces(segment.value());
    // The preedit's selected surface is only a Mozc hypothesis.  A number
    // generated from a kana reading (e.g. いつか -> 5日) must not become a
    // mandatory numeric literal for Zenz adoption.  Treat only a numeric
    // token present in the original conversion reading as a hard constraint.
    // With no segment key, fall back conservatively to the full live key.
    const absl::string_view numeric_reading =
        segment_key.empty() ? live_key : absl::string_view(segment_key);
    const std::vector<std::string> reading_surfaces =
        ExtractAsciiIdentitySurfaces(numeric_reading);
    for (const std::string& surface : identity_surfaces) {
      const ProtectedConversionSpan::Tier tier =
          ClassifyProtectedAsciiSurface(surface);
      if (tier == ProtectedConversionSpan::Tier::kNumericLiteral &&
          std::find(reading_surfaces.begin(), reading_surfaces.end(), surface) ==
              reading_surfaces.end()) {
        continue;
      }
      const std::string surface_key = InferProtectedKeyForEmbeddedSurface(
          segment_key, segment.value(), surface);
      // Numeric protection from a user-dictionary candidate has stronger
      // provenance.  Do not relax it merely because the same number appears
      // in the ordinary preedit.
      const bool already_protected =
          FindProtectedSurface(protected_spans, surface) != nullptr;
      AddOrUpdateProtectedSpan(
          surface_key, surface, tier,
          tier == ProtectedConversionSpan::Tier::kIdentityCritical &&
              !surface_key.empty(),
          mozc_value, protected_spans);
      if (tier == ProtectedConversionSpan::Tier::kNumericLiteral &&
          !already_protected) {
        if (ProtectedConversionSpan* added =
                FindProtectedSurface(protected_spans, surface)) {
          added->numeric_preedit_only = true;
        }
      }
    }
  }
}


bool IsSafeDirectUserDictionaryProtectedEntry(absl::string_view key,
                                              absl::string_view value) {
  if (key.empty() || value.empty()) {
    return false;
  }

  // Very short entries are too ambiguous for direct global matching. They can
  // still be protected through candidate provenance when the converter exposes
  // the selected user-dictionary candidate.
  if (Util::CharsLen(key) < 2 || Util::CharsLen(value) < 2) {
    return false;
  }

  return true;
}

std::vector<absl::string_view> GetUtf8SuffixesForUserDictionaryLookup(
    absl::string_view key) {
  std::vector<absl::string_view> suffixes;
  if (key.empty()) {
    return suffixes;
  }

  suffixes.reserve(Util::CharsLen(key));
  for (size_t i = 0; i < key.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(key[i]);
    if (i != 0 && (c & 0xC0) == 0x80) {
      continue;
    }
    suffixes.push_back(key.substr(i));
  }
  return suffixes;
}

// A lookup hit is not a selected path. For non-ASCII entries without path
// evidence, only accept an explicit registration aligned to a visible segment.
// A literal shared suffix (e.g. a particle) may follow the registered word.
// Do not infer a reading/surface alignment from unrelated substring matches.
std::optional<size_t> FindAlignedExplicitUserDictionaryValueOffset(
    const std::vector<ZenzBaselineSegment>& baseline, size_t key_offset,
    absl::string_view key, absl::string_view value) {
  size_t segment_offset = 0;
  size_t value_offset = 0;
  for (const ZenzBaselineSegment& segment : baseline) {
    if (segment_offset == key_offset &&
        absl::StartsWith(segment.key, key) &&
        absl::StartsWith(segment.value, value) &&
        absl::string_view(segment.key).substr(key.size()) ==
            absl::string_view(segment.value).substr(value.size())) {
      return value_offset;
    }
    segment_offset += segment.key.size();
    value_offset += segment.value.size();
  }
  return std::nullopt;
}

// A position identifies an occurrence, not every identical spelling in the
// baseline. Deduplicate independent evidence for the same occurrence only.
void AddPositionedUserDictionaryProtectedSpan(
    absl::string_view key, absl::string_view value, size_t key_offset,
    size_t value_offset, std::vector<ProtectedConversionSpan>* protected_spans) {
  for (const ProtectedConversionSpan& existing : *protected_spans) {
    if (existing.tier == ProtectedConversionSpan::Tier::kUserPreferred &&
        existing.source_value_offset == value_offset &&
        existing.value == value) {
      return;
    }
  }
  ProtectedConversionSpan span;
  span.key = std::string(key);
  span.value = std::string(value);
  span.tier = ProtectedConversionSpan::Tier::kUserPreferred;
  span.required_occurrences = 1;
  span.source_key_offset = key_offset;
  span.source_value_offset = value_offset;
  protected_spans->push_back(std::move(span));
}

void AddDirectUserDictionaryEntryProtectedSpans(
    const engine::EngineConverterInterface& converter,
    const commands::Output& output, absl::string_view live_key,
    absl::string_view mozc_value,
    std::vector<ProtectedConversionSpan>* protected_spans) {
  if (protected_spans == nullptr || live_key.empty() || mozc_value.empty()) {
    return;
  }

  std::vector<ZenzBaselineSegment> baseline;
  if (output.has_preedit()) {
    baseline = BuildZenzBaselineSegmentsFromPreedit(output.preedit());
    std::string baseline_key;
    std::string baseline_value;
    for (const ZenzBaselineSegment& segment : baseline) {
      baseline_key.append(segment.key);
      baseline_value.append(segment.value);
    }
    if (baseline_key != live_key || baseline_value != mozc_value) {
      baseline.clear();
    }
  }

  for (const absl::string_view suffix :
       GetUtf8SuffixesForUserDictionaryLookup(live_key)) {
    std::vector<UserDictionaryLookupResult> entries;
    converter.LookupUserDictionaryPrefixEntries(suffix, &entries);
    for (const UserDictionaryLookupResult& entry : entries) {
      const absl::string_view entry_key(entry.key);
      const absl::string_view entry_value(entry.value);
      if (!IsSafeDirectUserDictionaryProtectedEntry(entry_key, entry_value) ||
          !absl::StartsWith(suffix, entry_key)) {
        continue;
      }

      // Retain the previous ASCII/mixed/numeric lookup protection. This
      // change only replaces the unsupported Japanese lexical inference.
      if (ExtractAsciiIdentitySurfaces(entry_value).empty()) {
        if (!entry.is_explicit_registration) {
          continue;
        }
        const size_t key_offset = live_key.size() - suffix.size();
        const auto value_offset = FindAlignedExplicitUserDictionaryValueOffset(
            baseline, key_offset, entry_key, entry_value);
        if (value_offset.has_value()) {
          AddPositionedUserDictionaryProtectedSpan(
              entry_key, entry_value, key_offset, *value_offset,
              protected_spans);
        }
        continue;
      }

      AddOrUpdateProtectedSpan(
          entry_key, entry_value, ProtectedConversionSpan::Tier::kUserPreferred,
          false, mozc_value, protected_spans);
    }
  }
}

void AddSelectedUserDictionaryProtectedSpans(
    const engine::EngineConverterInterface& converter,
    absl::string_view live_key, absl::string_view mozc_value,
    std::vector<ProtectedConversionSpan>* protected_spans) {
  std::vector<converter::UserDictionarySpan> selected;
  if (!converter.GetSelectedUserDictionarySpans(&selected)) {
    return;
  }
  for (const converter::UserDictionarySpan& span : selected) {
    if (span.key.empty() || span.value.empty() ||
        span.key_offset > live_key.size() ||
        span.value_offset > mozc_value.size() ||
        live_key.substr(span.key_offset, span.key.size()) != span.key ||
        mozc_value.substr(span.value_offset, span.value.size()) != span.value ||
        !ExtractAsciiIdentitySurfaces(span.value).empty()) {
      continue;
    }
    AddPositionedUserDictionaryProtectedSpan(
        span.key, span.value, span.key_offset, span.value_offset,
        protected_spans);
  }
}

// Require the same literal at the same reading boundary after all repairs.
// A substring/count check alone would admit GPT -> GPT4, a moved occurrence,
// or a changed clause containing two indistinguishable copies. A changed
// Japanese clause can have any length. Reject ambiguous projections.
bool PreservesShiftAscii(
    const std::vector<composer::ShiftAsciiSpan>& literals,
    const ZenzAdoptionInput& input, absl::string_view proposed) {
  if (literals.empty()) return true;
  const auto projection = ProjectZenzValueToMozcSegments(
      input.baseline_segments, input.key, proposed);
  if (!projection.success) return false;
  auto next = literals.begin();
  size_t offset = 0;
  for (const auto& part : projection.segments) {
    const size_t end = offset + Util::CharsLen(part.key);
    if (next != literals.end() && next->start < end) {
      if (!part.boundary_known || offset != next->start ||
          part.key != next->key || part.mozc_value != next->value ||
          part.zenz_value != next->value) return false;
      ++next;
    }
    offset = end;
  }
  if (next != literals.end()) return false;
  // A changed Japanese neighbor must not absorb an added Latin character,
  // digit or symbol. Compare exact forms, without case or width folding.
  const auto spelling = [](absl::string_view value) {
    std::u32string result;
    for (const char32_t c : Util::Utf8ToUtf32(value)) {
      if ((c >= 0x20 && c <= 0x7e) || (c >= 0xff01 && c <= 0xff5e)) {
        result.push_back(c);
      }
    }
    return result;
  };
  return spelling(input.mozc_value) == spelling(proposed);
}

std::vector<ProtectedConversionSpan> BuildZenzProtectedConversionSpans(
    const composer::Composer& composer,
    const engine::EngineConverterInterface& converter,
    const commands::Output& output, absl::string_view live_key,
    absl::string_view mozc_value) {
  std::vector<ProtectedConversionSpan> protected_spans;

  if (output.has_all_candidate_words()) {
    const commands::CandidateList& candidate_list = output.all_candidate_words();
    const uint32_t focused_index = candidate_list.has_focused_index()
                                     ? candidate_list.focused_index()
                                     : 0;

    for (int i = 0; i < candidate_list.candidates_size(); ++i) {
      const commands::CandidateWord& candidate = candidate_list.candidates(i);
      const bool focused_candidate = candidate.index() == focused_index;

      if (!CandidateWordHasAttribute(candidate, commands::USER_DICTIONARY)) {
        continue;
      }

      if (candidate.value().empty()) {
        continue;
      }

      std::string candidate_key =
          candidate.has_key() ? candidate.key() : std::string();
      if (candidate_key.empty() && output.has_preedit()) {
        candidate_key =
            FindPreeditKeyForValue(output.preedit(), candidate.value());
      }

      std::string preedit_protected_key;
      if (output.has_preedit()) {
        preedit_protected_key = FindPreeditKeyForProtectedSurface(
            output.preedit(), candidate.value(), candidate_key);
      }

      // For non-focused candidates, protect only when the same surface is
      // actually visible in the current preedit.  This recovers embedded
      // user-dictionary words such as "じしょごの" -> "辞書語の" without pinning
      // unrelated user-dictionary candidates that merely exist in the candidate
      // list.
      if (!focused_candidate && preedit_protected_key.empty()) {
        continue;
      }

      const std::string protected_key = !preedit_protected_key.empty()
                                            ? preedit_protected_key
                                            : candidate_key;

      const std::vector<std::string> identity_surfaces =
          ExtractAsciiIdentitySurfaces(candidate.value());
      if (!identity_surfaces.empty()) {
        for (const std::string& surface : identity_surfaces) {
          const std::string surface_key = InferProtectedKeyForEmbeddedSurface(
              protected_key, candidate.value(), surface);
          const ProtectedConversionSpan::Tier tier =
              ClassifyProtectedAsciiSurface(surface);
          AddOrUpdateProtectedSpan(
              surface_key, surface, tier,
              tier == ProtectedConversionSpan::Tier::kIdentityCritical &&
                  !surface_key.empty(),
              mozc_value, &protected_spans);
        }
        continue;
      }

      // A candidate-level attribute does not identify a lexical range.
      // Non-ASCII lexical protection is collected from selected nodes or
      // independently aligned explicit registrations below.
    }
  }

  if (output.has_preedit()) {
    AddPreeditIdentityProtectedSpans(output.preedit(), live_key, mozc_value,
                                     &protected_spans);
  }

  AddSelectedUserDictionaryProtectedSpans(converter, live_key, mozc_value,
                                           &protected_spans);
  AddDirectUserDictionaryEntryProtectedSpans(converter, output, live_key,
                                             mozc_value, &protected_spans);

  // Extend the existing output-side, non-placeholder guard to normal-Mozc
  // system proper nouns, including embedded names in longer conversion paths.
  // Retain lexical boundaries: never match an arbitrary dictionary word against
  // the complete reading and never let the exception list weaken user entries.
  std::vector<converter::ProperNounSpan> selected_names;
  const bool has_selected_names =
      converter.GetSelectedProperNounSpans(&selected_names);
  if (has_selected_names) {
    for (const converter::ProperNounSpan& name : selected_names) {
      if (!kProtectSystemGeographicNames && name.is_geographic_name &&
          !name.verified_personal_full_name) {
        continue;
      }
      // Token boundaries differ between one-node and multi-node place names.
      // Use the full selected reading + surface for reviewed ambiguities.
      const bool protect_reading = ShouldProtectSelectedSystemProperNoun(
          name.key, name.value, name.token_readings,
          name.verified_personal_full_name);
      if (!protect_reading) {
        continue;
      }
      // Current ProtectedConversionSpan uses occurrence/boundary checks.
      // Skip repeated surfaces until a positional adoption guard is available.
      // This conservative rule prevents protecting the wrong occurrence.
      if (name.value.empty() ||
          CountSurfaceOccurrences(mozc_value, name.value) != 1 ||
          name.value_offset > mozc_value.size() ||
          mozc_value.compare(name.value_offset, name.value.size(),
                             name.value) != 0 ||
          name.key_offset > live_key.size() ||
          live_key.compare(name.key_offset, name.key.size(), name.key) != 0) {
        continue;
      }
      AddOrUpdateProtectedSpan(
          name.key, name.value,
          ProtectedConversionSpan::Tier::kSystemProperNoun, false,
          mozc_value, &protected_spans);
      // The selection is already checked against both the full key and value.
      // Do not attach an offset to a preexisting user-dictionary protection.
      if (ProtectedConversionSpan* added =
              FindProtectedSurface(&protected_spans, name.value);
          added != nullptr &&
          added->tier == ProtectedConversionSpan::Tier::kSystemProperNoun) {
        added->source_value_offset = name.value_offset;
        added->source_key_offset = name.key_offset;
        added->verified_personal_full_name = name.verified_personal_full_name;
      }
    }
  }

  // Keep dictionary protections, including user-provided Japanese surfaces.
  // Explicit input also covers single characters and punctuation-bearing IDs.
  if (composer.HasShiftAscii()) {
    for (const auto& literal : composer.GetShiftAsciiSpans()) {
      AddOrUpdateProtectedSpan(
          literal.key, literal.value,
          ProtectedConversionSpan::Tier::kIdentityCritical,
          /*repairable=*/false, mozc_value, &protected_spans);
    }
  }
  return protected_spans;
}

// Protect a single verified personal name with a natural proxy when the
// selected source reading and surface are uniquely and positionally verified.
// This never changes the original reading used for adoption and stale replies.
bool TryApplySingleVerifiedNameProxy(
    absl::string_view original_key, absl::string_view mozc_value,
    absl::string_view left_context, absl::string_view right_context,
    ZenzProtectedPromptResult* protected_prompt) {
  constexpr auto kProxyReading = NagamochiHistory::kProxyReading;
  constexpr auto kProxySurface = NagamochiHistory::kProxySurface;
  if (protected_prompt == nullptr || protected_prompt->placeholder_count != 0 ||
      protected_prompt->protected_spans.size() != 1 ||
      protected_prompt->key != original_key) {
    return false;
  }
  ProtectedConversionSpan& name = protected_prompt->protected_spans.front();
  if (name.tier != ProtectedConversionSpan::Tier::kSystemProperNoun ||
      !name.verified_personal_full_name || name.key.empty() ||
      name.value.empty() || !name.placeholder.empty() ||
      name.source_key_offset == std::string::npos ||
      name.source_value_offset == std::string::npos ||
      name.source_key_offset > original_key.size() ||
      name.source_value_offset > mozc_value.size() ||
      original_key.substr(name.source_key_offset, name.key.size()) != name.key ||
      mozc_value.substr(name.source_value_offset, name.value.size()) !=
          name.value ||
      CountSurfaceOccurrences(original_key, name.key) != 1 ||
      CountSurfaceOccurrences(mozc_value, name.value) != 1 ||
      absl::StrContains(original_key, kProxyReading) ||
      absl::StrContains(mozc_value, kProxySurface) ||
      absl::StrContains(left_context, kProxySurface) ||
      absl::StrContains(right_context, kProxySurface) ||
      absl::StrContains(left_context, kProxyReading) ||
      absl::StrContains(right_context, kProxyReading)) {
    return false;
  }
  // Do not proxy a name followed by an honorific in the original reading.
  const absl::string_view suffix =
      original_key.substr(name.source_key_offset + name.key.size());
  if (NagamochiHistory::StartsWithHonorific(suffix)) return false;
  protected_prompt->key.replace(name.source_key_offset, name.key.size(),
                                std::string(kProxyReading));
  name.placeholder = std::string(kProxySurface);
  protected_prompt->placeholder_count = 1;
  return true;
}

uint32_t GetLiveConversionDelayMillisec(const config::Config& config) {
  return std::min(config.live_conversion_delay_msec(),
                  kMaxLiveConversionDelayMillisec);
}

size_t GetLiveConversionMinKeyLength(const config::Config& config) {
  const uint32_t value = config.has_live_conversion_min_key_length()
                             ? config.live_conversion_min_key_length()
                             : kDefaultLiveConversionMinKeyLength;
  return static_cast<size_t>(
      std::clamp(value,
                 kMinLiveConversionMinKeyLength,
                 kMaxLiveConversionMinKeyLength));
}

// Capture the override with the other composition-start permissions. A
// panel click during conversion applies to the next reading, never to the
// visible candidate, its pending callbacks or the Undo snapshot.
bool LiveConversionEnabled(const ImeContext& context) {
#if defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
  if (context.client_context().linux_manual_conversion()) return false;
#endif
  return context.GetConfig().use_live_conversion();
}

bool ContainsJapaneseScriptSignal(absl::string_view text);

// The input mode describes the next keystroke. Only attributed Shift input
// can keep a Japanese reading live across a switch to ASCII. In particular
// an explicit ASCII session or a literal-only query does not start conversion.
bool LiveReadingAllowed(const composer::Composer& composer,
                        absl::string_view key) {
  const auto mode = composer.GetInputMode();
  const bool ascii = mode == transliteration::HALF_ASCII ||
                     mode == transliteration::FULL_ASCII;
  if (!composer.HasShiftAscii()) return !ascii;
  return ContainsJapaneseScriptSignal(key);
}

bool ShouldExposePreLiveConversionReading(const ImeContext& context) {
  const config::Config& config = context.GetConfig();
  if (!LiveConversionEnabled(context) ||
      context.state() != ImeContext::COMPOSITION) {
    return false;
  }

  if (context.composer().GetInputFieldType() == commands::Context::PASSWORD) {
    return false;
  }

  const size_t length = context.composer().GetLength();
  if (length != context.composer().GetCursor()) {
    return false;
  }

  const std::string key = context.composer().GetQueryForConversion();
  if (!LiveReadingAllowed(context.composer(), key)) return false;
  const size_t configured_min_key_length =
      GetLiveConversionMinKeyLength(config);

  // This state exists only while the configured minimum length is the reason
  // live conversion is being skipped.  If the same composition would still be
  // skipped with the minimum supported value (1), do not expose the reading.
  if (!ShouldSkipLiveConversionForCompositionKey(
          key, configured_min_key_length)) {
    return false;
  }
  return !ShouldSkipLiveConversionForCompositionKey(
      key, kMinLiveConversionMinKeyLength);
}

uint32_t GetZenzLiveCorrectionDelayMsec(const config::Config& config) {
  if (!config.has_zenz_live_correction_delay_msec()) {
    return kDefaultZenzLiveCorrectionDelayMsec;
  }
  return std::min(config.zenz_live_correction_delay_msec(),
                  kMaxZenzLiveCorrectionDelayMsec);
}

uint32_t GetZenzLiveCorrectionTimeoutMsec(const config::Config& config) {
  if (!config.has_zenz_live_correction_timeout_msec()) {
    return kDefaultZenzLiveCorrectionTimeoutMsec;
  }
  return std::min(config.zenz_live_correction_timeout_msec(),
                  kMaxZenzLiveCorrectionTimeoutMsec);
}

uint32_t GetZenzDeferredPresentationTimeoutMsec(
    const config::Config& config) {
  return std::clamp(config.zenz_deferred_presentation_timeout_msec(),
                    kMinZenzDeferredPresentationTimeoutMsec,
                    kMaxZenzDeferredPresentationTimeoutMsec);
}

uint32_t GetZenzLiveCorrectionMinKeyLength(const config::Config& config) {
  if (!config.has_zenz_live_correction_min_key_length()) {
    return kDefaultZenzLiveCorrectionMinKeyLength;
  }
  return std::max<uint32_t>(2, config.zenz_live_correction_min_key_length());
}

uint32_t GetZenzLiveCorrectionLeftContextLength(
    const config::Config& config) {
  return config.zenz_live_correction_left_context_length();
}

uint32_t GetZenzLiveCorrectionRightContextLength(
    const config::Config& config) {
  if (!config.use_zenz_live_correction_right_context()) {
    return 0;
  }

  const uint32_t length =
      config.zenz_live_correction_right_context_length();
  return std::min<uint32_t>(length,
                            kMaxZenzLiveCorrectionRightContextLength);
}

// Incognito prevents reading as well as writing persistent Zenz observations.
// Keep this independent of the learning preferences.
bool IsZenzPersistentPersonalizationContextAllowed(const ImeContext& context) {
  return !context.GetConfig().incognito_mode() &&
         !context.GetRequest().is_incognito_mode();
}

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
bool HasFeedbackScope(const config::Config& cfg) {
  return cfg.use_linux_session_feedback() != cfg.use_linux_profile_feedback();
}
#endif

bool RankingAndFeedbackAllowed(const config::Config& config) {
  return !config.incognito_mode() && !config.presentation_mode() &&
         config.history_learning_level() == config::Config::DEFAULT_HISTORY;
}

bool MitsumeSettingsMatch(const config::Config& saved,
                          const config::Config& local) {
  return saved.use_mitsume_unified_ranking() && !saved.use_auto_conversion() &&
         !local.use_auto_conversion() &&
         (!local.has_mitsume_model() ||
          local.mitsume_model() == saved.mitsume_model()) &&
         (!local.has_use_mitsume_unified_ranking() ||
          local.use_mitsume_unified_ranking()) &&
         (!local.has_use_live_conversion() ||
          local.use_live_conversion() == saved.use_live_conversion());
}

bool CanReuseZenzFeedbackAutomatically(const ImeContext& context) {
  return context.GetConfig().use_zenz_feedback_reuse() &&
         IsZenzPersistentPersonalizationContextAllowed(context);
}

ZenzFeedbackReusePolicy GetZenzFeedbackReusePolicy(
    const config::Config& config) {
  ZenzFeedbackReusePolicy policy;
  policy.minimum_key_length_enabled =
      config.use_zenz_feedback_min_key_length();
  policy.minimum_key_length =
      std::clamp<uint32_t>(config.zenz_feedback_min_key_length(), 1, 20);
  policy.auto_block_policy.enabled =
      config.use_zenz_auto_block_rejected_correction();
  policy.auto_block_policy.minimum_reject_count =
      static_cast<int>(config.zenz_auto_block_reject_threshold());
  policy.auto_block_policy.minimum_reject_percentage = static_cast<int>(
      config.zenz_auto_block_minimum_reject_percentage());
  return policy;
}

// Feedback uses the same sanitized, coarse context as live acceptance. Keep
// the selected text local to this operation and never use it as a store key.
ZenzContextAssemblySide FeedbackLeftContext(
    const ImeContext& context, const ZenzContextAssembler& assembler) {
  ZenzContextAssemblyInput source;
  source.preceding_text =
      GetZenzClientContextView(context.client_context()).preceding_text;
  source.left_max_chars =
      GetZenzLiveCorrectionLeftContextLength(context.GetConfig());
  auto left = assembler.Assemble(source).left;
  if (left.context_class.empty()) left.context_class = "empty";
  return left;
}

bool StartsWithString(absl::string_view text, absl::string_view prefix) {
  return text.size() >= prefix.size() &&
         text.substr(0, prefix.size()) == prefix;
}

struct ZenzTextPrivacyDecision {
  bool allow = false;
  const char* reason = "unspecified";
};

bool IsJapaneseScriptSignal(char32_t c) {
  // Hiragana
  if (0x3040 <= c && c <= 0x309F) {
    return true;
  }

  // Katakana
  if (0x30A0 <= c && c <= 0x30FF) {
    return true;
  }

  // Halfwidth Katakana
  if (0xFF66 <= c && c <= 0xFF9F) {
    return true;
  }

  // CJK Unified Ideographs
  if (0x4E00 <= c && c <= 0x9FFF) {
    return true;
  }

  // CJK Unified Ideographs Extension A
  if (0x3400 <= c && c <= 0x4DBF) {
    return true;
  }

  // CJK Compatibility Ideographs
  if (0xF900 <= c && c <= 0xFAFF) {
    return true;
  }

  // CJK extensions outside BMP.
  if ((0x20000 <= c && c <= 0x2A6DF) ||
      (0x2A700 <= c && c <= 0x2B73F) ||
      (0x2B740 <= c && c <= 0x2B81F) ||
      (0x2B820 <= c && c <= 0x2CEAF) ||
      (0x30000 <= c && c <= 0x3134F)) {
    return true;
  }

  return false;
}

bool ContainsJapaneseScriptSignal(
    absl::string_view text) {
  for (ConstChar32Iterator iter(text);
       !iter.Done();
       iter.Next()) {
    if (IsJapaneseScriptSignal(
            iter.Get())) {
      return true;
    }
  }

  return false;
}
ZenzTextPrivacyDecision EvaluateZenzLiveKeyPrivacy(
    absl::string_view key,
    size_t max_chars = NagamochiHistory::kMaxCorrectionReadingChars) {
  if (key.empty()) {
    return {false, "empty_key"};
  }

  if (!Util::IsValidUtf8(key)) {
    return {false, "invalid_utf8"};
  }

  for (const unsigned char c : key) {
    if (c < 0x20 ||
        c == 0x7f) {
      return {false, "control_char"};
    }
  }

  if (Util::CharsLen(key) > max_chars) {
    return {false, "key_too_long"};
  }

  // Preserve the existing live-key requirement exactly.
  if (!ContainsJapaneseScriptSignal(
          key)) {
    return {false, "no_japanese_signal"};
  }

  const ZenzTextPrivacyAnalysis privacy =
      ZenzTextPrivacyAnalyzer().Analyze(
          key,
          ZenzTextPrivacyPolicy::kLiveText);

  if (privacy.sensitive()) {
    return {
        false,
        privacy.reason(),
    };
  }

  return {true, "allow"};
}
ZenzTextPrivacyDecision EvaluateZenzLiveValuePrivacy(
    absl::string_view value,
    size_t max_chars = NagamochiHistory::kMaxCorrectionSurfaceChars) {
  if (value.empty()) {
    return {false, "empty_value"};
  }

  if (!Util::IsValidUtf8(value)) {
    return {false, "invalid_utf8"};
  }

  for (const unsigned char c : value) {
    if (c < 0x20 ||
        c == 0x7f) {
      return {false, "control_char"};
    }
  }

  if (Util::CharsLen(value) > max_chars) {
    return {false, "value_too_long"};
  }

  // Value intentionally does not require a Japanese-script signal.
  // Example: key=ぎっとはぶ, value=GitHub remains valid.
  const ZenzTextPrivacyAnalysis privacy =
      ZenzTextPrivacyAnalyzer().Analyze(
          value,
          ZenzTextPrivacyPolicy::kLiveText);

  if (privacy.sensitive()) {
    return {
        false,
        privacy.reason(),
    };
  }

  return {true, "allow"};
}
void AddPreeditSegment(absl::string_view key,
                       absl::string_view value,
                       commands::Preedit::Segment::Annotation annotation,
                       commands::Preedit* preedit) {
  commands::Preedit::Segment* segment = preedit->add_segment();
  segment->set_annotation(annotation);
  segment->set_key(std::string(key));
  segment->set_value(std::string(value));
  segment->set_value_length(Util::CharsLen(value));
}

void AddPreeditSegmentWithPendingRomanTail(
    absl::string_view key, absl::string_view value,
    size_t pending_roman_length, commands::Preedit* preedit) {
  const size_t value_length = Util::CharsLen(value);
  if (pending_roman_length == 0 || pending_roman_length > value_length) {
    AddPreeditSegment(key, value, commands::Preedit::Segment::UNDERLINE,
                      preedit);
    return;
  }

  const size_t stable_length = value_length - pending_roman_length;
  if (stable_length == 0) {
    AddPreeditSegment(key, value, commands::Preedit::Segment::UNDERLINE,
                      preedit);
    preedit->mutable_segment(preedit->segment_size() - 1)
        ->set_is_pending_roman(true);
    return;
  }

  const absl::string_view stable_value =
      Util::Utf8SubString(value, 0, stable_length);
  const absl::string_view pending_value =
      Util::Utf8SubString(value, stable_length, pending_roman_length);

  // This split is presentation-only, so it must never synthesize segment keys
  // from values. If the supplied key cannot preserve a non-empty stable prefix
  // plus the pending suffix exactly, keep the original segment unsplit.
  const size_t key_length = Util::CharsLen(key);
  if (key_length <= pending_roman_length) {
    AddPreeditSegment(key, value, commands::Preedit::Segment::UNDERLINE,
                      preedit);
    return;
  }

  const size_t stable_key_length = key_length - pending_roman_length;
  const absl::string_view stable_key =
      Util::Utf8SubString(key, 0, stable_key_length);
  const absl::string_view pending_key =
      Util::Utf8SubString(key, stable_key_length, pending_roman_length);

  AddPreeditSegment(stable_key, stable_value,
                    commands::Preedit::Segment::UNDERLINE, preedit);
  AddPreeditSegment(pending_key, pending_value,
                    commands::Preedit::Segment::UNDERLINE, preedit);
  preedit->mutable_segment(preedit->segment_size() - 1)
      ->set_is_pending_roman(true);
}

void MarkPendingRomanTailOnPreedit(const composer::Composer& composer,
                                   commands::Preedit* preedit) {
  if (preedit == nullptr || preedit->segment_size() == 0) {
    return;
  }

  const size_t pending_length = composer.GetPendingRomanDisplayLength();
  if (pending_length == 0) {
    return;
  }

  const std::string display = composer.GetStringForPreedit();
  const size_t display_length = Util::CharsLen(display);
  if (pending_length > display_length) {
    return;
  }

  const absl::string_view expected_display_suffix =
      Util::Utf8SubString(display, display_length - pending_length,
                          pending_length);

  const std::string query = composer.GetQueryForConversion();
  const size_t query_length = Util::CharsLen(query);
  if (pending_length > query_length) {
    return;
  }

  const absl::string_view expected_key_suffix =
      Util::Utf8SubString(query, query_length - pending_length,
                          pending_length);

  commands::Preedit::Segment* last =
      preedit->mutable_segment(preedit->segment_size() - 1);
  const size_t value_length = Util::CharsLen(last->value());
  const size_t key_length = Util::CharsLen(last->key());

  if (pending_length > value_length) {
    return;
  }

  const absl::string_view actual_value_suffix =
      Util::Utf8SubString(last->value(), value_length - pending_length,
                          pending_length);

  // A conversion candidate may preserve the unresolved roman either in the
  // visible preedit style (for example, full-width "ｔ") or in the conversion
  // query style (for example, ASCII "t").  Do not mark an unrelated converted
  // tail.
  if (actual_value_suffix != expected_display_suffix &&
      actual_value_suffix != expected_key_suffix) {
    return;
  }

  if (value_length == pending_length) {
    last->set_is_pending_roman(true);
    return;
  }

  // Splitting a conversion output segment is presentation-only.  Preserve the
  // concatenated key/value, cursor, highlighted position, annotation, and every
  // other segment field.  If the source key cannot be split at the same trailing
  // character count, leave the converter-owned presentation untouched.
  if (pending_length > key_length) {
    return;
  }

  const size_t stable_value_length = value_length - pending_length;
  const size_t stable_key_length = key_length - pending_length;

  const std::string stable_value(
      Util::Utf8SubString(last->value(), 0, stable_value_length));
  const std::string pending_value(actual_value_suffix);
  const std::string stable_key(
      Util::Utf8SubString(last->key(), 0, stable_key_length));
  const std::string pending_key(
      Util::Utf8SubString(last->key(), stable_key_length, pending_length));

  commands::Preedit::Segment pending_segment = *last;

  last->set_key(stable_key);
  last->set_value(stable_value);
  last->set_value_length(stable_value_length);
  last->set_is_pending_roman(false);

  pending_segment.set_key(pending_key);
  pending_segment.set_value(pending_value);
  pending_segment.set_value_length(pending_length);
  pending_segment.set_is_pending_roman(true);
  *preedit->add_segment() = std::move(pending_segment);
}
void RestorePreeditSegmentKeysForSymbolStyle(
    absl::string_view symbol_style_source,
    commands::Preedit* preedit) {
  if (symbol_style_source.empty() || preedit == nullptr ||
      preedit->segment_size() == 0) {
    return;
  }

  // Restore only display keys.  The converter-owned internal key, candidate
  // value, and feedback key remain unchanged.  Multi-segment preedit is handled
  // by restoring the concatenated display key and then distributing it back by
  // the original segment key character lengths.  This is safe for wave-dash
  // restoration because ASCII '~', FULLWIDTH TILDE '～', and WAVE DASH '〜' are
  // all single Unicode scalar values.
  std::string full_key;
  std::string full_value;
  std::vector<size_t> segment_key_char_lengths;
  segment_key_char_lengths.reserve(preedit->segment_size());

  for (int i = 0; i < preedit->segment_size(); ++i) {
    const commands::Preedit::Segment& segment = preedit->segment(i);
    const absl::string_view segment_key =
        segment.has_key() && !segment.key().empty()
            ? absl::string_view(segment.key())
            : absl::string_view(segment.value());

    full_key.append(segment_key.data(), segment_key.size());
    full_value.append(segment.value());
    segment_key_char_lengths.push_back(Util::CharsLen(segment_key));
  }

  const std::string restored_key =
      ZenzOutputValidator::RestoreUserVisibleSymbolStyle(
          symbol_style_source, full_value, full_key);

  if (restored_key == full_key ||
      Util::CharsLen(restored_key) != Util::CharsLen(full_key)) {
    return;
  }

  size_t offset = 0;
  for (int i = 0; i < preedit->segment_size(); ++i) {
    const size_t segment_chars = segment_key_char_lengths[i];
    preedit->mutable_segment(i)->set_key(
        std::string(Util::Utf8SubString(restored_key,
                                        offset,
                                        segment_chars)));
    offset += segment_chars;
  }
}

// Windows can report a translated symbol (or kana) with Caps and the
// physical Shift keys still attached. Keep that information for shortcuts.
// Only an unbound text key may use this fallback, never a modifier chord.
bool IsWindowsCapsShiftText(const commands::KeyEvent& key) {
#ifdef _WIN32
  using Key = commands::KeyEvent;
  const uint32_t code = key.key_code();
  if (!key.activated() || !key.has_mode() || key.mode() == commands::DIRECT ||
      key.has_special_key() || key.has_modifiers() ||
      key.input_style() != Key::FOLLOW_MODE ||
      !key.probable_key_event().empty() || code < '!' || code > '~' ||
      ('A' <= code && code <= 'Z') || ('a' <= code && code <= 'z')) {
    return false;
  }
  constexpr uint32_t kSides = Key::LEFT_SHIFT | Key::RIGHT_SHIFT;
  return (KeyEventUtil::GetModifiers(key) & ~kSides) ==
         (Key::CAPS | Key::SHIFT);
#else
  return false;
#endif
}

bool TryUnboundCapsShiftText(const ImeContext& context,
                             commands::Command* command,
                             keymap::CommandSequence* sequence) {
  if (!IsWindowsCapsShiftText(command->input().key())) {
    return false;
  }
  auto* key = command->mutable_input()->mutable_key();
  // The normal kana punctuation/symbol transform skips modified keys.
  // Retry it only after all explicit bindings have had their chance.
  key->clear_modifier_keys();
  if (key->has_key_string()) {
    commands::KeyEvent kana;
    kana.set_key_string(key->key_string());
    if (context.key_event_transformer().TransformKeyEvent(&kana)) {
      key->set_key_code(kana.key_code());
      key->set_key_string(kana.key_string());
    }
  }
  key->add_modifier_keys(commands::KeyEvent::CAPS);
  *sequence = {"InsertCharacter"};
  return true;
}

bool IsPlainBackspaceKey(const commands::KeyEvent& key) {
  return key.has_special_key() &&
         key.special_key() == commands::KeyEvent::BACKSPACE &&
         key.modifier_keys_size() == 0;
}

bool StartsShiftAsciiInput(
    const config::Config& config,
    const composer::Composer& composer,
    const commands::KeyEvent& key_event) {
  if (config.shift_key_mode_switch() !=
      config::Config::ASCII_INPUT_MODE) {
    return false;
  }

  if (key_event.input_style() != commands::KeyEvent::FOLLOW_MODE) {
    return false;
  }

  if (key_event.has_special_key()) {
    return false;
  }

  if (composer.GetInputFieldType() == commands::Context::PASSWORD) {
    return false;
  }

  const transliteration::TransliterationType input_mode =
      composer.GetInputMode();
  if (input_mode == transliteration::HALF_ASCII ||
      input_mode == transliteration::FULL_ASCII) {
    return false;
  }

  const size_t length = composer.GetLength();
  if (length == 0 || length != composer.GetCursor()) {
    return false;
  }

  std::string input;
  if (!key_event.key_string().empty()) {
    if (key_event.key_string().size() != 1) {
      return false;
    }
    input = key_event.key_string();
  } else if (key_event.has_key_code()) {
    if (key_event.key_code() > 0x7f) {
      return false;
    }
    input.push_back(static_cast<char>(key_event.key_code()));
  } else {
    return false;
  }

  const uint32_t modifiers = KeyEventUtil::GetModifiers(key_event);
  if (KeyEventUtil::HasCtrl(modifiers) ||
      KeyEventUtil::HasAlt(modifiers)) {
    return false;
  }

  const bool caps_locked = KeyEventUtil::HasCaps(modifiers);
  const char key = input[0];

  return (!caps_locked && ('A' <= key && key <= 'Z')) ||
         (caps_locked && ('a' <= key && key <= 'z'));
}

void ExtractPreeditKeyAndValue(const commands::Preedit& preedit,
                               std::string* key,
                               std::string* value) {
  key->clear();
  value->clear();

  for (int i = 0; i < preedit.segment_size(); ++i) {
    const commands::Preedit::Segment& segment = preedit.segment(i);
    value->append(segment.value());
    if (segment.has_key() && !segment.key().empty()) {
      key->append(segment.key());
    } else {
      key->append(segment.value());
    }
  }
}

// Set input mode if the current input mode is not the given mode.
void SwitchInputMode(const transliteration::TransliterationType mode,
                     composer::Composer* composer) {
  if (composer->GetInputMode() != mode) {
    composer->SetInputMode(mode);
  }
  composer->SetNewInput();
}

// Set input mode to the |composer| if the input mode of |composer| is not
// the given |mode|.
void ApplyCompositionMode(const commands::CompositionMode mode,
                          composer::Composer* composer) {
  switch (mode) {
    case commands::HIRAGANA:
      SwitchInputMode(transliteration::HIRAGANA, composer);
      break;
    case commands::FULL_KATAKANA:
      SwitchInputMode(transliteration::FULL_KATAKANA, composer);
      break;
    case commands::HALF_KATAKANA:
      SwitchInputMode(transliteration::HALF_KATAKANA, composer);
      break;
    case commands::FULL_ASCII:
      SwitchInputMode(transliteration::FULL_ASCII, composer);
      break;
    case commands::HALF_ASCII:
      SwitchInputMode(transliteration::HALF_ASCII, composer);
      break;
    default:
      LOG(DFATAL) << "ime on with invalid mode";
  }
}

// Return true if the specified key event consists of any modifier key only.
bool IsPureModifierKeyEvent(const commands::KeyEvent& key) {
  if (key.has_key_code()) {
    return false;
  }
  if (key.has_special_key()) {
    return false;
  }
  if (key.modifier_keys_size() == 0) {
    return false;
  }
  return true;
}

bool IsPureSpaceKey(const commands::KeyEvent& key) {
  if (key.has_key_code()) {
    return false;
  }
  if (key.modifier_keys_size() > 0) {
    return false;
  }
  if (!key.has_special_key()) {
    return false;
  }
  if (key.special_key() != commands::KeyEvent::SPACE) {
    return false;
  }
  return true;
}

// Set session state to the given state and also update related status.
void SetSessionState(const ImeContext::State state, ImeContext* context) {
  const ImeContext::State prev_state = context->state();
  context->set_state(state);
  switch (state) {
    case ImeContext::DIRECT:
    case ImeContext::PRECOMPOSITION:
      context->mutable_composer()->Reset();
      break;
    case ImeContext::CONVERSION:
      context->mutable_composer()->ResetInputMode();
      break;
    case ImeContext::COMPOSITION:
      if (prev_state == ImeContext::PRECOMPOSITION) {
        // Notify the start of composition to the converter so that internal
        // state can be refreshed by the client context (especially by
        // preceding text).
        context->mutable_converter()->OnStartComposition(
            context->client_context());
      }
      break;
    default:
      // Do nothing.
      break;
  }
}

void SetStateToPredompositionAndCancel(ImeContext* context) {
  SetSessionState(ImeContext::PRECOMPOSITION, context);
  // mutable_converter's internal state should be updated by calling Cancel().
  // Internal state contains:
  // - candidate list
  // - result text to commit
  if (!context->mutable_converter()->CheckState(
          EngineConverterInterface::COMPOSITION)) {
    context->mutable_converter()->Cancel();
  }
}

commands::CompositionMode ToCompositionMode(
    mozc::transliteration::TransliterationType type) {
  commands::CompositionMode mode = commands::HIRAGANA;
  switch (type) {
    case transliteration::HIRAGANA:
      mode = commands::HIRAGANA;
      break;
    case transliteration::FULL_KATAKANA:
      mode = commands::FULL_KATAKANA;
      break;
    case transliteration::HALF_KATAKANA:
      mode = commands::HALF_KATAKANA;
      break;
    case transliteration::FULL_ASCII:
      mode = commands::FULL_ASCII;
      break;
    case transliteration::HALF_ASCII:
      mode = commands::HALF_ASCII;
      break;
    default:
      LOG(ERROR) << "Unknown input mode: " << type;
      // use HIRAGANA as a default.
  }
  return mode;
}

ImeContext::State GetEffectiveStateForTestSendKey(const commands::KeyEvent& key,
                                                  ImeContext::State state) {
  if (!key.has_activated()) {
    return state;
  }
  if (state == ImeContext::DIRECT && key.activated()) {
    // Indirect IME On found.
    return ImeContext::PRECOMPOSITION;
  }
  if (state != ImeContext::DIRECT && !key.activated()) {
    // Indirect IME Off found.
    return ImeContext::DIRECT;
  }
  return state;
}

void MergeCommandResult(const commands::Result& step_result,
                        commands::Result* accumulated_result) {
  if (!accumulated_result->has_key() && !accumulated_result->has_value()) {
    *accumulated_result = step_result;
    return;
  }

  // A merged output no longer describes a single verified conversion.
  accumulated_result->clear_selected_alternative();
  if (step_result.has_key()) {
    accumulated_result->set_key(
        absl::StrCat(accumulated_result->key(), step_result.key()));
  }
  if (step_result.has_value()) {
    accumulated_result->set_value(
        absl::StrCat(accumulated_result->value(), step_result.value()));
  }
}

void AccumulateCommandOutput(const commands::Output& step_output,
                             bool* consumed,
                             bool* has_accumulated_result,
                             commands::Result* accumulated_result,
                             commands::Output* final_output) {
  *consumed = *consumed || step_output.consumed();
  *final_output = step_output;

  if (step_output.has_result()) {
    MergeCommandResult(step_output.result(), accumulated_result);
    *has_accumulated_result = true;
  }

  final_output->set_consumed(*consumed);
  if (*has_accumulated_result) {
    *final_output->mutable_result() = *accumulated_result;
  }
}

// TipSurroundingText::Get asks TSF for the last 20 UTF-16 units before
// the caret. As the preedit grows it can push part of the frozen prefix
// out of that window. Never treat a short or unanchored suffix as proof.
bool MatchesPreeditContext(absl::string_view frozen, absl::string_view current,
                           absl::string_view display) {
  if (display.empty()) return false;
  absl::string_view visible = current;
  if (!absl::ConsumeSuffix(&visible, display)) return false;
  if (visible == frozen) return true;
  constexpr size_t kTsfWindow = 20;
  if (visible.empty() || !frozen.ends_with(visible) ||
      current.size() > 3 * kTsfWindow || frozen.size() > 3 * kTsfWindow) {
    return false;
  }
  const auto utf16_length = [](absl::string_view text) {
    size_t units = 0;
    for (char32_t c : Util::Utf8ToUtf32(text)) {
      units += c > 0xffff ? 2 : 1;
    }
    return units;
  };
  return utf16_length(current) == kTsfWindow &&
         utf16_length(frozen) <= kTsfWindow;
}

bool IsLocalLexiconKey(const commands::Context& original,
                       const commands::Input& input) {
  const auto& now = input.context();
  return input.type() == commands::Input::SEND_KEY && input.has_key() &&
         !input.config().incognito_mode() && !input.config().presentation_mode() &&
         original.local_lexicon_normal_input() && now.local_lexicon_normal_input() &&
         !original.is_private_input() && !now.is_private_input() &&
         original.has_revision() == now.has_revision() &&
         original.revision() == now.revision() &&
         original.input_field_type() == commands::Context::NORMAL &&
         now.input_field_type() == commands::Context::NORMAL;
}

bool AutomaticZenzEnabled(const config::Config& config) {
  return config.use_live_conversion() && config.use_zenz_live_correction();
}

bool IsDeferredInput(commands::SessionCommand::CommandType type) {
  return type == commands::SessionCommand::APPLY_LIVE_CONVERSION ||
         type == commands::SessionCommand::APPLY_ZENZ_LIVE_CORRECTION ||
         type == commands::SessionCommand::RESUME_COMMAND_SEQUENCE;
}

#if defined(__linux__) && !defined(__ANDROID__)
// IBus and Fcitx5 bind keys and deferred commands to a focus revision.
// A matching reading and generation identify a task, not the input field.
// Legacy clients may omit revisions throughout. Renderer actions without
// a revision are not new input and do not invalidate the existing field.
bool LostInferenceFocus(const commands::Context& start,
                        std::optional<int32_t> focus,
                        const commands::Input& event) {
  if (start.has_revision()) focus = start.revision();
  if (!focus) return false;
  if (event.context().has_revision()) {
    return event.context().revision() != *focus;
  }
  return event.type() == commands::Input::SEND_KEY ||
         (event.type() == commands::Input::SEND_COMMAND &&
          IsDeferredInput(event.command().type()));
}
#endif

// TSF and IMK only send the focus revision and a privacy veto on timers.
// A timer can narrow an existing key grant, never create one.
bool SameLocalFocus(const commands::Context& client, const commands::Input& event) {
  const auto& now = event.context();
  return client.has_revision() && now.has_revision() &&
         client.revision() == now.revision() &&
         !event.config().incognito_mode() && !event.config().presentation_mode() &&
         !client.is_private_input() && !now.is_private_input() &&
         client.input_field_type() == commands::Context::NORMAL &&
         now.input_field_type() == commands::Context::NORMAL;
}
}  // namespace

Session::Session(const EngineInterface& engine,
                 std::shared_ptr<mitsume::Worker> worker)
    : context_(CreateContext(engine)), mitsume_worker_(std::move(worker)) {}

Session::~Session() { DiscardMitsume(); }

std::unique_ptr<ImeContext> Session::CreateContext(
    const EngineInterface& engine) const {
  auto context = std::make_unique<ImeContext>(engine.CreateEngineConverter());
  context->set_create_time(Clock::GetAbslTime());

#ifdef _WIN32
  // On Windows session is started with direct mode.
  // FIXME(toshiyuki): Ditto for Mac after verifying on Mac.
  context->set_state(ImeContext::DIRECT);
#else   // _WIN32
  context->set_state(ImeContext::PRECOMPOSITION);
#endif  // _WIN32

  // TODO(team): Remove #if based behavior change for cascading window.
  // Tests for session layer (session_handler_scenario_test, etc) can be
  // unstable.
#if (defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE) || defined(__linux__) || \
    defined(__wasm__)
  context->mutable_converter()->set_use_cascading_window(false);
#endif  // TARGET_OS_IPHONE || __linux__ || __wasm__

  return context;
}

void Session::PushUndoContext() {
  PushUndoSnapshot(std::make_unique<ImeContext>(*context_));
}

void Session::PushUndoSnapshot(std::unique_ptr<ImeContext> snapshot) {
  UndoEntry entry;
  entry.candidate_writes_blocked = candidate_writes_blocked_;
  entry.ai_restrictions = ai_restrictions_;
  entry.context = std::move(snapshot);

  // A pending live-conversion preedit is partly owned by Session rather than
  // ImeContext: the converted stable prefix and the raw suffix are composed at
  // output time. Preserve that display state so Undo can restore exactly what
  // the user saw before submitting it. Generation numbers are intentionally not
  // stored; PopUndoContext() issues a fresh generation to keep old callbacks
  // stale.
  // Active live conversion needs its editing provenance too. Ordinary
  // conversion would commit the old candidate before inserting the next key.
  if ((live_conversion_pending_ &&
       entry.context->state() == ImeContext::COMPOSITION) ||
      (IsLiveCompositionConversion() &&
       entry.context->state() == ImeContext::CONVERSION &&
       !HasDeferredZenzLivePresentation() &&
       (!HasVisibleZenzLiveCorrection() || entry.context->composer().HasShiftAscii()))) {
    LiveConversionUndoState state;
    if (HasVisibleZenzLiveCorrection()) {
      state.corrected_value = zenz_live_value_;
      state.corrected_context_class = zenz_live_context_class_;
      state.corrected_left_context = zenz_live_left_context_;
    }
    state.previous_prefix = previous_live_prefix_;
    state.pending_key = pending_live_conversion_key_;
    state.pending_input = pending_live_conversion_input_;
    state.pending_presentation = pending_live_conversion_presentation_;
    state.hold_pending_suggestion =
        pending_live_conversion_holds_passive_suggestion_;
    state.pending_suggestion_candidate_window =
        pending_live_conversion_suggestion_candidate_window_;
    if (pending_live_conversion_suggestion_context_ != nullptr) {
      state.pending_suggestion_context =
          std::make_unique<ImeContext>(
              *pending_live_conversion_suggestion_context_);
    }
    state.live_suggestion_candidate_window =
        live_conversion_suggestion_candidate_window_;
    if (live_conversion_suggestion_context_ != nullptr) {
      state.live_suggestion_context =
          std::make_unique<ImeContext>(*live_conversion_suggestion_context_);
    }
    state.live_key = live_conversion_key_;
    state.live_preedit = live_conversion_preedit_;
    state.live_value = live_conversion_value_;
    state.live_preedit_output = live_conversion_preedit_output_;
    entry.live_conversion = std::move(state);
  }

  pushed_undo_this_event_ = true;
  undo_contexts_.push_back(std::move(entry));

  // If the stack size exceeds the limitation, purge the oldest entries.
  while (undo_contexts_.size() > kMultipleUndoMaxSize) {
    undo_contexts_.pop_front();
  }
  DCHECK_LE(undo_contexts_.size(), kMultipleUndoMaxSize);
}

void Session::PushDirectCommitUndoContext() {
  PushUndoContext();
  DCHECK(!undo_contexts_.empty());
  undo_contexts_.back().revert_converter_on_undo = false;
}

void Session::PopUndoContext() {
  if (!HasUndoContext()) {
    return;
  }

  UndoEntry entry = std::move(undo_contexts_.back());
  undo_contexts_.pop_back();
  // Restoring a candidate cannot lift the restrictions of either the
  // original input or the event requesting the undo.
  candidate_writes_blocked_ |= entry.candidate_writes_blocked;
  ai_restrictions_.Restore(entry.ai_restrictions);
  context_ = std::move(entry.context);

  // Invalidate every callback issued before Undo. If the restored entry was
  // pending, it receives a new generation and a new callback from Undo().
  ClearLiveConversionState();

  if (!entry.live_conversion) return;
  auto& state = *entry.live_conversion;
  const auto current_key = context_->composer().GetQueryForConversion();
  if (current_key.empty()) return;
  if (context_->state() == ImeContext::CONVERSION) {
    if (state.live_key != current_key ||
        !LiveConversionEnabled(*context_))
      return;
    live_conversion_active_ = true;
    live_conversion_from_composition_ = true;
  } else {
    if (state.pending_key != current_key) return;
    live_conversion_pending_ = true;
    pending_live_conversion_generation_ = live_conversion_generation_;
    pending_live_conversion_key_ = std::move(state.pending_key);
    pending_live_conversion_input_ = std::move(state.pending_input);
    // Expired IDs must not bring back a stale candidate window.
    if (state.pending_suggestion_context &&
        CurrentSuggestion(*state.pending_suggestion_context)) {
      pending_live_conversion_holds_passive_suggestion_ =
          state.hold_pending_suggestion;
      pending_live_conversion_suggestion_candidate_window_ =
          std::move(state.pending_suggestion_candidate_window);
      pending_live_conversion_suggestion_context_ =
          std::move(state.pending_suggestion_context);
    }
  }
  previous_live_prefix_ = std::move(state.previous_prefix);
  if (state.live_suggestion_context &&
      CurrentSuggestion(*state.live_suggestion_context)) {
    live_conversion_suggestion_candidate_window_ =
        std::move(state.live_suggestion_candidate_window);
    live_conversion_suggestion_context_ =
        std::move(state.live_suggestion_context);
  }
  live_conversion_key_ = std::move(state.live_key);
  live_conversion_preedit_ = std::move(state.live_preedit);
  live_conversion_value_ = std::move(state.live_value);
  live_conversion_preedit_output_ =
      std::move(state.live_preedit_output);
  pending_live_conversion_presentation_ =
      std::move(state.pending_presentation);
  if (live_conversion_active_ && !state.corrected_value.empty()) {
    zenz_live_visible_generation_ = ++zenz_live_generation_;
    zenz_live_key_ = live_conversion_key_;
    zenz_live_display_key_ = live_conversion_preedit_;
    zenz_live_mozc_value_ = live_conversion_value_;
    zenz_live_value_ = std::move(state.corrected_value);
    zenz_live_context_class_ = std::move(state.corrected_context_class);
    zenz_live_left_context_ = std::move(state.corrected_left_context);
    zenz_live_stable_spans_ = BuildStablePresentationSpans(zenz_live_value_);
  }
  if (state.suppress_suggestions) SuppressLiveSuggestions();
}

bool Session::ShouldRevertConverterOnUndo() const {
  return HasUndoContext() &&
         undo_contexts_.back().revert_converter_on_undo;
}

void Session::ClearUndoContext() { undo_contexts_.clear(); }

bool Session::HasUndoContext() const { return !undo_contexts_.empty(); }

bool Session::IsCancelKeyForCompositionOrConversion(
    const commands::KeyEvent& key) const {
  const keymap::KeyMapManager* keymap = &context_->GetKeyMapManager();

  keymap::CompositionState::Commands composition_command;
  if (keymap->GetCommandComposition(key, &composition_command) &&
      composition_command == keymap::CompositionState::CANCEL) {
    return true;
  }

  keymap::ConversionState::Commands conversion_command;
  if (keymap->GetCommandConversion(key, &conversion_command) &&
      conversion_command == keymap::ConversionState::CANCEL) {
    return true;
  }

  return false;
}

void Session::SetTransliterationPresentationScope(
    commands::Command* command) const {
  if (!command->output().has_preedit()) {
    return;
  }
  commands::Output* output = command->mutable_output();
  commands::Preedit* preedit = output->mutable_preedit();
  // Snapshots can be reused by deferred presentation. Always recompute scope
  // from the final state, rather than trusting copied presentation metadata.
  preedit->clear_transliteration_scope();
  preedit->clear_use_composition_caret();
  if (output->live_conversion() && context_->composer().HasShiftAscii()) {
    preedit->set_use_composition_caret(true);
    // Synthetic Zenz output also needs the current mode on IME ON.
    OutputMode(command);
  }
  if (context_->state() != ImeContext::CONVERSION ||
      !context_->converter().CheckState(EngineConverterInterface::CONVERSION) ||
      output->live_conversion_pending() || HasDeferredZenzLivePresentation() ||
      preedit->segment_size() == 0) {
    return;
  }
  if (IsLiveCompositionConversion()) {
    preedit->set_transliteration_scope(
        commands::Preedit::TRANSLITERATION_SCOPE_WHOLE);
  } else if (!output->live_conversion() &&
             !output->zenz_live_correction_applied()) {
    preedit->set_transliteration_scope(
        commands::Preedit::TRANSLITERATION_SCOPE_FOCUSED);
  }
}

void Session::MaybeSetUndoStatus(commands::Command* command) const {
  if (HasUndoContext()) {
    command->mutable_output()->mutable_status()->set_undo_available(true);
  }
}

void Session::EnsureIMEIsOn() {
  if (context_->state() == ImeContext::DIRECT) {
    SetSessionState(ImeContext::PRECOMPOSITION, context_.get());
  }
}

// Private input can reuse feedback but cannot generate new observations.
bool Session::CanPersistZenzLearningFromInput() const {
  return !ai_restrictions_.learning &&
         IsZenzPersistentPersonalizationContextAllowed(*context_) &&
         !context_->client_context().is_private_input() &&
         context_->client_context().input_field_type() !=
             commands::Context::PASSWORD &&
         context_->composer().GetInputFieldType() != commands::Context::PASSWORD;
}

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
void Session::ClearSessionFeedback() {
  if (!feedback_revision_) return;
  feedback_revision_.reset();
  zenz_feedback_store_.EnableSessionMemory(false);
  ForgetPendingFeedbackObservation();
}

void Session::ClearSessionObservations() {
  if (!feedback_revision_ || UsingProfileFeedback()) return;
  zenz_feedback_store_.ClearSessionObservations();
  ForgetPendingFeedbackObservation();
}

void Session::ForgetPendingFeedbackObservation() {
  // A queued comparison must never recreate erased data on the next key.
  // Mozc history is independent and retains its own Undo handles.
  pending_zenz_feedback_.feedback_acceptance_write_succeeded = false;
  if (!pending_zenz_feedback_.mozc_history_learning_requested &&
      !pending_zenz_feedback_.mozc_history_learning_applied) {
    pending_zenz_feedback_ = PendingZenzFeedback();
  }
}

void Session::PrepareSessionFeedback(const commands::Input& input) {
  const auto& config = context_->GetConfig();
  const auto& local = input.config();
  const auto& now = input.context();
  // IBus and Fcitx5 attach the focus revision to keys and callbacks. Only a
  // fresh key can open a scope. A callback, an in-flight composition, or an
  // event-local setting can revoke permission but never acquire it.
  const bool key = input.type() == commands::Input::SEND_KEY;
  const bool starting = key && (context_->state() == ImeContext::PRECOMPOSITION ||
                                context_->state() == ImeContext::DIRECT);
  // A candidate action identifies an existing row, never new input.
  // MatchesCandidateAction separately validates the reading and row.
  const auto& action = input.command();
  const bool candidate_identity =
      (action.type() == commands::SessionCommand::PIN_CANDIDATE ||
       action.type() == commands::SessionCommand::UNPIN_CANDIDATE ||
       action.type() == commands::SessionCommand::SUPPRESS_CANDIDATE) &&
      action.has_id() && !action.pin_reading().empty() && !action.text().empty();
  // Application-provided text (including reconversion) ends the scope.
  // A candidate action can only continue the existing focus revision.
  const bool ordinary_input =
      key ? input.has_key() && now.linux_session_feedback_eligible()
          : input.type() == commands::Input::SEND_COMMAND &&
                input.has_command() && action.composition_events().empty() &&
                (!action.has_text() || candidate_identity);
  const bool veto =
      (local.has_use_linux_session_feedback() &&
       local.use_linux_session_feedback() != config.use_linux_session_feedback()) ||
      (local.has_use_linux_profile_feedback() &&
       local.use_linux_profile_feedback() != config.use_linux_profile_feedback()) ||
      (local.has_use_zenz_feedback_recording() &&
       !local.use_zenz_feedback_recording()) ||
      (local.has_use_zenz_feedback_reuse() &&
       !local.use_zenz_feedback_reuse());
  if (!HasFeedbackScope(config) || !ordinary_input || veto ||
      !RankingAndFeedbackAllowed(config) || !RankingAndFeedbackAllowed(local) ||
      context_->GetRequest().is_incognito_mode() ||
      !now.has_revision() || now.is_private_input() ||
      now.input_field_type() != commands::Context::NORMAL ||
      context_->composer().GetInputFieldType() != commands::Context::NORMAL ||
      !context_->composer().source_text().empty() ||
      !context_->composer().GetHandwritingCompositions().empty() ||
      (!starting && !context_->converter().conversion_preferences().use_history)) {
    ClearSessionFeedback();
    return;
  }
  if (feedback_revision_ != now.revision()) {
    ClearSessionFeedback();
    if (starting) {
      if (config.use_linux_profile_feedback()) {
        if (!feedback_profile_ ||
            !zenz_feedback_store_.AttachProfile(*feedback_profile_)) return;
      } else {
        zenz_feedback_store_.EnableSessionMemory(true);
      }
      feedback_revision_ = now.revision();
    }
  }
}
#endif

bool Session::CanRecordZenzFeedback(absl::string_view context_class) const {
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  if (!zenz_feedback_store_.CanUseSessionMemory(context_class)) return false;
#endif
  return context_->GetConfig().use_zenz_feedback_recording() &&
         CanPersistZenzLearningFromInput();
}

bool Session::CanLearnZenzToMozcHistory() const {
  return context_->GetConfig().use_zenz_mozc_history_learning() &&
         CanPersistZenzLearningFromInput();
}

bool Session::NagamochiContextAllowed(const commands::Input& input) const {
  const auto& config = context_->GetConfig();
  const auto& client = context_->client_context();
  const auto& now = input.context();
  // The explicit "convert without history" action opts out of both inputs.
  // The dictionary's learning level only controls session history.
  return nagamochi::kDesktop && !config.presentation_mode() &&
         !input.config().incognito_mode() && !input.config().presentation_mode() &&
         (!client.has_revision() || !now.has_revision() ||
          client.revision() == now.revision()) &&
         context_->composer().source_text().empty() &&
         context_->composer().GetHandwritingCompositions().empty() &&
         IsZenzPersistentPersonalizationContextAllowed(*context_) &&
         !client.is_private_input() && !now.is_private_input() &&
         client.input_field_type() == commands::Context::NORMAL &&
         now.input_field_type() == commands::Context::NORMAL &&
         context_->composer().GetInputFieldType() == commands::Context::NORMAL &&
         context_->converter().conversion_preferences().use_history;
}

bool Session::MayUseNagamochi(const commands::Input& input) const {
  const auto& config = context_->GetConfig();
  const auto& local = input.config();
  return !ai_restrictions_.history && config.use_nagamochi_history() &&
         config.history_learning_level() == config::Config::DEFAULT_HISTORY &&
         local.history_learning_level() == config::Config::DEFAULT_HISTORY &&
         (!local.has_use_nagamochi_history() || local.use_nagamochi_history()) &&
         NagamochiContextAllowed(input);
}

bool Session::MayUseReferenceText(const commands::Input& input) const {
  const auto& config = context_->GetConfig();
  // Only the saved setting supplies text. An event can veto, never opt in.
  return !ai_restrictions_.reference && config.use_nagamochi_reference_text() &&
         !config.nagamochi_reference_text().empty() &&
         (!input.config().has_use_nagamochi_reference_text() ||
          input.config().use_nagamochi_reference_text()) &&
         NagamochiContextAllowed(input);
}

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
void Session::RevokeIncognitoContext() {
  // A setting and the corresponding frontend notification can arrive in
  // either order. Do not revive a pending prompt if the setting is restored
  // before the callback. A reading-only request remains valid.
  ai_restrictions_.SuppressPersonalization();
  ai_restrictions_.surroundings = true;
  if (pending_zenz_live_.pending &&
      !PendingPersonalizationAllowed(commands::Input::default_instance())) {
    CancelPendingZenzLiveCorrection(/*preserve_presentation=*/true);
  }
}
#endif

bool Session::MayUseZenzSurroundings(const commands::Input& input) const {
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  // PRECOMPOSITION starts a fresh reading and clears the sticky veto.
  // Always check the current policy, even for clients without a field hint.
  if (!IsZenzPersistentPersonalizationContextAllowed(*context_) ||
      input.config().incognito_mode() || input.request().is_incognito_mode()) {
    return false;
  }
#endif
  return !ai_restrictions_.surroundings &&
         MayUseZenzSurroundingText(context_->client_context()) &&
         MayUseZenzSurroundingText(input.context());
}

bool Session::PendingPersonalizationAllowed(const commands::Input& input) const {
  // A delayed or in-flight request may carry surroundings independently of
  // either history or reference text. A restricted event revokes that grant.
  if ((!pending_zenz_live_.left_context.empty() ||
       !pending_zenz_live_.right_context.empty()) &&
      !MayUseZenzSurroundings(input)) {
    return false;
  }
  return (!pending_zenz_live_.uses_nagamochi_history || MayUseNagamochi(input)) &&
         (!pending_zenz_live_.uses_reference_text || MayUseReferenceText(input));
}

void Session::ClearNagamochiHistory() {
  nagamochi_history_.Clear();
  if (zenz_live_corrector_) zenz_live_corrector_->CancelPreparation();
  nagamochi_last_commit_ = 0;
  nagamochi_rejected_key_.clear();
  nagamochi_rejected_value_.clear();
  if (pending_zenz_live_.pending && pending_zenz_live_.uses_nagamochi_history) {
    CancelPendingZenzLiveCorrection(/*preserve_presentation=*/true);
  }
}

void Session::PrepareNagamochi(const commands::Input& input) {
  UpdateMitsumePermissions(input);
  pushed_undo_this_event_ = false;
#if !defined(__linux__) || defined(__ANDROID__)
  if (!nagamochi::kDesktop) return;
#endif
  if (context_->state() == ImeContext::PRECOMPOSITION ||
      context_->state() == ImeContext::DIRECT) {
    ai_restrictions_ = {};
    nagamochi_rejected_key_.clear();
    nagamochi_rejected_value_.clear();
  }
  if (input.context().input_field_type() == commands::Context::PASSWORD ||
      context_->client_context().input_field_type() == commands::Context::PASSWORD ||
      context_->composer().GetInputFieldType() == commands::Context::PASSWORD) {
    ai_restrictions_.inference = true;
  }
#if defined(__linux__) && !defined(__ANDROID__)
  if (LostInferenceFocus(context_->client_context(),
                         ai_restrictions_.detached_focus, input)) {
    ai_restrictions_.inference = true;
  }
  if (ai_restrictions_.inference) {
    ai_restrictions_.SuppressPersonalization();
    ai_restrictions_.surroundings = true;
  }
  // A privacy change applies to the entire reading. A model or mode
  // mismatch invalidates just the speculative ranking already requested.
  if (!RankingAndFeedbackAllowed(context_->GetConfig()) ||
      !RankingAndFeedbackAllowed(input.config()) ||
      context_->GetRequest().is_incognito_mode()) {
    ai_restrictions_.ranking = true;
  }
#endif
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  if (input.request().is_incognito_mode()) RevokeIncognitoContext();
#endif
  // Both wire versions may carry surrounding text, even when the scorer
  // cannot use history. Revoke outstanding work before a context-free timer
  // can resubmit it. Only the history-specific permissions depend on v2.
  if (!MayUseZenzSurroundings(input)) ai_restrictions_.surroundings = true;
  // Mitsume cannot score restricted input, even without surrounding text.
  // A notification between two keys may leave a prepared ticket behind.
  if (ai_restrictions_.surroundings || ai_restrictions_.ranking ||
      ((pending_mitsume_ || prepare_on_space_) &&
       !MitsumeSettingsMatch(context_->GetConfig(), input.config()))) {
    DiscardMitsume();
  }
  // Linux v1 also has session feedback and optional Mozc learning. A private
  // event vetoes both, independently of support for history in the prompt.
  if (ai_restrictions_.inference || input.context().is_private_input() ||
      input.config().incognito_mode() || !CanPersistZenzLearningFromInput()) {
    ai_restrictions_.learning = true;
    // Drop an undecided comparison, including the punctuation-commit path.
    // A previous completed observation still owns its undo window.
    if (pending_zenz_feedback_.action ==
            PendingZenzFeedback::Action::kCompareFinalCommit &&
        !pending_zenz_feedback_.has_final_committed_value) {
      pending_zenz_feedback_ = PendingZenzFeedback();
    }
  }
  if (nagamochi::kDesktop) UpdateNagamochiPermissions(input);
  if (pending_zenz_live_.pending &&
      (ai_restrictions_.inference || !PendingPersonalizationAllowed(input))) {
    CancelPendingZenzLiveCorrection(/*preserve_presentation=*/true);
  }
}

void Session::UpdateNagamochiPermissions(const commands::Input& input) {
  // A callback may omit the original context. A sensitive event suppresses
  // both reading and writing until a fresh composition begins.
  if (!MayUseNagamochi(input)) {
    nagamochi_history_.InvalidateScope();
    if (zenz_live_corrector_) zenz_live_corrector_->CancelPreparation();
    ai_restrictions_.history = true;
    nagamochi_rejected_key_.clear();
    nagamochi_rejected_value_.clear();
  }
  if (!MayUseReferenceText(input)) ai_restrictions_.reference = true;
}

void Session::ObserveNagamochi(commands::Command* command) {
  if (!command->output().has_result()) return;
  auto* result = command->mutable_output()->mutable_result();
  const bool verified = result->has_selected_alternative();
  const bool correction = result->selected_alternative() ||
      (!nagamochi_rejected_key_.empty() && result->key() == nagamochi_rejected_key_ &&
       result->value() != nagamochi_rejected_value_);
  nagamochi_rejected_key_.clear();
  nagamochi_rejected_value_.clear();
  result->clear_selected_alternative();
  nagamochi_last_commit_ = 0;
  if (!verified || !MayUseNagamochi(command->input()) ||
      !command->output().consumed() || result->type() != commands::Result::STRING ||
      result->cursor_offset() != 0 ||
      !EvaluateZenzLiveKeyPrivacy(result->key(), NagamochiHistory::kMaxCommitChars)
           .allow ||
      !EvaluateZenzLiveValuePrivacy(result->value(), NagamochiHistory::kMaxCommitChars)
           .allow) {
    return;
  }
  // Only the final committed span, never the pending display, a rejected
  // result, a prediction with an untyped suffix or the surrounding text.
  nagamochi_last_commit_ = nagamochi_history_.RecordCommit(
      result->value(), result->key(), correction,
      context_->converter().CommittedPersonalName(*result));
  if (pushed_undo_this_event_ && HasUndoContext()) {
    undo_contexts_.back().nagamochi_commit = nagamochi_last_commit_;
  }
}

void Session::RevertNagamochi(bool force) {
  if (force || !context_->GetConfig().preserve_learning_on_commit_undo()) {
    nagamochi_history_.Undo(nagamochi_last_commit_);
    if (zenz_live_corrector_) zenz_live_corrector_->CancelPreparation();
  }
  nagamochi_last_commit_ = 0;
}

bool Session::RestrictComposition(commands::Command* command) {
  auto* out = command->mutable_output();
  out->Clear();
  out->set_consumed(false);
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
  const auto& input = command->input();
  const auto& now = input.context();
  const auto& start = context_->client_context();
  const auto& composer = context_->composer();
  const auto focus = start.has_revision()
                         ? std::optional<int32_t>(start.revision())
                         : ai_restrictions_.detached_focus;
  // A toolkit hint can change while incognito keeps both events private.
  // Reasserting privacy still retires every derived result. A public event
  // can only close a real restriction, never reissue a public reading.
  const bool was_private =
      ai_restrictions_.field_private.value_or(start.is_private_input());
  // This operation cannot transfer a selection, a handwriting result, or
  // a reading across fields. Rejection never returns a snapshot to the caller.
  if (input.type() != commands::Input::SEND_COMMAND || input.has_key() ||
      input.command().has_text() || input.command().has_id() ||
      input.command().composition_events_size() != 0 ||
      !focus || !now.has_revision() || now.revision() != *focus ||
      !now.has_is_private_input() ||
      (!now.is_private_input() && !was_private) ||
      now.has_preceding_text() || now.has_following_text() ||
      now.has_zenz_preceding_text() || now.has_zenz_following_text() ||
      now.input_field_type() != commands::Context::NORMAL ||
      start.input_field_type() != commands::Context::NORMAL ||
      composer.GetInputFieldType() != commands::Context::NORMAL ||
      (context_->state() != ImeContext::COMPOSITION &&
       context_->state() != ImeContext::CONVERSION) ||
      command_sequence_waits_for_reconversion_ || !composer.source_text().empty() ||
      !composer.GetHandwritingCompositions().empty() ||
      composer.GetLength() == 0 || composer.GetRawString().empty()) {
    return true;
  }

  // Retire every derived owner before rendering. Reset() drops history
  // segments as well as candidates. ResetContext() would erase the Composer.
  // Zero reserves the per-session seed for the first actual page.
  if (candidate_page_generation_) ++candidate_page_generation_;
  ++command_sequence_generation_;
  pending_command_sequence_.clear();
  pending_command_sequence_key_.clear();
  ClearLiveConversionState();
  composition_holds_passive_suggestion_ = false;
  ClearPendingRerankedPreeditCommitAfterConvertCancel();
  ClearUndoContext();
  DiscardMitsume();
  ClearNagamochiHistory();
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  ClearSessionFeedback();
#endif
  // Close rollback windows for earlier completed commits. Do not confirm
  // an undecided comparison or run deferred compatibility learning here.
  for (uint64_t id : pending_zenz_feedback_.mozc_history_revert_ids) {
    context_->mutable_converter()->ConfirmExternalConversionLearning(id);
  }
  pending_zenz_feedback_ = PendingZenzFeedback();
  ConfirmPendingDirectCommitLearning("privacy_transition");
  context_->mutable_output()->Clear();
  context_->mutable_converter()->Reset();
  SetSessionState(ImeContext::COMPOSITION, context_.get());

  commands::Context restricted;
  restricted.set_revision(*focus);
  restricted.set_is_private_input(true);
  restricted.set_vertical_writing(start.vertical_writing());
  restricted.set_suppress_suggestion(start.suppress_suggestion());
  if (start.linux_manual_conversion()) restricted.set_linux_manual_conversion(true);
  *context_->mutable_client_context() = std::move(restricted);
  candidate_writes_blocked_ = true;
  ai_restrictions_.SuppressPersonalization();
  ai_restrictions_.surroundings = true;
  ai_restrictions_.field_private = now.is_private_input();
  context_->converter().FillPreedit(composer, out->mutable_preedit());
  out->set_consumed(out->preedit().segment_size() != 0);
#endif
  return true;
}

bool Session::ProtectReadingInput(commands::Input* input) const {
  if (!ai_restrictions_.field_private.has_value() ||
      (context_->state() != ImeContext::COMPOSITION &&
       context_->state() != ImeContext::CONVERSION)) {
    return false;
  }
  // Commits and predictions also use the event context, not just the
  // composition snapshot. Do not retain a newly supplied document prefix
  // in a deferred key or permit learning on a public Enter after PRIVATE.
  auto* now = input->mutable_context();
  const bool restore_public =
      !*ai_restrictions_.field_private && now->has_is_private_input() &&
      !now->is_private_input() && now->has_revision() &&
      now->revision() == context_->client_context().revision() &&
      now->input_field_type() == commands::Context::NORMAL;
  now->set_is_private_input(true);
  now->clear_preceding_text();
  now->clear_following_text();
  now->clear_zenz_preceding_text();
  now->clear_zenz_following_text();
  now->clear_verified_empty_surroundings();
  now->clear_linux_session_feedback_eligible();
  now->clear_local_lexicon_normal_input();
  now->clear_mitsume_preedit_only();
  now->set_mitsume_context_policy(commands::Context::MITSUME_BLOCKED);
  return restore_public;
}

#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
uint64_t Session::NextCandidatePage() {
  // A replayed input in another session must not reproduce the same page.
  // No session ID is exposed. Disable the action on absent/short entropy.
  displayed_suggestion_ids_.clear();
  if (candidate_page_generation_) return ++candidate_page_generation_;
  uint64_t seed;
  if (getrandom(&seed, sizeof(seed), GRND_NONBLOCK) == sizeof(seed)) {
    candidate_page_generation_ = seed;
  }
  return candidate_page_generation_;
}

bool Session::AcceptSuggestionClick(const commands::Input& input) const {
  const auto& action = input.command();
  const auto& now = input.context();
  const auto& start = context_->client_context();
  return action.has_id() && !action.has_text() && !action.has_pin_reading() &&
         !input.has_key() && action.candidate_page_generation() != 0 &&
         action.candidate_page_generation() == candidate_page_generation_ &&
         now.has_revision() && start.has_revision() &&
         now.revision() == start.revision() && now.has_is_private_input() &&
         !now.is_private_input() && CanEditCandidateData() &&
         !input.config().presentation_mode() &&
         !context_->GetConfig().presentation_mode() &&
         now.input_field_type() == commands::Context::NORMAL &&
         (context_->state() == ImeContext::COMPOSITION ||
          live_conversion_pending_ || live_conversion_active_) &&
         std::count(displayed_suggestion_ids_.begin(),
                    displayed_suggestion_ids_.end(), action.id()) == 1;
}
#endif

bool Session::SendCommand(commands::Command* command) {
  UpdateTime();
  if (command->input().command().type() ==
      commands::SessionCommand::RESTRICT_COMPOSITION) {
    return RestrictComposition(command);
  }
  ProtectReadingInput(command->mutable_input());
  UpdatePreferences(command);
  if (!command->input().has_command()) {
    return false;
  }
  ObserveCandidatePrivacy(command->input());
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
  // Check before any pending work, learning or converter ownership changes.
  // Keep legacy clients (no generation field) on their existing protocol.
  const auto& action = command->input().command();
  if (action.type() == commands::SessionCommand::SUBMIT_CANDIDATE &&
      action.has_candidate_page_generation() &&
      !AcceptSuggestionClick(command->input())) {
    command->mutable_output()->Clear();
    command->mutable_output()->set_consumed(false);
    return true;
  }
  if (action.type() != commands::SessionCommand::GET_STATUS) {
    displayed_suggestion_ids_.clear();
  }
#endif
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  PrepareSessionFeedback(command->input());
#endif
  // The three deferred handlers check their generation and reading
  // before allowing an event to affect the current composition.
  if (!IsDeferredInput(command->input().command().type())) {
    PrepareNagamochi(command->input());
  }
  TransformInput(command->mutable_input());

  const commands::SessionCommand& session_command = command->input().command();
  // Only defer the invalidation for a pure return from temporary ASCII.
  // Recheck the query and its authority after executing the actual command.
  const uint32_t previous_generation = pending_live_conversion_generation_;
  const bool returning = pending_mitsume_ && live_conversion_pending_ &&
      !pending_mitsume_->query.literals.empty() &&
      context_->composer().IsShiftAsciiInput() &&
      ((session_command.type() == commands::SessionCommand::TURN_ON_IME &&
        !session_command.has_composition_mode()) ||
       ((session_command.type() == commands::SessionCommand::SWITCH_COMPOSITION_MODE ||
         session_command.type() == commands::SessionCommand::TURN_ON_IME) &&
        session_command.has_composition_mode() &&
        session_command.composition_mode() == commands::HIRAGANA));
  // A Zenz timer can outlive its composition. Neither live timer is a user
  // edit. Its own generation check decides whether it may change the display.
  if (session_command.type() !=
          commands::SessionCommand::APPLY_LIVE_CONVERSION &&
      session_command.type() !=
          commands::SessionCommand::APPLY_ZENZ_LIVE_CORRECTION &&
      session_command.type() != commands::SessionCommand::GET_STATUS &&
      session_command.type() != commands::SessionCommand::NONE && !returning) {
    DiscardMitsume();
  }
  // SEND_COMMAND bypasses SendKey's generation invalidation. Candidate
  // selection/highlighting, cursor movement, and other client-side actions
  // must cancel a pending macro too, even when the reading stays unchanged.
  // Only query commands, timer callbacks, and the expected TSF reconversion
  // acknowledgement are allowed to preserve the suspended continuation.
  switch (session_command.type()) {
    case commands::SessionCommand::NONE:
    case commands::SessionCommand::GET_STATUS:
    case commands::SessionCommand::APPLY_LIVE_CONVERSION:
    case commands::SessionCommand::APPLY_ZENZ_LIVE_CORRECTION:
    case commands::SessionCommand::RESUME_COMMAND_SEQUENCE:
      break;
    case commands::SessionCommand::CONVERT_REVERSE:
      if (command_sequence_waits_for_reconversion_) break;
      [[fallthrough]];
    default:
      ++command_sequence_generation_;
      pending_command_sequence_.clear();
      pending_command_sequence_key_.clear();
      command_sequence_waits_for_reconversion_ = false;
      break;
  }
  HandlePendingDirectCommitLearningForSessionCommand(session_command.type());
  HandlePendingZenzFeedbackForSessionCommand(session_command.type());

  bool result = false;
  if (session_command.type() ==
      commands::SessionCommand::SWITCH_COMPOSITION_MODE) {
    if (!session_command.has_composition_mode()) {
      return false;
    }
    switch (session_command.composition_mode()) {
      case commands::DIRECT:
        // TODO(komatsu): Implement here.
        break;
      case commands::HIRAGANA:
        result = CompositionModeHiragana(command);
        break;
      case commands::FULL_KATAKANA:
        result = CompositionModeFullKatakana(command);
        break;
      case commands::HALF_ASCII:
        result = CompositionModeHalfASCII(command);
        break;
      case commands::FULL_ASCII:
        result = CompositionModeFullASCII(command);
        break;
      case commands::HALF_KATAKANA:
        result = CompositionModeHalfKatakana(command);
        break;
      default:
        LOG(ERROR) << "Unknown mode: " << session_command.composition_mode();
        break;
    }
    if (returning && !KeepMixedMitsume(command->input(), previous_generation))
      DiscardMitsume();
    SetTransliterationPresentationScope(command);
    AttachMacCommandBindings(command);
    MaybeSetUndoStatus(command);
    return result;
  }

  DCHECK_EQ(false, result);
  switch (command->input().command().type()) {
    case commands::SessionCommand::NONE:
      result = DoNothing(command);
      break;
    case commands::SessionCommand::REVERT:
      result = Revert(command);
      break;
    case commands::SessionCommand::SUBMIT:
      result = Commit(command);
      break;
    case commands::SessionCommand::SELECT_CANDIDATE:
      result = SelectCandidate(command);
      break;
    case commands::SessionCommand::SUBMIT_CANDIDATE:
      result = CommitCandidate(command);
      break;
    case commands::SessionCommand::HIGHLIGHT_CANDIDATE:
      result = HighlightCandidate(command);
      break;
    case commands::SessionCommand::PIN_CANDIDATE:
      result = UpdatePinnedCandidate(command, true);
      break;
    case commands::SessionCommand::UNPIN_CANDIDATE:
      result = UpdatePinnedCandidate(command, false);
      break;
    case commands::SessionCommand::SUPPRESS_CANDIDATE:
      result = DeleteSelectedCandidate(command);
      break;
    case commands::SessionCommand::RESTORE_SUPPRESSED_READING: {
      // Recovery can select a different row after suppression. Restore only
      // the original reading, never a row or its persistent action.
      std::vector<std::string> keys;
      if (context_->state() == ImeContext::CONVERSION &&
          !session_command.pin_reading().empty() && !live_conversion_active_ &&
          !live_conversion_pending_ &&
          context_->converter().GetConversionSegmentKeys(&keys) &&
          keys.size() == 1 && keys.front() == session_command.pin_reading()) {
        result = ConvertCancel(command);
      } else {
        result = DoNothing(command);
      }
      break;
    }
    case commands::SessionCommand::GET_STATUS:
      result = GetStatus(command);
      break;
    case commands::SessionCommand::CONVERT_REVERSE:
      result = ConvertReverse(command);
      break;
    case commands::SessionCommand::UNDO:
      result = Undo(command);
      break;
    case commands::SessionCommand::RESET_CONTEXT:
      result = ResetContext(command);
      break;
    case commands::SessionCommand::MOVE_CURSOR:
      result = MoveCursorTo(command);
      break;
    case commands::SessionCommand::SWITCH_INPUT_FIELD_TYPE:
      result = SwitchInputFieldType(command);
      break;
    case commands::SessionCommand::UNDO_OR_REWIND:
      result = UndoOrRewind(command);
      break;
    case commands::SessionCommand::COMMIT_RAW_TEXT:
      result = CommitRawText(command);
      break;
    case commands::SessionCommand::CONVERT_PREV_PAGE:
      result = ConvertPrevPage(command);
      break;
    case commands::SessionCommand::CONVERT_NEXT_PAGE:
      result = ConvertNextPage(command);
      break;
    case commands::SessionCommand::TURN_ON_IME:
      result = MakeSureIMEOn(command);
      if (returning && !KeepMixedMitsume(command->input(), previous_generation))
        DiscardMitsume();
      break;
    case commands::SessionCommand::TURN_OFF_IME:
      result = MakeSureIMEOff(command);
      break;
    case commands::SessionCommand::DELETE_CANDIDATE_FROM_HISTORY:
      result = DeleteCandidateFromHistory(command);
      break;
    case commands::SessionCommand::STOP_KEY_TOGGLING:
      result = StopKeyToggling(command);
      break;
    case commands::SessionCommand::UPDATE_COMPOSITION:
      result = UpdateComposition(command);
      break;

    case commands::SessionCommand::APPLY_LIVE_CONVERSION:
      result = ApplyDelayedLiveConversion(command);
      break;

    case commands::SessionCommand::APPLY_ZENZ_LIVE_CORRECTION:
      result = ApplyZenzLiveCorrection(command);
      break;
    case commands::SessionCommand::RESUME_COMMAND_SEQUENCE:
      result = ResumeCommandSequence(command);
      break;

    case commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE:
      // This command is a client-side callback command.  It should normally be
      // handled by the TSF client from Output::Callback.  If it reaches the
      // server through SendCommand unexpectedly, consume it without changing the
      // current composition.
      result = DoNothing(command);
      break;

    case commands::SessionCommand::REQUEST_NWP: {
      ConversionPreferences conversion_preferences =
          context_->converter().conversion_preferences();
      conversion_preferences.request_suggestion =
          command->input().request_suggestion();
      // Resets converter's state (e.g. previous segments).
      // NWP will be generated from surrounding text given by the client.
      context_->mutable_converter()->Reset();
      result = context_->mutable_converter()->Suggest(
          context_->composer(), command->input().context(),
          conversion_preferences);
      if (result) {
        Output(command);
      }
      break;
    }
    default:
      LOG(WARNING) << "Unknown session command";
      result = DoNothing(command);
      break;
  }
  if (context_->state() != ImeContext::CONVERSION) {
    live_conversion_active_ = false;
    live_conversion_from_composition_ = false;
    manual_zenz_commit_on_next_input_ = false;
    ClearZenzLiveCorrectionState();
  }

  SetTransliterationPresentationScope(command);
  AttachMacCommandBindings(command);
  MaybeSetUndoStatus(command);
  if (result) ObserveNagamochi(command);
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
  if (result) PublishSuggestionPage(command);
#endif
  return result;
}

bool Session::TestSendKey(commands::Command* command) {
  const auto& input = command->input();
  if (KeyEventUtil::HasMacCommand(KeyEventUtil::GetModifiers(input.key()))) {
    command->mutable_output()->set_consumed(
        CanHandleMacCommand(input.key(), input.context()));
    return true;
  }
  UpdateTime();
  UpdatePreferences(command);
  TransformInput(command->mutable_input());

  if (context_->state() == ImeContext::NONE) {
    // This must be an error.
    LOG(ERROR) << "Invalid state: NONE";
    return false;
  }

  const commands::KeyEvent& key = command->input().key();

  // TEST_SEND_KEY is a *probe* (notably on Windows TSF).  In particular,
  // EchoBack(), EchoBackAndClearUndoContext(), Revert(), and DoNothing() can
  // reset the converter or modify reversible learning.  Never call them here.
  // Only the matching SEND_KEY is allowed to perform those operations.
  const auto pass_through = [&]() {
    command->mutable_output()->set_consumed(false);
    OutputKey(command);
    return true;
  };
  const auto consume = [&]() {
    command->mutable_output()->set_consumed(true);
    OutputMode(command);
    // Preserve the existing TEST_SEND_KEY presentation contract (preedit and
    // candidate window) without consuming converter output.  PopOutput() is
    // intentionally avoided here: it clears converter result/command state.
    // FillOutput() is const and only populates the response protobuf.
    if (context_->state() == ImeContext::COMPOSITION ||
        context_->state() == ImeContext::CONVERSION) {
      context_->converter().FillOutput(context_->composer(),
                                       command->mutable_output());
      MaybeUpdateCandidateActionFooter(command->mutable_output());
    }
    return true;
  };

  // To support indirect IME on/off by using KeyEvent::activated, use effective
  // state instead of directly using context_->state().
  const ImeContext::State state =
      GetEffectiveStateForTestSendKey(key, context_->state());

  const keymap::KeyMapManager* keymap = &context_->GetKeyMapManager();

  // Direct input
  if (state == ImeContext::DIRECT) {
    keymap::DirectInputState::Commands key_command;
    if (!keymap->GetCommandDirect(key, &key_command) ||
        key_command == keymap::DirectInputState::NONE) {
      return pass_through();
    }
    return consume();
  }

  // Precomposition
  if (state == ImeContext::PRECOMPOSITION) {
    keymap::PrecompositionState::Commands key_command;
    const bool is_suggestion =
        context_->converter().CheckState(EngineConverterInterface::SUGGESTION);
    const bool result =
        is_suggestion ? keymap->GetCommandZeroQuerySuggestion(key, &key_command)
                      : keymap->GetCommandPrecomposition(key, &key_command);
    if (!result) {
      // Match the cross-state Cancel fallback in SendKeyPrecompositionState
      // without modifying the pending learning or undo history.
      if (!IsWindowsCapsShiftText(key) ||
          ((HasUndoContext() || nagamochi_last_commit_ != 0 ||
            pending_direct_commit_learning_.pending ||
            pending_zenz_feedback_.pending) &&
           IsCancelKeyForCompositionOrConversion(key))) {
        return pass_through();
      }
      return consume();
    }
    if (key_command == keymap::PrecompositionState::NONE) {
      return pass_through();
    }
    // If the input_style is DIRECT_INPUT, KeyEvent is not consumed
    // and done echo back.  It works only when key_string is equal to
    // key_code.  We should fix this limitation when the as_is flag is
    // used for rather than numpad characters.
    if (key_command == keymap::PrecompositionState::INSERT_CHARACTER &&
        key.input_style() == commands::KeyEvent::DIRECT_INPUT) {
      return pass_through();
    }

    // TODO(komatsu): This is a hack to work around the problem with
    // the inconsistency between TestSendKey and SendKey.
    switch (key_command) {
      case keymap::PrecompositionState::INSERT_SPACE:
        if (!IsFullWidthInsertSpace(command->input()) && IsPureSpaceKey(key)) {
          return pass_through();
        }
        return consume();
      case keymap::PrecompositionState::RECONVERT_SELECTION_OR_INSERT_SPACE:
        // TestSendKey reserves Space so the TSF client can inspect selection.
        // SendKey then prepares an explicit Space fallback that the client
        // applies only when reconversion is unavailable.
        return consume();
      case keymap::PrecompositionState::INSERT_ALTERNATE_SPACE:
        if (IsFullWidthInsertSpace(command->input()) && IsPureSpaceKey(key)) {
          return pass_through();
        }
        return consume();
      case keymap::PrecompositionState::INSERT_HALF_SPACE:
        if (IsPureSpaceKey(key)) {
          return pass_through();
        }
        return consume();
      case keymap::PrecompositionState::INSERT_FULL_SPACE:
        return consume();
      default:
        // Do nothing.
        break;
    }

    if (key_command == keymap::PrecompositionState::REVERT) {
      return pass_through();
    }
    // CancelLastLearning, like other bound commands, is merely reserved here.
    // Its learning rollback is performed only by SendKey().
    if (key_command == keymap::PrecompositionState::CANCEL_LAST_LEARNING) {
      return consume();
    }

    // If undo context is empty, echoes back the key event so that it can be
    // handled by the application. b/5553298
    if (key_command == keymap::PrecompositionState::UNDO && !HasUndoContext()) {
      return pass_through();
    }

    return consume();
  }

  // Do nothing.
  return consume();
}

// IMK and TSF can discover vertical layout only after marking begins.
// Refresh this bit alone, preserving the original text, privacy and revision.
void Session::UpdateCompositionDirection(const commands::Context& context) {
  if (!context.has_vertical_writing() ||
      context.vertical_writing() == context_->client_context().vertical_writing()) {
    return;
  }
  // Prepared native paths already contain the previous date order.
  DiscardMitsume();
  context_->mutable_client_context()->set_vertical_writing(
      context.vertical_writing());
}

bool Session::SendKey(commands::Command* command) {
  // A binding can disappear while the previous preedit is on screen. Decline
  // before touching live conversion, learning, undo, or deferred sequences.
  const auto& input = command->input();
  if (KeyEventUtil::HasMacCommand(KeyEventUtil::GetModifiers(input.key())) &&
      !CanHandleMacCommand(input.key(), input.context())) {
    command->mutable_output()->set_consumed(false);
    return true;
  }
  restore_public_key_ = ProtectReadingInput(command->mutable_input());
  ObserveCandidatePrivacy(input);
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
  displayed_suggestion_ids_.clear();
#endif
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  PrepareSessionFeedback(input);
#endif
  // The first key needs the new client snapshot in SendKeyPrecompositionState.
  // During conversion, keep the original snapshot to detect a focus change.
  if (context_->state() != ImeContext::PRECOMPOSITION) {
    PrepareNagamochi(input);
  }
  const auto previous_ticket = pending_mitsume_ ? pending_mitsume_->ticket : 0;
  const uint32_t previous_generation = pending_live_conversion_generation_;
  const bool was_temporary = previous_ticket &&
                             context_->composer().IsShiftAsciiInput();
  // With a TSF caret inside the composition, preceding_text can end in
  // the previous *display*, e.g. 車ｓｈ while the composer holds しゃｓｈ.
  // Compare before editing. Only the frozen prefix can enter the query.
  preceding_includes_preedit_ = false;
  const auto& now = command->input().context();
  const auto& cfg = context_->GetConfig();
  const bool live = context_->state() == ImeContext::CONVERSION &&
                    IsLiveCompositionConversion();
  if (context_->state() == ImeContext::COMPOSITION || live) {
    UpdateCompositionDirection(now);
  }
  if (mitsume_model_available_ && cfg.use_mitsume_unified_ranking() &&
      (context_->state() == ImeContext::COMPOSITION || live) &&
      now.has_preceding_text() && !now.is_private_input() &&
      now.input_field_type() == commands::Context::NORMAL &&
      context_->composer().GetCursor() == context_->composer().GetLength()) {
    const auto& before = context_->client_context().preceding_text();
    const auto& current = now.preceding_text();
    if (current != before) {
      if (live) {
        absl::string_view shown = live_conversion_value_;
        if (HasDeferredZenzLivePresentation()) {
          shown = deferred_zenz_live_presentation_->visible_value;
        } else if (HasVisibleZenzLiveCorrection()) {
          shown = zenz_live_value_;
        }
        preceding_includes_preedit_ =
            MatchesPreeditContext(before, current, shown);
      } else if (live_conversion_pending_) {
        commands::Command display;
        if (OutputPendingLiveConversion(&display)) {
          std::string shown;
          for (const auto& segment : display.output().preedit().segment()) {
            shown += segment.value();
          }
          preceding_includes_preedit_ =
              MatchesPreeditContext(before, current, shown);
        }
      } else {
        preceding_includes_preedit_ = MatchesPreeditContext(
            before, current, context_->composer().GetStringForPreedit());
      }
    }
  }
  // A new physical key always invalidates a suspended macro, including a
  // reconversion continuation that has not reached the TSF callback yet.
  ++command_sequence_generation_;
  pending_command_sequence_.clear();
  pending_command_sequence_key_.clear();
  command_sequence_waits_for_reconversion_ = false;
  UpdateTime();
  UpdatePreferences(command);
  TransformInput(command->mutable_input());
  // To support indirect IME on/off by using KeyEvent::activated, use effective
  // state instead of directly using context_->state().
  HandleIndirectImeOnOff(command);

  bool result = false;
  switch (context_->state()) {
    case ImeContext::DIRECT:
      result = SendKeyDirectInputState(command);
      break;

    case ImeContext::PRECOMPOSITION:
      result = SendKeyPrecompositionState(command);
      break;

    case ImeContext::COMPOSITION:
      result = SendKeyCompositionState(command);
      break;

    case ImeContext::CONVERSION:
      result = SendKeyConversionState(command);
      break;

    case ImeContext::NONE:
      result = false;
      break;
  }

  // Only the current edit may leave fresh work behind. Returning to the
  // same reading must not resurrect the previous ticket.
  if (context_->state() != ImeContext::COMPOSITION) prepare_on_space_ = false;
  if (pending_mitsume_ &&
      (context_->state() != ImeContext::COMPOSITION ||
       (pending_mitsume_->ticket == previous_ticket &&
        !(was_temporary && KeepMixedMitsume(input, previous_generation))))) {
    DiscardMitsume();
  }
  if (context_->state() != ImeContext::CONVERSION) {
    live_conversion_active_ = false;
    live_conversion_from_composition_ = false;
    manual_zenz_commit_on_next_input_ = false;
    ClearZenzLiveCorrectionState();
  }

  SetTransliterationPresentationScope(command);
  AttachMacCommandBindings(command);
  MaybeSetUndoStatus(command);
  if (result) ObserveNagamochi(command);
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
  if (result) PublishSuggestionPage(command);
#endif
  return result;
}

bool Session::UpdateCompositionInternal(commands::Command* command) {
  AdoptEnglishDictionary(*command);
  CancelLiveBackspace();
  command->mutable_output()->set_consumed(true);

  context_->mutable_composer()->Reset();
  // Use the top entry for now.
  context_->mutable_composer()->SetCompositionsForHandwriting(
      command->input().command().composition_events());
  ClearUndoContext();
  SetSessionState(ImeContext::COMPOSITION, context_.get());

  if (Suggest(command->input())) {
    Output(command);
    return true;
  }

  OutputComposition(command);
  return true;
}

bool Session::UpdateComposition(commands::Command* command) {
  bool result = false;
  switch (context_->state()) {
    case ImeContext::DIRECT:
      result = EchoBackAndClearUndoContext(command);
      break;

    case ImeContext::PRECOMPOSITION:
      [[fallthrough]];
    case ImeContext::COMPOSITION:
      result = UpdateCompositionInternal(command);
      break;

    case ImeContext::CONVERSION:
      result = false;
      break;

    case ImeContext::NONE:
      result = false;
      break;
  }
  return result;
}

bool Session::ExecuteCommandSequence(
    const keymap::CommandSequence& command_sequence,
    commands::Command* command) {
  return ExecuteCommandSequenceWithInitialOutput(command_sequence, nullptr,
                                                 command);
}

bool Session::ExecuteCommandSequenceWithInitialOutput(
    const keymap::CommandSequence& command_sequence,
    const commands::Output* initial_output,
    commands::Command* command) {
#if defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
  // Enforce the binding policy before the first step. Suppressing only a
  // callback can still commit a fallback Space, run a macro prefix or let
  // its suffix edit an unreported selection. A disabled key must be consumed
  // even when the client reports no selection. Keep any earlier output.
  if (config::LinuxReconversionKeysDisabled(context_->GetConfig()) &&
      keymap::ContainsReconversion(command_sequence)) {
    if (initial_output != nullptr) {
      *command->mutable_output() = *initial_output;
    }
    command->mutable_output()->set_consumed(true);
    return true;
  }
#endif
  bool executed = false;
  bool consumed = false;
  bool has_accumulated_result = false;
  commands::Result accumulated_result;
  commands::Output final_output;

  if (initial_output != nullptr) {
    AccumulateCommandOutput(*initial_output,
                            &consumed,
                            &has_accumulated_result,
                            &accumulated_result,
                            &final_output);
    executed = true;
  }

  for (size_t i = 0; i < command_sequence.size(); ++i) {
    const std::string& command_name = command_sequence[i];
    if (command_name.empty()) continue;

    const std::optional<uint32_t> delay = ParseKeymapDelay(command_name);
    if (delay.has_value()) {
      if (*delay == 0 || i + 1 == command_sequence.size()) continue;
      // An earlier command may already have installed an asynchronous
      // callback (live conversion, Zenz, undo, etc.). Never overwrite it with
      // RESUME_COMMAND_SEQUENCE: preserving that callback is more important
      // than running unsupported chained steps. Malformed imported keymaps
      // can reach here even if the normal keymap validator rejects them.
      if (final_output.has_callback()) {
        LOG(WARNING) << "Skipping keymap Delay after asynchronous callback";
        final_output.set_consumed(consumed);
        if (has_accumulated_result) {
          *final_output.mutable_result() = accumulated_result;
        }
        *command->mutable_output() = final_output;
        return true;
      }
      pending_command_sequence_.assign(command_sequence.begin() + i + 1,
                                       command_sequence.end());
      command_sequence_waits_for_reconversion_ = false;
      pending_command_sequence_key_ = context_->composer().GetQueryForConversion();
      commands::Output::Callback* callback =
          final_output.mutable_callback();
      callback->mutable_session_command()->set_type(
          commands::SessionCommand::RESUME_COMMAND_SEQUENCE);
      callback->mutable_session_command()->set_command_sequence_generation(
          ++command_sequence_generation_);
      callback->set_delay_millisec(*delay);
      // Delaying the remainder must not change the original key's
      // pass-through semantics (e.g. a half-width Space).
      final_output.set_consumed(consumed);
      if (has_accumulated_result) {
        *final_output.mutable_result() = accumulated_result;
      }
      *command->mutable_output() = final_output;
      return true;
    }

    command->mutable_output()->Clear();

    if (!ExecuteCommandName(command_name, command)) {
      if (!executed) {
        return DoNothing(command);
      }

      final_output.set_consumed(consumed);
      if (has_accumulated_result) {
        *final_output.mutable_result() = accumulated_result;
      }
      *command->mutable_output() = final_output;
      return true;
    }

    executed = true;

    const commands::Output step_output = command->output();
    AccumulateCommandOutput(step_output,
                            &consumed,
                            &has_accumulated_result,
                            &accumulated_result,
                            &final_output);

    // Suspend until the frontend has accepted the reverse conversion
    // and applied its preedit or retained-selection panel. Running the
    // suffix here could edit the source selection in PRECOMPOSITION.
    // Neither callback's fallback resumes the sequence.
    if (i + 1 < command_sequence.size() && step_output.has_callback() &&
        step_output.callback().has_session_command()) {
      const commands::SessionCommand::CommandType callback_type =
          step_output.callback().session_command().type();
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD))
      // TSF, IBus and Fcitx 5 return the generation after presentation.
      const bool is_regular_reconversion =
          command_name == "Reconvert" &&
          callback_type == commands::SessionCommand::CONVERT_REVERSE;
#else
      const bool is_regular_reconversion = false;
#endif
      if (is_regular_reconversion ||
          (command_name == "ReconvertSelectionOrInsertSpace" &&
           callback_type ==
               commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE)) {
        pending_command_sequence_.assign(command_sequence.begin() + i + 1,
                                         command_sequence.end());
        command_sequence_waits_for_reconversion_ = true;
        pending_command_sequence_key_.clear();
        ++command_sequence_generation_;
        final_output.set_consumed(consumed);
        *command->mutable_output() = final_output;
        return true;
      }
    }
  }

  if (!executed) {
    return DoNothing(command);
  }

  final_output.set_consumed(consumed);
  if (has_accumulated_result) {
    *final_output.mutable_result() = accumulated_result;
  }
  *command->mutable_output() = final_output;
  return true;
}

bool Session::ResumeCommandSequence(commands::Command* command) {
  command->mutable_output()->set_consumed(true);
  const commands::SessionCommand& resume = command->input().command();
  if (!resume.has_command_sequence_generation() ||
      resume.command_sequence_generation() != command_sequence_generation_ ||
      pending_command_sequence_.empty()) {
    return IgnoreStaleDelayedLiveConversion(command);
  }
  if (!command_sequence_waits_for_reconversion_ &&
      context_->composer().GetQueryForConversion() !=
          pending_command_sequence_key_) {
    pending_command_sequence_.clear();
    pending_command_sequence_key_.clear();
    return IgnoreStaleDelayedLiveConversion(command);
  }
  if (command_sequence_waits_for_reconversion_) {
    // A client acknowledgement must correspond to an active conversion.
    if (context_->state() != ImeContext::CONVERSION) {
      pending_command_sequence_.clear();
      command_sequence_waits_for_reconversion_ = false;
      return IgnoreStaleDelayedLiveConversion(command);
    }
  }
  PrepareNagamochi(command->input());
  keymap::CommandSequence remaining = std::move(pending_command_sequence_);
  pending_command_sequence_.clear();
  command_sequence_waits_for_reconversion_ = false;
  pending_command_sequence_key_.clear();
  ++command_sequence_generation_;
  // A continuation may only install a new callback, not emit fresh preedit.
  // The baseline output must be carried forward, or the Windows TSF client
  // will interpret an empty output as EndComposition.
  if (!remaining.empty() &&
      (remaining.front() == "ForceZenzLiveCorrection" ||
       remaining.front() == "ForceZenzLiveCorrectionWithoutFeedback")) {
    // ForceZenzLiveCorrection builds its own baseline output. Avoid a second
    // PopOutput in one callback, which may duplicate TSF composition text.
    return ExecuteCommandSequence(remaining, command);
  }
  OutputFromState(command);
  const commands::Output initial = command->output();
  return ExecuteCommandSequenceWithInitialOutput(remaining, &initial, command);
}

bool Session::ExecuteCommandName(const std::string& command_name,
                                 commands::Command* command) {
  const keymap::KeyMapManager* keymap = &context_->GetKeyMapManager();

  switch (context_->state()) {
    case ImeContext::DIRECT: {
      keymap::DirectInputState::Commands key_command;
      if (!keymap->ResolveDirectCommandName(command_name, &key_command)) {
        return false;
      }
      return ExecuteDirectInputCommand(key_command, command);
    }

    case ImeContext::PRECOMPOSITION: {
      keymap::PrecompositionState::Commands key_command;
      if (!keymap->ResolvePrecompositionCommandName(command_name,
                                                    &key_command)) {
        return false;
      }
      return ExecutePrecompositionCommand(key_command, command);
    }

    case ImeContext::COMPOSITION: {
      keymap::CompositionState::Commands key_command;
      if (!keymap->ResolveCompositionCommandName(command_name, &key_command)) {
        return false;
      }
      return ExecuteCompositionCommand(key_command, command);
    }

    case ImeContext::CONVERSION: {
      keymap::ConversionState::Commands key_command;
      if (!keymap->ResolveConversionCommandName(command_name, &key_command)) {
        return false;
      }
      return ExecuteConversionCommand(key_command, command);
    }

    case ImeContext::NONE:
      return false;
  }

  return false;
}

bool Session::ExecuteDirectInputCommand(
    keymap::DirectInputState::Commands key_command,
    commands::Command* command) {
  switch (key_command) {
    case keymap::DirectInputState::IME_ON:
      return IMEOn(command);
    case keymap::DirectInputState::COMPOSITION_MODE_HIRAGANA:
      return CompositionModeHiragana(command);
    case keymap::DirectInputState::COMPOSITION_MODE_FULL_KATAKANA:
      return CompositionModeFullKatakana(command);
    case keymap::DirectInputState::COMPOSITION_MODE_HALF_KATAKANA:
      return CompositionModeHalfKatakana(command);
    case keymap::DirectInputState::COMPOSITION_MODE_FULL_ALPHANUMERIC:
      return CompositionModeFullASCII(command);
    case keymap::DirectInputState::COMPOSITION_MODE_HALF_ALPHANUMERIC:
      return CompositionModeHalfASCII(command);
    case keymap::DirectInputState::NONE:
      return EchoBackAndClearUndoContext(command);
    case keymap::DirectInputState::RECONVERT:
      return RequestConvertReverse(command);
  }

  return false;
}

bool Session::ExecutePrecompositionCommand(
    keymap::PrecompositionState::Commands key_command,
    commands::Command* command) {
  switch (key_command) {
    case keymap::PrecompositionState::INSERT_CHARACTER:
      return InsertCharacter(command);
    case keymap::PrecompositionState::INSERT_SPACE:
      return InsertSpace(command);
    case keymap::PrecompositionState::INSERT_ALTERNATE_SPACE:
      return InsertSpaceToggled(command);
    case keymap::PrecompositionState::INSERT_HALF_SPACE:
      return InsertSpaceHalfWidth(command);
    case keymap::PrecompositionState::INSERT_FULL_SPACE:
      return InsertSpaceFullWidth(command);
    case keymap::PrecompositionState::TOGGLE_ALPHANUMERIC_MODE:
      return ToggleAlphanumericMode(command);
    case keymap::PrecompositionState::REVERT:
      return Revert(command);
    case keymap::PrecompositionState::CANCEL_LAST_LEARNING:
      return CancelLastLearning(command);
    case keymap::PrecompositionState::UNDO:
      return RequestUndo(command);
    case keymap::PrecompositionState::IME_OFF:
      return IMEOff(command);
    case keymap::PrecompositionState::IME_ON:
      return IMEOnWhenAlreadyOn(command);

    case keymap::PrecompositionState::COMPOSITION_MODE_HIRAGANA:
      return CompositionModeHiragana(command);
    case keymap::PrecompositionState::COMPOSITION_MODE_FULL_KATAKANA:
      return CompositionModeFullKatakana(command);
    case keymap::PrecompositionState::COMPOSITION_MODE_HALF_KATAKANA:
      return CompositionModeHalfKatakana(command);
    case keymap::PrecompositionState::COMPOSITION_MODE_FULL_ALPHANUMERIC:
      return CompositionModeFullASCII(command);
    case keymap::PrecompositionState::COMPOSITION_MODE_HALF_ALPHANUMERIC:
      return CompositionModeHalfASCII(command);
    case keymap::PrecompositionState::COMPOSITION_MODE_SWITCH_KANA_TYPE:
      return CompositionModeSwitchKanaType(command);

    case keymap::PrecompositionState::LAUNCH_CONFIG_DIALOG:
      return LaunchConfigDialog(command);
    case keymap::PrecompositionState::LAUNCH_DICTIONARY_TOOL:
      return LaunchDictionaryTool(command);
    case keymap::PrecompositionState::LAUNCH_WORD_REGISTER_DIALOG:
      return LaunchWordRegisterDialog(command);

    case keymap::PrecompositionState::CANCEL:
      return EditCancel(command);
    case keymap::PrecompositionState::CANCEL_AND_IME_OFF:
      return EditCancelAndIMEOff(command);
    case keymap::PrecompositionState::COMMIT_FIRST_SUGGESTION:
      return CommitFirstSuggestion(command);
    case keymap::PrecompositionState::PREDICT_AND_CONVERT:
      return PredictAndConvert(command);

    case keymap::PrecompositionState::NONE:
      // The caller already resolved an explicit precomposition binding.
      // Do not reinterpret its physical key as a different state's Cancel.
      return EchoBackAndClearUndoContext(command);
    case keymap::PrecompositionState::RECONVERT:
      return RequestConvertReverse(command);
    case keymap::PrecompositionState::RECONVERT_SELECTION_OR_INSERT_SPACE:
      return RequestReconvertSelectionOrInsertSpace(command);

    case keymap::PrecompositionState::IME_ACTION:
      return ImeAction(command);
  }

  return false;
}

bool Session::ExecuteCompositionCommand(
    keymap::CompositionState::Commands key_command,
    commands::Command* command) {
  switch (key_command) {
    case keymap::CompositionState::FORCE_ZENZ_LIVE_CORRECTION:
      return ForceZenzLiveCorrection(command);
    case keymap::CompositionState::FORCE_ZENZ_LIVE_CORRECTION_WITHOUT_FEEDBACK:
      return ForceZenzLiveCorrection(command, /*bypass_automatic_feedback=*/true);
    case keymap::CompositionState::INSERT_CHARACTER:
      return InsertCharacter(command);

    case keymap::CompositionState::COMMIT:
      return Commit(command);

    case keymap::CompositionState::COMMIT_FIRST_SUGGESTION:
      return CommitFirstSuggestion(command);

    case keymap::CompositionState::CONVERT:
      return Convert(command, /*explicit_key=*/true);

    case keymap::CompositionState::CONVERT_WITHOUT_HISTORY:
      return ConvertWithoutHistory(command);

    case keymap::CompositionState::PREDICT_AND_CONVERT:
      return PredictAndConvert(command);

    case keymap::CompositionState::DEL:
      return Delete(command);

    case keymap::CompositionState::BACKSPACE:
      return Backspace(command);

    case keymap::CompositionState::INSERT_SPACE:
      return InsertSpace(command);

    case keymap::CompositionState::INSERT_ALTERNATE_SPACE:
      return InsertSpaceToggled(command);

    case keymap::CompositionState::INSERT_HALF_SPACE:
      return InsertSpaceHalfWidth(command);

    case keymap::CompositionState::INSERT_FULL_SPACE:
      return InsertSpaceFullWidth(command);

    case keymap::CompositionState::MOVE_CURSOR_LEFT:
      return MoveCursorLeft(command);

    case keymap::CompositionState::MOVE_CURSOR_RIGHT:
      return MoveCursorRight(command);

    case keymap::CompositionState::MOVE_CURSOR_TO_BEGINNING:
      return MoveCursorToBeginning(command);

    case keymap::CompositionState::MOVE_MOVE_CURSOR_TO_END:
      return MoveCursorToEnd(command);

    case keymap::CompositionState::CANCEL:
      return EditCancel(command);

    case keymap::CompositionState::CANCEL_AND_IME_OFF:
      return EditCancelAndIMEOff(command);

    case keymap::CompositionState::UNDO:
      return RequestUndo(command);

    case keymap::CompositionState::IME_OFF:
      return IMEOff(command);

    case keymap::CompositionState::IME_ON:
      return IMEOnWhenAlreadyOn(command);

    case keymap::CompositionState::CONVERT_TO_HIRAGANA:
      return ConvertToHiragana(command);

    case keymap::CompositionState::CONVERT_TO_FULL_KATAKANA:
      return ConvertToFullKatakana(command);

    case keymap::CompositionState::CONVERT_TO_HALF_KATAKANA:
      return ConvertToHalfKatakana(command);

    case keymap::CompositionState::CONVERT_TO_HALF_WIDTH:
      return ConvertToHalfWidth(command);

    case keymap::CompositionState::CONVERT_TO_FULL_ALPHANUMERIC:
      return ConvertToFullASCII(command);

    case keymap::CompositionState::CONVERT_TO_HALF_ALPHANUMERIC:
      return ConvertToHalfASCII(command);

    case keymap::CompositionState::SWITCH_KANA_TYPE:
      return SwitchKanaType(command);

    case keymap::CompositionState::DISPLAY_AS_HIRAGANA:
      return DisplayAsHiragana(command);

    case keymap::CompositionState::DISPLAY_AS_FULL_KATAKANA:
      return DisplayAsFullKatakana(command);

    case keymap::CompositionState::DISPLAY_AS_HALF_KATAKANA:
      return DisplayAsHalfKatakana(command);

    case keymap::CompositionState::TRANSLATE_HALF_WIDTH:
      return TranslateHalfWidth(command);

    case keymap::CompositionState::TRANSLATE_FULL_ASCII:
      return TranslateFullASCII(command);

    case keymap::CompositionState::TRANSLATE_HALF_ASCII:
      return TranslateHalfASCII(command);

    case keymap::CompositionState::TOGGLE_ALPHANUMERIC_MODE:
      return ToggleAlphanumericMode(command);

    case keymap::CompositionState::COMPOSITION_MODE_HIRAGANA:
      return CompositionModeHiragana(command);

    case keymap::CompositionState::COMPOSITION_MODE_FULL_KATAKANA:
      return CompositionModeFullKatakana(command);

    case keymap::CompositionState::COMPOSITION_MODE_HALF_KATAKANA:
      return CompositionModeHalfKatakana(command);

    case keymap::CompositionState::COMPOSITION_MODE_FULL_ALPHANUMERIC:
      return CompositionModeFullASCII(command);

    case keymap::CompositionState::COMPOSITION_MODE_HALF_ALPHANUMERIC:
      return CompositionModeHalfASCII(command);

    case keymap::CompositionState::NONE:
      return DoNothing(command);
  }

  return false;
}

bool Session::ExecuteConversionCommand(
    keymap::ConversionState::Commands key_command,
    commands::Command* command) {
  switch (key_command) {
    case keymap::ConversionState::FORCE_ZENZ_LIVE_CORRECTION:
      return ForceZenzLiveCorrection(command);
    case keymap::ConversionState::FORCE_ZENZ_LIVE_CORRECTION_WITHOUT_FEEDBACK:
      return ForceZenzLiveCorrection(command, /*bypass_automatic_feedback=*/true);
    case keymap::ConversionState::REVERT_ZENZ_TO_MOZC:
      return HasVisibleZenzLiveCorrection()
                 ? RevertZenzLiveCorrectionToNormalConversion(command)
                 : DoNothing(command);
    case keymap::ConversionState::BLOCK_VISIBLE_ZENZ_CORRECTION:
      return BlockVisibleZenzCorrection(command);
    case keymap::ConversionState::BACKSPACE:
      // Backspace() edits the composer, not the visible kanji surface. An
      // ordinary (non-live) conversion must first return to composition.
      if (!live_conversion_active_ &&
          context_->state() == ImeContext::CONVERSION &&
          !ConvertCancel(command)) {
        return false;
      }
      return Backspace(command);
    case keymap::ConversionState::INSERT_CHARACTER:
      return InsertCharacter(command);

    case keymap::ConversionState::INSERT_SPACE:
      return InsertSpace(command);

    case keymap::ConversionState::INSERT_ALTERNATE_SPACE:
      return InsertSpaceToggled(command);

    case keymap::ConversionState::INSERT_HALF_SPACE:
      return InsertSpaceHalfWidth(command);

    case keymap::ConversionState::INSERT_FULL_SPACE:
      return InsertSpaceFullWidth(command);

    case keymap::ConversionState::COMMIT:
      return Commit(command);

    case keymap::ConversionState::COMMIT_FIRST_SUGGESTION:
      return CommitFirstSuggestion(command);

    case keymap::ConversionState::COMMIT_SEGMENT:
      return CommitSegment(command);

    case keymap::ConversionState::CONVERT_NEXT:
      return ConvertNext(command);

    case keymap::ConversionState::CONVERT_PREV:
      return ConvertPrev(command);

    case keymap::ConversionState::CONVERT_NEXT_PAGE:
      return ConvertNextPage(command);

    case keymap::ConversionState::CONVERT_PREV_PAGE:
      return ConvertPrevPage(command);

    case keymap::ConversionState::PREDICT_AND_CONVERT:
      return PredictAndConvert(command);

    case keymap::ConversionState::SEGMENT_FOCUS_LEFT:
      return SegmentFocusLeft(command);

    case keymap::ConversionState::SEGMENT_FOCUS_RIGHT:
      return SegmentFocusRight(command);

    case keymap::ConversionState::SEGMENT_FOCUS_FIRST:
      return SegmentFocusLeftEdge(command);

    case keymap::ConversionState::SEGMENT_FOCUS_LAST:
      return SegmentFocusLast(command);

    case keymap::ConversionState::SEGMENT_WIDTH_EXPAND:
      return SegmentWidthExpand(command);

    case keymap::ConversionState::SEGMENT_WIDTH_SHRINK:
      return SegmentWidthShrink(command);

    case keymap::ConversionState::CANCEL:
      return ConvertCancel(command);

    case keymap::ConversionState::CANCEL_AND_IME_OFF:
      return EditCancelAndIMEOff(command);

    case keymap::ConversionState::UNDO:
      return RequestUndo(command);

    case keymap::ConversionState::IME_OFF:
      return IMEOff(command);

    case keymap::ConversionState::IME_ON:
      return IMEOnWhenAlreadyOn(command);

    case keymap::ConversionState::CONVERT_TO_HIRAGANA:
      return ConvertToHiragana(command);

    case keymap::ConversionState::CONVERT_TO_FULL_KATAKANA:
      return ConvertToFullKatakana(command);

    case keymap::ConversionState::CONVERT_TO_HALF_KATAKANA:
      return ConvertToHalfKatakana(command);

    case keymap::ConversionState::CONVERT_TO_HALF_WIDTH:
      return ConvertToHalfWidth(command);

    case keymap::ConversionState::CONVERT_TO_FULL_ALPHANUMERIC:
      return ConvertToFullASCII(command);

    case keymap::ConversionState::CONVERT_TO_HALF_ALPHANUMERIC:
      return ConvertToHalfASCII(command);

    case keymap::ConversionState::SWITCH_KANA_TYPE:
      return SwitchKanaType(command);

    case keymap::ConversionState::DISPLAY_AS_HIRAGANA:
      return DisplayAsHiragana(command);

    case keymap::ConversionState::DISPLAY_AS_FULL_KATAKANA:
      return DisplayAsFullKatakana(command);

    case keymap::ConversionState::DISPLAY_AS_HALF_KATAKANA:
      return DisplayAsHalfKatakana(command);

    case keymap::ConversionState::TRANSLATE_HALF_WIDTH:
      return TranslateHalfWidth(command);

    case keymap::ConversionState::TRANSLATE_FULL_ASCII:
      return TranslateFullASCII(command);

    case keymap::ConversionState::TRANSLATE_HALF_ASCII:
      return TranslateHalfASCII(command);

    case keymap::ConversionState::TOGGLE_ALPHANUMERIC_MODE:
      return ToggleAlphanumericMode(command);

    case keymap::ConversionState::COMPOSITION_MODE_HIRAGANA:
      return CompositionModeHiragana(command);

    case keymap::ConversionState::COMPOSITION_MODE_FULL_KATAKANA:
      return CompositionModeFullKatakana(command);

    case keymap::ConversionState::COMPOSITION_MODE_HALF_KATAKANA:
      return CompositionModeHalfKatakana(command);

    case keymap::ConversionState::COMPOSITION_MODE_FULL_ALPHANUMERIC:
      return CompositionModeFullASCII(command);

    case keymap::ConversionState::COMPOSITION_MODE_HALF_ALPHANUMERIC:
      return CompositionModeHalfASCII(command);

    case keymap::ConversionState::REPORT_BUG:
      return ReportBug(command);

    case keymap::ConversionState::DELETE_SELECTED_CANDIDATE:
      return DeleteSelectedCandidate(command);

    case keymap::ConversionState::NONE:
      return DoNothing(command);
  }

  return false;
}

bool Session::SendKeyDirectInputState(commands::Command* command) {
  keymap::CommandSequence command_sequence;
  const keymap::KeyMapManager* keymap = &context_->GetKeyMapManager();
  if (!keymap->GetCommandSequenceDirect(command->input().key(),
                                        &command_sequence)) {
    return EchoBackAndClearUndoContext(command);
  }

  return ExecuteCommandSequence(command_sequence, command);
}

bool Session::SendKeyPrecompositionState(commands::Command* command) {
  keymap::CommandSequence command_sequence;
  const keymap::KeyMapManager* keymap = &context_->GetKeyMapManager();
  const bool result =
      context_->converter().CheckState(EngineConverterInterface::SUGGESTION)
          ? keymap->GetCommandSequenceZeroQuerySuggestion(
                command->input().key(), &command_sequence)
          : keymap->GetCommandSequencePrecomposition(command->input().key(),
                                                     &command_sequence);

  if (!result) {
    if (HasUndoContext() &&
        IsCancelKeyForCompositionOrConversion(command->input().key())) {
      return Revert(command);
    }

    if ((nagamochi_last_commit_ != 0 || pending_direct_commit_learning_.pending ||
         pending_zenz_feedback_.pending) &&
        IsCancelKeyForCompositionOrConversion(command->input().key())) {
      // A direct-commit punctuation/symbol or accepted Zenz result may have
      // already sent text to the application without creating Mozc's undo
      // context. A cancel-like key such as Ctrl+Z should still cancel all
      // pending learning/feedback, while the key itself is echoed back so
      // that the application can undo the visible text.
      RevertNagamochi();
      DiscardPendingDirectCommitLearning(
          "precomposition_cancel_key_after_direct_commit_learning");
      DiscardPendingZenzFeedback(
          "precomposition_cancel_key_after_pending_zenz_feedback");
      return EchoBackAndClearUndoContext(command);
    }
    if (!TryUnboundCapsShiftText(*context_, command, &command_sequence)) {
      return EchoBackAndClearUndoContext(command);
    }
  }

  // Update the client context (if any) for later use. Note that the client
  // context is updated only here. In other words, we will stop updating the
  // client context once a conversion starts (mainly for performance reasons).
  if (command->has_input() && command->input().has_context()) {
    *context_->mutable_client_context() = command->input().context();

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
    const commands::Context& client_context = command->input().context();
    if (client_context.has_preceding_text()) {
      MozcLeftContextDebugOutput(
          "[mozc-left-context] session context has preceding_text");
    } else {
      MozcLeftContextDebugOutput(
          "[mozc-left-context] session context has no preceding_text");
    }
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)

  } else {
    context_->mutable_client_context()->Clear();

#if defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
    MozcLeftContextDebugOutput("[mozc-left-context] session no context");
#endif  // defined(_WIN32) && defined(MOZC_LEFT_CONTEXT_DEBUG)
  }

  PrepareNagamochi(command->input());
  return ExecuteCommandSequence(command_sequence, command);
}

namespace {
bool SuppressSuggestion(const commands::Input& input);
bool IsPassiveLiveSuggestionCandidateWindow(
    const commands::CandidateWindow& candidate_window);
bool HaveSamePassiveSuggestionCandidates(
    const commands::CandidateWindow& lhs,
    const commands::CandidateWindow& rhs);
}  // namespace

bool Session::LookupComposition(const commands::KeyEvent& key,
                                keymap::CommandSequence* sequence) const {
  const keymap::KeyMapManager* keymap = &context_->GetKeyMapManager();
  // During delayed live conversion, the real converter may still have an
  // obsolete SUGGESTION state.  Select the keymap from the visible window.
  const bool has_visible_suggestion =
      live_conversion_pending_
          ? IsPassiveLiveSuggestionCandidateWindow(
                pending_live_conversion_suggestion_candidate_window_)
          : context_->converter().CheckState(EngineConverterInterface::SUGGESTION);
  return has_visible_suggestion
             ? keymap->GetCommandSequenceSuggestion(key, sequence)
             : keymap->GetCommandSequenceComposition(key, sequence);
}

bool Session::SendKeyCompositionState(commands::Command* command) {
  keymap::CommandSequence command_sequence;
  if (!LookupComposition(command->input().key(), &command_sequence) &&
      !TryUnboundCapsShiftText(*context_, command, &command_sequence)) {
    return DoNothing(command);
  }

  return ExecuteCommandSequence(command_sequence, command);
}

namespace {

bool IsTransliterationCommand(keymap::ConversionState::Commands command) {
  using State = keymap::ConversionState;
  switch (command) {
    case State::CONVERT_TO_HIRAGANA:
    case State::CONVERT_TO_FULL_KATAKANA:
    case State::CONVERT_TO_HALF_KATAKANA:
    case State::CONVERT_TO_HALF_WIDTH:
    case State::CONVERT_TO_FULL_ALPHANUMERIC:
    case State::CONVERT_TO_HALF_ALPHANUMERIC:
    case State::SWITCH_KANA_TYPE:
    case State::DISPLAY_AS_HIRAGANA:
    case State::DISPLAY_AS_FULL_KATAKANA:
    case State::DISPLAY_AS_HALF_KATAKANA:
    case State::TRANSLATE_HALF_WIDTH:
    case State::TRANSLATE_FULL_ASCII:
    case State::TRANSLATE_HALF_ASCII:
      return true;
    default:
      return false;
  }
}

}  // namespace

bool Session::IsLiveCompositionConversion() const {
  return live_conversion_active_ && live_conversion_from_composition_ &&
         LiveConversionEnabled(*context_);
}

bool Session::LookupConversion(const commands::KeyEvent& key, bool is_prediction,
                               bool live_keymap_active, bool zenz_visible,
                               bool* specialized,
                               keymap::CommandSequence* sequence) const {
  const keymap::KeyMapManager* keymap = &context_->GetKeyMapManager();
  *specialized = false;
  bool result = false;
  if (is_prediction) {
    result = keymap->GetCommandSequencePrediction(key, sequence);
  } else if (zenz_visible && live_keymap_active) {
    result = keymap->GetCommandSequenceZenzLiveConversion(key, sequence, specialized);
  } else if (zenz_visible) {
    result = keymap->GetCommandSequenceZenzConversion(key, sequence, specialized);
  } else if (live_keymap_active) {
    result = keymap->GetCommandSequenceLiveConversion(key, sequence, specialized);
  } else {
    result = keymap->GetCommandSequenceConversion(key, sequence);
  }

  // Resolve keys against the visible interaction target, not merely the
  // underlying CONVERSION state.  A specialized LiveConversion/ZenzConversion
  // rule still wins; a passive Suggestion action overrides the ordinary
  // Conversion fallback while that suggestion is visible.
  //
  // Only single-step, suggestion-specific actions cross this state boundary.
  // Other keys (including Space and Backspace), and custom multi-step macros,
  // keep their ordinary conversion semantics.
  if (live_keymap_active && !is_prediction && !*specialized &&
      IsPassiveLiveSuggestionCandidateWindow(
          live_conversion_suggestion_candidate_window_)) {
    keymap::CommandSequence suggestion_sequence;
    if (keymap->GetCommandSequenceExplicitSuggestion(
            key, &suggestion_sequence) &&
        suggestion_sequence.size() == 1 &&
        (suggestion_sequence.front() == "CommitFirstSuggestion" ||
         suggestion_sequence.front() == "PredictAndConvert")) {
      *sequence = std::move(suggestion_sequence);
      result = true;
    }
  }

  return result;
}

bool Session::CanHandleMacCommand(const commands::KeyEvent& key,
                                  const commands::Context& context) const {
  if (!KeyEventUtil::IsMacCommandChord(key) || key.has_activated() ||
      context.is_private_input() ||
      context.input_field_type() != commands::Context::NORMAL ||
      context_->composer().GetInputFieldType() != commands::Context::NORMAL ||
      context_->client_context().is_private_input() ||
      context_->client_context().input_field_type() != commands::Context::NORMAL) {
    return false;
  }
  keymap::CommandSequence sequence;
  if (context_->state() == ImeContext::COMPOSITION) {
    return LookupComposition(key, &sequence) && !sequence.empty();
  }
  if (context_->state() != ImeContext::CONVERSION) return false;
  bool specialized = false;
  return LookupConversion(
             key, context_->converter().CheckState(EngineConverterInterface::PREDICTION),
             IsLiveCompositionConversion(), HasVisibleZenzLiveCorrection(),
             &specialized, &sequence) &&
         !sequence.empty();
}

void Session::AttachMacCommandBindings(commands::Command* command) const {
  auto* output = command->mutable_output();
  output->clear_mac_command_binding();
  if (!output->consumed() || output->preedit().segment_size() == 0) return;
  // Empty by default. Only configured chords need lookup, never all letters.
  for (const auto& [info, key] :
       context_->GetKeyMapManager().mac_command_bindings()) {
    if (CanHandleMacCommand(key, command->input().context())) {
      output->add_mac_command_binding(info);
    }
  }
}

bool Session::SendKeyConversionState(commands::Command* command) {
  keymap::CommandSequence command_sequence;
  const keymap::KeyMapManager* keymap = &context_->GetKeyMapManager();
  const bool is_prediction =
      context_->converter().CheckState(EngineConverterInterface::PREDICTION);
  // Manual Zenz can temporarily use the live converter implementation even
  // when use_live_conversion() is false.  Do not equate its internal flag with
  // the user's live-conversion mode.
  const bool live_keymap_active = IsLiveCompositionConversion();
  const bool zenz_visible = HasVisibleZenzLiveCorrection();
  bool specialized_override = false;
  bool result = LookupConversion(
      command->input().key(), is_prediction, live_keymap_active, zenz_visible,
      &specialized_override, &command_sequence);
  if (!result) {
    result = TryUnboundCapsShiftText(*context_, command, &command_sequence);
  }
  if (!result || command_sequence.empty()) {
    return DoNothing(command);
  }

  keymap::ConversionState::Commands key_command;
  if (!keymap->ResolveConversionCommandName(command_sequence.front(),
                                            &key_command)) {
    return DoNothing(command);
  }

  const commands::KeyEvent& input_key = command->input().key();

  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] SendKeyConversionState"
      " key_command=", static_cast<int>(key_command),
      " live_conversion_active=", ZenzBool(live_conversion_active_),
      " ", ZenzRedactedTextStats("live_key", live_conversion_key_),
      " ", ZenzRedactedTextStats("live_value", live_conversion_value_),
      " pending_zenz_pending=", ZenzBool(pending_zenz_live_.pending),
      " pending_zenz_gen=", pending_zenz_live_.generation,
      " pending_context_class=", pending_zenz_live_.context_class,
      " ", ZenzRedactedTextStats("pending_key", pending_zenz_live_.key),
      " ", ZenzRedactedTextStats("pending_value",
                                  pending_zenz_live_.mozc_value),
      " ", ZenzRedactedTextStats("zenz_key", zenz_live_key_),
      " ", ZenzRedactedTextStats("zenz_value", zenz_live_value_),
      " state=", static_cast<int>(context_->state()),
      " has_special_key=", ZenzBool(input_key.has_special_key()),
      " special_key=",
      input_key.has_special_key()
          ? static_cast<int>(input_key.special_key())
          : -1,
      " has_key_code=", ZenzBool(input_key.has_key_code()),
      " key_code=", input_key.has_key_code() ? input_key.key_code() : 0,
      " has_key_string=", ZenzBool(input_key.has_key_string()),
      " key_string_bytes=",
      input_key.has_key_string() ? input_key.key_string().size() : 0,
      " modifier_count=", input_key.modifier_keys_size(),
      " has_mode=", ZenzBool(input_key.has_mode()),
      " mode=", input_key.has_mode() ? static_cast<int>(input_key.mode()) : -1,
      " input_style=", static_cast<int>(input_key.input_style())));

  // Manual block must run while the visible Zenz snapshot still exists.
  // It is not an ordinary Mozc candidate deletion.
  if (key_command ==
      keymap::ConversionState::BLOCK_VISIBLE_ZENZ_CORRECTION) {
    return BlockVisibleZenzCorrection(command);
  }

  // Explicit user-selected return to the baseline. Handle before the
  // generic live-conversion promotion clears the visible Zenz snapshot.
  // Ordinary Conversion is preserved if the command is not applicable.
  if (key_command == keymap::ConversionState::REVERT_ZENZ_TO_MOZC) {
    return HasVisibleZenzLiveCorrection()
               ? RevertZenzLiveCorrectionToNormalConversion(command)
               : DoNothing(command);
  }

  // A standalone manual Zenz correction is not a candidate-navigation action.
  // Avoid clearing live provenance before ForceZenzLiveCorrection captures it.
  // Multi-step sequences retain their existing ordered-command semantics.
  if ((key_command == keymap::ConversionState::FORCE_ZENZ_LIVE_CORRECTION ||
       key_command == keymap::ConversionState::
                          FORCE_ZENZ_LIVE_CORRECTION_WITHOUT_FEEDBACK) &&
      command_sequence.size() == 1) {
    return ExecuteCommandSequence(command_sequence, command);
  }

  // Honor an explicit editing command on any bound key. Keep the command
  // sequence dispatcher responsible for executing macro continuations.
  // This must precede generic live-conversion promotion/feedback rejection.
  if (key_command == keymap::ConversionState::BACKSPACE) {
    return ExecuteCommandSequence(command_sequence, command);
  }

  // Transliteration is a change of script, not rejection of a contextual
  // candidate. Let the actual command consume the live-composition provenance
  // before generic promotion discards it. Keep the sequence dispatcher so a
  // following macro step observes the state produced by transliteration.
  if (live_keymap_active && !is_prediction &&
      IsTransliterationCommand(key_command)) {
    return ExecuteCommandSequence(command_sequence, command);
  }

  if (live_conversion_active_) {
    using State = keymap::ConversionState;
    if (context_->composer().HasShiftAscii() &&
        (key_command == State::NONE || key_command == State::IME_ON ||
         key_command == State::COMPOSITION_MODE_HIRAGANA ||
         key_command == State::COMPOSITION_MODE_FULL_ALPHANUMERIC ||
         key_command == State::COMPOSITION_MODE_HALF_ALPHANUMERIC ||
         key_command == State::COMPOSITION_MODE_FULL_KATAKANA ||
         key_command == State::COMPOSITION_MODE_HALF_KATAKANA ||
         key_command == State::TOGGLE_ALPHANUMERIC_MODE)) {
      return ExecuteCommandSequence(command_sequence, command);
    }
    // Backward compatibility with older CUSTOM tables lacking a specialized
    // Backspace row. Built-in maps now express this behavior explicitly in
    // LiveConversion, and custom explicit overrides always win. Manual Zenz
    // can temporarily set live_conversion_active_ even when it originated in
    // ordinary conversion, where an inherited Cancel must remain Cancel.
    if (live_keymap_active && IsPlainBackspaceKey(input_key) &&
        key_command == keymap::ConversionState::CANCEL &&
        !specialized_override) {
      DiscardPendingZenzFeedback("backspace_after_zenz");
      // Backspace() calls CancelLiveConversionForEditing(), which must see a
      // deferred Zenz presentation before it is cleared so it can restore the
      // actually visible preedit rather than the hidden Mozc result.
      return Backspace(command);
    }

    // In deferred-presentation mode, Enter must commit only the preedit the
    // user actually saw.  The internal Mozc conversion is speculative until it
    // has either been revealed explicitly or selected as the Zenz fallback.
    if (key_command == keymap::ConversionState::COMMIT &&
        HasDeferredZenzLivePresentation()) {
      if (!CommitDeferredZenzLivePresentationForSubmit(command)) {
        return false;
      }

      if (command_sequence.size() == 1) {
        return true;
      }

      const commands::Output deferred_commit_output = command->output();
      keymap::CommandSequence remaining_sequence(
          command_sequence.begin() + 1, command_sequence.end());
      return ExecuteCommandSequenceWithInitialOutput(
          remaining_sequence, &deferred_commit_output, command);
    }

    // If a zenz correction is visible, Enter should commit the zenz value
    // immediately. Do not route this through normal Commit(), because some client
    // paths may promote the live conversion state before Commit() observes the
    // zenz state.
    if (key_command == keymap::ConversionState::COMMIT &&
        HasVisibleZenzLiveCorrection()) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] commit key while zenz visible ",
          ZenzRedactedTextStats("key", zenz_live_key_),
          " ", ZenzRedactedTextStats("value", zenz_live_value_)));

      if (!CommitZenzLiveCorrectionResult(command, ZenzCommitOrigin::kSubmit)) {
        return false;
      }

      if (command_sequence.size() == 1) {
        return true;
      }

      const commands::Output zenz_commit_output = command->output();

      keymap::CommandSequence remaining_sequence(
          command_sequence.begin() + 1, command_sequence.end());
      return ExecuteCommandSequenceWithInitialOutput(
          remaining_sequence, &zenz_commit_output, command);
    }

    // Cancelling a still-visible Zenz correction is not itself negative
    // feedback. Preserve the exact Zenz observation across ConvertCancel(),
    // then compare it with the user's eventual full commit. Requiring the
    // reading to match prevents edits to the composition from being treated as
    // rejection of the original correction.
    if (key_command == keymap::ConversionState::CANCEL &&
        HasVisibleZenzLiveCorrection()) {
      const std::string cancelled_zenz_key = zenz_live_key_;
      const std::string cancelled_zenz_context_class =
          zenz_live_context_class_.empty()
              ? "empty"
              : zenz_live_context_class_;
      const std::string cancelled_zenz_value = zenz_live_value_;

      if (!ExecuteCommandSequence(command_sequence, command)) {
        return false;
      }

      if (context_->state() == ImeContext::COMPOSITION &&
          context_->composer().GetQueryForConversion() ==
              cancelled_zenz_key) {
        SetPendingZenzFeedbackComparison(
            cancelled_zenz_key,
            cancelled_zenz_context_class,
            cancelled_zenz_value,
            "cancel_visible_zenz_to_composition",
            true);
      }
      return true;
    }

    // While a hidden Mozc result is waiting for Zenz, plain Space explicitly
    // asks for normal Mozc conversion. Reveal the already-computed first Mozc
    // result without advancing to the second candidate on the same keypress.
    if (key_command == keymap::ConversionState::CONVERT_NEXT &&
        IsPureSpaceKey(input_key) &&
        HasDeferredZenzLivePresentation()) {
      return RevealDeferredZenzLiveConversion(command);
    }

    // While a zenz correction is visible, plain Space is an explicit
    // candidate-change operation.  Reject the speculative zenz layer and
    // restore the underlying Mozc conversion, but promote it to ordinary
    // conversion state so the next text input commits it instead of extending
    // the same live-conversion composition.
    if (key_command == keymap::ConversionState::CONVERT_NEXT &&
        IsPureSpaceKey(input_key) &&
        HasVisibleZenzLiveCorrection()) {
      return RevertZenzLiveCorrectionToNormalConversion(command);
    }

    // IME-off commits the current user-visible presentation before switching
    // to direct input.  Do not let the generic conversion-command path clear a
    // deferred or visible Zenz presentation first; Commit() already knows how
    // to commit either presentation correctly.
    if (key_command == keymap::ConversionState::IME_OFF &&
        (HasDeferredZenzLivePresentation() ||
         HasVisibleZenzLiveCorrection())) {
      return ExecuteCommandSequence(command_sequence, command);
    }

    // Commit the exact passive suggestion snapshot before the generic
    // promotion clears live provenance.  The snapshot commit also preserves
    // ordinary suggestion learning and Undo semantics.
    if (key_command == keymap::ConversionState::COMMIT_FIRST_SUGGESTION) {
      return ExecuteCommandSequence(command_sequence, command);
    }

    // A prediction key such as Tab should focus prediction candidates even while
    // live conversion is active.  Do this before the generic live-conversion
    // promotion below, otherwise PredictAndConvert() would see an ordinary
    // CONVERSION state and fall back to ConvertNext().  Other conversion
    // commands still follow their existing keymap-defined conversion path.
    if (key_command == keymap::ConversionState::PREDICT_AND_CONVERT) {
      if (!PredictAndConvertFromLiveConversion(command)) {
        return false;
      }

      if (command_sequence.size() == 1) {
        return true;
      }

      const commands::Output prediction_output = command->output();
      keymap::CommandSequence remaining_sequence(
          command_sequence.begin() + 1, command_sequence.end());
      return ExecuteCommandSequenceWithInitialOutput(
          remaining_sequence, &prediction_output, command);
    }

    // Explicit conversion operations such as Space, candidate movement, or Cancel
    // promote live conversion back to normal conversion behavior.  When a visible
    // zenz layer exists, plain Space is consumed above to peel off that layer first.
    if (key_command != keymap::ConversionState::INSERT_CHARACTER &&
        !(live_keymap_active &&
          key_command == keymap::ConversionState::COMMIT)) {
      // The live preview has no explicitly selected clause. Its internal
      // first-clause navigation anchor must not make the first left movement
      // wrap to the tail. Resolve only this initial command as a first-clause
      // selection; subsequent macro steps retain ordinary cyclic movement.
      if (live_keymap_active && !is_prediction &&
          key_command == keymap::ConversionState::SEGMENT_FOCUS_LEFT) {
        command_sequence.front() = "SegmentFocusFirst";
      }
      if (key_command != keymap::ConversionState::COMMIT) {
        if (key_command == keymap::ConversionState::CANCEL ||
            key_command == keymap::ConversionState::CANCEL_AND_IME_OFF ||
            key_command == keymap::ConversionState::UNDO) {
          DiscardPendingZenzFeedback("cancel_after_zenz");
        } else if (HasVisibleZenzLiveCorrection()) {
          SetPendingZenzFeedbackRejected("explicit_conversion_after_zenz");
        }
        ClearZenzLiveCorrectionState();
      }
      live_conversion_active_ = false;
      live_conversion_from_composition_ = false;
      manual_zenz_commit_on_next_input_ = false;
      context_->mutable_converter()->SetCandidateListVisible(true);
    }
  }

  return ExecuteCommandSequence(command_sequence, command);
}

void Session::UpdatePreferences(const commands::Command* command) {
  DCHECK(command);
  const config::Config& config = command->input().config();
  if (command->input().has_capability()) {
    *context_->mutable_client_capability() = command->input().capability();
  }

  // Update config values modified temporarily.
  // TODO(team): Stop using config for temporary modification.
  if (config.has_selection_shortcut()) {
    context_->mutable_converter()->set_selection_shortcut(
        config.selection_shortcut());
  }

#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS) && \
    !defined(GOOGLE_JAPANESE_INPUT_BUILD) && !defined(__wasm__)
  // The historic proto default is true. Linux requires explicit opt-in
  // from both the saved profile and a client supporting one-panel groups.
  const auto& saved = context_->GetConfig();
  context_->mutable_converter()->SetSinglePanelGroups(
      config.has_use_cascading_window() && config.use_cascading_window() &&
      saved.has_use_cascading_window() && saved.use_cascading_window());
#elif (defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE) || defined(__linux__) || \
    defined(__wasm__)
  context_->mutable_converter()->set_use_cascading_window(false);
#else
  if (config.has_use_cascading_window()) {
    context_->mutable_converter()->set_use_cascading_window(
        config.use_cascading_window());
  }
#endif  // TARGET_OS_IPHONE || __linux__ || __wasm__
}

bool Session::IMEOn(commands::Command* command) {
  command->mutable_output()->set_consumed(true);
  ClearUndoContext();

  SetSessionState(ImeContext::PRECOMPOSITION, context_.get());
  if (command->input().has_key() && command->input().key().has_mode()) {
    ApplyCompositionMode(command->input().key().mode(),
                         context_->mutable_composer());
  }
  OutputMode(command);
  return true;
}

bool Session::IMEOnWhenAlreadyOn(commands::Command* command) {
  const composer::Composer& composer = context_->composer();
  // Shift-triggered ASCII mode is temporary.  Restore Japanese input without
  // committing the existing preedit, which may contain both ASCII and kana.
  // An explicitly selected HALF_ASCII mode has no distinct comeback mode.
  if (composer.GetInputMode() == transliteration::HALF_ASCII &&
      composer.GetComebackInputMode() != composer.GetInputMode()) {
    return CompositionModeHiragana(command);
  }
  return DoNothing(command);
}

bool Session::IMEOff(commands::Command* command) {
  if (!CheckPrediction(command->input())) return DoNothing(command);
  ConfirmPendingDirectCommitLearning("ime_off_after_direct_commit_learning");

  command->mutable_output()->set_consumed(true);
  ClearUndoContext();

  Commit(command);
  ConfirmPendingZenzFeedback();

  // Reset the context.
  context_->mutable_converter()->Reset();

  SetSessionState(ImeContext::DIRECT, context_.get());
  OutputMode(command);
  return true;
}

bool Session::MakeSureIMEOn(mozc::commands::Command* command) {
  if (command->input().has_command() &&
      command->input().command().has_composition_mode() &&
      (command->input().command().composition_mode() == commands::DIRECT)) {
    // This is invalid and unsupported usage.
    return false;
  }

  command->mutable_output()->set_consumed(true);
  if (context_->state() == ImeContext::DIRECT) {
    ClearUndoContext();
    SetSessionState(ImeContext::PRECOMPOSITION, context_.get());
  }
  const auto& requested = command->input().command();
  if (context_->composer().HasShiftAscii() &&
      ((!requested.has_composition_mode() &&
        context_->composer().IsShiftAsciiInput()) ||
       requested.composition_mode() == commands::HIRAGANA)) {
    return CompositionModeHiragana(command);
  }
  if (command->input().has_command() &&
      command->input().command().has_composition_mode()) {
    ApplyCompositionMode(command->input().command().composition_mode(),
                         context_->mutable_composer());
  }
  if (context_->composer().HasShiftAscii() &&
      RedisplayLiveConversion(command, /*rearm=*/false)) return true;
  OutputMode(command);
  return true;
}

bool Session::MakeSureIMEOff(mozc::commands::Command* command) {
  ConfirmPendingDirectCommitLearning(
      "make_sure_ime_off_after_direct_commit_learning");

  if (command->input().has_command() &&
      command->input().command().has_composition_mode() &&
      (command->input().command().composition_mode() == commands::DIRECT)) {
    // This is invalid and unsupported usage.
    return false;
  }

  command->mutable_output()->set_consumed(true);
  if (context_->state() != ImeContext::DIRECT) {
    if (!CheckPrediction(command->input())) return DoNothing(command);
    ClearUndoContext();
    Commit(command);
    // Reset the context.
    context_->mutable_converter()->Reset();
    SetSessionState(ImeContext::DIRECT, context_.get());
  }
  ConfirmPendingZenzFeedback();
  if (command->input().has_command() &&
      command->input().command().has_composition_mode()) {
    ApplyCompositionMode(command->input().command().composition_mode(),
                         context_->mutable_composer());
  }
  OutputMode(command);
  return true;
}

bool Session::EchoBack(commands::Command* command) {
  command->mutable_output()->set_consumed(false);
  context_->mutable_converter()->Reset();
  OutputKey(command);
  return true;
}

bool Session::EchoBackAndClearUndoContext(commands::Command* command) {
  command->mutable_output()->set_consumed(false);

  // Don't clear undo context when KeyEvent has a modifier key only.
  // TODO(hsumita): A modifier key may be assigned to another functions.
  //                ex) InsertSpace
  //                We need to check it outside of this function.
  const commands::KeyEvent& key_event = command->input().key();

  // Learning cancellation is decided by the executed keymap command (Revert,
  // Undo, or CancelLastLearning), not the physical Backspace/Escape key.
  // Pass-through keys end the short reversible window. Cancel-like fallbacks
  // are handled before reaching this method in SendKeyPrecompositionState().
  if (!IsPureModifierKeyEvent(key_event)) {
    nagamochi_last_commit_ = 0;
    ConfirmPendingDirectCommitLearning("echo_back_after_direct_commit");
    ConfirmPendingZenzFeedback();
    ClearUndoContext();
  }

  return EchoBack(command);
}

bool Session::DoNothing(commands::Command* command) {
  command->mutable_output()->set_consumed(true);
  if (RedisplayLiveConversion(
          command, command->input().type() == commands::Input::SEND_KEY &&
                       !context_->composer().HasShiftAscii())) {
    return true;
  }
  // Quick hack for zero query suggestion.
  // Caveats: Resetting converter causes b/8703702 on Windows.
  // Basically we should not *do* something in DoNothing.
  // TODO(komatsu): Fix this.
  if (context_->GetRequest().zero_query_suggestion() &&
      context_->converter().IsActive() &&
      (context_->state() == ImeContext::PRECOMPOSITION)) {
    context_->mutable_converter()->Reset();
    Output(command);
  }
  if (context_->state() & (ImeContext::COMPOSITION | ImeContext::CONVERSION)) {
    Output(command);
  }
  return true;
}

bool Session::CancelLastLearning(commands::Command* command) {
  if (context_->state() != ImeContext::PRECOMPOSITION) {
    return DoNothing(command);
  }

  // Bypass the retention preference only for this explicit command.  Preserve
  // the Undo snapshot so the user may still restore the text independently.
  RevertNagamochi(/*force=*/true);
  DiscardPendingDirectCommitLearning("explicit_cancel_last_learning",
                                     DirectRollback::kCancelLearning);
  DiscardPendingZenzFeedback("explicit_cancel_last_learning", true);
  if (ShouldRevertConverterOnUndo()) {
    context_->mutable_converter()->RevertCommit();
    // A subsequent text Undo must not revert the same learning a second time.
    undo_contexts_.back().revert_converter_on_undo = false;
  }

  command->mutable_output()->set_consumed(true);
  Output(command);
  return true;
}

bool Session::Revert(commands::Command* command) {
  if (context_->state() == ImeContext::PRECOMPOSITION) RevertNagamochi();
  DiscardPendingDirectCommitLearning(
      "revert_after_direct_commit_learning");
  DiscardPendingZenzFeedback("revert_after_pending_feedback");

  ClearPendingRerankedPreeditCommitAfterConvertCancel();

  if (context_->state() == ImeContext::PRECOMPOSITION) {
    if (context_->GetConfig().preserve_learning_on_commit_undo()) {
      context_->mutable_converter()->ConfirmLastCommitLearning();
    } else {
      context_->mutable_converter()->Revert();
    }
    return EchoBackAndClearUndoContext(command);
  }

  if (!(context_->state() &
        (ImeContext::COMPOSITION | ImeContext::CONVERSION))) {
    return DoNothing(command);
  }

  command->mutable_output()->set_consumed(true);
  ClearUndoContext();

  SetStateToPredompositionAndCancel(context_.get());
  ClearLiveConversionState();
  Output(command);
  return true;
}

bool Session::ResetContext(commands::Command* command) {
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  ClearSessionFeedback();
#endif
  ClearNagamochiHistory();
  DiscardMitsume();
  ConfirmPendingDirectCommitLearning(
      "reset_context_after_direct_commit_learning");
  ConfirmPendingZenzFeedback();

  ClearPendingRerankedPreeditCommitAfterConvertCancel();

  if (context_->state() == ImeContext::PRECOMPOSITION) {
    context_->mutable_converter()->Reset();
    return EchoBackAndClearUndoContext(command);
  }

  command->mutable_output()->set_consumed(true);
  ClearUndoContext();

  context_->mutable_converter()->Reset();

  SetStateToPredompositionAndCancel(context_.get());
  ClearLiveConversionState();
  Output(command);
  return true;
}

void Session::SetTable(std::shared_ptr<const composer::Table> table) {
  DiscardMitsume();
  if (!table) {
    return;
  }
  ClearUndoContext();
  context_->mutable_composer()->SetTable(std::move(table));
}

void Session::SetConfig(std::shared_ptr<const config::Config> config) {
  SetConfigInternal(std::move(config), false);
}

void Session::SetConfigSnapshot(std::shared_ptr<const config::Config> config,
                                bool entering_incognito) {
  DCHECK(config);
  const auto& previous = context_->GetConfig();
  const bool composing = context_->state() == ImeContext::COMPOSITION ||
                         context_->state() == ImeContext::CONVERSION;
  if (composing && (!previous.english_dictionary_sources().empty() ||
                    !config->english_dictionary_sources().empty())) {
    if (entering_incognito ||
        previous.enable_english_input_exceptions() !=
            config->enable_english_input_exceptions() ||
        previous.incognito_mode() != config->incognito_mode() ||
        previous.presentation_mode() != config->presentation_mode()) {
      // Policy transitions take effect now. A callback for the old reading
      // must not use a different rule set, even if the raw keys still match.
      if (live_conversion_pending_) {
        CancelPendingLiveConversion();
      } else if (pending_zenz_live_.pending) {
        CancelPendingZenzLiveCorrection(/*preserve_presentation=*/true);
      }
      if (context_->converter().CheckState(EngineConverterInterface::SUGGESTION)) {
        context_->mutable_converter()->Cancel();
      }
    } else if (config->enable_english_input_exceptions() &&
               !config->incognito_mode() && !config->presentation_mode()) {
      // A file may already have changed when an unrelated preference is
      // saved. Apply the new preferences, but retain this reading's rows.
      // Do the copy only on the settings path, never on ordinary key events.
      auto pinned = std::make_shared<config::Config>(*config);
      pinned->mutable_english_input_exceptions()->CopyFrom(
          previous.english_input_exceptions());
      if (pinned->english_dictionary_sources().empty()) {
        // Retain provenance after unlink so command candidates cannot export
        // these old rows. SessionHandler restores the saved links and rows.
        pinned->mutable_english_dictionary_sources()->CopyFrom(
            previous.english_dictionary_sources());
      }
      SetConfigInternal(std::move(pinned), true);
      StageEnglishDictionary(std::move(config));
      return;
    }
  }
  SetConfigInternal(std::move(config), true);
}

void Session::StageEnglishDictionary(
    std::shared_ptr<const config::Config> snapshot) {
  if (snapshot == staged_english_dictionary_) return;
  staged_english_dictionary_ = std::move(snapshot);
  suppressed_english_dictionary_.reset();
}

void Session::WithholdEnglishDictionary(
    std::shared_ptr<const config::Config> saved) {
  // An unlinked dictionary can still be pinned by the current reading or
  // an Undo snapshot. A pending generation alone is safe to replace.
  const auto& current = context_->GetConfig();
  const bool internal = &current == saved.get() ||
      (staged_english_dictionary_ == saved &&
       &current == suppressed_english_dictionary_.get());
  if (!current.english_dictionary_sources().empty() && !internal) {
    // Never commit a previously selected external spelling on the first
    // protected key. Keep the composer and its original keystrokes.
    if (context_->state() == ImeContext::CONVERSION) {
      CancelLiveConversionForEditing();
      if (context_->converter().IsActive()) {
        context_->mutable_converter()->Cancel();
      }
      SetSessionState(ImeContext::COMPOSITION, context_.get());
    }
    SetConfigSnapshot(std::move(saved), /*entering_incognito=*/true);
    return;
  }
  if (std::any_of(undo_contexts_.begin(), undo_contexts_.end(),
                  [&](const UndoEntry& entry) {
                    const auto& cfg = entry.context->GetConfig();
                    return !cfg.english_dictionary_sources().empty() &&
                           &cfg != saved.get() && &cfg != &current;
                  })) {
    ClearUndoContext();
  }
  if (staged_english_dictionary_ || !saved->english_dictionary_sources().empty()) {
    StageEnglishDictionary(std::move(saved));
  }
}

void Session::AdoptEnglishDictionary(const commands::Command& command) {
  if (!staged_english_dictionary_ ||
      (context_->state() != ImeContext::PRECOMPOSITION &&
       context_->state() != ImeContext::DIRECT)) {
    return;
  }
  // Preserve creation-time live suppression even after a per-key capability
  // override. Normalize once per adopted generation, never per keystroke.
  const auto& snapshot = staged_english_dictionary_;
  if ((suppress_live_conversion_ || snapshot->use_auto_conversion()) &&
      snapshot->use_live_conversion() && !suppressed_english_dictionary_) {
    auto normalized = std::make_shared<config::Config>(*snapshot);
    normalized->set_use_live_conversion(false);
    suppressed_english_dictionary_ = std::move(normalized);
  }
  const auto& effective = suppressed_english_dictionary_
                              ? suppressed_english_dictionary_
                              : snapshot;
  if (effective.get() == &context_->GetConfig()) return;

  // Changing the index is not a settings edit. Keep the Undo stack and
  // learning ledger, but retire all delayed work from the previous reading.
  DiscardMitsume();
  ClearLiveConversionState();
  context_->SetConfigSnapshot(effective);
  UpdatePreferences(&command);
}

void Session::InvalidateLocalWork() {
  // A detached ImeContext also owns the config and request from its creation.
  // Drop the candidate IDs and their owner together, even on a local miss.
  if (live_conversion_from_composition_ &&
      (context_->converter().HasLocalLexiconView() ||
       pending_zenz_live_.local_view)) {
    CancelLiveConversionForEditing();
    ClearLiveConversionState();
  } else if (pending_zenz_live_.local_view) {
    CancelPendingZenzLiveCorrection();
  }
  if (context_->converter().HasLocalLexiconView() &&
      context_->converter().CheckState(EngineConverterInterface::SUGGESTION |
                                       EngineConverterInterface::PREDICTION)) {
    context_->mutable_converter()->Cancel();
    if (context_->state() == ImeContext::CONVERSION) {
      SetSessionState(ImeContext::COMPOSITION, context_.get());
    }
  }
  ClearLiveSuggestions();
  composition_holds_passive_suggestion_ = false;
}

void Session::ClearLiveSuggestions() {
  pending_live_conversion_suggestion_candidate_window_.Clear();
  pending_live_conversion_suggestion_context_.reset();
  pending_live_conversion_holds_passive_suggestion_ = false;
  live_conversion_suggestion_candidate_window_.Clear();
  live_conversion_suggestion_context_.reset();
  live_conversion_holds_passive_suggestion_ = false;
  if (deferred_zenz_live_presentation_) {
    auto& deferred = *deferred_zenz_live_presentation_;
    deferred.previous_live_suggestion_candidate_window.Clear();
    deferred.previous_live_suggestion_context.reset();
  }
}

// Discard IDs together with their owner, without cancelling the preedit or
// timer. A rearmed callback may omit the field context. Keep only the veto
// for this reservation, never for the next reading.
void Session::SuppressLiveSuggestions() {
  ClearLiveSuggestions();
  if (live_conversion_pending_) {
    pending_live_conversion_input_.mutable_context()->set_suppress_suggestion(
        true);
  }
}

namespace {
mitsume::Model SelectedMitsumeModel(const config::Config& cfg) {
  return cfg.mitsume_model() == config::Config::MITSUME_MEDIUM
             ? mitsume::Model::kMedium
             : mitsume::Model::kNano;
}
}  // namespace

void Session::SetConfigInternal(std::shared_ptr<const config::Config> config,
                                bool immutable_snapshot) {
  DiscardMitsume();
  DCHECK(config);
  if (config->incognito_mode()) candidate_writes_blocked_ = true;
  // A policy change supersedes any file-only update waiting for the next
  // composition. Never let an old generation restore the previous policy.
  staged_english_dictionary_.reset();
  suppressed_english_dictionary_.reset();
  if (immutable_snapshot && !config->english_dictionary_sources().empty()) {
    staged_english_dictionary_ = config;
  }
  if (nagamochi::kDesktop &&
      (!config->use_nagamochi_history() || config->incognito_mode() ||
       config->presentation_mode() ||
       config->history_learning_level() != config::Config::DEFAULT_HISTORY)) {
    ClearNagamochiHistory();
  }
  const auto& previous = context_->GetConfig();
  // Both automatic and explicit requests already own their sanitized prompt.
  // Revocation must survive restoring the original settings before the
  // next callback. Only automatic requests have a minimum reading length.
  // The four legacy conditions are embedded in v1 prompts, never in v2.
  if (pending_zenz_live_.pending) {
    const auto& pending = pending_zenz_live_;
    const bool stale_conditions =
        !nagamochi::kDesktop &&
        (previous.zenz_live_correction_profile() !=
             config->zenz_live_correction_profile() ||
         previous.zenz_live_correction_topic() !=
             config->zenz_live_correction_topic() ||
         previous.zenz_live_correction_style() !=
             config->zenz_live_correction_style() ||
         previous.zenz_live_correction_settings() !=
             config->zenz_live_correction_settings());
    const uint32_t minimum = GetZenzLiveCorrectionMinKeyLength(*config);
    if (stale_conditions ||
        (!pending.forced && minimum > GetZenzLiveCorrectionMinKeyLength(previous) &&
         Util::CharsLen(pending.key) < minimum) ||
        Util::CharsLen(pending.left_context) >
            GetZenzLiveCorrectionLeftContextLength(*config) ||
        Util::CharsLen(pending.right_context) >
            GetZenzLiveCorrectionRightContextLength(*config)) {
      CancelPendingZenzLiveCorrection(/*preserve_presentation=*/true);
    }
  }
#if defined(__linux__) && !defined(__ANDROID__)
  // Revoke automatic work at the settings transition, including requests
  // with no history, glossary or surrounding text. A later re-enable cannot
  // revive a queued timer or response. Manual correction is independent.
  if (pending_zenz_live_.pending && !pending_zenz_live_.forced &&
      AutomaticZenzEnabled(previous) && !AutomaticZenzEnabled(*config)) {
    CancelPendingZenzLiveCorrection(/*preserve_presentation=*/true);
  }
#endif
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  // Applying the setting must revoke an in-progress reading even when a
  // second settings update restores the old value before the next key.
  if (config->incognito_mode()) RevokeIncognitoContext();
  if (!RankingAndFeedbackAllowed(*config)) ai_restrictions_.ranking = true;
  if (!HasFeedbackScope(*config) ||
      previous.use_linux_profile_feedback() != config->use_linux_profile_feedback() ||
      !RankingAndFeedbackAllowed(*config)) {
    ClearSessionFeedback();
  } else if (!config->use_zenz_feedback_recording() &&
             pending_zenz_feedback_.action ==
                 PendingZenzFeedback::Action::kCompareFinalCommit) {
    // Changing automatic recording must not delete explicit manual blocks,
    // or allow a pending comparison to write once recording is off.
    pending_zenz_feedback_ = PendingZenzFeedback();
  }
#endif
  if (nagamochi::kDesktop &&
      (previous.use_nagamochi_history() != config->use_nagamochi_history() ||
       previous.use_nagamochi_reference_text() !=
           config->use_nagamochi_reference_text() ||
       (pending_zenz_live_.uses_reference_text &&
        (previous.nagamochi_reference_text() != config->nagamochi_reference_text() ||
         config->incognito_mode() || config->presentation_mode())))) {
    CancelPendingZenzLiveCorrection(/*preserve_presentation=*/true);
  }
  ClearUndoContext();
  CancelLiveBackspace();
  if (context_->composer().HasShiftAscii() &&
      (!config->use_live_conversion() ||
       config->commit_live_conversion_on_shift_ascii_input() !=
           previous.commit_live_conversion_on_shift_ascii_input())) {
    CancelLiveConversionForEditing();
    ClearLiveConversionState();
  }
  if (config->use_auto_conversion() || suppress_live_conversion_) {
    // Keep the shared user config unchanged. Also protect callers that
    // supply a Config directly instead of using ConfigHandler's normalization.
    if (config->use_live_conversion()) {
      auto normalized = std::make_shared<config::Config>(*config);
      normalized->set_use_live_conversion(false);
      config = std::move(normalized);
      if (staged_english_dictionary_) suppressed_english_dictionary_ = config;
    }
    // A settings change must invalidate existing automatic live work, not
    // just prevent scheduling new work. Keep ordinary/manual conversion.
    if (live_conversion_pending_ ||
        (live_conversion_active_ && live_conversion_from_composition_)) {
      CancelLiveConversionForEditing();
      ClearLiveConversionState();
    }
  }
  mitsume_model_available_ = mitsume_worker_ &&
      config->use_mitsume_unified_ranking() &&
      mitsume_worker_->IsModelAvailable(SelectedMitsumeModel(*config));
  if (config.get() != &context_->GetConfig()) InvalidateLocalWork();
  if (immutable_snapshot) {
    context_->SetConfigSnapshot(std::move(config));
  } else {
    context_->SetConfig(std::move(config));
  }
}

void Session::SetRequest(std::shared_ptr<const commands::Request> request) {
  DiscardMitsume();
  DCHECK(request);
  if (request->is_incognito_mode()) {
    candidate_writes_blocked_ = true;
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
    RevokeIncognitoContext();
    ClearSessionFeedback();
#endif
    ClearNagamochiHistory();
    if (pending_zenz_live_.uses_reference_text) {
      CancelPendingZenzLiveCorrection(/*preserve_presentation=*/true);
    }
  }
  ClearUndoContext();
  if (request.get() != &context_->GetRequest()) InvalidateLocalWork();
  context_->SetRequest(std::move(request));
}

void Session::SetKeyMapManager(
    std::shared_ptr<const mozc::keymap::KeyMapManager> key_map_manager) {
  DCHECK(key_map_manager);
  context_->SetKeyMapManager(key_map_manager);
}

bool Session::GetStatus(commands::Command* command) {
  OutputMode(command);
  return true;
}

bool Session::RequestConvertReverse(commands::Command* command) {
  if (context_->state() != ImeContext::PRECOMPOSITION &&
      context_->state() != ImeContext::DIRECT) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);
  Output(command);

  // Fill callback message.
  commands::SessionCommand* session_command =
      command->mutable_output()->mutable_callback()->mutable_session_command();
  session_command->set_type(commands::SessionCommand::CONVERT_REVERSE);
  return true;
}

bool Session::RequestReconvertSelectionOrInsertSpace(
    commands::Command* command) {
  if (context_->state() != ImeContext::PRECOMPOSITION) {
    return DoNothing(command);
  }

#if defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
  // GTK can report a caret for a real selection. Missing or stale client
  // vetoes are never permission to insert. Even constructing the fallback
  // would clear Undo and finalize pending learning. Dedicated space
  // commands continue to work independently of this binding.
  command->mutable_output()->set_consumed(true);
  OutputMode(command);
#else
  // Once a physical Space has been reserved, some clients cannot deliver
  // a pass-through key. Keep the explicit fallback for those clients.
  const bool inserted =
      IsFullWidthInsertSpace(command->input())
          ? InsertSpaceFullWidth(command)
          : InsertSpaceHalfWidth(command, /*allow_pass_through=*/false);
  if (!inserted) return false;
#endif

  commands::SessionCommand* session_command =
      command->mutable_output()->mutable_callback()->mutable_session_command();
  session_command->set_type(
      commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
  return true;
}

bool Session::ConvertReverse(commands::Command* command) {
  ConversionDeadline deadline;
#if defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
  // Leave room for publication and IPC before the Linux selection client
  // abandons its reply at three seconds. Neither lookup gets a new budget.
  deadline.limit = ConversionDeadline::Clock::now() + std::chrono::seconds(2);
#endif
  return ConvertReverseUntil(command, deadline);
}

bool Session::ConvertReverseUntil(commands::Command* command,
                                  ConversionDeadline deadline) {
  if (context_->state() != ImeContext::PRECOMPOSITION &&
      context_->state() != ImeContext::DIRECT) {
    return DoNothing(command);
  }

  // A refusal acknowledges the selection key but cannot authorize an
  // edit, pop a pending result or resume a suspended key sequence.
  auto refuse = [&] {
    if (command_sequence_waits_for_reconversion_) {
      ++command_sequence_generation_;
      pending_command_sequence_.clear();
      pending_command_sequence_key_.clear();
      command_sequence_waits_for_reconversion_ = false;
    }
    command->clear_output();
    // Match a no-op in precomposition. Reporting a fresh mode or status
    // here would be indistinguishable from an actual mode change.
    command->mutable_output()->set_consumed(true);
    return true;
  };

  AdoptEnglishDictionary(*command);
  const std::string& composition = command->input().command().text();

  // Validate before requesting reverse conversion
  if (!Util::IsValidUtf8(composition)) {
    DLOG(INFO) << "Input is not valid text as utf8";
    return refuse();
  }
  for (ConstChar32Iterator iter(composition); !iter.Done(); iter.Next()) {
    if (!Util::IsAcceptableCharacterAsCandidate(iter.Get())) {
      DLOG(INFO)
          << "Input contains characters not suitable for reverse conversion";
      return refuse();
    }
  }

  std::string reading;
  if (deadline.Expired() ||
      !context_->mutable_converter()->GetReadingText(composition, &reading,
                                                     deadline) ||
      deadline.Expired()) {
    return refuse();
  }

  // A visible preedit authorizes the client to replace the entire selection.
  // Never convert just the prefix that fit in the composer. The reading can
  // expand independently of the source byte count. Keep the current composer
  // and undo history intact until the complete reading has been converted.
  // Convert mutates both the composer view and the converter's candidates.
  // Work on a detached context so a failed or late solve cannot clear the
  // live converter's previous state, even when a rewriter already ran.
  auto draft = std::make_unique<ImeContext>(*context_);
  composer::Composer& staged = *draft->mutable_composer();
  staged.Reset();
  if (reading.empty() || !staged.InsertCharacterPreedit(reading) ||
      staged.Empty()) {
    return refuse();
  }
  // Keep source_text for reverse-specific normalization, learning and
  // rewriter policies even when there is nothing to restore on Cancel.
  staged.set_source_text(
      composition, command->input().command().reconversion_source_retained());
  ConversionPreferences preferences =
      draft->converter().conversion_preferences();
  preferences.deadline = deadline;
  if (deadline.Expired() ||
      !draft->mutable_converter()->Convert(staged, preferences) ||
      deadline.Expired()) {
    return refuse();
  }
  // As with manual re-conversion, Clone deliberately leaves rollback
  // ownership on the source until the complete draft is accepted.
  if (!context_->mutable_converter()
           ->TransferExternalConversionLearningOwnershipTo(
               draft->mutable_converter())) {
    return refuse();
  }
  context_ = std::move(draft);
  ClearUndoContext();

  command->mutable_output()->set_consumed(true);

  SetSessionState(ImeContext::CONVERSION, context_.get());
  context_->mutable_converter()->SetCandidateListVisible(true);
  Output(command);
  if (command_sequence_waits_for_reconversion_ &&
      !pending_command_sequence_.empty()) {
    command->mutable_output()->set_command_sequence_resume_generation(
        command_sequence_generation_);
  }
  return true;
}

bool Session::RequestUndo(commands::Command* command) {
  // This only requests a platform callback.  The platform may decline or be
  // unable to delete committed text, so reversible learning is left intact
  // until Undo() actually accepts the request.
  if (!(context_->state() &
        (ImeContext::PRECOMPOSITION | ImeContext::CONVERSION |
         ImeContext::COMPOSITION))) {
    return DoNothing(command);
  }

  // If undo context is empty, echoes back the key event so that it can be
  // handled by the application. b/5553298
  if (context_->state() == ImeContext::PRECOMPOSITION && !HasUndoContext()) {
    return EchoBack(command);
  }

  command->mutable_output()->set_consumed(true);
  Output(command);

  // The platform may return UNDO without the original field restrictions.
  if (HasUndoContext() && undo_contexts_.back().live_conversion &&
      SuppressSuggestion(command->input())) {
    undo_contexts_.back().live_conversion->suppress_suggestions = true;
  }

  // Fill callback message.
  commands::SessionCommand* session_command =
      command->mutable_output()->mutable_callback()->mutable_session_command();
  session_command->set_type(commands::SessionCommand::UNDO);
  return true;
}

bool Session::Undo(commands::Command* command) {
  if (!(context_->state() &
        (ImeContext::PRECOMPOSITION | ImeContext::CONVERSION |
         ImeContext::COMPOSITION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);

  // A redundant Undo must not re-emit invalidated IDs via FillOutput.
  if (!HasUndoContext() && context_->converter().HasLocalLexiconView() &&
      context_->converter().CheckState(EngineConverterInterface::SUGGESTION |
                                       EngineConverterInterface::PREDICTION) &&
      !CurrentSuggestion(*context_, &command->input())) return DoNothing(command);
  // Check the undo context
  if (!HasUndoContext()) {
    if (RedisplayLiveConversion(command, /*rearm=*/false)) return true;
    // Preserve the preedit/candidate presentation for a redundant Undo, but
    // do not reset the converter or any reversible learning state.  Unlike
    // DoNothing(), FillOutput() does not consume the converter's output.
    OutputMode(command);
    if (context_->state() == ImeContext::COMPOSITION ||
        context_->state() == ImeContext::CONVERSION) {
      context_->converter().FillOutput(context_->composer(),
                                       command->mutable_output());
      MaybeUpdateCandidateActionFooter(command->mutable_output());
    }
    return true;
  }

  size_t result_size = 0;
  int32_t cursor_offset = 0;
  if (context_->output().has_result()) {
    // Check the client's capability
    if (!(context_->client_capability().text_deletion() &
          commands::Capability::DELETE_PRECEDING_TEXT)) {
      // DoNothing() may reset an active zero-query converter; do not touch
      // reversible learning when the client cannot delete the committed text.
      OutputMode(command);
      return true;
    }
    result_size = Util::CharsLen(context_->output().result().value());
    cursor_offset = context_->output().result().cursor_offset();
  }

  // Validate before mutating any of the learning ledgers or undo snapshots.
  // A failed Undo (e.g. DELETE_PRECEDING_TEXT not supported by the client)
  // must not leave the committed text visible with its learning deleted.
  DiscardPendingDirectCommitLearning(
      "undo_command_after_direct_commit_learning", DirectRollback::kUndo);
  DiscardPendingZenzFeedback("undo_command_after_pending_feedback");
  ClearPendingRerankedPreeditCommitAfterConvertCancel();

  // Roll back converter learning only for commit paths that actually used the
  // converter. Pending-display Submit commits a visible string directly and
  // therefore has no converter learning to revert.
  if (ShouldRevertConverterOnUndo()) {
    if (context_->GetConfig().preserve_learning_on_commit_undo()) {
      context_->mutable_converter()->ConfirmLastCommitLearning();
    } else {
      context_->mutable_converter()->RevertCommit();
    }
  }

  if (!context_->GetConfig().preserve_learning_on_commit_undo()) {
    nagamochi_history_.Undo(undo_contexts_.back().nagamochi_commit);
    if (zenz_live_corrector_) zenz_live_corrector_->CancelPreparation();
  }
  nagamochi_last_commit_ = 0;
  PopUndoContext();
#if defined(__linux__) && !defined(__ANDROID__)
  // The undo command was checked against the post-commit context. Recheck
  // its focus against the restored reading before rearming a live timer.
  if (context_->state() == ImeContext::COMPOSITION ||
      context_->state() == ImeContext::CONVERSION) {
    PrepareNagamochi(command->input());
  }
#endif

  if (result_size > 0) {
    commands::DeletionRange* range =
        command->mutable_output()->mutable_deletion_range();
    range->set_offset(-(static_cast<int32_t>(result_size) + cursor_offset));
    range->set_length(result_size);
  }

  if (!RedisplayLiveConversion(command, /*rearm=*/true)) Output(command);
  return true;
}

#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
void Session::PublishSuggestionPage(commands::Command* command) {
  // Live conversion can replace Output()'s candidate list with a detached
  // suggestion. Bind the final page only, never an intermediate or a preview.
  const auto& window = command->output().candidate_window();
  if (!IsPassiveLiveSuggestionCandidateWindow(window)) return;
  auto* page = command->mutable_output()->mutable_candidate_window();
  page->clear_candidate_page_generation();
  const auto& start = context_->client_context();
  if (!start.has_revision() || !start.has_is_private_input() ||
      !CanEditCandidateData() || context_->GetConfig().presentation_mode() ||
      (context_->state() != ImeContext::COMPOSITION &&
       !live_conversion_pending_ && !live_conversion_active_)) {
    return;
  }
  const uint64_t generation = NextCandidatePage();
  if (!generation) return;
  for (const auto& row : window.candidate()) {
    if (row.has_id() && !row.value().empty()) {
      displayed_suggestion_ids_.push_back(row.id());
    }
  }
  if (!displayed_suggestion_ids_.empty()) {
    page->set_candidate_page_generation(generation);
  }
}
#endif

const commands::CandidateWindow& Session::LiveSuggestionWindow() const {
  return live_conversion_pending_
             ? pending_live_conversion_suggestion_candidate_window_
             : live_conversion_suggestion_candidate_window_;
}

// A candidate ID is local to the cloned converter that produced the list.
// Validate the same list for redisplay, focus, clicks and keyboard selection.
const ImeContext* Session::VerifiedLiveSuggestion(const commands::Input* event,
                                                  std::optional<int> id) const {
  if (!live_conversion_pending_ && !live_conversion_active_) return nullptr;
  if (event && SuppressSuggestion(*event)) return nullptr;
  const auto& window = LiveSuggestionWindow();
  const auto& owner = live_conversion_pending_
                          ? pending_live_conversion_suggestion_context_
                          : live_conversion_suggestion_context_;
  if (!owner || !IsPassiveLiveSuggestionCandidateWindow(window) ||
      !CurrentSuggestion(*owner, event) ||
      !owner->converter().CheckState(EngineConverterInterface::SUGGESTION) ||
      owner->composer().GetQueryForConversion() !=
          context_->composer().GetQueryForConversion()) {
    return nullptr;
  }
  if (id && std::none_of(
                window.candidate().begin(), window.candidate().end(),
                [&](const auto& c) { return c.has_id() && c.id() == *id; })) {
    return nullptr;
  }

  commands::Output snapshot;
  owner->converter().FillOutput(owner->composer(), &snapshot);
  return HaveSamePassiveSuggestionCandidates(window,
                                             snapshot.candidate_window())
             ? owner.get()
             : nullptr;
}

bool Session::SelectCandidateInternal(commands::Command* command) {
  // If the current state is not conversion, composition or
  // precomposition, the candidate window should not be shown.  (On
  // composition or precomposition, the window is able to be shown as
  // a suggestion window).
  if (!(context_->state() & (ImeContext::CONVERSION | ImeContext::COMPOSITION |
                             ImeContext::PRECOMPOSITION))) {
    return false;
  }
  if (!command->input().has_command() || !command->input().command().has_id()) {
    LOG(WARNING) << "input.command or input.command.id did not exist.";
    return false;
  }
  // Passive live suggestions belong to a cloned ImeContext, not the real
  // converter.  Candidate IDs are local to their owning candidate list.  Never
  // resolve a displayed suggestion ID against the hidden real converter.
  if (live_conversion_pending_ || live_conversion_active_) {
    const auto* suggestion_context = VerifiedLiveSuggestion(
        &command->input(), command->input().command().id());
    if (!suggestion_context) return false;

    auto focused_context = std::make_unique<ImeContext>(*suggestion_context);
    if (!focused_context->mutable_converter()
             ->FocusSuggestionCandidateWithoutPrediction(
                 command->input().command().id())) {
      return false;
    }
    if (HasVisibleZenzLiveCorrection()) {
      SetPendingZenzFeedbackRejected(
          "candidate_selection_after_zenz", ZenzOverride::kPrediction);
    }
    ClearLiveConversionState();
    context_ = std::move(focused_context);
    command->mutable_output()->set_consumed(true);
    SetSessionState(ImeContext::CONVERSION, context_.get());
    return true;
  }

  if (!context_->converter().IsActive()) {
    LOG(WARNING) << "converter is not active. (no candidates)";
    return false;
  }

  if (!CheckPrediction(command->input()) ||
      (context_->converter().CheckState(EngineConverterInterface::SUGGESTION) &&
       !CurrentSuggestion(*context_, &command->input()))) {
    return false;
  }
  // A candidate ID from the visible SUGGESTION list must be resolved
  // against that very list, not against a newly generated PREDICTION list.
  // FocusSuggestionCandidateWithoutPrediction also retains the provenance
  // needed when the later commit uses EngineConverter::Commit().
  if (context_->converter().CheckState(EngineConverterInterface::SUGGESTION)) {
    if (!context_->mutable_converter()
             ->FocusSuggestionCandidateWithoutPrediction(
                 command->input().command().id())) {
      return false;
    }
  } else {
    context_->mutable_converter()->CandidateMoveToId(
        command->input().command().id(), context_->composer());
  }
  command->mutable_output()->set_consumed(true);
  SetSessionState(ImeContext::CONVERSION, context_.get());

  return true;
}

void Session::ObserveCandidatePrivacy(const commands::Input& input) {
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
  // TEST_SEND_KEY never enters here. Commands and later keys may remove
  // permission, but an omitted context cannot make a private reading public.
  if (input.type() == commands::Input::SEND_KEY &&
      (context_->state() == ImeContext::PRECOMPOSITION ||
       context_->state() == ImeContext::DIRECT)) {
    candidate_writes_blocked_ = false;
  }
  const auto& now = input.context();
  if (now.is_private_input() ||
      now.input_field_type() != commands::Context::NORMAL ||
      context_->composer().GetInputFieldType() != commands::Context::NORMAL ||
      input.config().incognito_mode() || context_->GetConfig().incognito_mode() ||
      context_->GetRequest().is_incognito_mode()) {
    candidate_writes_blocked_ = true;
  }
#endif
}

bool Session::CanEditCandidateData() const {
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
  const auto& start = context_->client_context();
  return !candidate_writes_blocked_ && !start.is_private_input() &&
         start.input_field_type() == commands::Context::NORMAL &&
         context_->composer().GetInputFieldType() == commands::Context::NORMAL &&
         !context_->GetConfig().incognito_mode() &&
         !context_->GetRequest().is_incognito_mode();
#else
  return true;
#endif
}

bool Session::MatchesCandidateAction(
    const commands::SessionCommand& action) const {
  if (!CanEditCandidateData() || context_->state() != ImeContext::CONVERSION ||
      !context_->converter().CheckState(EngineConverterInterface::CONVERSION) ||
      !action.has_id() || !action.has_text() || action.text().empty() ||
      !action.has_pin_reading() || context_->GetConfig().incognito_mode() ||
      context_->composer().GetInputFieldType() == commands::Context::PASSWORD ||
      live_conversion_pending_ || live_conversion_active_) {
    return false;
  }
  const bool hide =
      action.type() == commands::SessionCommand::SUPPRESS_CANDIDATE;
  if (hide &&
      (action.id() < 0 || !action.candidate_page_generation() ||
       action.candidate_page_generation() != candidate_page_generation_)) {
    return false;
  }

  // Do not infer the reading from a candidate ID. IDs are transient and
  // detached Zenz suggestions can reuse the same integer in another context.
  std::vector<std::string> keys;
  if (!context_->converter().GetConversionSegmentKeys(&keys) ||
      keys.size() != 1 || keys[0].empty() ||
      keys[0] != action.pin_reading()) {
    return false;
  }

  commands::Output snapshot;
  context_->converter().FillOutput(context_->composer(), &snapshot);
  if (!snapshot.has_candidate_window() ||
      snapshot.candidate_window().category() != commands::CONVERSION) {
    return false;
  }
  for (const auto& candidate : snapshot.candidate_window().candidate()) {
    if (candidate.has_id() && candidate.id() == action.id() &&
        candidate.value() == action.text()) {
      // pin_eligible also verifies the underlying candidate key, excludes
      // groups, commands and meta candidates and requires a single segment.
      return !hide || (candidate.pin_eligible() && !candidate.pinned() &&
                       candidate.annotation().suppressible() &&
                       !candidate.annotation().deletable());
    }
  }
  return false;
}

bool Session::UpdatePinnedCandidate(commands::Command* command, bool pin) {
  const auto& action = command->input().command();
  if (!MatchesCandidateAction(action)) return DoNothing(command);
  const auto& reading = action.pin_reading();

  // The renderer's identity match alone cannot distinguish normal, meta,
  // command, or multi-segment candidates. Reject ineligible pins BEFORE any
  // persistent write; leave a previous valid pin for this reading intact.
  if (pin && !context_->converter().CanPinCandidate(
                 action.id(), reading, action.text())) {
    LOG(WARNING) << "[mozkey-pin] rejected: candidate is not promotable";
    return DoNothing(command);
  }

  engine::PinnedCandidateStore& store =
      engine::PinnedCandidateStore::Instance();
  const bool saved = pin ? store.Pin(reading, action.text())
                         : store.Unpin(reading, action.text());
  if (!saved) {
    LOG(WARNING) << "[mozkey-pin] rejected: store write or conditional unpin failed";
    return DoNothing(command);
  }
  // A successful pin should be visible immediately. Move the in-memory
  // candidate to the top without issuing a new conversion (or changing the
  // user's stored history). On unpin, clear its marker now and let the next
  // conversion compute ordinary ranking again.
  if (pin && !context_->mutable_converter()->PromotePinnedCandidate(
                 action.id(), reading, action.text())) {
    LOG(WARNING) << "[mozkey-pin] persisted but in-place promotion unavailable";
  }
  command->mutable_output()->set_consumed(true);
  Output(command);
  return true;
}

bool Session::SelectCandidate(commands::Command* command) {
  if (!SelectCandidateInternal(command)) {
    return DoNothing(command);
  }
  Output(command);
  return true;
}

bool Session::CommitCandidate(commands::Command* command) {
  if (!(context_->state() & (ImeContext::COMPOSITION | ImeContext::CONVERSION |
                             ImeContext::PRECOMPOSITION))) {
    return false;
  }
  const commands::Input& input = command->input();
  if (!input.has_command() || !input.command().has_id()) {
    LOG(WARNING) << "input.command or input.command.id did not exist.";
    return false;
  }

  const bool submit_passive_live_suggestion =
      live_conversion_active_ || live_conversion_pending_;
  const auto* suggestion_context =
      submit_passive_live_suggestion
          ? VerifiedLiveSuggestion(&input, input.command().id())
          : context_.get();
  if (!suggestion_context) return DoNothing(command);

  if (!submit_passive_live_suggestion &&
      !context_->converter().IsActive()) {
    LOG(WARNING) << "converter is not active. (no candidates)";
    return false;
  }
  if (!submit_passive_live_suggestion &&
      (context_->state() & ImeContext::CONVERSION)) {
    if (!CheckPrediction(input)) return DoNothing(command);
    command->mutable_output()->set_consumed(true);
    PushUndoContext();
    context_->mutable_converter()->CandidateMoveToId(input.command().id(),
                                                     context_->composer());
    CommitHeadToFocusedSegmentsInternal(input.context());
  } else {
    const auto& source = *suggestion_context;
    if (!source.converter().CheckState(EngineConverterInterface::SUGGESTION) ||
        (!submit_passive_live_suggestion && !CurrentSuggestion(source, &input))) {
      return DoNothing(command);
    }
    // Like CommitFirstSuggestion, commit the displayed ID on a detached
    // converter. A rejected commit must not publish a new owner or Undo.
    auto committed = std::make_unique<ImeContext>(source);
    size_t consumed_key_size = 0;
    if (!committed->mutable_converter()->CommitSuggestionById(
            input.command().id(), committed->composer(), input.context(),
            &consumed_key_size)) {
      return DoNothing(command);
    }
    if (!submit_passive_live_suggestion &&
        !context_->mutable_converter()
             ->TransferExternalConversionLearningOwnershipTo(
                 committed->mutable_converter())) {
      committed->mutable_converter()->RevertCommit();
      return DoNothing(command);
    }
    command->mutable_output()->set_consumed(true);
    if (submit_passive_live_suggestion) {
      PushLiveSuggestionUndoContext(input, /*by_id=*/true);
    } else {
      // Ownership was transferred above. Reuse the unmodified context for
      // Undo instead of deep-copying the same candidate list a second time.
      PushUndoSnapshot(std::move(context_));
    }
    context_ = std::move(committed);
    if (consumed_key_size < context_->composer().GetLength()) {
      context_->mutable_composer()->DeleteRange(0, consumed_key_size);
      MoveCursorToEndInternal(command, false);
      *context_->mutable_output() = command->output();
      return true;
    }
  }

  return FinishCandidateCommit(command);
}

bool Session::FinishCandidateCommit(commands::Command* command) {
  if (!context_->converter().IsActive()) {
    // If the converter is not active (ie. the segment size was one.),
    // the state should be switched to precomposition.
    SetSessionState(ImeContext::PRECOMPOSITION, context_.get());

    // Get suggestion if zero_query_suggestion is set.
    // zero_query_suggestion is usually set where the client is a
    // mobile.
    if (context_->GetRequest().zero_query_suggestion()) {
      Suggest(command->input());
    }
  }
  Output(command);
  // Copy the previous output for Undo.
  *context_->mutable_output() = command->output();
  return true;
}

bool Session::HighlightCandidate(commands::Command* command) {
  if (!SelectCandidateInternal(command)) {
    return false;
  }
  context_->mutable_converter()->SetCandidateListVisible(true);
  Output(command);
  return true;
}

bool Session::MaybeSelectCandidate(commands::Command* command,
                                   bool allow_commit) {
  if (!CheckPrediction(command->input())) return false;
  if (context_->state() != ImeContext::CONVERSION) {
    return false;
  }
  // When using special romaji table (== The key event is from a virtual
  // keyboard), don't consume it as a shortcut selection operation.
  if (context_->GetRequest().special_romanji_table() !=
      commands::Request::DEFAULT_TABLE) {
    return false;
  }

  // Note that SHORTCUT_ASDFGHJKL should be handled even when the CapsLock is
  // enabled. This is why we need to normalize the key event here.
  // See b/5655743.
  commands::KeyEvent normalized_keyevent;
  KeyEventUtil::NormalizeModifiers(command->input().key(),
                                   &normalized_keyevent);

  const char shortcut = static_cast<char>(normalized_keyevent.key_code());
  const size_t page_size =
      command->input().context().app_owned_candidate_page_size();
  auto* converter = context_->mutable_converter();
  const bool commit =
      allow_commit && context_->GetConfig().commit_on_candidate_shortcut() &&
      converter->CheckState(EngineConverterInterface::CONVERSION);

  // Selection mutates the focused candidate and may move the viewport.
  // Take a snapshot only for bound keys, and publish it only after success.
  std::unique_ptr<ImeContext> before;
  if (commit) {
    if (normalized_keyevent.key_code() > 0x7f ||
        !converter->CandidateShortcutIndex(shortcut).has_value()) {
      return false;
    }
    before = std::make_unique<ImeContext>(*context_);
  }
  const bool selected = converter->CandidateMoveToShortcut(shortcut, page_size);
  if (selected) {
    ClearPendingRerankedPreeditCommitAfterConvertCancel();
  } else if (!commit) {
    return false;
  }
  // Consume an assigned but empty row without committing or recording Undo.
  if (!selected || !commit ||
      !converter->CanCommitShortcutSelection(
          page_size, before->converter().ShowingChildPanel())) {
    Output(command);
    return true;
  }

  PushUndoSnapshot(std::move(before));
  CommitHeadToFocusedSegmentsInternal(command->input().context());
  if (converter->CheckState(EngineConverterInterface::CONVERSION)) {
    // The converter has already rebuilt the list for the next segment.
    converter->SetCandidateListVisible(true);
  }
  return FinishCandidateCommit(command);
}

void Session::CancelPendingLiveConversion() {
  if (IsLiveBackspacePending()) pending_live_conversion_presentation_.reset();
  ++live_conversion_generation_;
  live_conversion_pending_ = false;
  pending_live_conversion_generation_ = 0;
  pending_live_conversion_key_.clear();
  pending_live_conversion_input_.Clear();
  pending_live_conversion_suggestion_candidate_window_.Clear();
  pending_live_conversion_suggestion_context_.reset();
  pending_live_conversion_holds_passive_suggestion_ = false;
  CancelPendingZenzLiveCorrection();
}

void Session::ClearLiveConversionState() {
  ++live_conversion_generation_;

  live_conversion_active_ = false;

  live_conversion_from_composition_ = false;
  manual_zenz_commit_on_next_input_ = false;
  live_conversion_pending_ = false;
  pending_live_conversion_generation_ = 0;
  pending_live_conversion_key_.clear();
  pending_live_conversion_input_.Clear();
  ClearLiveSuggestions();

  live_conversion_key_.clear();
  live_conversion_preedit_.clear();
  live_conversion_value_.clear();
  previous_live_prefix_ = {};
  live_conversion_preedit_output_.Clear();
  pending_live_conversion_presentation_.reset();
  live_conversion_protected_spans_.clear();
  ClearZenzLiveCorrectionState();
}

void Session::CancelLiveConversionForEditing() {
  manual_zenz_commit_on_next_input_ = false;
  if (HasDeferredZenzLivePresentation()) {
    RestoreDeferredZenzLivePresentationForEditing();
    pending_live_conversion_presentation_.reset();
    return;
  }

  pending_live_conversion_presentation_.reset();
  CancelPendingLiveConversion();
  ClearZenzLiveCorrectionState();

  if (!live_conversion_active_) {
    return;
  }

  live_conversion_active_ = false;

  live_conversion_from_composition_ = false;
  SetSessionState(ImeContext::COMPOSITION, context_.get());
  context_->mutable_converter()->Cancel();
}

namespace {
bool IsPassiveLiveSuggestionCandidateWindow(
    const commands::CandidateWindow& candidate_window) {
  return candidate_window.has_category() &&
         candidate_window.category() == commands::SUGGESTION &&
         candidate_window.candidate_size() > 0 &&
         !candidate_window.has_focused_index();
}

constexpr size_t kMaxPendingRomanLengthForSuggestionRefresh = 2;

bool ShouldHoldSuggestionForPendingRoman(
    const composer::Composer& composer) {
  const size_t pending_length = composer.GetPendingRomanInputLength();
  if (pending_length == 0) {
    return false;
  }

  // Only the first unresolved Roman sequence of a fresh composition is allowed
  // to refresh suggestion, and only through two characters (e.g. "s" -> "sh",
  // "k" -> "ky"). Once a fixed reading exists before the suffix, even the
  // first pending character holds the previously displayed suggestion.
  if (!composer.IsPendingRomanInputAtCompositionStart()) {
    return true;
  }

  return pending_length > kMaxPendingRomanLengthForSuggestionRefresh;
}

bool IsPendingRomanSuggestionHoldKey(const commands::KeyEvent& key) {
  if (!key.has_key_code() || key.has_key_string() ||
      key.input_style() != commands::KeyEvent::FOLLOW_MODE ||
      key.modifier_keys_size() != 0 ||
      (key.has_modifiers() && key.modifiers() != 0)) {
    return false;
  }

  // Only an unmodified physical lower-case Roman key is eligible.  Modifier
  // combinations such as Ctrl+a can preserve a lower-case key_code while also
  // carrying modifier_keys, so they must be excluded explicitly rather than
  // inferred from key_code casing.
  const uint32_t key_code = key.key_code();
  return key_code >= static_cast<uint32_t>('a') &&
         key_code <= static_cast<uint32_t>('z');
}

bool HaveSamePassiveSuggestionCandidates(
    const commands::CandidateWindow& lhs,
    const commands::CandidateWindow& rhs) {
  if (!IsPassiveLiveSuggestionCandidateWindow(lhs) ||
      !IsPassiveLiveSuggestionCandidateWindow(rhs) ||
      lhs.candidate_size() != rhs.candidate_size()) {
    return false;
  }

  for (int i = 0; i < lhs.candidate_size(); ++i) {
    const commands::CandidateWindow::Candidate& lhs_candidate =
        lhs.candidate(i);
    const commands::CandidateWindow::Candidate& rhs_candidate =
        rhs.candidate(i);

    if (lhs_candidate.has_id() != rhs_candidate.has_id() ||
        (lhs_candidate.has_id() &&
         lhs_candidate.id() != rhs_candidate.id()) ||
        lhs_candidate.value() != rhs_candidate.value()) {
      return false;
    }
  }
  return true;
}

// Pending-Roman HOLD must not retain a raw-input rescue with an obsolete
// value. This detects the actual displayed candidate, not merely a change in
// keystrokes: unrelated Japanese suggestions keep their stable candidate IDs.
bool HasStaleRawInputRescue(const composer::Composer& before,
                            const composer::Composer& after,
                            const commands::CandidateWindow& window) {
  const std::string raw = before.GetRawString();
  if (raw.size() <= 3 || raw == before.GetStringForPreedit() ||
      raw == after.GetRawString() ||
      !IsPassiveLiveSuggestionCandidateWindow(window)) {
    return false;
  }
  for (const auto& candidate : window.candidate()) {
    if (candidate.value() == raw) {
      return true;
    }
  }
  return false;
}

bool ShouldSuppressShiftedAsciiAutoSuggestion(
    const config::Config& config,
    const composer::Composer& composer);
}  // namespace

bool Session::MaybeStartLiveConversion(commands::Command* command) {
  return MaybeStartLiveConversionInternal(
      command, /*allow_zenz_live_correction=*/true,
      /*held_suggestion=*/nullptr);
}

bool Session::MaybeStartLiveConversionAfterEditing(
    commands::Command* command) {
  const config::Config& config = context_->GetConfig();
  const bool suppress_zenz_for_edit =
      config.use_zenz_live_correction() &&
      config.defer_live_conversion_display_until_zenz_result();
  return MaybeStartLiveConversionInternal(
      command, /*allow_zenz_live_correction=*/!suppress_zenz_for_edit,
      /*held_suggestion=*/nullptr);
}

bool Session::MaybeStartLiveConversionInternal(
    commands::Command* command, const bool allow_zenz_live_correction,
    PassiveSuggestionSnapshot* held_suggestion) {
  if (!LiveConversionEnabled(*context_)) {
    return false;
  }

  if (context_->state() != ImeContext::COMPOSITION) {
    return false;
  }

  if (context_->composer().GetInputFieldType() == commands::Context::PASSWORD) {
    return false;
  }

  const size_t length = context_->composer().GetLength();
  const std::string live_conversion_key =
      context_->composer().GetQueryForConversion();

  if (!LiveReadingAllowed(context_->composer(), live_conversion_key) ||
      ShouldSkipLiveConversionForCompositionKey(
          live_conversion_key,
          GetLiveConversionMinKeyLength(context_->GetConfig())) ||
      length != context_->composer().GetCursor()) {
    return false;
  }

  // The original key supplies prediction preferences, but either the key
  // or the callback can disallow suggestions for this reading. Apply this
  // before taking any snapshots, including the deferred Zenz fallback.
  const bool suppress_suggestions =
      SuppressSuggestion(command->input()) ||
      (live_conversion_pending_ &&
       pending_live_conversion_key_ == live_conversion_key &&
       SuppressSuggestion(pending_live_conversion_input_));
  if (suppress_suggestions) ClearLiveSuggestions();

  // Capture the raw composition before Convert(). These strings are the stable
  // source for the next pending-suffix display.
  const std::string live_conversion_preedit =
      context_->composer().GetStringForPreedit();

  // In deferred-presentation mode, Mozc still runs first because its result is
  // the Zenz baseline, validation reference, and fallback. Preserve the last
  // presentation the user actually saw, but do not construct the next visible
  // snapshot yet. A romaji key can rewrite the current chunk in place, so the
  // safe reusable prefix must be determined against the *new* Mozc segments
  // produced by Convert(), not against the previous hidden Mozc result.
  std::optional<DeferredZenzLivePresentation> deferred_zenz_presentation;
  const config::Config& config = context_->GetConfig();
  if (allow_zenz_live_correction && config.use_zenz_live_correction() &&
      config.defer_live_conversion_display_until_zenz_result()) {
    DeferredZenzLivePresentation state;
    state.previous_live_key = live_conversion_key_;
    state.previous_live_preedit = live_conversion_preedit_;
    state.previous_live_value = live_conversion_value_;
    state.previous_live_preedit_output = live_conversion_preedit_output_;
    state.previous_live_suggestion_candidate_window =
        live_conversion_suggestion_candidate_window_;
    if (IsPassiveLiveSuggestionCandidateWindow(
            state.previous_live_suggestion_candidate_window) &&
        live_conversion_suggestion_context_ != nullptr) {
      state.previous_live_suggestion_context =
          std::make_unique<ImeContext>(*live_conversion_suggestion_context_);
    } else {
      state.previous_live_suggestion_candidate_window.Clear();
    }

    if (pending_live_conversion_presentation_.has_value()) {
      // Keep the full previous visible basis even when the current composition
      // is no longer a textual prefix of it. After Convert(), the new Mozc
      // segment boundaries may still prove that a leading part is safe to
      // preserve.
      state.continued_input_presentation =
          *pending_live_conversion_presentation_;
    } else if (!live_conversion_key_.empty() &&
               !live_conversion_preedit_.empty() &&
               !live_conversion_value_.empty() &&
               live_conversion_preedit_output_.segment_size() > 0) {
      PendingLiveConversionPresentation presentation;
      presentation.key = live_conversion_key_;
      presentation.raw_preedit = live_conversion_preedit_;
      presentation.value = live_conversion_value_;
      presentation.preedit_output = live_conversion_preedit_output_;
      presentation.stable_spans =
          BuildStablePresentationSpans(presentation.value);
      state.continued_input_presentation = std::move(presentation);
    }

    deferred_zenz_presentation = std::move(state);
  }

  // Delayed live-conversion callbacks are SEND_COMMAND inputs and may not carry
  // the same request_suggestion/context data as the original SEND_KEY input.
  // Keep the original input for passive suggestion generation so the suggestion
  // window does not disappear when the delayed live conversion materializes.
  const bool use_pending_live_conversion_input =
      live_conversion_pending_ &&
      pending_live_conversion_key_ == live_conversion_key &&
      pending_live_conversion_input_.type() != commands::Input::NONE;
  commands::Input live_conversion_suggestion_input =
      use_pending_live_conversion_input ? pending_live_conversion_input_
                                        : command->input();
  commands::CandidateWindow pending_live_conversion_suggestion_candidate_window =
      std::move(pending_live_conversion_suggestion_candidate_window_);
  std::unique_ptr<ImeContext> pending_live_conversion_suggestion_context =
      std::move(pending_live_conversion_suggestion_context_);
  const bool should_hold_pending_roman_suggestion =
      held_suggestion != nullptr ||
      (live_conversion_pending_ &&
       pending_live_conversion_holds_passive_suggestion_);

  live_conversion_pending_ = false;
  pending_live_conversion_generation_ = 0;
  pending_live_conversion_key_.clear();
  pending_live_conversion_input_.Clear();
  pending_live_conversion_suggestion_candidate_window_.Clear();
  pending_live_conversion_suggestion_context_.reset();
  pending_live_conversion_holds_passive_suggestion_ = false;

  // Keep ZIP lookup enabled during live conversion, while keeping the
  // numeric literal first. Space can then navigate the SAME candidate set.
  ConversionPreferences live_preferences =
      context_->converter().conversion_preferences();
  live_preferences.prefer_zipcode_literal_top = true;
  live_preferences.protect_shift_ascii = true;
  // Live presentation is not an explicit choice of a candidate-only spelling.
  // Keep Japanese conversion active and select a native Japanese result.
  live_preferences.prevent_candidate_only_english_auto_selection = true;
  const auto& client = context_->client_context();
  const bool local_key = IsLocalLexiconKey(client, live_conversion_suggestion_input) &&
      (IsLocalLexiconKey(client, command->input()) ||
       (use_pending_live_conversion_input &&
        command->input().type() == commands::Input::SEND_COMMAND &&
        command->input().command().type() == commands::SessionCommand::APPLY_LIVE_CONVERSION &&
        SameLocalFocus(client, command->input())));
  live_preferences.local_lexicon = local_key;
  if (!local_key) {
    live_conversion_suggestion_input.mutable_context()->clear_local_lexicon_normal_input();
    if (pending_live_conversion_suggestion_context &&
        pending_live_conversion_suggestion_context->converter().HasLocalLexiconView()) {
      pending_live_conversion_suggestion_candidate_window.Clear();
      pending_live_conversion_suggestion_context.reset();
    }
  }
  TakeMitsume(command->input(), &live_preferences);
  // Use the same client context as ordinary conversion.  The compatibility
  // ConvertWithPreferences wrapper supplies an empty Context, which discards
  // preceding_text needed by the contextual particle reranker in live mode.
  if (!context_->mutable_converter()->Convert(
          context_->composer(), context_->client_context(),
          live_preferences)) {
    if (ShouldKeepPendingLiveConversionForTransientSokuon(live_conversion_key) &&
        OutputPendingLiveConversion(command)) {
      ClearZenzLiveCorrectionState();
      return true;
    }

    pending_live_conversion_presentation_.reset();
    OutputComposition(command);
    return true;
  }

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  const bool promoted =
      allow_zenz_live_correction &&
      MaybePromoteSessionFeedback(command->input(), live_preferences,
          use_pending_live_conversion_input ? &live_conversion_suggestion_input
                                            : nullptr);
#endif
  // Live conversion is a temporary view of the same ongoing composition.
  // SetSessionState(CONVERSION) also calls Composer::ResetInputMode(), which
  // marks the next key as a new input. That separates a pending roman suffix
  // from a following symbol without its own table rule (e.g. n + ')'), even
  // when the custom table contains a combined rule such as n) -> ん）.
  // Preserve the composer input mode and chunk continuity for further typing.
  context_->set_state(ImeContext::CONVERSION);
  live_conversion_active_ = true;
  live_conversion_from_composition_ = true;

  // Keep the candidate list visible internally so that the Windows renderer is
  // updated.
  context_->mutable_converter()->SetCandidateListVisible(true);

  Output(command);

  if (command->output().has_preedit()) {
    RestorePreeditSegmentKeysForSymbolStyle(
        live_conversion_preedit,
        command->mutable_output()->mutable_preedit());
  }

  command->mutable_output()->set_live_conversion(true);
  command->mutable_output()->set_live_conversion_pending(false);

  LivePreeditPrefix previous;
  if (pending_live_conversion_presentation_) {
    previous = std::move(*pending_live_conversion_presentation_);
  } else {
    previous = {std::move(live_conversion_key_),
                std::move(live_conversion_preedit_),
                std::move(live_conversion_value_)};
  }
  live_conversion_key_ = live_conversion_key;
  live_conversion_preedit_ = live_conversion_preedit;

  if (command->output().has_preedit()) {
    live_conversion_preedit_output_ = command->output().preedit();
    // Tag the cached Mozc clauses, not the raw suffix of a later pending
    // preview. Provenance travels with each copied segment, including when
    // deferred Zenz presentation salvages only a safe Mozc prefix.
    for (auto& segment : *live_conversion_preedit_output_.mutable_segment()) {
      if (!segment.is_pending_roman() &&
          (segment.annotation() == commands::Preedit::Segment::UNDERLINE ||
           segment.annotation() == commands::Preedit::Segment::HIGHLIGHT)) {
        segment.set_is_stable_mozc_clause(true);
      }
    }

    std::string unused_key;
    ExtractPreeditKeyAndValue(command->output().preedit(),
                              &unused_key,
                              &live_conversion_value_);
  } else {
    live_conversion_preedit_output_.Clear();
    live_conversion_value_ = context_->composer().GetStringForSubmission();
  }

  ClearZenzLiveCorrectionState();
  if (!previous.key.empty() && live_conversion_key_.starts_with(previous.key) &&
      live_conversion_preedit_.starts_with(previous.raw_preedit)) {
    previous_live_prefix_ = std::move(previous);
  } else {
    previous_live_prefix_ = {};
  }
  pending_live_conversion_presentation_.reset();
  live_conversion_protected_spans_.clear();
  if (context_->GetConfig().use_zenz_live_correction()) {
    live_conversion_protected_spans_ = BuildZenzProtectedConversionSpans(
        context_->composer(), context_->converter(), command->output(),
        live_conversion_key_, live_conversion_value_);
  }

  // Passive suggestion belongs to the current composer query and must be
  // materialized before any synchronous Zenz feedback fast-path can replace
  // the preedit. Otherwise a feedback hit skips Suggest() entirely and either
  // hides the suggestion or leaves a renderer-specific stale window behind.
  const bool should_suppress_shifted_ascii_suggestion =
      ShouldSuppressShiftedAsciiAutoSuggestion(context_->GetConfig(),
                                               context_->composer());

  live_conversion_holds_passive_suggestion_ = false;

  if (suppress_suggestions || should_suppress_shifted_ascii_suggestion) {
    if (should_suppress_shifted_ascii_suggestion) ClearLiveSuggestions();
    command->mutable_output()->clear_candidate_window();
  } else if (should_hold_pending_roman_suggestion) {
    PassiveSuggestionSnapshot fallback_snapshot;
    PassiveSuggestionSnapshot* snapshot = held_suggestion;

    if ((snapshot == nullptr || snapshot->context == nullptr) &&
        IsPassiveLiveSuggestionCandidateWindow(
            pending_live_conversion_suggestion_candidate_window) &&
        pending_live_conversion_suggestion_context != nullptr) {
      fallback_snapshot.candidate_window =
          std::move(pending_live_conversion_suggestion_candidate_window);
      fallback_snapshot.context =
          std::move(pending_live_conversion_suggestion_context);
      snapshot = &fallback_snapshot;
    }

    if ((snapshot == nullptr || snapshot->context == nullptr) &&
        IsPassiveLiveSuggestionCandidateWindow(
            live_conversion_suggestion_candidate_window_) &&
        live_conversion_suggestion_context_ != nullptr) {
      fallback_snapshot.candidate_window =
          std::move(live_conversion_suggestion_candidate_window_);
      fallback_snapshot.context =
          std::move(live_conversion_suggestion_context_);
      snapshot = &fallback_snapshot;
    }

    live_conversion_suggestion_candidate_window_.Clear();
    live_conversion_suggestion_context_.reset();

    if (snapshot != nullptr &&
        AttachPassiveSuggestionSnapshot(
            live_conversion_suggestion_input, snapshot,
            command->mutable_output())) {
      live_conversion_suggestion_candidate_window_ =
          snapshot->candidate_window;
      live_conversion_suggestion_context_ =
          std::move(snapshot->context);
      live_conversion_holds_passive_suggestion_ = true;
    } else {
      command->mutable_output()->clear_candidate_window();
    }
  } else if (!AttachLiveConversionSuggestionCandidateWindow(
                 live_conversion_suggestion_input, command->mutable_output()) &&
             pending_live_conversion_suggestion_candidate_window
                     .candidate_size() > 0 &&
             pending_live_conversion_suggestion_context &&
             CurrentSuggestion(*pending_live_conversion_suggestion_context,
                               &live_conversion_suggestion_input)) {
    // A delayed-live-conversion suggestion may only be reused with the exact
    // cloned context that produced its candidate IDs.
    live_conversion_suggestion_candidate_window_ =
        std::move(pending_live_conversion_suggestion_candidate_window);
    live_conversion_suggestion_context_ =
        std::move(pending_live_conversion_suggestion_context);
    AttachCachedLiveConversionSuggestionCandidateWindow(
        command->mutable_output(), &command->input());
  }

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  // This is an ordinary conversion, including Space and Enter. Do not
  // replace it with a second inference or count it as a new AI acceptance.
  if (promoted) return true;
#endif
  // The old generation was already cancelled. Preserve a contextual Mozc
  // choice even if the model would receive no history. Explicit invocations
  // use ForceZenzLiveCorrection and remain available.
  if (nagamochi::kDesktop && allow_zenz_live_correction &&
      context_->GetConfig().use_zenz_live_correction() &&
      context_->GetConfig().use_nagamochi_history() &&
      context_->converter().HasSelectedContextualHistory()) {
    return true;
  }

  if (allow_zenz_live_correction &&
      MaybeApplyZenzFeedbackLiveCorrection(command)) {
    return true;
  }

  // The normal preedit and its segment provenance already include the
  // consumed Mitsume result. Zenz works from this snapshot. A late worker
  // response cannot replace the visible result or the reversion target.
  const bool zenz_scheduled =
      allow_zenz_live_correction &&
      MaybeScheduleZenzLiveCorrection(
          command, /*forced=*/false, /*bypass_automatic_feedback=*/false,
          deferred_zenz_presentation.has_value()
              ? GetZenzDeferredPresentationTimeoutMsec(config)
              : 0);
  if (zenz_scheduled && deferred_zenz_presentation.has_value()) {
    DeferredZenzLivePresentation& state = *deferred_zenz_presentation;

    commands::Command visible_command;
    *visible_command.mutable_input() = command->input();

    PendingLiveConversionPresentation stable_presentation;
    bool built_from_previous_presentation = false;
    if (state.continued_input_presentation.has_value()) {
      built_from_previous_presentation =
          OutputPendingLiveConversionWithPresentation(
              &visible_command, &*state.continued_input_presentation,
              &stable_presentation);
    }

    if (!built_from_previous_presentation) {
      // There is no provably reusable visible prefix. Raw composition is the
      // truthful fallback, but only after the new Mozc result has had a chance
      // to establish safe segment boundaries.
      OutputComposition(&visible_command);
      state.continued_input_presentation.reset();
    } else if (!stable_presentation.key.empty() &&
               !stable_presentation.raw_preedit.empty() &&
               !stable_presentation.value.empty() &&
               stable_presentation.preedit_output.segment_size() > 0) {
      // Preserve exactly the basis that was proven safe against the new Mozc
      // result. This may be a shorter segment prefix than the old visible
      // presentation and must survive transient romaji rewrites on the next
      // key event.
      state.continued_input_presentation =
          std::move(stable_presentation);
    } else {
      state.continued_input_presentation.reset();
    }

    if (visible_command.output().has_preedit()) {
      state.visible_preedit = visible_command.output().preedit();
      state.visible_raw_preedit = live_conversion_preedit;
      state.visible_key = live_conversion_key;

      std::string unused_visible_key;
      ExtractPreeditKeyAndValue(
          visible_command.output().preedit(),
          &unused_visible_key, &state.visible_value);

      deferred_zenz_live_presentation_ = std::move(state);
      OverrideOutputWithDeferredZenzLivePresentation(command);
    }
  }
  return true;
}

bool Session::OutputPendingLiveConversion(commands::Command* command) const {
  const PendingLiveConversionPresentation* presentation =
      pending_live_conversion_presentation_.has_value()
          ? &*pending_live_conversion_presentation_
          : nullptr;
  return OutputPendingLiveConversionWithPresentation(
      command, presentation, nullptr);
}

bool Session::OutputPendingLiveConversionWithPresentation(
    commands::Command* command,
    const PendingLiveConversionPresentation* presentation,
    PendingLiveConversionPresentation* stable_presentation) const {
  commands::Preedit preedit;
  if (!BuildPendingLivePreedit(context_->composer(), presentation, &preedit,
                               stable_presentation)) {
    return false;
  }

  OutputMode(command);
  commands::Output* output = command->mutable_output();
  *output->mutable_preedit() = std::move(preedit);
  output->set_pre_live_conversion_reading(
      ShouldExposePreLiveConversionReading(*context_));
  output->clear_candidate_window();
  output->set_live_conversion(true);
  output->set_live_conversion_pending(true);
  return true;
}

bool Session::BuildPendingLivePreedit(
    const composer::Composer& composer,
    const PendingLiveConversionPresentation* presentation,
    commands::Preedit* preedit,
    PendingLiveConversionPresentation* stable_presentation) const {
  if (stable_presentation != nullptr) {
    *stable_presentation = PendingLiveConversionPresentation();
  }

  const std::string current_key = composer.GetQueryForConversion();
  const std::string raw_preedit = composer.GetStringForPreedit();

  const std::string* stable_key = &live_conversion_key_;
  const std::string* stable_raw_preedit = &live_conversion_preedit_;
  const std::string* stable_value = &live_conversion_value_;
  const commands::Preedit* stable_preedit_output =
      &live_conversion_preedit_output_;
  const std::vector<StablePresentationSpan>* stable_spans = nullptr;
  bool selected_visible_presentation = false;

  // A visible Zenz presentation is synthetic and may later cease to be a
  // textual prefix when the trailing romaji chunk is rewritten in place.  Do
  // not ask the *new* Mozc segmentation to rediscover the old display
  // boundary.  First reuse the leading key/value spans that were already
  // proven by the Mozc result that existed when the visible presentation was
  // captured.  Each span is indivisible: a character-level common prefix is
  // never treated as a reading/value correspondence.
  std::optional<PendingLiveConversionPresentation>
      safe_common_prefix_presentation;

  if (presentation != nullptr) {
    if (StartsWithString(current_key, presentation->key) &&
        StartsWithString(raw_preedit, presentation->raw_preedit)) {
      stable_key = &presentation->key;
      stable_raw_preedit = &presentation->raw_preedit;
      stable_value = &presentation->value;
      stable_preedit_output = &presentation->preedit_output;
      stable_spans = &presentation->stable_spans;
      selected_visible_presentation = true;
    } else if (!presentation->stable_spans.empty()) {
      PendingLiveConversionPresentation prefix;
      std::string prefix_key;
      std::string prefix_raw_preedit;
      std::string prefix_value;

      for (const StablePresentationSpan& span : presentation->stable_spans) {
        const std::string next_key = absl::StrCat(prefix_key, span.key);
        const std::string next_raw_preedit =
            absl::StrCat(prefix_raw_preedit, span.raw_preedit);
        const std::string next_value = absl::StrCat(prefix_value, span.value);

        if (!StartsWithString(presentation->key, next_key) ||
            !StartsWithString(presentation->raw_preedit, next_raw_preedit) ||
            !StartsWithString(presentation->value, next_value) ||
            !StartsWithString(current_key, next_key) ||
            !StartsWithString(raw_preedit, next_raw_preedit)) {
          break;
        }

        prefix_key = next_key;
        prefix_raw_preedit = next_raw_preedit;
        prefix_value = next_value;
        prefix.key = prefix_key;
        prefix.raw_preedit = prefix_raw_preedit;
        prefix.value = prefix_value;
        *prefix.preedit_output.add_segment() = span.preedit_segment;
        prefix.stable_spans.push_back(span);
      }

      if (!prefix.key.empty() && !prefix.raw_preedit.empty() &&
          !prefix.value.empty() && prefix.preedit_output.segment_size() > 0) {
        prefix.preedit_output.set_cursor(Util::CharsLen(prefix.value));
        safe_common_prefix_presentation = std::move(prefix);

        stable_key = &safe_common_prefix_presentation->key;
        stable_raw_preedit =
            &safe_common_prefix_presentation->raw_preedit;
        stable_value = &safe_common_prefix_presentation->value;
        stable_preedit_output =
            &safe_common_prefix_presentation->preedit_output;
        stable_spans = &safe_common_prefix_presentation->stable_spans;
        selected_visible_presentation = true;
      }
    }

    // Older presentations do not necessarily have stable spans yet.  Keep the
    // post-Convert outer-segment salvage as a conservative fallback, but only
    // when no previously proven span survived.  This fallback never splits a
    // converter segment and therefore cannot invent a key/value boundary.
    if (!selected_visible_presentation && !presentation->value.empty() &&
        !live_conversion_key_.empty() && !live_conversion_preedit_.empty() &&
        live_conversion_preedit_output_.segment_size() > 0) {
      PendingLiveConversionPresentation prefix;
      std::string prefix_value;
      std::string prefix_raw_preedit;
      size_t prefix_key_chars = 0;

      const size_t live_key_chars = Util::CharsLen(live_conversion_key_);
      for (int i = 0; i < live_conversion_preedit_output_.segment_size(); ++i) {
        const commands::Preedit::Segment& segment =
            live_conversion_preedit_output_.segment(i);
        if (!segment.has_key() || segment.key().empty() ||
            segment.value().empty()) {
          break;
        }

        const std::string next_value =
            absl::StrCat(prefix_value, segment.value());
        if (!StartsWithString(presentation->value, next_value)) {
          break;
        }

        const std::string next_raw_preedit =
            absl::StrCat(prefix_raw_preedit, segment.key());
        const size_t segment_key_chars = Util::CharsLen(segment.key());
        const size_t next_key_chars = prefix_key_chars + segment_key_chars;
        if (next_key_chars > live_key_chars) {
          break;
        }

        const std::string next_key = std::string(
            Util::Utf8SubString(live_conversion_key_, 0, next_key_chars));

        if (!StartsWithString(live_conversion_preedit_, next_raw_preedit) ||
            !StartsWithString(presentation->key, next_key) ||
            !StartsWithString(presentation->raw_preedit, next_raw_preedit) ||
            !StartsWithString(current_key, next_key) ||
            !StartsWithString(raw_preedit, next_raw_preedit)) {
          break;
        }

        StablePresentationSpan span;
        span.key = std::string(Util::Utf8SubString(
            live_conversion_key_, prefix_key_chars, segment_key_chars));
        span.raw_preedit = segment.key();
        span.value = segment.value();
        span.preedit_segment = segment;

        prefix.key = next_key;
        prefix.raw_preedit = next_raw_preedit;
        prefix.value = next_value;
        *prefix.preedit_output.add_segment() = segment;
        prefix.stable_spans.push_back(std::move(span));

        prefix_value = next_value;
        prefix_raw_preedit = next_raw_preedit;
        prefix_key_chars = next_key_chars;
      }

      if (!prefix.key.empty() && !prefix.raw_preedit.empty() &&
          !prefix.value.empty() && prefix.preedit_output.segment_size() > 0) {
        prefix.preedit_output.set_cursor(Util::CharsLen(prefix.value));
        safe_common_prefix_presentation = std::move(prefix);

        stable_key = &safe_common_prefix_presentation->key;
        stable_raw_preedit =
            &safe_common_prefix_presentation->raw_preedit;
        stable_value = &safe_common_prefix_presentation->value;
        stable_preedit_output =
            &safe_common_prefix_presentation->preedit_output;
        stable_spans = &safe_common_prefix_presentation->stable_spans;
        selected_visible_presentation = true;
      }
    }
  }

  const bool has_stable_live_conversion =
      !stable_key->empty() && !stable_raw_preedit->empty() &&
      !stable_value->empty() && stable_preedit_output->segment_size() > 0;

  // First composition after starting IME has no stable converted prefix yet.
  // In that case, raw pending display is expected and should still be debounced.
  if (!has_stable_live_conversion) {
    context_->converter().FillPreedit(composer, preedit);
    RestorePreeditSegmentKeysForSymbolStyle(raw_preedit, preedit);
    return true;
  }

  // If stable-prefix composition cannot be built safely, do not fall back to
  // raw hiragana. The caller should immediately run live conversion instead.
  if (!StartsWithString(current_key, *stable_key) ||
      !StartsWithString(raw_preedit, *stable_raw_preedit)) {
    if (!composer.HasShiftAscii()) return false;
    // No proven alignment remains (e.g. the first clause was edited).
    // Display only the current reading and keep the debounce contract.
    context_->converter().FillPreedit(composer, preedit);
    RestorePreeditSegmentKeysForSymbolStyle(raw_preedit, preedit);
    return true;
  }

  const std::string suffix_key = current_key.substr(stable_key->size());
  const std::string suffix_value =
      raw_preedit.substr(stable_raw_preedit->size());

  // Reuse the exact segment structure, annotations and display provenance
  // from the presentation that proved this prefix. The new suffix below
  // deliberately has no stable Mozc clause marker.
  for (int i = 0; i < stable_preedit_output->segment_size(); ++i) {
    *preedit->add_segment() = stable_preedit_output->segment(i);
  }

  if (!suffix_value.empty()) {
    AddPreeditSegmentWithPendingRomanTail(
        suffix_key.empty() ? suffix_value : suffix_key, suffix_value,
        composer.GetPendingRomanDisplayLength(), preedit);
  }

  RestorePreeditSegmentKeysForSymbolStyle(raw_preedit, preedit);

  preedit->set_cursor(Util::CharsLen(*stable_value) +
                      Util::CharsLen(suffix_value));

  if (stable_presentation != nullptr) {
    // A splice point is evidence for submission only. Promoting an ordinary
    // live preview to a special presentation would change scheduling and
    // the next preedit even when direct commit is disabled.
    const auto& earlier =
        presentation ? presentation->earlier : previous_live_prefix_;
    if (!earlier.key.empty() && stable_key->starts_with(earlier.key) &&
        stable_raw_preedit->starts_with(earlier.raw_preedit) &&
        stable_value->starts_with(earlier.value)) {
      stable_presentation->earlier = earlier;
    }
    stable_presentation->key = *stable_key;
    stable_presentation->raw_preedit = *stable_raw_preedit;
    stable_presentation->value = *stable_value;
    stable_presentation->preedit_output = *stable_preedit_output;
    if (stable_spans != nullptr) {
      stable_presentation->stable_spans = *stable_spans;
    } else {
      stable_presentation->stable_spans =
          BuildStablePresentationSpans(*stable_value);
    }
  }

  return true;
}

std::vector<Session::StablePresentationSpan>
Session::BuildStablePresentationSpans(absl::string_view visible_value) const {
  return MergeStablePresentationSpans(visible_value, {});
}

std::vector<Session::StablePresentationSpan>
Session::MergeStablePresentationSpans(
    absl::string_view visible_value,
    const std::vector<StablePresentationSpan>& previous_spans) const {
  std::vector<StablePresentationSpan> spans;
  if (visible_value.empty() || live_conversion_key_.empty() ||
      live_conversion_preedit_.empty() ||
      live_conversion_preedit_output_.segment_size() == 0) {
    return spans;
  }

  std::string prefix_key;
  std::string prefix_raw_preedit;
  std::string prefix_value;
  size_t prefix_key_chars = 0;

  // Keep the longest leading sequence of previously proven spans that still
  // matches both the current reading and the newly visible Zenz value.  The
  // spans are indivisible: if a span changes anywhere, discard that span and
  // everything after it instead of taking a character-level common prefix.
  for (const StablePresentationSpan& span : previous_spans) {
    if (span.key.empty() || span.raw_preedit.empty() || span.value.empty() ||
        !span.preedit_segment.has_key() ||
        span.preedit_segment.key() != span.raw_preedit ||
        span.preedit_segment.value() != span.value) {
      break;
    }

    const std::string next_key = absl::StrCat(prefix_key, span.key);
    const std::string next_raw_preedit =
        absl::StrCat(prefix_raw_preedit, span.raw_preedit);
    const std::string next_value = absl::StrCat(prefix_value, span.value);
    if (!StartsWithString(live_conversion_key_, next_key) ||
        !StartsWithString(live_conversion_preedit_, next_raw_preedit) ||
        !StartsWithString(visible_value, next_value)) {
      break;
    }

    spans.push_back(span);
    prefix_key = next_key;
    prefix_raw_preedit = next_raw_preedit;
    prefix_value = next_value;
    prefix_key_chars += Util::CharsLen(span.key);
  }

  // The latest Mozc result may be more coarsely segmented than the retained
  // spans.  It must never coarsen or replace a still-valid old span.  New Mozc
  // segments are therefore used only to extend the proven prefix when one of
  // their boundaries lands exactly at the end of the retained prefix.
  int extension_begin = 0;
  if (!spans.empty()) {
    std::string mozc_raw_preedit;
    size_t mozc_key_chars = 0;
    bool found_exact_boundary = false;

    for (int i = 0; i < live_conversion_preedit_output_.segment_size(); ++i) {
      const commands::Preedit::Segment& segment =
          live_conversion_preedit_output_.segment(i);
      if (!segment.has_key() || segment.key().empty()) {
        return spans;
      }

      mozc_raw_preedit.append(segment.key());
      mozc_key_chars += Util::CharsLen(segment.key());
      if (mozc_key_chars > prefix_key_chars ||
          mozc_raw_preedit.size() > prefix_raw_preedit.size()) {
        return spans;
      }

      if (mozc_key_chars == prefix_key_chars &&
          mozc_raw_preedit == prefix_raw_preedit) {
        const std::string mozc_key = std::string(
            Util::Utf8SubString(live_conversion_key_, 0, mozc_key_chars));
        if (mozc_key != prefix_key) {
          return spans;
        }
        extension_begin = i + 1;
        found_exact_boundary = true;
        break;
      }
    }

    if (!found_exact_boundary) {
      return spans;
    }
  }

  const size_t live_key_chars = Util::CharsLen(live_conversion_key_);
  for (int i = extension_begin;
       i < live_conversion_preedit_output_.segment_size(); ++i) {
    const commands::Preedit::Segment& segment =
        live_conversion_preedit_output_.segment(i);
    if (!segment.has_key() || segment.key().empty() ||
        segment.value().empty()) {
      break;
    }

    const size_t segment_key_chars = Util::CharsLen(segment.key());
    const size_t next_key_chars = prefix_key_chars + segment_key_chars;
    const std::string next_raw_preedit =
        absl::StrCat(prefix_raw_preedit, segment.key());
    const std::string next_value =
        absl::StrCat(prefix_value, segment.value());
    if (next_key_chars > live_key_chars ||
        !StartsWithString(live_conversion_preedit_, next_raw_preedit) ||
        !StartsWithString(visible_value, next_value)) {
      break;
    }

    const std::string next_key = std::string(
        Util::Utf8SubString(live_conversion_key_, 0, next_key_chars));
    if (!StartsWithString(live_conversion_key_, next_key)) {
      break;
    }

    StablePresentationSpan span;
    span.key = std::string(Util::Utf8SubString(
        live_conversion_key_, prefix_key_chars, segment_key_chars));
    span.raw_preedit = segment.key();
    span.value = segment.value();
    span.preedit_segment = segment;
    spans.push_back(std::move(span));

    prefix_key = next_key;
    prefix_raw_preedit = next_raw_preedit;
    prefix_value = next_value;
    prefix_key_chars = next_key_chars;
  }

  return spans;
}

std::optional<Session::PendingLiveConversionPresentation>
Session::CapturePendingLiveConversionPresentationForContinuedInput() const {
  PendingLiveConversionPresentation presentation;

  // GetQueryForPrediction() trims trailing alphabet characters.  If it differs
  // from the conversion query, the tail is still a transient romaji fragment
  // such as the "s" in "さすがでs".  Do not promote that transient display to
  // a new stable basis: the next key may rewrite it in place ("s" + "u" ->
  // "す").
  const std::string current_key = context_->composer().GetQueryForConversion();
  const std::string current_raw_preedit =
      context_->composer().GetStringForPreedit();
  const bool has_transient_trailing_alphabet =
      context_->composer().GetQueryForPrediction() != current_key;

  if (has_transient_trailing_alphabet &&
      pending_live_conversion_presentation_.has_value()) {
    const PendingLiveConversionPresentation& stable =
        *pending_live_conversion_presentation_;
    if (StartsWithString(current_key, stable.key) &&
        StartsWithString(current_raw_preedit, stable.raw_preedit)) {
      return stable;
    }
  }

  if (HasVisibleZenzLiveCorrection()) {
    if (!previous_live_prefix_.key.empty() &&
        current_key.starts_with(previous_live_prefix_.key) &&
        current_raw_preedit.starts_with(previous_live_prefix_.raw_preedit) &&
        zenz_live_value_.starts_with(previous_live_prefix_.value)) {
      presentation.earlier = previous_live_prefix_;
    }
    presentation.key = current_key;
    presentation.raw_preedit = current_raw_preedit;
    presentation.value = zenz_live_value_;
    presentation.preedit_output = zenz_live_preedit_output_;
    presentation.stable_spans = MergeStablePresentationSpans(
        presentation.value, zenz_live_stable_spans_);
    if (!presentation.key.empty() && !presentation.raw_preedit.empty() &&
        !presentation.value.empty() &&
        presentation.preedit_output.segment_size() > 0) {
      return presentation;
    }
  }

  if (HasDeferredZenzLivePresentation()) {
    if (deferred_zenz_live_presentation_->continued_input_presentation
            .has_value()) {
      return deferred_zenz_live_presentation_->continued_input_presentation;
    }

    presentation.key = deferred_zenz_live_presentation_->visible_key;
    presentation.raw_preedit =
        deferred_zenz_live_presentation_->visible_raw_preedit;
    presentation.value = deferred_zenz_live_presentation_->visible_value;
    presentation.preedit_output =
        deferred_zenz_live_presentation_->visible_preedit;
    presentation.stable_spans =
        BuildStablePresentationSpans(presentation.value);
    if (!presentation.key.empty() && !presentation.raw_preedit.empty() &&
        !presentation.value.empty() &&
        presentation.preedit_output.segment_size() > 0) {
      return presentation;
    }
  }

  if (pending_live_conversion_presentation_.has_value()) {
    return pending_live_conversion_presentation_;
  }

  if (live_conversion_active_ && context_->composer().HasShiftAscii() &&
      live_conversion_key_ == current_key &&
      live_conversion_preedit_ == current_raw_preedit &&
      !context_->converter().HasLocalLexiconView()) {
    presentation.key = live_conversion_key_;
    presentation.raw_preedit = live_conversion_preedit_;
    presentation.value = live_conversion_value_;
    presentation.preedit_output = live_conversion_preedit_output_;
    presentation.stable_spans = BuildStablePresentationSpans(presentation.value);
    return presentation;
  }
  return std::nullopt;
}

void Session::AttachDelayedLiveConversionCallback(
    commands::Command* command) const {
  uint32_t delay = NextLiveDelay(
      pending_mitsume_ && pending_mitsume_->edited
          ? 0
          : GetLiveConversionDelayMillisec(context_->GetConfig()));
  if (IsLiveBackspacePending()) {
    delay = *pending_live_conversion_presentation_->backspace_delay_msec;
    if (delay) delay = NextLiveDelay(delay);
  }
  // Undo restores the visible preedit, never an old scoring ticket. There
  // is no timer to restore for an immediate preview or a reading hold.
  if (delay == 0) return;
  commands::Output::Callback* callback =
      command->mutable_output()->mutable_callback();

  commands::SessionCommand* session_command =
      callback->mutable_session_command();

  session_command->set_type(
      commands::SessionCommand::APPLY_LIVE_CONVERSION);
  session_command->set_live_conversion_generation(
      pending_live_conversion_generation_);
  session_command->set_live_conversion_key(pending_live_conversion_key_);

  callback->set_delay_millisec(delay);
}

namespace {
bool IsMitsumePreeditSnapshot(const commands::Context& ctx) {
  return ctx.mitsume_preedit_only() && ctx.has_mitsume_context_policy() &&
         ctx.mitsume_context_policy() == commands::Context::MITSUME_BLOCKED &&
         ctx.has_preceding_text() && ctx.has_following_text() &&
         ctx.following_text().empty() && !ctx.local_lexicon_normal_input() &&
         !ctx.verified_empty_surroundings();
}

// Compatibility for older Windows clients and IMK. The old wire format
// also used two explicit empty AI fields for a platform veto (e.g. IMM32).
bool LegacyMitsumeContextAllowed(const commands::Context& ctx,
                                 const commands::Context& start) {
  if (!ctx.has_zenz_preceding_text() || !ctx.zenz_preceding_text().empty() ||
      !ctx.has_zenz_following_text() || !ctx.zenz_following_text().empty()) {
    return true;
  }
  return ctx.verified_empty_surroundings() && ctx.has_preceding_text() &&
         ctx.preceding_text().empty() && ctx.following_text().empty() &&
         start.preceding_text().empty();
}
}  // namespace

void Session::UpdateMitsumePermissions(const commands::Input& input) {
  if (context_->state() != ImeContext::COMPOSITION &&
      context_->state() != ImeContext::CONVERSION) {
    return;
  }
  const auto& start = context_->client_context();
  const auto& now = input.context();
  const bool blocked = now.has_mitsume_context_policy() &&
                       now.mitsume_context_policy() ==
                           commands::Context::MITSUME_BLOCKED;
  if (!blocked && !start.has_mitsume_context_policy()) return;
  // A preedit-only key can continue only that same restricted protocol.
  // A notification cannot grant a switch from a document to preedit scope.
  const bool preedit = input.type() == commands::Input::SEND_KEY &&
                       IsMitsumePreeditSnapshot(start) &&
                       IsMitsumePreeditSnapshot(now);
  if (!now.is_private_input() &&
      now.input_field_type() == commands::Context::NORMAL &&
      (!blocked || preedit)) {
    return;
  }
  // The next key still includes input from this composition. Invalidate
  // the grant along with the worker ticket, including on a notification.
  auto* client = context_->mutable_client_context();
  client->clear_mitsume_preedit_only();
  client->set_mitsume_context_policy(commands::Context::MITSUME_BLOCKED);
  DiscardMitsume();
}

bool Session::CanUseMitsume(const commands::Input& input) const {
  const auto& cfg = context_->GetConfig();
  const auto& local = input.config();
  const auto& client = context_->client_context();
  const auto& now = input.context();
  const auto& composer = context_->composer();
  if (ai_restrictions_.surroundings || ai_restrictions_.ranking ||
      !mitsume_model_available_ || !MitsumeSettingsMatch(cfg, local) ||
      !RankingAndFeedbackAllowed(cfg) || !RankingAndFeedbackAllowed(local) ||
      context_->GetRequest().is_incognito_mode() ||
      context_->state() != ImeContext::COMPOSITION ||
      !context_->converter().conversion_preferences().use_history ||
      !client.has_revision() || !now.has_revision() ||
      client.revision() != now.revision() || client.is_private_input() ||
      now.is_private_input() ||
      client.input_field_type() != commands::Context::NORMAL ||
      now.input_field_type() != commands::Context::NORMAL ||
      composer.GetInputFieldType() != commands::Context::NORMAL ||
      !composer.source_text().empty() ||
      !composer.GetHandwritingCompositions().empty())
    return false;

  const bool mixed = composer.HasShiftAscii();
  if (mixed && (!LiveConversionEnabled(*context_) ||
                cfg.commit_live_conversion_on_shift_ascii_input() ||
                local.commit_live_conversion_on_shift_ascii_input() ||
                cfg.shift_key_mode_switch() != config::Config::ASCII_INPUT_MODE ||
                (local.has_shift_key_mode_switch() &&
                 local.shift_key_mode_switch() != cfg.shift_key_mode_switch())))
    return false;
  const auto mode = composer.GetInputMode();
  if (mode != transliteration::HIRAGANA &&
      !(mixed && composer.IsShiftAsciiInput() &&
        (mode == transliteration::HALF_ASCII ||
         mode == transliteration::FULL_ASCII))) return false;

  // A validated timer callback carries the current focus revision only.
  // Ordinary key events must also agree with the frozen composition context.
  // A mode-only client command can also carry just a revision. It may
  // retain an existing ticket, never create one or upgrade its permissions.
  const bool delayed =
      input.type() == commands::Input::SEND_COMMAND &&
      (input.command().type() == commands::SessionCommand::APPLY_LIVE_CONVERSION ||
       (mixed && pending_mitsume_ &&
        (input.command().type() == commands::SessionCommand::TURN_ON_IME ||
         input.command().type() == commands::SessionCommand::SWITCH_COMPOSITION_MODE)));
  if (client.mitsume_preedit_only() || now.mitsume_preedit_only()) {
    if (!IsMitsumePreeditSnapshot(client) || !client.preceding_text().empty()) {
      return false;
    }
    if (delayed) {
      // A timer can only consume a previously submitted, matching ticket.
      return LiveConversionEnabled(*context_) && !now.has_mitsume_context_policy() &&
             !now.mitsume_preedit_only() && !now.has_preceding_text() &&
             !now.has_following_text() && !now.local_lexicon_normal_input() &&
             !now.verified_empty_surroundings();
    }
    // The first physical key alone is insufficient. With an empty frozen
    // prefix MatchesPreeditContext requires exact equality with the display.
    return input.type() == commands::Input::SEND_KEY && input.has_key() &&
           IsMitsumePreeditSnapshot(now) && !now.preceding_text().empty() &&
           preceding_includes_preedit_;
  }
  if (client.has_mitsume_context_policy()) {
    // Only the initial generic read can authorize scoring. Do not switch
    // protocols mid-composition or grant access from a timer or a preedit.
    if (client.mitsume_context_policy() != commands::Context::MITSUME_ALLOWED ||
        (!delayed && !now.has_mitsume_context_policy()) ||
        (now.has_mitsume_context_policy() &&
         now.mitsume_context_policy() == commands::Context::MITSUME_BLOCKED)) {
      return false;
    }
  } else if (now.has_mitsume_context_policy() ||
             !LegacyMitsumeContextAllowed(client, client) ||
             !LegacyMitsumeContextAllowed(now, client)) {
    return false;
  }
  if (!client.has_preceding_text() || (!delayed && !now.has_preceding_text()) ||
      (now.has_preceding_text() &&
       now.preceding_text() != client.preceding_text() &&
       (delayed || !preceding_includes_preedit_)))
    return false;
  return true;
}

std::optional<mitsume::Query> Session::MitsumeQuery(
    const commands::Input& input) const {
  const auto& composer = context_->composer();
  if (composer.GetCursor() != composer.GetLength() || !CanUseMitsume(input))
    return std::nullopt;
  const auto& client = context_->client_context();
  const auto& cfg = context_->GetConfig();
  // Use the exact reading that conversion would consume now. Prediction
  // trims a trailing Roman n even when conversion resolves it to ん.
  // ValidReading rejects unresolved alphabetic tails. A following key
  // replaces the ticket before any earlier interpretation can be used.
  const std::string reading = composer.GetQueryForConversion();
  mitsume::Literals literals;
  if (composer.HasShiftAscii()) {
    if (ShouldSkipLiveConversionForCompositionKey(
            reading, GetLiveConversionMinKeyLength(cfg)))
      return std::nullopt;
    literals = composer.GetShiftAsciiSpans();
    if (literals.empty()) return std::nullopt;
  }
  if (!mitsume::ValidReading(reading, literals) ||
      !EvaluateZenzLiveKeyPrivacy(reading).allow)
    return std::nullopt;
  // Never request additional surrounding text. Honor the platform veto on
  // fallback and use the shared privacy filter even with Zenz disabled.
  ZenzContextAssemblyInput context;
  context.preceding_text = client.preceding_text();
  context.left_max_chars = mitsume::kMaxLeftContext;
  return mitsume::Query{
      reading,
      client.mitsume_preedit_only()
          ? std::string()
          : zenz_context_assembler_.Assemble(context).left.prompt_context,
      {},
      SelectedMitsumeModel(cfg),
      std::move(literals)};
}

bool Session::KeepMixedMitsume(const commands::Input& input,
                               uint32_t previous_generation) const {
  return pending_mitsume_ && !pending_mitsume_->query.literals.empty() &&
         live_conversion_pending_ &&
         pending_live_conversion_generation_ == previous_generation &&
         context_->composer().GetInputMode() == transliteration::HIRAGANA &&
         pending_live_conversion_key_ == pending_mitsume_->query.reading &&
         MitsumeQuery(input) == pending_mitsume_->query &&
         pending_mitsume_->ranking->Current(context_->GetConfig());
}

void Session::DiscardMitsume() {
  prepare_on_space_ = false;
  if (!pending_mitsume_) return;
  mitsume_worker_->Discard(pending_mitsume_->ticket);
  pending_mitsume_.reset();
}

void Session::PrepareMitsume(const commands::Input& input, bool on_space) {
  DiscardMitsume();
  if (input.type() != commands::Input::SEND_KEY || !input.has_key() ||
      (IsPureSpaceKey(input.key()) && !on_space)) {
    return;
  }
  if (on_space && context_->composer().HasShiftAscii()) return;
  if (context_->composer().GetCursor() != context_->composer().GetLength()) {
    prepare_on_space_ = !on_space && CanUseMitsume(input);
    return;
  }
  const auto start = mitsume::Worker::Clock::now();
  auto query = MitsumeQuery(input);
  if (!query) return;
  // Prepare native paths while composing, before the live timer or Space.
  // Only sanitized strings leave this thread. The graph, if needed, remains
  // owned by this one pending generation, never by the worker.
  const auto& client = context_->client_context();
  const bool allow = IsLocalLexiconKey(client, input);
  commands::Context restricted;
  if (!allow && client.local_lexicon_normal_input()) {
    restricted = client;
    restricted.clear_local_lexicon_normal_input();
  }
  auto ranking = context_->converter().PrepareMitsume(
      context_->composer(), !allow && client.local_lexicon_normal_input()
                                ? restricted : client);
  if (!ranking) return;
  for (const auto& text : ranking->surfaces()) {
    if (!EvaluateZenzLiveValuePrivacy(text).allow) return;
    if (!query->literals.empty()) {
      const auto folded = japanese_util::FullWidthAsciiToHalfWidthAscii(text);
      if (folded != text && !EvaluateZenzLiveValuePrivacy(folded).allow) return;
    }
  }
  mitsume::Query batch = *query;
  batch.surfaces = ranking->surfaces();
  if (!ranking->Current(context_->GetConfig())) return;
  const auto ticket = mitsume_worker_->Submit(std::move(batch));
  if (ticket) {
    pending_mitsume_ =
        PendingMitsume{ticket, std::move(*query), std::move(ranking)};
    if (!pending_mitsume_->query.literals.empty())
      pending_mitsume_->mixed_start = start;
  }
}

void Session::TakeMitsume(const commands::Input& input,
                          engine::ConversionPreferences* preferences,
                          mitsume::Worker::Deadline deadline) {
  if (!pending_mitsume_) return;
  auto pending = std::exchange(pending_mitsume_, std::nullopt);
  if (MitsumeQuery(input) != pending->query ||
      !pending->ranking->Current(context_->GetConfig())) {
    mitsume_worker_->Discard(pending->ticket);
    return;
  }
  // Never block an automatic preview. A delayed callback still uses the
  // original publication cutoff, even if a newer result is now available.
  if (deadline == mitsume::Worker::Deadline{} &&
      pending->live_limit != mitsume::Worker::Deadline{} &&
      mitsume::Worker::Clock::now() >= pending->live_limit) {
    deadline = pending->live_limit;
  }
  auto result = mitsume_worker_->Take(pending->ticket, deadline);
  if (result && pending->ranking->Current(context_->GetConfig()) &&
      result->Matches(pending->query.reading, pending->ranking->surfaces())) {
    preferences->mitsume_ranking = std::move(pending->ranking);
    preferences->mitsume_evidence = std::move(result);
  }
}

namespace {
using MitsumeClock = mitsume::Worker::Clock;
constexpr auto kPreviewTick = std::chrono::milliseconds(8);

constexpr std::chrono::milliseconds MitsumeBudget(mitsume::Model model) {
  return std::chrono::milliseconds(model == mitsume::Model::kMedium ? 120 : 35);
}
}  // namespace

void Session::ScheduleMitsumePreview(uint32_t delay_ms) {
  if (!pending_mitsume_ || mitsume_worker_->Settled(pending_mitsume_->ticket)) {
    return;
  }
  const auto now = pending_mitsume_->query.literals.empty()
                       ? MitsumeClock::now()
                       : pending_mitsume_->mixed_start;
  const auto budget = MitsumeBudget(pending_mitsume_->query.model);
  const auto delay = std::chrono::milliseconds(delay_ms);
  // The configured delay overlaps scoring. Leave a small coalescing window
  // for a burst of edits. The worker never postpones an earlier start.
  const auto start = std::max(kPreviewTick, delay - budget);
  pending_mitsume_->live_limit = now + std::max(delay, budget);
  mitsume_worker_->Expedite(pending_mitsume_->ticket, now + start,
                            pending_mitsume_->live_limit);
}

uint32_t Session::NextLiveDelay(uint32_t delay_ms) const {
  if (delay_ms && pending_mitsume_ && !pending_mitsume_->query.literals.empty()) {
    const auto due = pending_mitsume_->mixed_start +
                     std::chrono::milliseconds(delay_ms);
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(
        due - MitsumeClock::now());
    return static_cast<uint32_t>(std::max<int64_t>(1, left.count()));
  }
  if (delay_ms != 0 || !pending_mitsume_ ||
      pending_mitsume_->live_limit == MitsumeClock::time_point{}) {
    return delay_ms;
  }
  const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(
      pending_mitsume_->live_limit - MitsumeClock::now());
  return static_cast<uint32_t>(
      std::max<int64_t>(1, std::min(remaining, kPreviewTick).count()));
}

bool Session::DeferMitsumePreview(commands::Command* command) {
  if (!pending_mitsume_ ||
      MitsumeClock::now() >= pending_mitsume_->live_limit ||
      mitsume_worker_->Settled(pending_mitsume_->ticket) ||
      MitsumeQuery(command->input()) != pending_mitsume_->query ||
      !pending_mitsume_->ranking->Current(context_->GetConfig()) ||
      !OutputPendingLiveConversion(command)) {
    return false;
  }
  AttachCachedLiveConversionSuggestionCandidateWindow(command->mutable_output(),
                                                      &command->input());
  AttachDelayedLiveConversionCallback(command);
  command->mutable_output()->mutable_callback()->set_delay_millisec(
      NextLiveDelay(0));
  return true;
}

bool Session::HasIncompleteMitsumeReading(const commands::Input& input,
                                          absl::string_view key) const {
  // Mixed input with no safe ranking must still take the V8 timer path.
  return !pending_mitsume_ && !context_->composer().HasShiftAscii() &&
         context_->composer().GetPendingRomanInputLength() != 0 &&
         !mitsume::ValidReading(key) && CanUseMitsume(input);
}

bool Session::ScheduleEditedReading(commands::Command* command) {
  PrepareMitsume(command->input());
  if (context_->composer().HasShiftAscii()) {
    return MaybeScheduleLiveConversion(command);
  }
  if (pending_mitsume_) {
    pending_mitsume_->edited = true;
  } else if (!HasIncompleteMitsumeReading(
                 command->input(),
                 context_->composer().GetQueryForConversion())) {
    return MaybeStartLiveConversionAfterEditing(command);
  }
  return MaybeScheduleLiveConversion(command);
}

bool Session::MaybeScheduleLiveConversion(
    commands::Command* command,
    PassiveSuggestionSnapshot* held_suggestion) {
  if (!LiveConversionEnabled(*context_)) {
    return false;
  }

  if (context_->state() != ImeContext::COMPOSITION) {
    return false;
  }

  if (context_->composer().GetInputFieldType() == commands::Context::PASSWORD) {
    return false;
  }

  const size_t length = context_->composer().GetLength();
  const std::string key = context_->composer().GetQueryForConversion();

  const bool should_skip_live_conversion =
      !LiveReadingAllowed(context_->composer(), key) ||
      ShouldSkipLiveConversionForCompositionKey(
          key,
          GetLiveConversionMinKeyLength(context_->GetConfig()));
  const bool cursor_at_end = length == context_->composer().GetCursor();

  if (should_skip_live_conversion || !cursor_at_end) {

    CancelPendingLiveConversion();
    return false;
  }

  const bool edited = pending_mitsume_ && pending_mitsume_->edited;
  const uint32_t delay_msec =
      edited ? 0 : GetLiveConversionDelayMillisec(context_->GetConfig());
  // A pending Roman chunk can be rewritten in place. Converting it now
  // would make the next completed kana fail the stable-prefix check.
  // Use Composer semantics, independent of dimming and of the active table.
  // A trailing n that already resolves to ん remains eligible for ranking.
  const bool unresolved = HasIncompleteMitsumeReading(command->input(), key);
  ScheduleMitsumePreview(delay_msec);
  if (!unresolved && delay_msec == 0 &&
      (!pending_mitsume_ ||
       pending_mitsume_->live_limit == MitsumeClock::time_point{})) {
    if (edited) return MaybeStartLiveConversionAfterEditing(command);
    return MaybeStartLiveConversionInternal(
        command, /*allow_zenz_live_correction=*/true, held_suggestion);
  }

  ++live_conversion_generation_;
  live_conversion_pending_ = true;
  pending_live_conversion_generation_ = live_conversion_generation_;
  pending_live_conversion_key_ = key;
  pending_live_conversion_input_ = command->input();
  pending_live_conversion_suggestion_candidate_window_.Clear();
  pending_live_conversion_suggestion_context_.reset();
  pending_live_conversion_holds_passive_suggestion_ = false;

  if (!OutputPendingLiveConversion(command)) {
    // Avoid showing raw hiragana fallback. If pending display cannot be built
    // from the stable converted prefix, materialize live conversion immediately.
    if (edited) return MaybeStartLiveConversionAfterEditing(command);
    return MaybeStartLiveConversion(command);
  }

  // On Linux, overlap the first automatic correction's model startup with
  // an actual pending live conversion. A missing privacy or focus marker is
  // not permission. No reading, context, history or deadline goes to Start.
  if constexpr (nagamochi::kLinuxRuntimeV2) {
    const auto& input = command->input();
    const auto& now = input.context();
    const auto& start = context_->client_context();
    const auto& cfg = context_->GetConfig();
    if (!edited && !unresolved && delay_msec > 0 &&
        input.type() == commands::Input::SEND_KEY && input.has_key() &&
        AutomaticZenzEnabled(cfg) && !cfg.use_auto_conversion() &&
        length >= GetZenzLiveCorrectionMinKeyLength(cfg) &&
        now.has_revision() && start.has_revision() &&
        now.has_is_private_input() && start.has_is_private_input() &&
        RankingAndFeedbackAllowed(cfg) && RankingAndFeedbackAllowed(input.config()) &&
        NagamochiContextAllowed(input) && MayUseZenzForConversion(input) &&
        EvaluateZenzLiveKeyPrivacy(key).allow) {
      EnsureZenzLiveCorrector()->Start(/*prepare_runtime=*/true);
    }
  }

  if (held_suggestion != nullptr) {
    if (AttachPassiveSuggestionSnapshot(
            command->input(), held_suggestion, command->mutable_output())) {
      pending_live_conversion_suggestion_candidate_window_ =
          held_suggestion->candidate_window;
      pending_live_conversion_suggestion_context_ =
          std::move(held_suggestion->context);
      pending_live_conversion_holds_passive_suggestion_ = true;
      live_conversion_suggestion_candidate_window_.Clear();
      live_conversion_suggestion_context_.reset();
    } else {
      command->mutable_output()->clear_candidate_window();
    }
  } else if (
      AttachLiveConversionSuggestionCandidateWindow(
          command->input(), command->mutable_output())) {
    pending_live_conversion_suggestion_candidate_window_ =
        command->output().candidate_window();
    pending_live_conversion_suggestion_context_ =
        std::move(live_conversion_suggestion_context_);
    live_conversion_suggestion_candidate_window_.Clear();
  }
  if (!unresolved) AttachDelayedLiveConversionCallback(command);

  return true;
}

void Session::OutputActiveLiveConversion(commands::Command* command) {
  Output(command);

  if (command->output().has_preedit()) {
    RestorePreeditSegmentKeysForSymbolStyle(
        live_conversion_preedit_.empty() ? live_conversion_key_
                                         : live_conversion_preedit_,
        command->mutable_output()->mutable_preedit());
  }

  command->mutable_output()->set_live_conversion(true);
  command->mutable_output()->set_live_conversion_pending(false);
  AttachCachedLiveConversionSuggestionCandidateWindow(command->mutable_output(),
                                                      &command->input());
  OverrideOutputWithDeferredZenzLivePresentation(command);
}

// Reconstruct the current display from its owners. Never replay a previous
// Output: it could contain a result, a deletion range or obsolete candidate
// IDs.
bool Session::RedisplayLiveConversion(commands::Command* command, bool rearm) {
  if (live_conversion_pending_) {
    if (context_->state() == ImeContext::COMPOSITION &&
        OutputPendingLiveConversion(command)) {
      AttachCachedLiveConversionSuggestionCandidateWindow(
          command->mutable_output(), &command->input());
      if (rearm) AttachDelayedLiveConversionCallback(command);
      return true;
    }
    // An explicit conversion or an incompatible snapshot supersedes the timer.
    CancelPendingLiveConversion();
  }
  if (!live_conversion_active_ || context_->state() != ImeContext::CONVERSION) {
    return false;
  }
  if (HasVisibleZenzLiveCorrection()) {
    return OutputZenzLiveCorrection(zenz_live_value_, command);
  }
  if (pending_zenz_live_.pending) {
    return OutputCurrentLiveConversionWithZenzPending(command);
  }
  OutputActiveLiveConversion(command);
  return true;
}

bool Session::IgnoreStaleDelayedLiveConversion(commands::Command* command) {
  command->mutable_output()->set_consumed(true);
  if (!RedisplayLiveConversion(command, /*rearm=*/false))
    OutputFromState(command);
  return true;
}

bool Session::StaleShiftAsciiCallback(const commands::Input& input) const {
  if (!context_->composer().HasShiftAscii()) return false;
  const auto& client = context_->client_context();
  const auto& now = input.context();
  return (client.has_revision() && now.has_revision() &&
          client.revision() != now.revision()) ||
         now.input_field_type() == commands::Context::PASSWORD ||
         (now.is_private_input() && !client.is_private_input());
}

bool Session::ApplyDelayedLiveConversion(commands::Command* command) {
  command->mutable_output()->set_consumed(true);

  const commands::SessionCommand& session_command =
      command->input().command();

  if (!live_conversion_pending_) {
    return IgnoreStaleDelayedLiveConversion(command);
  }

  if (!session_command.has_live_conversion_generation() ||
      session_command.live_conversion_generation() !=
          pending_live_conversion_generation_) {
    return IgnoreStaleDelayedLiveConversion(command);
  }

  if (!session_command.has_live_conversion_key() ||
      session_command.live_conversion_key() != pending_live_conversion_key_) {
    return IgnoreStaleDelayedLiveConversion(command);
  }

  if (context_->state() != ImeContext::COMPOSITION) {
    return IgnoreStaleDelayedLiveConversion(command);
  }

  const std::string current_key = context_->composer().GetQueryForConversion();
  if (current_key != pending_live_conversion_key_) {
    return IgnoreStaleDelayedLiveConversion(command);
  }
  if (StaleShiftAsciiCallback(command->input())) {
    PrepareNagamochi(command->input());
    DiscardMitsume();
    CancelPendingLiveConversion();
    OutputFromState(command);
    return true;
  }
  PrepareNagamochi(command->input());

  const size_t length = context_->composer().GetLength();
  const bool should_skip_live_conversion =
      !LiveReadingAllowed(context_->composer(), current_key) ||
      ShouldSkipLiveConversionForCompositionKey(
          current_key,
          GetLiveConversionMinKeyLength(context_->GetConfig()));
  const bool cursor_at_end = length == context_->composer().GetCursor();

  if (should_skip_live_conversion || !cursor_at_end) {

    CancelPendingLiveConversion();
    OutputFromState(command);
    return true;
  }

  if (IsLiveBackspacePending()) {
    if (*pending_live_conversion_presentation_->backspace_delay_msec == 0 ||
        context_->client_context().is_private_input() ||
        command->input().context().is_private_input() ||
        context_->client_context().input_field_type() !=
            commands::Context::NORMAL ||
        command->input().context().input_field_type() !=
            commands::Context::NORMAL ||
        context_->composer().GetInputFieldType() != commands::Context::NORMAL) {
      return IgnoreStaleDelayedLiveConversion(command);
    }
    if (DeferMitsumePreview(command)) return true;
    UpdateCompositionDirection(command->input().context());
    pending_live_conversion_presentation_.reset();
    return MaybeStartLiveConversionAfterEditing(command);
  }
  if (DeferMitsumePreview(command)) return true;
  UpdateCompositionDirection(command->input().context());
  if (pending_mitsume_ && pending_mitsume_->edited)
    return MaybeStartLiveConversionAfterEditing(command);
  return MaybeStartLiveConversion(command);
}

std::string Session::BuildZenzFeedbackContextClass(
    absl::string_view left_context) const {
  const ZenzContextSanitizationResult result =
      zenz_context_sanitizer_.SanitizeForZenz(
          left_context, GetZenzLiveCorrectionLeftContextLength(
                            context_->GetConfig()));

  // Do not persist raw context or reversible context snippets.  Feedback uses
  // only a coarse non-reversible class.
  return result.context_class.empty() ? "empty" : result.context_class;
}

void Session::RecordZenzLiveCorrectionAccepted(
    absl::string_view key,
    absl::string_view left_context,
    absl::string_view value) {
  if (!CanRecordZenzFeedback()) {
    return;
  }

  if (key.empty() || value.empty()) {
    LOG(ERROR) << "[zenz-feedback] skip accepted empty key/value";
    return;
  }

  const ZenzTextPrivacyDecision key_privacy =
      EvaluateZenzLiveKeyPrivacy(key);
  if (!key_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] skip accepted key_privacy reason=",
        key_privacy.reason,
        " ",
        ZenzRedactedTextStats("key", key)));
    return;
  }

  const ZenzTextPrivacyDecision value_privacy =
      EvaluateZenzLiveValuePrivacy(value);
  if (!value_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] skip accepted value_privacy reason=",
        value_privacy.reason,
        " ",
        ZenzRedactedTextStats("value", value)));
    return;
  }

  const std::string context_class =
      BuildZenzFeedbackContextClass(left_context);

  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] accepted ",
      ZenzRedactedTextStats("key", key),
      " ", ZenzRedactedTextStats("value", value),
      " context_class=", context_class));

  // ZenzFeedbackStore owns only the full request/response pair.  More general
  // learning from an accepted correction is handled separately through Mozc
  // history below.
  zenz_feedback_store_.RecordAccepted(key, context_class, value);

  ZenzDebugOutput("[zenz-feedback] RecordAccepted returned");
}

bool Session::MaybeLearnZenzCandidateToMozcHistory(
    absl::string_view key,
    absl::string_view value,
    std::vector<uint64_t>* revert_ids) {
  if (!CanLearnZenzToMozcHistory()) {
    return false;
  }

  // Mozc history learning is intentionally separate from ZenzFeedbackStore.
  // The feedback TSV remains full-sequence scoped, while Mozc history can learn
  // the accepted external conversion result using converter/history semantics.
  if (key.empty() || value.empty()) {
    return false;
  }

  if (context_->composer().GetInputFieldType() ==
      commands::Context::PASSWORD) {
    return false;
  }

  const ZenzTextPrivacyDecision key_privacy =
      EvaluateZenzLiveKeyPrivacy(key);
  if (!key_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] skip mozc history key_privacy reason=",
        key_privacy.reason,
        " ",
        ZenzRedactedTextStats("key", key)));
    return false;
  }

  const ZenzTextPrivacyDecision value_privacy =
      EvaluateZenzLiveValuePrivacy(value);
  if (!value_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] skip mozc history value_privacy reason=",
        value_privacy.reason,
        " ",
        ZenzRedactedTextStats("value", value)));
    return false;
  }

  if (revert_ids == nullptr) {
    return context_->mutable_converter()->LearnExternalConversionResult(
        key, value, context_->client_context());
  }

  const uint64_t revert_id =
      context_->mutable_converter()->LearnExternalConversionResultReversibly(
          key, value, context_->client_context());
  if (revert_id == 0) {
    return false;
  }
  revert_ids->push_back(revert_id);
  return true;
}

int Session::MaybeLearnZenzReverseSegmentsToMozcHistory(
    const std::vector<std::pair<std::string, std::string>>& segments,
    std::vector<uint64_t>* revert_ids) {
  int learned_count = 0;
  for (const auto& [key, value] : segments) {
    if (MaybeLearnZenzCandidateToMozcHistory(key, value, revert_ids)) {
      ++learned_count;
    }
  }
  return learned_count;
}

int Session::MaybeLearnZenzProjectedSegmentsToMozcHistory(
    const std::vector<ZenzProjectedLearningSegment>& segments,
    std::vector<uint64_t>* revert_ids) {
  if (!CanLearnZenzToMozcHistory()) {
    return 0;
  }
  if (context_->composer().GetInputFieldType() ==
      commands::Context::PASSWORD) {
    return 0;
  }

  int learned_count = 0;
  std::vector<ExternalConversionSegment> external_span;
  external_span.reserve(segments.size());

  auto flush_span = [&]() {
    if (external_span.empty()) {
      return;
    }

    bool has_learning_signal = external_span.front().boundary_resized;
    for (const ExternalConversionSegment& segment : external_span) {
      has_learning_signal = has_learning_signal || segment.is_reranked;
    }
    if (!has_learning_signal) {
      external_span.clear();
      return;
    }

    bool learned_span = false;
    if (revert_ids == nullptr) {
      learned_span =
          context_->mutable_converter()->LearnExternalConversionSegments(
              external_span, context_->client_context());
    } else {
      const uint64_t revert_id =
          context_->mutable_converter()
              ->LearnExternalConversionSegmentsReversibly(
                  external_span, context_->client_context());
      if (revert_id != 0) {
        revert_ids->push_back(revert_id);
        learned_span = true;
      }
    }

    if (learned_span) {
      learned_count += static_cast<int>(external_span.size());
      external_span.clear();
      return;
    }

    // A structured commit can still fail for a local downstream reason.
    // Preserve only explicit rerank evidence as independent single-segment
    // learning; never synthesize boundary history from a degraded span.
    for (const ExternalConversionSegment& segment : external_span) {
      if (segment.is_reranked &&
          MaybeLearnZenzCandidateToMozcHistory(
              segment.key, segment.value, revert_ids)) {
        ++learned_count;
      }
    }
    external_span.clear();
  };

  bool span_boundary_resized = false;
  for (const ZenzProjectedLearningSegment& segment : segments) {
    const std::string& key = segment.key;
    const std::string& value = segment.value;

    // An unresolved aggregate proves only its outer correspondence. Keep it as
    // a barrier between independently safe spans, but never generalize it as a
    // synthetic reranked segment when native resegmentation failed.
    if (segment.needs_native_resolution) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] split projected mozc history unresolved native ",
          ZenzRedactedTextStats("key", key),
          " ", ZenzRedactedTextStats("value", value)));
      flush_span();
      continue;
    }

    if (key.empty() || value.empty()) {
      flush_span();
      continue;
    }

    const ZenzTextPrivacyDecision key_privacy =
        EvaluateZenzLiveKeyPrivacy(key);
    if (!key_privacy.allow) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] split projected mozc history key_privacy reason=",
          key_privacy.reason,
          " ",
          ZenzRedactedTextStats("key", key)));
      flush_span();
      continue;
    }

    const ZenzTextPrivacyDecision value_privacy =
        EvaluateZenzLiveValuePrivacy(value);
    if (!value_privacy.allow) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] split projected mozc history value_privacy reason=",
          value_privacy.reason,
          " ",
          ZenzRedactedTextStats("value", value)));
      flush_span();
      continue;
    }

    if (!external_span.empty() &&
        span_boundary_resized != segment.boundary_resized) {
      flush_span();
    }
    if (external_span.empty()) {
      span_boundary_resized = segment.boundary_resized;
    }

    external_span.push_back(
        {key, value, segment.is_reranked, segment.boundary_resized});
  }

  flush_span();
  return learned_count;
}

void Session::ApplyPendingZenzAcceptedMozcHistoryLearning() {
  if (!pending_zenz_feedback_.pending ||
      pending_zenz_feedback_.action !=
          PendingZenzFeedback::Action::kAccepted ||
      !pending_zenz_feedback_.mozc_history_learning_requested ||
      pending_zenz_feedback_.mozc_history_learning_applied) {
    return;
  }

  // Mark this commit point exactly once. If privacy/configuration now denies
  // learning, never re-attempt it when the rollback window later closes.
  pending_zenz_feedback_.mozc_history_learning_applied = true;
  if (!CanLearnZenzToMozcHistory()) {
    return;
  }
  std::vector<uint64_t>* revert_ids =
      &pending_zenz_feedback_.mozc_history_revert_ids;

  const int projected_segment_learning_count =
      MaybeLearnZenzProjectedSegmentsToMozcHistory(
          pending_zenz_feedback_.reverse_projected_learning_segments,
          revert_ids);

  bool learned_to_mozc_history = false;
  int reverse_segment_learning_count = 0;
  if (projected_segment_learning_count == 0 &&
      !pending_zenz_feedback_.has_shift_literals) {
    learned_to_mozc_history =
        MaybeLearnZenzCandidateToMozcHistory(
            pending_zenz_feedback_.key,
            pending_zenz_feedback_.value,
            revert_ids);
    reverse_segment_learning_count =
        MaybeLearnZenzReverseSegmentsToMozcHistory(
            pending_zenz_feedback_.reverse_learning_segments,
            revert_ids);
  }

  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] commit-point mozc history applied projected=",
      projected_segment_learning_count,
      " fallback_full=", ZenzBool(learned_to_mozc_history),
      " reverse_segments=", reverse_segment_learning_count,
      " revert_handles=", revert_ids->size(),
      " context_class=", pending_zenz_feedback_.context_class));
}

bool Session::HasVisibleZenzLiveCorrection() const {
  if (zenz_live_visible_generation_ == 0 ||
      zenz_live_key_.empty() ||
      zenz_live_value_.empty() ||
      zenz_live_mozc_value_.empty()) {
    return false;
  }

  if (!live_conversion_active_) {
    return false;
  }

  if (context_->state() != ImeContext::CONVERSION) {
    return false;
  }

  if (live_conversion_key_ != zenz_live_key_) {
    return false;
  }

  if (live_conversion_value_ != zenz_live_mozc_value_) {
    return false;
  }

  return true;
}

void Session::SetPendingZenzFeedbackAccepted(
    absl::string_view key,
    absl::string_view context_class,
    absl::string_view value) {
  const bool record_feedback = CanRecordZenzFeedback(context_class);
  const bool learn_mozc_history = CanLearnZenzToMozcHistory();
  if (!record_feedback && !learn_mozc_history) {
    return;
  }

  if (key.empty() || value.empty()) {
    return;
  }

  const ZenzTextPrivacyDecision key_privacy =
      EvaluateZenzLiveKeyPrivacy(key);
  if (!key_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] skip pending accepted key_privacy reason=",
        key_privacy.reason,
        " ",
        ZenzRedactedTextStats("key", key)));
    return;
  }

  const ZenzTextPrivacyDecision value_privacy =
      EvaluateZenzLiveValuePrivacy(value);
  if (!value_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] skip pending accepted value_privacy reason=",
        value_privacy.reason,
        " ",
        ZenzRedactedTextStats("value", value)));
    return;
  }

  pending_zenz_feedback_.pending = true;
  pending_zenz_feedback_.action = PendingZenzFeedback::Action::kAccepted;
  pending_zenz_feedback_.key = std::string(key);
  pending_zenz_feedback_.context_class =
      context_class.empty() ? "empty" : std::string(context_class);
  pending_zenz_feedback_.value = std::string(value);
  pending_zenz_feedback_.reason.clear();
  pending_zenz_feedback_.has_final_committed_value = false;
  pending_zenz_feedback_.final_committed_value.clear();
  pending_zenz_feedback_.require_final_committed_key_match = false;
  pending_zenz_feedback_.final_committed_key.clear();
  pending_zenz_feedback_.feedback_acceptance_write_succeeded = false;
  pending_zenz_feedback_.mozc_history_learning_requested = learn_mozc_history;
  // Native Japanese islands can be learned independently. Never teach
  // the entire mixed phrase as a substitute for a failed projection.
  pending_zenz_feedback_.has_shift_literals = context_->composer().HasShiftAscii();
  pending_zenz_feedback_.mozc_history_learning_applied = false;
  pending_zenz_feedback_.mozc_history_revert_ids.clear();

  // A=ON/C=OFF records the full sequence without constructing generalized
  // Mozc-learning segments. A=OFF/C=ON does the converse.
  if (!learn_mozc_history) {
    pending_zenz_feedback_.feedback_acceptance_write_succeeded =
        zenz_feedback_store_.RecordAccepted(
            pending_zenz_feedback_.key,
            pending_zenz_feedback_.context_class,
            pending_zenz_feedback_.value);
    return;
  }

  ZenzReverseLearningProjection reverse_learning_projection =
      BuildZenzReverseLearningSegmentsFromPreedit(
          live_conversion_preedit_output_, key, value);

  auto is_projected_segment_learnable =
      [&](const ZenzProjectedLearningSegment& projected) {
        return !projected.key.empty() && !projected.value.empty() &&
               EvaluateZenzLiveKeyPrivacy(projected.key).allow &&
               EvaluateZenzLiveValuePrivacy(projected.value).allow;
      };

  auto append_native_resolution =
      [&](absl::Span<const ZenzProjectedLearningSegment> projected_span,
          absl::string_view reason,
          std::vector<ZenzProjectedLearningSegment>* output) -> bool {
        if (projected_span.empty() || output == nullptr) {
          return false;
        }

        // Prefer the exact live-Mozc boundaries whenever projection already
        // proved them. A fixed-boundary immutable conversion is stronger
        // evidence than reverse conversion because it does not have to infer
        // reading boundaries from the accepted surface. Native resegmentation
        // remains the fallback only when these known boundaries cannot
        // reproduce the accepted surfaces.
        bool all_boundaries_known = true;
        std::vector<ExternalConversionSegment> fixed_boundary_segments;
        fixed_boundary_segments.reserve(projected_span.size());
        for (const ZenzProjectedLearningSegment& projected : projected_span) {
          if (projected.needs_native_resolution ||
              projected.boundary_resized) {
            all_boundaries_known = false;
            break;
          }
          fixed_boundary_segments.push_back(
              {projected.key, projected.value, false, false});
        }

        if (all_boundaries_known) {
          std::vector<ExternalConversionSegment> evaluated_segments;
          if (context_->mutable_converter()->EvaluateExternalConversionSegments(
                  fixed_boundary_segments, context_->client_context(),
                  &evaluated_segments) &&
              evaluated_segments.size() == projected_span.size()) {
            bool exact_fixed_boundary_match = true;
            for (size_t i = 0; i < evaluated_segments.size(); ++i) {
              if (evaluated_segments[i].key != projected_span[i].key ||
                  evaluated_segments[i].value != projected_span[i].value ||
                  evaluated_segments[i].boundary_resized) {
                exact_fixed_boundary_match = false;
                break;
              }
            }

            if (exact_fixed_boundary_match) {
              size_t reranked_count = 0;
              for (size_t i = 0; i < evaluated_segments.size(); ++i) {
                const bool is_reranked =
                    evaluated_segments[i].is_reranked ||
                    projected_span[i].is_reranked;
                if (is_reranked) {
                  ++reranked_count;
                }
                output->push_back(
                    {evaluated_segments[i].key, evaluated_segments[i].value,
                     is_reranked, false, false, {}});
              }

              ZenzDebugOutput(absl::StrCat(
                  "[zenz-feedback] fixed-boundary projection preserved ",
                  reason, " segments=", evaluated_segments.size(),
                  " reranked=", reranked_count));
              return true;
            }
          }
        }

        std::string span_key;
        std::string span_value;
        std::vector<std::string> baseline_keys;
        for (const ZenzProjectedLearningSegment& projected : projected_span) {
          span_key.append(projected.key);
          span_value.append(projected.value);
          if (projected.needs_native_resolution &&
              !projected.baseline_keys.empty()) {
            baseline_keys.insert(baseline_keys.end(),
                                 projected.baseline_keys.begin(),
                                 projected.baseline_keys.end());
          } else {
            baseline_keys.push_back(projected.key);
          }
        }

        std::vector<ExternalConversionSegment> native_segments;
        if (!context_->mutable_converter()->ResolveExternalConversionSegments(
                span_key, span_value, context_->client_context(),
                &native_segments)) {
          return false;
        }

        if (native_segments.empty()) {
          return false;
        }

        bool boundary_resized =
            native_segments.size() != baseline_keys.size();
        if (!boundary_resized) {
          for (size_t i = 0; i < native_segments.size(); ++i) {
            if (native_segments[i].key != baseline_keys[i]) {
              boundary_resized = true;
              break;
            }
          }
        }

        bool one_to_one_projection =
            native_segments.size() == projected_span.size();
        if (one_to_one_projection) {
          for (size_t i = 0; i < native_segments.size(); ++i) {
            if (native_segments[i].key != projected_span[i].key ||
                native_segments[i].value != projected_span[i].value) {
              one_to_one_projection = false;
              break;
            }
          }
        }

        size_t reranked_count = 0;
        for (size_t i = 0; i < native_segments.size(); ++i) {
          const ExternalConversionSegment& segment = native_segments[i];
          const bool is_reranked =
              segment.is_reranked ||
              (one_to_one_projection && projected_span[i].is_reranked);
          if (is_reranked) {
            ++reranked_count;
          }
          output->push_back(
              {segment.key, segment.value, is_reranked,
               boundary_resized, false, {}});
        }

        ZenzDebugOutput(absl::StrCat(
            "[zenz-feedback] native resegmentation resolved ", reason,
            " segments=", native_segments.size(),
            " reranked=", reranked_count,
            " boundary_resized=", ZenzBool(boundary_resized)));
        return true;
      };

  // Context-loss hardening is useful for reusable lexical choices such as
  // "げんしょう -> 現象", but it is optional learning work. Bound the number
  // of extra fixed-boundary conversions per accepted Zenz result so
  // punctuation-heavy text cannot turn history enrichment into input latency.
  constexpr size_t kMaxContextLossProbesPerAcceptedFeedback = 2;
  size_t context_loss_probe_count = 0;

  auto append_context_loss_hardening =
      [&](absl::Span<const ZenzProjectedLearningSegment> evaluation_prefix,
          absl::Span<const ZenzProjectedLearningSegment> lexical_island,
          std::vector<ZenzProjectedLearningSegment>* output) -> bool {
        if (evaluation_prefix.empty() || lexical_island.empty() ||
            output == nullptr) {
          return false;
        }

        std::vector<ExternalConversionSegment> expected_segments;
        expected_segments.reserve(evaluation_prefix.size());
        for (const ZenzProjectedLearningSegment& projected :
             evaluation_prefix) {
          if (projected.needs_native_resolution ||
              projected.boundary_resized) {
            return false;
          }
          expected_segments.push_back(
              {projected.key, projected.value, false, false});
        }

        if (context_loss_probe_count >=
            kMaxContextLossProbesPerAcceptedFeedback) {
          ZenzDebugOutput(
              "[zenz-feedback] context-loss probe budget exhausted");
          return false;
        }
        ++context_loss_probe_count;

        std::vector<ExternalConversionSegment> evaluated_segments;
        if (!context_->mutable_converter()->EvaluateExternalConversionSegments(
                expected_segments, context_->client_context(),
                &evaluated_segments)) {
          return false;
        }

        if (evaluated_segments.size() != evaluation_prefix.size()) {
          return false;
        }

        for (size_t i = 0; i < evaluated_segments.size(); ++i) {
          if (evaluated_segments[i].key != evaluation_prefix[i].key ||
              evaluated_segments[i].value != evaluation_prefix[i].value ||
              evaluated_segments[i].boundary_resized) {
            return false;
          }
        }

        // The prefix probe preserves every already-typed segment and removes
        // only future right context. Therefore only the final lexical segment
        // has direct evidence of context loss. Do not promote earlier non-top
        // candidates merely because they are lower ranked in a history-free
        // probe.
        if (!evaluated_segments.back().is_reranked) {
          return false;
        }

        for (size_t i = 0; i < lexical_island.size(); ++i) {
          const ZenzProjectedLearningSegment& segment = lexical_island[i];
          output->push_back(
              {segment.key, segment.value,
               i + 1 == lexical_island.size(),
               false, false, {}});
        }

        ZenzDebugOutput(absl::StrCat(
            "[zenz-feedback] fixed-boundary context-loss hardening prefix=",
            evaluated_segments.size(), " island=", lexical_island.size(),
            " reranked=1"));
        return true;
      };
  // Punctuation and other non-learnable projected units divide the accepted
  // text into lexical islands. Within each island, re-run Mozc-native
  // resegmentation only for the smallest range that actually changed. This is
  // important when a changed lexical item is embedded in a larger live-Mozc
  // segment, e.g.
  //   key:   きいたりするげんしょう(
  //   Mozc:  聞いたりする減少（
  //   Zenz:  聞いたりする現象（
  // Stage 2D can peel the unchanged '(' separator. The resolver below then
  // sees "きいたりするげんしょう" -> "聞いたりする現象" and can recover
  // [きいたりする][げんしょう], allowing boundary history and candidate
  // history to be learned without teaching any boundary across punctuation.
  if (!reverse_learning_projection.projected_segments.empty()) {
    const std::vector<ZenzProjectedLearningSegment> projected_segments =
        reverse_learning_projection.projected_segments;
    std::vector<ZenzProjectedLearningSegment> resolved_projection;
    resolved_projection.reserve(projected_segments.size());

    size_t island_begin = 0;
    while (island_begin < projected_segments.size()) {
      if (!is_projected_segment_learnable(
              projected_segments[island_begin])) {
        ZenzProjectedLearningSegment separator =
            projected_segments[island_begin];
        separator.boundary_resized = false;
        separator.needs_native_resolution = false;
        separator.baseline_keys.clear();
        resolved_projection.push_back(std::move(separator));
        ++island_begin;
        continue;
      }

      size_t island_end = island_begin;
      while (island_end < projected_segments.size() &&
             is_projected_segment_learnable(
                 projected_segments[island_end])) {
        ++island_end;
      }

      size_t first_changed = island_end;
      size_t last_changed = island_begin;
      for (size_t i = island_begin; i < island_end; ++i) {
        if (projected_segments[i].is_reranked ||
            projected_segments[i].needs_native_resolution) {
          if (first_changed == island_end) {
            first_changed = i;
          }
          last_changed = i;
        }
      }

      if (first_changed == island_end) {
        const absl::Span<const ZenzProjectedLearningSegment> unchanged_island(
            projected_segments.data() + island_begin,
            island_end - island_begin);
        const bool has_following_separator =
            island_end < projected_segments.size() &&
            !is_projected_segment_learnable(projected_segments[island_end]);

        // Full-context Mozc may already show the accepted surface because of
        // future right context that has not been typed yet. Preserve all
        // already-typed left context in the read-only prefix probe, omit the
        // following separator/right context, and harden only the final lexical
        // segment when that exact surface stops being top-ranked.
        const absl::Span<const ZenzProjectedLearningSegment> evaluation_prefix(
            projected_segments.data(), island_end);
        if (!has_following_separator ||
            !append_context_loss_hardening(
                evaluation_prefix, unchanged_island,
                &resolved_projection)) {
          for (size_t i = island_begin; i < island_end; ++i) {
            resolved_projection.push_back(projected_segments[i]);
          }
        }
        island_begin = island_end;
        continue;
      }

      for (size_t i = island_begin; i < first_changed; ++i) {
        resolved_projection.push_back(projected_segments[i]);
      }

      const absl::Span<const ZenzProjectedLearningSegment> changed_span(
          projected_segments.data() + first_changed,
          last_changed - first_changed + 1);
      const bool range_resolved = append_native_resolution(
          changed_span, "lexical island", &resolved_projection);

      if (!range_resolved) {
        for (size_t i = first_changed; i <= last_changed; ++i) {
          ZenzProjectedLearningSegment projected = projected_segments[i];

          // If the failed changed range contains several projected units, an
          // unresolved aggregate inside it may still be independently
          // resolvable. Preserve that narrower fallback. For a one-unit range
          // the exact same key/value was already tried above, so do not probe
          // it twice.
          if (projected.needs_native_resolution &&
              first_changed != last_changed) {
            const absl::Span<const ZenzProjectedLearningSegment> local_span(
                &projected_segments[i], 1);
            if (append_native_resolution(local_span, "local span",
                                         &resolved_projection)) {
              continue;
            }
          }

          if (projected.needs_native_resolution) {
            // Native resegmentation failed, so preserve the unresolved marker.
            // MaybeLearnZenzProjectedSegmentsToMozcHistory treats this unit as
            // a non-learnable span barrier instead of inventing one segment.
            projected.boundary_resized = false;
            resolved_projection.push_back(std::move(projected));
            continue;
          }

          projected.boundary_resized = false;
          projected.baseline_keys.clear();
          resolved_projection.push_back(std::move(projected));
        }
      }

      for (size_t i = last_changed + 1; i < island_end; ++i) {
        resolved_projection.push_back(projected_segments[i]);
      }

      island_begin = island_end;
    }

    reverse_learning_projection.projected_segments =
        std::move(resolved_projection);
  }

  // A projection can still be unavailable when the live snapshot does not
  // describe the accepted full key at all. Preserve the conservative
  // whole-sequence native fallback for that case.
  if (reverse_learning_projection.projected_segments.empty() &&
      !pending_zenz_feedback_.has_shift_literals) {
    std::vector<ExternalConversionSegment> native_segments;
    if (context_->mutable_converter()->ResolveExternalConversionSegments(
            key, value, context_->client_context(), &native_segments)) {
      size_t reranked_count = 0;
      bool all_native_segments_privacy_valid = true;
      for (const ExternalConversionSegment& segment : native_segments) {
        if (segment.is_reranked) {
          ++reranked_count;
        }
        if (!EvaluateZenzLiveKeyPrivacy(segment.key).allow ||
            !EvaluateZenzLiveValuePrivacy(segment.value).allow) {
          all_native_segments_privacy_valid = false;
        }
      }

      if (!native_segments.empty()) {
        bool boundary_resized = false;
        if (all_native_segments_privacy_valid) {
          const std::vector<ZenzBaselineSegment> live_baseline =
              BuildZenzBaselineSegmentsFromPreedit(
                  live_conversion_preedit_output_);
          std::vector<ZenzBaselineSegment> reconciled_live_baseline;
          if (ReconcileZenzBaselineKeysForRequest(
                  live_baseline, key, &reconciled_live_baseline)) {
            boundary_resized =
                reconciled_live_baseline.size() != native_segments.size();
            if (!boundary_resized) {
              for (size_t i = 0; i < native_segments.size(); ++i) {
                if (reconciled_live_baseline[i].key !=
                    native_segments[i].key) {
                  boundary_resized = true;
                  break;
                }
              }
            }
          }
        }

        reverse_learning_projection.projected_segments.reserve(
            native_segments.size());
        for (const ExternalConversionSegment& segment : native_segments) {
          reverse_learning_projection.projected_segments.push_back(
              {segment.key, segment.value, segment.is_reranked,
               boundary_resized, false, {}});
          if (segment.is_reranked &&
              !(segment.key == key && segment.value == value)) {
            reverse_learning_projection.changed_segments.push_back(
                {segment.key, segment.value});
          }
        }
        ZenzDebugOutput(absl::StrCat(
            "[zenz-feedback] native resegmentation resolved full sequence"
            " segments=",
            native_segments.size(), " reranked=", reranked_count,
            " boundary_resized=", ZenzBool(boundary_resized)));
      }
    }
  }

  // reverse_learning_projection.changed_segments was collected before native
  // fixed-boundary evaluation / resegmentation.  Do not let that stale local
  // evidence reappear through ConfirmPendingZenzFeedback's fallback after the
  // resolved projection changed either the surface partition or its rerank
  // evidence.  A local fallback pair remains valid only when the final
  // projection still contains the exact key/value pair with explicit rerank
  // evidence and no unresolved native-boundary question.
  std::vector<std::pair<std::string, std::string>>
      validated_changed_segments;
  validated_changed_segments.reserve(
      reverse_learning_projection.changed_segments.size());
  for (const auto& changed_segment :
       reverse_learning_projection.changed_segments) {
    const auto resolved = std::find_if(
        reverse_learning_projection.projected_segments.begin(),
        reverse_learning_projection.projected_segments.end(),
        [&](const ZenzProjectedLearningSegment& segment) {
          return !segment.needs_native_resolution && segment.is_reranked &&
                 segment.key == changed_segment.first &&
                 segment.value == changed_segment.second;
        });
    if (resolved != reverse_learning_projection.projected_segments.end()) {
      validated_changed_segments.push_back(changed_segment);
    }
  }
  reverse_learning_projection.changed_segments =
      std::move(validated_changed_segments);

  pending_zenz_feedback_.reverse_learning_segments =
      reverse_learning_projection.changed_segments;
  pending_zenz_feedback_.reverse_projected_learning_segments =
      reverse_learning_projection.projected_segments;

  // An explicit commit is authoritative positive evidence for A, independent
  // of whether C will add a Mozc history observation.
  if (record_feedback) {
    pending_zenz_feedback_.feedback_acceptance_write_succeeded =
        zenz_feedback_store_.RecordAccepted(
            pending_zenz_feedback_.key,
            pending_zenz_feedback_.context_class,
            pending_zenz_feedback_.value);
  }

  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] accepted pending with rollback window ",
      ZenzRedactedTextStats("key", key),
      " ", ZenzRedactedTextStats("value", value),
      " context_class=", pending_zenz_feedback_.context_class));
}

void Session::SetPendingZenzFeedbackComparison(
    absl::string_view key,
    absl::string_view context_class,
    absl::string_view value,
    absl::string_view reason,
    bool require_final_committed_key_match,
    ZenzOverride origin) {
  const bool remember_rejection =
      reason != "auto_block_shadow_compare" &&
      MayUseNagamochi(commands::Input::default_instance());
  const bool record_feedback = CanRecordZenzFeedback(context_class);
  if ((!remember_rejection && !record_feedback) || key.empty() ||
      value.empty()) {
    return;
  }

  const ZenzTextPrivacyDecision key_privacy = EvaluateZenzLiveKeyPrivacy(key);
  if (!key_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] skip pending comparison key_privacy reason=",
        key_privacy.reason,
        " ",
        ZenzRedactedTextStats("key", key)));
    return;
  }

  const ZenzTextPrivacyDecision value_privacy =
      EvaluateZenzLiveValuePrivacy(value);
  if (!value_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] skip pending comparison value_privacy reason=",
        value_privacy.reason,
        " ",
        ZenzRedactedTextStats("value", value)));
    return;
  }

  // A single choice can guide the next prompt and update saved feedback.
  if (remember_rejection) {
    nagamochi_rejected_key_.assign(key);
    nagamochi_rejected_value_.assign(value);
  }
  if (!record_feedback) {
    return;
  }

  pending_zenz_feedback_.pending = true;
  pending_zenz_feedback_.action =
      PendingZenzFeedback::Action::kCompareFinalCommit;
  pending_zenz_feedback_.key = std::string(key);
  pending_zenz_feedback_.context_class =
      context_class.empty() ? "empty" : std::string(context_class);
  pending_zenz_feedback_.value = std::string(value);
  pending_zenz_feedback_.reason = std::string(reason);
  pending_zenz_feedback_.has_final_committed_value = false;
  pending_zenz_feedback_.final_committed_value.clear();
  pending_zenz_feedback_.origin = origin;
  pending_zenz_feedback_.require_final_committed_key_match =
      require_final_committed_key_match;
  pending_zenz_feedback_.final_committed_key.clear();
  pending_zenz_feedback_.reverse_learning_segments.clear();
  pending_zenz_feedback_.reverse_projected_learning_segments.clear();
  pending_zenz_feedback_.feedback_acceptance_write_succeeded = false;
  pending_zenz_feedback_.mozc_history_learning_requested = false;
  pending_zenz_feedback_.mozc_history_learning_applied = false;
  pending_zenz_feedback_.mozc_history_revert_ids.clear();

  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] pending final comparison ",
      ZenzRedactedTextStats("key", pending_zenz_feedback_.key),
      " ", ZenzRedactedTextStats("value", pending_zenz_feedback_.value),
      " context_class=", pending_zenz_feedback_.context_class,
      " reason=", pending_zenz_feedback_.reason,
      " require_key_match=",
      ZenzBool(pending_zenz_feedback_.require_final_committed_key_match)));
}

void Session::SetPendingZenzFeedbackRejected(absl::string_view reason,
                                             ZenzOverride origin) {
  if (!HasVisibleZenzLiveCorrection()) {
    return;
  }

  SetPendingZenzFeedbackComparison(
      zenz_live_key_,
      zenz_live_context_class_.empty() ? "empty" : zenz_live_context_class_,
      zenz_live_value_, reason, false, origin);
}

namespace {

// A prediction can complete untyped text. Result::key may omit an inflection,
// so compare the full sequence of committed tokens, including suffixes. A
// displayed label or a matching prefix is insufficient evidence of a choice.
bool MatchesPredictionReading(const commands::Result& result,
                              absl::string_view reading) {
  if (reading.empty() || result.type() != commands::Result::STRING ||
      result.value().empty()) {
    return false;
  }
  absl::string_view surface = result.value();
  for (const auto& token : result.tokens()) {
    if (!absl::ConsumePrefix(&reading, token.key()) ||
        !absl::ConsumePrefix(&surface, token.value())) {
      return false;
    }
  }
  return reading.empty() && surface.empty();
}

}  // namespace

void Session::ObservePendingZenzFeedbackCommittedResult(
    const commands::Command& command,
    absl::string_view reason) {
  if (!pending_zenz_feedback_.pending ||
      pending_zenz_feedback_.action !=
          PendingZenzFeedback::Action::kCompareFinalCommit) {
    return;
  }

  // A direct-commit punctuation path may have already captured the user's
  // suffix-free final choice before emitting a result that contains the
  // punctuation. Do not overwrite that stronger comparison target.
  if (pending_zenz_feedback_.has_final_committed_value) {
    return;
  }

  // Only a fully committed conversion/direct commit should resolve a pending
  // final comparison. Partial segment commits stay in CONVERSION and must not
  // be interpreted as the user's final full-sequence decision.
  const bool prediction =
      pending_zenz_feedback_.origin == ZenzOverride::kPrediction;
  if (context_->state() != ImeContext::PRECOMPOSITION) {
    // Once a prefix is committed, a later result describes only the remainder.
    if (prediction && command.output().has_result()) {
      pending_zenz_feedback_ = PendingZenzFeedback();
    }
    return;
  }

  if (!command.output().has_result() ||
      !command.output().result().has_value()) {
    return;
  }

  if (!CanRecordZenzFeedback(pending_zenz_feedback_.context_class) ||
      (prediction && !MatchesPredictionReading(command.output().result(),
                                               pending_zenz_feedback_.key))) {
    pending_zenz_feedback_ = PendingZenzFeedback();
    return;
  }
  pending_zenz_feedback_.has_final_committed_value = true;
  pending_zenz_feedback_.final_committed_value =
      command.output().result().value();
  pending_zenz_feedback_.final_committed_key = command.output().result().key();

  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] observed final committed value reason=", reason,
      " ", ZenzRedactedTextStats("key", pending_zenz_feedback_.key),
      " ", ZenzRedactedTextStats("zenz_value", pending_zenz_feedback_.value),
      " ", ZenzRedactedTextStats("final_value",
                                  pending_zenz_feedback_.final_committed_value),
      " ", ZenzRedactedTextStats("final_key",
                                  pending_zenz_feedback_.final_committed_key),
      " context_class=", pending_zenz_feedback_.context_class,
      " pending_reason=", pending_zenz_feedback_.reason));
}

void Session::ConfirmPendingZenzFeedback() {
  if (!pending_zenz_feedback_.pending) {
    return;
  }

  if (!IsZenzPersistentPersonalizationContextAllowed(*context_)) {
    for (const uint64_t revert_id :
         pending_zenz_feedback_.mozc_history_revert_ids) {
      context_->mutable_converter()->ConfirmExternalConversionLearning(
          revert_id);
    }
    pending_zenz_feedback_ = PendingZenzFeedback();
    return;
  }

  if (pending_zenz_feedback_.action ==
      PendingZenzFeedback::Action::kAccepted) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] confirm pending accepted ",
        ZenzRedactedTextStats("key", pending_zenz_feedback_.key),
        " ", ZenzRedactedTextStats("value", pending_zenz_feedback_.value),
        " context_class=", pending_zenz_feedback_.context_class));

    if (pending_zenz_feedback_.mozc_history_learning_applied) {
      int confirmed_count = 0;
      for (const uint64_t revert_id :
           pending_zenz_feedback_.mozc_history_revert_ids) {
        if (context_->mutable_converter()->ConfirmExternalConversionLearning(
                revert_id)) {
          ++confirmed_count;
        }
      }
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] confirm commit-point mozc history handles=",
          confirmed_count,
          " context_class=", pending_zenz_feedback_.context_class));
    } else if (pending_zenz_feedback_.mozc_history_learning_requested &&
               CanLearnZenzToMozcHistory()) {
      // Compatibility path for callers that prepare a pending acceptance
      // without a commit-point callback. C remains authoritative here.
      const int projected_segment_learning_count =
          MaybeLearnZenzProjectedSegmentsToMozcHistory(
              pending_zenz_feedback_.reverse_projected_learning_segments);

      bool learned_to_mozc_history = false;
      int reverse_segment_learning_count = 0;
      if (projected_segment_learning_count == 0 &&
      !pending_zenz_feedback_.has_shift_literals) {
        learned_to_mozc_history =
            MaybeLearnZenzCandidateToMozcHistory(
                pending_zenz_feedback_.key,
                pending_zenz_feedback_.value);
        reverse_segment_learning_count =
            MaybeLearnZenzReverseSegmentsToMozcHistory(
                pending_zenz_feedback_.reverse_learning_segments);
      }

      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] deferred compatibility mozc history projected=",
          projected_segment_learning_count,
          " fallback_full=", ZenzBool(learned_to_mozc_history),
          " reverse_segments=", reverse_segment_learning_count,
          " context_class=", pending_zenz_feedback_.context_class));
    }
  } else if (pending_zenz_feedback_.action ==
             PendingZenzFeedback::Action::kCompareFinalCommit &&
             context_->GetConfig().use_zenz_feedback_recording()) {
    // The observed commit already passed its input-scope check. A new key
    // may belong to a different field when it closes the undo window.
    if (!pending_zenz_feedback_.has_final_committed_value) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] neutralize pending comparison without final commit ",
          ZenzRedactedTextStats("key", pending_zenz_feedback_.key),
          " ", ZenzRedactedTextStats("value", pending_zenz_feedback_.value),
          " context_class=", pending_zenz_feedback_.context_class,
          " reason=", pending_zenz_feedback_.reason));
    } else if (pending_zenz_feedback_.require_final_committed_key_match &&
               pending_zenz_feedback_.final_committed_key !=
                   pending_zenz_feedback_.key) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] neutralize shadow comparison key mismatch ",
          ZenzRedactedTextStats("key", pending_zenz_feedback_.key),
          " ", ZenzRedactedTextStats(
                   "final_key", pending_zenz_feedback_.final_committed_key),
          " context_class=", pending_zenz_feedback_.context_class));
    } else if (pending_zenz_feedback_.final_committed_value ==
               pending_zenz_feedback_.value) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] confirm final comparison accepted ",
          ZenzRedactedTextStats("key", pending_zenz_feedback_.key),
          " ", ZenzRedactedTextStats("value", pending_zenz_feedback_.value),
          " context_class=", pending_zenz_feedback_.context_class,
          " reason=", pending_zenz_feedback_.reason));

      // A matching normal commit is positive evidence for the Zenz correction,
      // but it is not an explicit Zenz commit. The normal conversion path has
      // already handled Mozc history learning, so update only the Zenz feedback
      // full-sequence observation here.
      zenz_feedback_store_.RecordAccepted(
          pending_zenz_feedback_.key,
          pending_zenz_feedback_.context_class,
          pending_zenz_feedback_.value);
    } else {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] confirm final comparison rejected ",
          ZenzRedactedTextStats("key", pending_zenz_feedback_.key),
          " ", ZenzRedactedTextStats("value", pending_zenz_feedback_.value),
          " context_class=", pending_zenz_feedback_.context_class,
          " reason=", pending_zenz_feedback_.reason));

      // Mismatching feedback remains full-sequence scoped and must not create
      // segment-local negative evidence.
      zenz_feedback_store_.RecordRejected(
          pending_zenz_feedback_.key,
          pending_zenz_feedback_.context_class,
          pending_zenz_feedback_.value,
          pending_zenz_feedback_.reason);
    }
  }

  pending_zenz_feedback_ = PendingZenzFeedback();
}

void Session::DiscardPendingZenzFeedback(absl::string_view reason,
                                         bool force_rollback) {
  if (!pending_zenz_feedback_.pending) {
    return;
  }

  // Only an accepted Zenz commit or an actually observed final Mozc commit
  // qualifies for retention.  An uncommitted Zenz proposal is not evidence.
  if (!force_rollback &&
      context_->GetConfig().preserve_learning_on_commit_undo() &&
      (pending_zenz_feedback_.action ==
           PendingZenzFeedback::Action::kAccepted ||
       pending_zenz_feedback_.has_final_committed_value)) {
    ConfirmPendingZenzFeedback();
    return;
  }

  // When A recorded an accepted observation, Undo/Backspace/Escape append
  // its positive-event compensation (not a rejected event). C's independent
  // reversible handles are reverted even if A was disabled.
  if (pending_zenz_feedback_.action ==
      PendingZenzFeedback::Action::kAccepted) {
    int reverted_mozc_history_count = 0;
    if (pending_zenz_feedback_.mozc_history_learning_applied) {
      for (auto it = pending_zenz_feedback_.mozc_history_revert_ids.rbegin();
           it != pending_zenz_feedback_.mozc_history_revert_ids.rend(); ++it) {
        if (context_->mutable_converter()->RevertExternalConversionLearning(
                *it)) {
          ++reverted_mozc_history_count;
        }
      }
    }

    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] rollback commit-point mozc history handles=",
        reverted_mozc_history_count,
        " reason=", reason));

    // Only compensate an acceptance successfully appended by A. A failed
    // append must not subtract a previously accepted observation for this key.
    // Incognito remains the exception: never write the TSV while active.
    if (pending_zenz_feedback_.feedback_acceptance_write_succeeded &&
        IsZenzPersistentPersonalizationContextAllowed(*context_)) {
      zenz_feedback_store_.RecordAcceptedRollback(
          pending_zenz_feedback_.key, pending_zenz_feedback_.context_class,
          pending_zenz_feedback_.value, reason);
    }
  }

  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] discard pending feedback reason=", reason,
      " ", ZenzRedactedTextStats("key", pending_zenz_feedback_.key),
      " ", ZenzRedactedTextStats("value", pending_zenz_feedback_.value),
      " context_class=", pending_zenz_feedback_.context_class));

  pending_zenz_feedback_ = PendingZenzFeedback();
}

bool Session::SetPendingDirectCommitLearning(
    absl::string_view key,
    absl::string_view value,
    absl::string_view reason) {
  if (key.empty() || value.empty()) {
    return false;
  }

  if (context_->client_context().is_private_input()) {
    return false;
  }

  if (context_->composer().GetInputFieldType() ==
      commands::Context::PASSWORD) {
    return false;
  }

  pending_direct_commit_learning_.pending = true;
  pending_direct_commit_learning_.key = std::string(key);
  pending_direct_commit_learning_.value = std::string(value);
  pending_direct_commit_learning_.reason = std::string(reason);

  // Keep a snapshot of the converter state immediately after the normal
  // conversion commit.  The current converter will be reset later by
  // CommitStringDirectly(), so delayed cancellation must use this snapshot to
  // revert the original rich Mozc learning.
  pending_direct_commit_learning_.revert_context =
      std::make_unique<ImeContext>(*context_);

  ZenzDebugOutput(absl::StrCat(
      "[direct-commit-learning] pending delayed revert reason=", reason,
      " ", ZenzRedactedTextStats("key",
                                 pending_direct_commit_learning_.key),
      " ", ZenzRedactedTextStats("value",
                                 pending_direct_commit_learning_.value)));

  return true;
}

bool Session::SetPendingDirectCommitLearningFromCommittedResult(
    const commands::Command& command,
    absl::string_view reason) {
  if (!command.output().has_result()) {
    return false;
  }

  const commands::Result& result = command.output().result();
  return SetPendingDirectCommitLearning(result.key(), result.value(), reason);
}

void Session::ConfirmPendingDirectCommitLearning(absl::string_view reason) {
  if (!pending_direct_commit_learning_.pending) {
    return;
  }

  // The current converter may already have been Reset() by a direct commit.
  // Finalize the saved commit's revert state without undoing its learning.
  if (pending_direct_commit_learning_.revert_context != nullptr) {
    pending_direct_commit_learning_.revert_context
        ->mutable_converter()
        ->ConfirmLastCommitLearning();
  }

  ZenzDebugOutput(absl::StrCat(
      "[direct-commit-learning] confirm reason=", reason,
      " original_reason=", pending_direct_commit_learning_.reason,
      " ", ZenzRedactedTextStats("key",
                                 pending_direct_commit_learning_.key),
      " ", ZenzRedactedTextStats("value",
                                 pending_direct_commit_learning_.value)));

  pending_direct_commit_learning_ = PendingDirectCommitLearning();
}

void Session::DiscardPendingDirectCommitLearning(absl::string_view reason,
                                                 DirectRollback mode) {
  if (!pending_direct_commit_learning_.pending) {
    return;
  }

  if (mode != DirectRollback::kCancelLearning &&
      context_->GetConfig().preserve_learning_on_commit_undo()) {
    ConfirmPendingDirectCommitLearning(reason);
    return;
  }

  if (pending_direct_commit_learning_.revert_context != nullptr) {
    auto* const converter =
        pending_direct_commit_learning_.revert_context->mutable_converter();
    if (mode == DirectRollback::kApplicationEdit) {
      converter->Revert();
    } else {
      converter->RevertCommit();
    }
  }

  ZenzDebugOutput(absl::StrCat(
      "[direct-commit-learning] discard and revert reason=", reason,
      " original_reason=", pending_direct_commit_learning_.reason,
      " ", ZenzRedactedTextStats("key",
                                 pending_direct_commit_learning_.key),
      " ", ZenzRedactedTextStats("value",
                                 pending_direct_commit_learning_.value)));

  pending_direct_commit_learning_ = PendingDirectCommitLearning();
}

void Session::HandlePendingDirectCommitLearningForKeyEvent(
    const commands::KeyEvent& key) {
  if (!pending_direct_commit_learning_.pending) {
    return;
  }

  // Called after command dispatch has selected InsertCharacter.  The raw key
  // could be Backspace/Escape in a custom mapping: its physical identity must
  // never turn an insertion action into a learning rollback.
  if (IsPureModifierKeyEvent(key)) {
    return;
  }

  ConfirmPendingDirectCommitLearning("next_real_key_after_direct_commit");
}

void Session::HandlePendingDirectCommitLearningForSessionCommand(
    commands::SessionCommand::CommandType type) {
  if (!pending_direct_commit_learning_.pending) {
    return;
  }

  switch (type) {
    case commands::SessionCommand::REVERT:
      // UNDO is handled by Undo() after validating text restoration support.
      DiscardPendingDirectCommitLearning(
          "session_command_discard_after_direct_commit");
      break;
    case commands::SessionCommand::RESET_CONTEXT:
      // Context loss commonly follows a committed search/form submission. It
      // closes the rollback window; it is not evidence that the commit was
      // undone.
      ConfirmPendingDirectCommitLearning(
          "session_command_reset_context_after_direct_commit");
      break;
    default:
      break;
  }
}

void Session::HandlePendingZenzFeedbackForKeyEvent(
    const commands::KeyEvent& key) {
  if (!pending_zenz_feedback_.pending) {
    return;
  }

  // This function is called only from InsertCharacter(), i.e. after the keymap
  // has already classified the event as text insertion.  Do not re-classify the
  // event here by key_string/key_code; some real romaji input events may have no
  // useful key_string.
  //
  // While still in conversion, keys such as Space, Enter, candidate movement,
  // and candidate shortcut selection are still part of deciding the current
  // conversion result. They must not confirm pending zenz feedback.
  if (context_->state() == ImeContext::CONVERSION) {
    return;
  }

  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] confirm pending by InsertCharacter"
      " state=", static_cast<int>(context_->state()),
      " has_key_string=", ZenzBool(key.has_key_string()),
      " key_string_bytes=",
      key.has_key_string() ? key.key_string().size() : 0,
      " has_key_code=", ZenzBool(key.has_key_code()),
      " key_code=", key.has_key_code() ? key.key_code() : 0));

  ConfirmPendingZenzFeedback();
}

void Session::HandlePendingZenzFeedbackForSessionCommand(
    commands::SessionCommand::CommandType type) {
  switch (type) {
    case commands::SessionCommand::REVERT:
      // UNDO is handled by Undo() after validating text restoration support.
      DiscardPendingZenzFeedback("session_command_discard");
      break;
    case commands::SessionCommand::RESET_CONTEXT:
      // A focus/page/context transition after commit is a confirmation, not an
      // undo. kCompareFinalCommit without an observed final value remains
      // neutral inside ConfirmPendingZenzFeedback().
      ConfirmPendingZenzFeedback();
      break;
    default:
      break;
  }
}

bool Session::HasDeferredZenzLivePresentation() const {
  return deferred_zenz_live_presentation_.has_value();
}

void Session::ClearDeferredZenzLivePresentation() {
  deferred_zenz_live_presentation_.reset();
}

void Session::OverrideOutputWithDeferredZenzLivePresentation(
    commands::Command* command) const {
  if (!HasDeferredZenzLivePresentation()) {
    return;
  }

  commands::Output* output = command->mutable_output();
  if (output->has_candidate_window() &&
      !IsPassiveLiveSuggestionCandidateWindow(output->candidate_window())) {
    output->clear_candidate_window();
  }
  *output->mutable_preedit() =
      deferred_zenz_live_presentation_->visible_preedit;
  output->set_live_conversion(true);
  // A scope change can cancel the request while retaining the visible
  // preedit. Display it like a held reading (possibly with stable clauses).
  // Neither flag schedules a timer.
  output->set_live_conversion_pending(!pending_zenz_live_.pending);
  output->set_zenz_live_correction_pending(pending_zenz_live_.pending);
  output->set_zenz_live_correction_applied(false);
}

void Session::RestoreDeferredZenzLivePresentationForEditing() {
  if (!HasDeferredZenzLivePresentation()) {
    return;
  }

  DeferredZenzLivePresentation state =
      std::move(*deferred_zenz_live_presentation_);
  deferred_zenz_live_presentation_.reset();

  ++live_conversion_generation_;
  live_conversion_pending_ = false;
  pending_live_conversion_generation_ = 0;
  pending_live_conversion_key_.clear();
  pending_live_conversion_input_.Clear();
  pending_live_conversion_suggestion_candidate_window_.Clear();
  pending_live_conversion_suggestion_context_.reset();

  CancelPendingZenzLiveCorrection();

  if (live_conversion_active_ &&
      context_->state() == ImeContext::CONVERSION) {
    live_conversion_active_ = false;
    live_conversion_from_composition_ = false;
    SetSessionState(ImeContext::COMPOSITION, context_.get());
    context_->mutable_converter()->Cancel();
  }

  live_conversion_key_ = std::move(state.previous_live_key);
  live_conversion_preedit_ = std::move(state.previous_live_preedit);
  live_conversion_value_ = std::move(state.previous_live_value);
  previous_live_prefix_ = {};
  live_conversion_preedit_output_ =
      std::move(state.previous_live_preedit_output);
  live_conversion_suggestion_candidate_window_ =
      std::move(state.previous_live_suggestion_candidate_window);
  live_conversion_suggestion_context_ =
      std::move(state.previous_live_suggestion_context);
  live_conversion_protected_spans_.clear();
}

void Session::PrepareDeferredLiveUndo(const commands::Input& input) {
  DCHECK(HasDeferredZenzLivePresentation());
  // The last visible value is the commit payload. Its raw tail is still
  // editable, so it must not become part of the verified prefix on Undo.
  auto presentation =
      CapturePendingLiveConversionPresentationForContinuedInput();
  auto window = std::move(live_conversion_suggestion_candidate_window_);
  auto owner = std::move(live_conversion_suggestion_context_);
  const bool hold = live_conversion_holds_passive_suggestion_;
  RestoreDeferredZenzLivePresentationForEditing();

  // RestoreDeferred... invalidated the old request. PopUndoContext will
  // assign a fresh generation and check the candidate owner again.
  live_conversion_pending_ = true;
  pending_live_conversion_key_ = context_->composer().GetQueryForConversion();
  pending_live_conversion_input_ = input;
  pending_live_conversion_presentation_ = std::move(presentation);
  pending_live_conversion_suggestion_candidate_window_ = std::move(window);
  pending_live_conversion_suggestion_context_ = std::move(owner);
  pending_live_conversion_holds_passive_suggestion_ = hold;
}

bool Session::CommitDeferredZenzLivePresentationForSubmit(
    commands::Command* command) {
  if (!HasDeferredZenzLivePresentation()) return false;

  const std::string visible_key = deferred_zenz_live_presentation_->visible_key;
  const std::string visible_value =
      deferred_zenz_live_presentation_->visible_value;
  if (visible_key.empty() || visible_value.empty()) {
    RestoreDeferredZenzLivePresentationForEditing();
    return CommitInternal(
        command, context_->GetRequest().zero_query_suggestion());
  }

  PrepareDeferredLiveUndo(command->input());
  PushDirectCommitUndoContext();
  ClearPendingRerankedPreeditCommitAfterConvertCancel();
  ClearLiveConversionState();
  CommitStringDirectly(visible_key, visible_value, command);
  *context_->mutable_output() = command->output();
  return true;
}

bool Session::RevealDeferredZenzLiveConversion(
    commands::Command* command) {
  if (!HasDeferredZenzLivePresentation() || !live_conversion_active_ ||
      context_->state() != ImeContext::CONVERSION) {
    return false;
  }

  const commands::Preedit live_preedit = live_conversion_preedit_output_;
  const std::string live_value = live_conversion_value_;

  CancelPendingZenzLiveCorrection();
  ClearLiveConversionState();
  context_->mutable_converter()->SetCandidateListVisible(false);

  command->mutable_output()->set_consumed(true);
  OutputMode(command);

  commands::Output* output = command->mutable_output();
  output->clear_candidate_window();
  if (live_preedit.segment_size() > 0) {
    *output->mutable_preedit() = live_preedit;
    output->mutable_preedit()->set_cursor(Util::CharsLen(live_value));
  } else {
    Output(command);
    output = command->mutable_output();
    output->clear_candidate_window();
  }

  output->set_live_conversion(false);
  output->set_live_conversion_pending(false);
  output->set_zenz_live_correction_pending(false);
  output->set_zenz_live_correction_applied(false);
  return true;
}

void Session::CancelPendingZenzLiveCorrection(bool preserve_presentation) {
  ++zenz_live_generation_;
  pending_zenz_live_ = PendingZenzLiveCorrection();
  if (!preserve_presentation) ClearDeferredZenzLivePresentation();

  if (zenz_live_corrector_ != nullptr) {
    zenz_live_corrector_->CancelPending();
  }
}

void Session::ClearZenzLiveCorrectionState() {
  ++zenz_live_generation_;
  pending_zenz_live_ = PendingZenzLiveCorrection();
  ClearDeferredZenzLivePresentation();

  if (zenz_live_corrector_ != nullptr) {
    zenz_live_corrector_->CancelPending();
  }

  zenz_live_visible_generation_ = 0;
  zenz_live_key_.clear();
  zenz_live_display_key_.clear();
  zenz_live_value_.clear();
  zenz_live_mozc_value_.clear();
  zenz_live_context_class_.clear();
  zenz_live_left_context_.clear();
  zenz_live_preedit_output_.Clear();
  zenz_live_stable_spans_.clear();
}

bool Session::MayUseZenzForConversion(const commands::Input& input,
                                      bool forced) const {
  if (ai_restrictions_.inference ||
      input.context().input_field_type() == commands::Context::PASSWORD ||
      context_->client_context().input_field_type() == commands::Context::PASSWORD ||
      context_->composer().GetInputFieldType() == commands::Context::PASSWORD) {
    return false;
  }
  if (!context_->converter().HasLocalLexiconView()) {
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
    // Ordinary conversion has already resolved the user's exact choice.
    // Only an explicit invocation can replace it. Never bypass the stricter
    // input and local-lexicon rules for an invocation of either kind.
    if (!forced && context_->converter().HasApplicablePin()) return false;
#endif
    return true;
  }
  const auto& config = context_->GetConfig();
  const auto& client = context_->client_context();
  if ((live_conversion_from_composition_ || pending_zenz_live_.local_live) &&
      !LiveConversionEnabled(*context_)) {
    return false;
  }
  if (config.incognito_mode() ||
      config.presentation_mode() || context_->GetRequest().is_incognito_mode() ||
      !context_->converter().LocalLexiconCurrent() ||
      !client.local_lexicon_normal_input() ||
      !SameLocalFocus(client, input) ||
      context_->composer().GetInputFieldType() != commands::Context::NORMAL ||
      !context_->converter().conversion_preferences().use_history ||
      context_->converter().HasLocalPin(context_->composer().GetQueryForConversion()) ||
      engine::PinnedCandidateStore::Instance().Lookup(
          context_->composer().GetQueryForConversion()).has_value()) return false;
  return IsLocalLexiconKey(client, input) ||
      (input.type() == commands::Input::SEND_COMMAND &&
       (input.command().type() == commands::SessionCommand::APPLY_LIVE_CONVERSION ||
        input.command().type() == commands::SessionCommand::APPLY_ZENZ_LIVE_CORRECTION));
}

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
bool Session::MaybePromoteSessionFeedback(
    const commands::Input& input, const ConversionPreferences& preferences,
    const commands::Input* pending_key) {
  // Only a fresh foreground conversion may read the session's observations.
  // A live timer can continue an existing grant, but never open one.
  const auto& config = context_->GetConfig();
  const auto& origin = pending_key ? *pending_key : input;
  if (!feedback_revision_ || context_->state() != ImeContext::COMPOSITION ||
      !preferences.use_history || preferences.ignore_zenz_feedback ||
      preferences.mitsume_ranking ||
      context_->converter().HasLocalLexiconView() ||
      !HasFeedbackScope(config) ||
      !config.use_zenz_feedback_promotion() ||
      !input.config().use_zenz_feedback_promotion() ||
      !origin.config().use_zenz_feedback_promotion() ||
      !CanReuseZenzFeedbackAutomatically(*context_) ||
      !CanPersistZenzLearningFromInput() || !MayUseZenzForConversion(input)) {
    return false;
  }
  const auto granted = [this](const commands::Context& ctx) {
    return ctx.linux_session_feedback_eligible() && ctx.has_revision() &&
           ctx.revision() == *feedback_revision_ && !ctx.is_private_input() &&
           ctx.input_field_type() == commands::Context::NORMAL;
  };
  const bool timer =
      pending_key && input.type() == commands::Input::SEND_COMMAND &&
      input.command().type() == commands::SessionCommand::APPLY_LIVE_CONVERSION;
  if (origin.type() != commands::Input::SEND_KEY || !origin.has_key() ||
      !granted(origin.context()) || !granted(context_->client_context()) ||
      (!timer && input.type() != commands::Input::SEND_KEY) ||
      !input.context().has_revision() ||
      input.context().revision() != *feedback_revision_) {
    return false;
  }
  const auto& composer = context_->composer();
  const std::string key = composer.GetQueryForConversion();
  if (!zenz_feedback_store_.HasSessionFeedbackForKey(key) ||
      !EvaluateZenzLiveKeyPrivacy(key).allow) {
    return false;
  }

  const auto left = FeedbackLeftContext(*context_, zenz_context_assembler_);
  if (!zenz_feedback_store_.CanUseSessionMemory(left.context_class)) {
    return false;
  }
  const auto ranked = zenz_feedback_store_.GetRankedCandidates(
      key, left.context_class, GetZenzFeedbackReusePolicy(config));
  // An unavailable winner or a tie is not evidence for a different surface.
  // GetRankedCandidates already excludes manual and automatic blocks.
  if (ranked.empty() ||
      (ranked.size() > 1 && ranked[0].total_score == ranked[1].total_score)) {
    return false;
  }
  const std::string& value = ranked.front().value;
  if (zenz_feedback_store_.SessionBlockWouldOverflow(key, left.context_class,
                                                     value) ||
      !EvaluateZenzLiveValuePrivacy(value).allow ||
      IsCandidateOnlyAutomaticEnglishValue(*context_, value) ||
      !context_->converter().HasExactConversionAlternative(key, value)) {
    return false;
  }

  // Revalidate against the *current* ordinary result, not the one from
  // acceptance. No repair may turn the stored preference into new text.
  commands::Output snapshot;
  context_->converter().FillOutput(composer, &snapshot);
  const auto& preedit = snapshot.preedit();
  if (preedit.segment_size() != 1 || preedit.segment(0).key() != key ||
      preedit.segment(0).is_pending_roman()) {
    return false;
  }
  const std::string& baseline = preedit.segment(0).value();
  if (!EvaluateZenzLiveValuePrivacy(baseline).allow ||
      ZenzOutputValidator::RepairUserControlledSymbols(key, baseline, value) !=
          value) {
    return false;
  }
  ZenzValidationInput validation;
  validation.key = key;
  validation.mozc_value = baseline;
  validation.zenz_value = value;
  validation.left_context = left.prompt_context;
  validation.min_key_length = 1;  // Already checked by the reuse policy.
  validation.allow_zenz_emoji_changes = config.allow_zenz_emoji_changes();
  if (!zenz_output_validator_.ValidateCandidateText(validation).accept) {
    return false;
  }
  ZenzAdoptionInput adoption;
  adoption.key = key;
  adoption.mozc_value = baseline;
  adoption.zenz_value = value;
  adoption.protected_spans = BuildZenzProtectedConversionSpans(
      context_->composer(), context_->converter(), snapshot, key, baseline);
  adoption.baseline_segments =
      BuildZenzAdoptionBaselineSegments(preedit, key, baseline);
  const auto decision = zenz_adoption_policy_.Decide(adoption);
  if (decision.action != ZenzAdoptionResult::Action::kAcceptAsIs ||
      decision.value != value) {
    return false;
  }
  if ((config.use_zenz_strict_reading_preservation() ||
       input.config().use_zenz_strict_reading_preservation() ||
       origin.config().use_zenz_strict_reading_preservation()) &&
      !ValidateZenzStrictReading(context_->mutable_converter(), key, value)
           .accept) {
    return false;
  }
  return context_->mutable_converter()->PreferOrdinaryAlternative(
      key, baseline, value);
}
#endif

bool Session::MaybeApplyZenzFeedbackLiveCorrection(
    commands::Command* command) {
  const config::Config& config = context_->GetConfig();

  // Block-only mode must reach inference. Its result is checked against
  // the saved rejections in ApplyZenzLiveCorrectionResult.
  if (!config.use_zenz_feedback_promotion() ||
      !CanReuseZenzFeedbackAutomatically(*context_)) {
    return false;
  }

  if (!config.use_zenz_live_correction()) {
    return false;
  }

  if (!LiveConversionEnabled(*context_) ||
      !MayUseZenzForConversion(command->input())) {
    return false;
  }

  if (!live_conversion_active_) {
    return false;
  }

  if (context_->state() != ImeContext::CONVERSION) {
    return false;
  }

  if (context_->composer().GetInputFieldType() == commands::Context::PASSWORD) {
    return false;
  }

  if (live_conversion_key_.empty() || live_conversion_value_.empty()) {
    return false;
  }

  // Single-segment feedback belongs to ordinary candidate ranking (on Linux
  // via MaybePromoteSessionFeedback). Never replay it as a synthetic result
  // over a newer explicit user-history selection.
  //
  // Multi-segment live conversions cannot be safely represented by
  // ZenzFeedbackCandidateRewriter without collapsing converter-owned segment
  // boundaries.  Keep the fast path only for those full-phrase corrections.
  if (live_conversion_preedit_output_.segment_size() <= 1) {
    return false;
  }

  const ZenzTextPrivacyDecision key_privacy =
      EvaluateZenzLiveKeyPrivacy(live_conversion_key_);
  if (!key_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] fast path skip key_privacy reason=",
        key_privacy.reason,
        " ",
        ZenzRedactedTextStats("key", live_conversion_key_)));
    return false;
  }

  const ZenzTextPrivacyDecision mozc_value_privacy =
      EvaluateZenzLiveValuePrivacy(live_conversion_value_);
  if (!mozc_value_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] fast path skip mozc_value_privacy reason=",
        mozc_value_privacy.reason,
        " ",
        ZenzRedactedTextStats("value", live_conversion_value_)));
    return false;
  }

  const uint32_t min_key_len = GetZenzLiveCorrectionMinKeyLength(config);
  if (Util::CharsLen(live_conversion_key_) < min_key_len) {
    return false;
  }

  const auto left = FeedbackLeftContext(*context_, zenz_context_assembler_);
  const std::string& left_context_for_validation = left.prompt_context;
  const std::string& context_class = left.context_class;

  const auto policy = GetZenzFeedbackReusePolicy(config);
  const std::vector<ZenzFeedbackCandidate> feedback_candidates =
      zenz_feedback_store_.GetAcceptedCandidates(
          live_conversion_key_, context_class, policy);

  if (feedback_candidates.empty()) {
    return false;
  }

  const absl::string_view feedback_symbol_style_source =
      live_conversion_preedit_.empty() ? live_conversion_key_
                                       : live_conversion_preedit_;

  ZenzStrictReadingCache strict_reading_cache;
  for (const ZenzFeedbackCandidate& feedback_candidate :
       feedback_candidates) {
    const std::string feedback_value =
        ZenzOutputValidator::RepairUserControlledSymbols(
            feedback_symbol_style_source, live_conversion_value_,
            feedback_candidate.value);

    if (feedback_value != feedback_candidate.value) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] repaired user-controlled symbols ",
          ZenzRedactedTextStats("value", feedback_value),
          " ", ZenzRedactedTextStats("raw_value", feedback_candidate.value),
          " context_class=", context_class));
    }

    const ZenzTextPrivacyDecision feedback_value_privacy =
        EvaluateZenzLiveValuePrivacy(feedback_value);
    if (!feedback_value_privacy.allow) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] fast path candidate rejected reason=value_privacy_",
          feedback_value_privacy.reason,
          " ",
          ZenzRedactedTextStats("key", live_conversion_key_),
          " ",
          ZenzRedactedTextStats("value", feedback_value),
          " context_class=", context_class,
          " accepted_count=", feedback_candidate.accepted_count,
          " rejected_count=", feedback_candidate.rejected_count));
      continue;
    }

    ZenzValidationInput validation_input;
    validation_input.key = live_conversion_key_;
    validation_input.mozc_value = live_conversion_value_;
    validation_input.zenz_value = feedback_value;
    validation_input.left_context = left_context_for_validation;
    validation_input.min_key_length = min_key_len;
    validation_input.allow_synthetic_candidate =
        config.use_zenz_synthetic_candidate();
    validation_input.allow_zenz_emoji_changes =
        config.allow_zenz_emoji_changes();

    const ZenzValidationResult validation =
        zenz_output_validator_.Validate(validation_input);

    if (!validation.accept) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] fast path candidate rejected reason=",
          validation.reason,
          " ", ZenzRedactedTextStats("key", live_conversion_key_),
          " ", ZenzRedactedTextStats("value", feedback_value),
          " context_class=", context_class,
          " accepted_count=", feedback_candidate.accepted_count,
          " rejected_count=", feedback_candidate.rejected_count));
      continue;
    }

    ZenzAdoptionInput adoption_input;
    adoption_input.key = live_conversion_key_;
    adoption_input.mozc_value = live_conversion_value_;
    adoption_input.zenz_value = feedback_value;
    adoption_input.protected_spans = live_conversion_protected_spans_;
    adoption_input.baseline_segments = BuildZenzAdoptionBaselineSegments(
        live_conversion_preedit_output_, live_conversion_key_,
        live_conversion_value_);

    const ZenzAdoptionResult adoption =
        zenz_adoption_policy_.Decide(adoption_input);
    if (adoption.action == ZenzAdoptionResult::Action::kReject) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] fast path candidate rejected reason=",
          adoption.reason,
          " ", ZenzRedactedTextStats("key", live_conversion_key_),
          " ", ZenzRedactedTextStats("value", feedback_value),
          " context_class=", context_class,
          " accepted_count=", feedback_candidate.accepted_count,
          " rejected_count=", feedback_candidate.rejected_count));
      continue;
    }

    // Apply the same policy to the final (potentially repaired) surface.
    if (!config.allow_zenz_emoji_changes() &&
        !ZenzOutputValidator::PreservesEmojiSequences(
            live_conversion_value_, adoption.value)) {
      ZenzDebugOutput(
          "[zenz-feedback] rejected "
          "reason=emoji_sequence_changed_after_adoption");
      continue;
    }

    const std::string adopted_feedback_value = adoption.value;
    if (context_->composer().HasShiftAscii() &&
        !PreservesShiftAscii(context_->composer().GetShiftAsciiSpans(),
                             adoption_input, adopted_feedback_value)) {
      continue;
    }
    if (!MayUseZenzForConversion(command->input()) ||
        context_->converter().IsSuppressedPair(live_conversion_key_,
                                               adopted_feedback_value)) continue;
    if (IsCandidateOnlyAutomaticEnglishValue(
            *context_, adopted_feedback_value)) {
      continue;
    }

    // Adoption may safely repair a learned Zenz candidate back to the exact
    // normal Mozc surface. Such a result has no presentation value and must not
    // create visible Zenz state. Keep scanning in case a later feedback
    // candidate still provides a meaningful correction.
    if (adopted_feedback_value == live_conversion_value_) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz-feedback] fast path candidate skipped "
          "reason=same_as_mozc_after_adoption ",
          ZenzRedactedTextStats("key", live_conversion_key_),
          " ", ZenzRedactedTextStats("value", adopted_feedback_value),
          " context_class=", context_class,
          " adoption=", adoption.reason,
          " accepted_count=", feedback_candidate.accepted_count,
          " rejected_count=", feedback_candidate.rejected_count));
      continue;
    }

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
    if (zenz_feedback_store_.SessionBlockWouldOverflow(
            live_conversion_key_, context_class, adopted_feedback_value)) {
      continue;
    }
#endif
    // A stored spelling can be repaired to a *different* blocked spelling.
    // Match the final text as we do for fresh AI responses, without reading
    // feedback twice on the unchanged path or modifying either observation.
    if (adopted_feedback_value != feedback_candidate.value &&
        (!EvaluateZenzLiveValuePrivacy(adopted_feedback_value).allow ||
         zenz_feedback_store_
                 .Decide(live_conversion_key_, context_class,
                         adopted_feedback_value, policy)
                 .action == ZenzFeedbackAction::kReject)) {
      continue;
    }

    if (config.use_zenz_strict_reading_preservation()) {
      const ZenzValidationResult reading_validation = ValidateZenzStrictReading(
          context_->mutable_converter(), live_conversion_key_,
          adopted_feedback_value, &strict_reading_cache);
      if (!reading_validation.accept) {
        ZenzDebugOutput(absl::StrCat(
            "[zenz-feedback] fast path rejected reason=",
            reading_validation.reason));
        continue;
      }
    }

    ++zenz_live_generation_;
    pending_zenz_live_ = PendingZenzLiveCorrection();

    zenz_live_visible_generation_ = zenz_live_generation_;
    zenz_live_key_ = live_conversion_key_;
    zenz_live_display_key_ = live_conversion_preedit_.empty()
                                 ? live_conversion_key_
                                 : live_conversion_preedit_;
    zenz_live_value_ = adopted_feedback_value;
    zenz_live_mozc_value_ = live_conversion_value_;
    zenz_live_context_class_ = context_class;
    zenz_live_left_context_ = left_context_for_validation;

    ZenzDebugOutput(absl::StrCat(
        "[zenz-feedback] fast path applied ",
        ZenzRedactedTextStats("key", zenz_live_key_),
        " ", ZenzRedactedTextStats("value", zenz_live_value_),
        " ", ZenzRedactedTextStats("mozc_value", zenz_live_mozc_value_),
        " adoption=", adoption.reason,
        " context_class=", zenz_live_context_class_,
        " accepted_count=", feedback_candidate.accepted_count,
        " rejected_count=", feedback_candidate.rejected_count));

    return OutputZenzLiveCorrection(adopted_feedback_value, command);
  }

  return false;
}

bool Session::ForceZenzLiveCorrection(
    commands::Command* command, const bool bypass_automatic_feedback) {
  // Explicit user action. Build a regular Mozc conversion as the baseline,
  // then run the existing asynchronous Zenz validation/adoption pipeline.
  // Never convert or export a password or a previous input field's reading.
  if (ai_restrictions_.inference ||
      command->input().context().input_field_type() == commands::Context::PASSWORD ||
      context_->client_context().input_field_type() == commands::Context::PASSWORD ||
      context_->composer().GetInputFieldType() == commands::Context::PASSWORD) {
    return DoNothing(command);
  }
  const bool local = context_->state() == ImeContext::CONVERSION &&
                     context_->converter().HasLocalLexiconView();
  if (local && (context_->GetConfig().incognito_mode() ||
                context_->GetRequest().is_incognito_mode() ||
                context_->client_context().is_private_input() ||
                command->input().context().is_private_input() ||
                command->input().context().input_field_type() !=
                    commands::Context::NORMAL)) {
    return DoNothing(command);
  }
  if (local && (context_->converter().HasLocalPin(
                    context_->composer().GetQueryForConversion()) ||
                engine::PinnedCandidateStore::Instance().Lookup(
                    context_->composer().GetQueryForConversion()).has_value() ||
                !context_->converter().LocalLexiconCurrent())) return DoNothing(command);
  const bool granted =
      local && MayUseZenzForConversion(command->input(), /*forced=*/true);
  std::unique_ptr<ImeContext> original;
  const bool previously_live = live_conversion_active_;
  const bool originally_live_composition =
      (live_conversion_active_ && live_conversion_from_composition_) ||
      ((live_conversion_pending_ ||
        (context_->state() == ImeContext::COMPOSITION &&
         context_->composer().HasShiftAscii())) &&
       LiveConversionEnabled(*context_));
  if (context_->state() == ImeContext::COMPOSITION ||
      ((bypass_automatic_feedback || (local && !granted)) &&
       context_->state() == ImeContext::CONVERSION)) {
    if (context_->composer().GetQueryForConversion().empty()) {
      return DoNothing(command);
    }
    // Rebuild a detached baseline for a feedback-free invocation or for
    // any active view that may contain optional ordinary lexicon paths.
    engine::ConversionPreferences preferences =
        context_->converter().conversion_preferences();
    preferences.local_lexicon = false;
    preferences.ignore_zenz_feedback = bypass_automatic_feedback;
    preferences.protect_shift_ascii = true;
    if (context_->state() == ImeContext::CONVERSION) {
      // Re-convert on a detached session context. StartConversion() resets
      // EngineConverter's state on failure, so touching the active converter
      // could strand the session in CONVERSION with no conversion result.
      auto tentative_context = std::make_unique<ImeContext>(*context_);
      if (!tentative_context->mutable_converter()->Convert(
              tentative_context->composer(),
              tentative_context->client_context(), preferences)) {
        return DoNothing(command);
      }
      // Clone() deliberately drops external-learning rollback ownership.
      // Now that conversion succeeded, transfer the original handles
      // rather than losing them when replacing the session context.
      // A failed handoff leaves the original context untouched.
      if (!context_->mutable_converter()
               ->TransferExternalConversionLearningOwnershipTo(
                   tentative_context->mutable_converter())) {
        return DoNothing(command);
      }
      // Discard superseded callbacks only when the replacement succeeded.
      // The composer was already in CONVERSION: do not call SetSessionState,
      // which resets the active input mode and can split a pending romaji chunk.
      CancelPendingLiveConversion();
      if (local) original = std::move(context_);
      context_ = std::move(tentative_context);
    } else {
      // Preserve the established composition -> conversion transition.
      CancelPendingLiveConversion();
      if (!context_->mutable_converter()->Convert(
              context_->composer(), context_->client_context(), preferences)) {
        return DoNothing(command);
      }
      if (context_->composer().HasShiftAscii()) {
        context_->set_state(ImeContext::CONVERSION);
      } else {
        SetSessionState(ImeContext::CONVERSION, context_.get());
      }
    }
  } else if (context_->state() != ImeContext::CONVERSION) {
    return DoNothing(command);
  }

  // A successful explicit conversion supersedes any earlier decision to
  // commit the hiragana restored by ConvertCancel().  In particular, direct
  // punctuation must commit the newly visible Zenz result, not the old preedit.
  if (!original) ClearPendingRerankedPreeditCommitAfterConvertCancel();

  const auto restore_local = [&] {
    if (!original) return;
    // Clone dropped its rollback tokens. Move the same handles back before
    // discarding the temporary baseline. Neither view commits or learns.
    ClearLiveConversionState();
    if (!context_->mutable_converter()
             ->TransferExternalConversionLearningOwnershipTo(
                 original->mutable_converter())) return;
    context_ = std::move(original);
    command->mutable_output()->Clear();
    command->mutable_output()->set_consumed(true);
    Output(command);
  };

  command->mutable_output()->set_consumed(true);
  Output(command);
  const std::string key = context_->composer().GetQueryForConversion();
  if (key.empty() || !command->output().has_preedit()) {
    restore_local();
    return true;
  }
  std::string unused_key;
  std::string mozc_value;
  ExtractPreeditKeyAndValue(command->output().preedit(), &unused_key,
                            &mozc_value);
  if (mozc_value.empty()) {
    restore_local();
    return true;
  }

  // Clear any earlier auto request before creating the explicit generation.
  ClearZenzLiveCorrectionState();
  live_conversion_active_ = true;
  live_conversion_from_composition_ = originally_live_composition;
  live_conversion_key_ = key;
  live_conversion_preedit_ = context_->composer().GetStringForPreedit();
  live_conversion_value_ = mozc_value;
  previous_live_prefix_ = {};
  live_conversion_preedit_output_ = command->output().preedit();
  live_conversion_protected_spans_ = BuildZenzProtectedConversionSpans(
      context_->composer(), context_->converter(), command->output(), key,
      mozc_value);
  if (originally_live_composition && context_->composer().HasShiftAscii()) {
    command->mutable_output()->set_live_conversion(true);
  }
  const bool scheduled = MaybeScheduleZenzLiveCorrection(
      command, /*forced=*/true, bypass_automatic_feedback);
  if (original) {
    if (!scheduled) {
      restore_local();
      return true;
    }
    ClearPendingRerankedPreeditCommitAfterConvertCancel();
  }
  if (!scheduled && originally_live_composition &&
      !context_->GetConfig().commit_live_conversion_on_shift_ascii_input() &&
      LiveConversionEnabled(*context_)) {
    // Even when the request is vetoed, keep the conversion editable on
    // Shift. An ordinary next key retains the manual acceptance behavior.
    manual_zenz_commit_on_next_input_ = !context_->composer().HasShiftAscii();
    command->mutable_output()->set_live_conversion(true);
    return true;
  }
  if (!scheduled && !previously_live) {
    // Rejected by the regular privacy/eligibility gates. Preserve ordinary
    // conversion semantics rather than leaving a spurious live-conversion mode.
    ClearLiveConversionState();
  } else {
    // Even when the asynchronous response fails, the user's explicit
    // conversion decision remains until text insertion or another command.
    manual_zenz_commit_on_next_input_ =
        !originally_live_composition || !context_->composer().HasShiftAscii();
  }
  return true;
}

bool Session::MaybeScheduleZenzLiveCorrection(
    commands::Command* command, const bool forced,
    const bool bypass_automatic_feedback,
    const uint32_t presentation_timeout_msec) {
  const config::Config& config = context_->GetConfig();

  if (!forced && (!LiveConversionEnabled(*context_) ||
                  !config.use_zenz_live_correction())) {
    return false;
  }

  if (!live_conversion_active_ ||
      !MayUseZenzForConversion(command->input(), forced)) {
    return false;
  }

  if (context_->state() != ImeContext::CONVERSION) {
    return false;
  }

  if (context_->composer().GetInputFieldType() == commands::Context::PASSWORD) {
    return false;
  }

  if (live_conversion_key_.empty() || live_conversion_value_.empty()) {
    return false;
  }

  const ZenzTextPrivacyDecision key_privacy =
      EvaluateZenzLiveKeyPrivacy(live_conversion_key_);
  if (!key_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] skip key_privacy reason=",
        key_privacy.reason,
        " ",
        ZenzRedactedTextStats("key", live_conversion_key_)));
    return false;
  }

  const ZenzTextPrivacyDecision mozc_value_privacy =
      EvaluateZenzLiveValuePrivacy(live_conversion_value_);
  if (!mozc_value_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] skip mozc_value_privacy reason=",
        mozc_value_privacy.reason,
        " ",
        ZenzRedactedTextStats("value", live_conversion_value_)));
    return false;
  }

  const uint32_t min_key_len = GetZenzLiveCorrectionMinKeyLength(config);
  if (!forced && Util::CharsLen(live_conversion_key_) < min_key_len) {
    return false;
  }

  const uint32_t left_context_len =
      GetZenzLiveCorrectionLeftContextLength(config);
  const uint32_t right_context_len =
      GetZenzLiveCorrectionRightContextLength(config);

  const ZenzClientContextView zenz_client_context =
      MayUseZenzSurroundings(command->input())
          ? GetZenzClientContextView(context_->client_context())
          : ZenzClientContextView{};
  ZenzContextAssemblyInput context_input;
  context_input.preceding_text = zenz_client_context.preceding_text;
  context_input.following_text = zenz_client_context.following_text;
  context_input.left_max_chars = left_context_len;
  context_input.right_max_chars = right_context_len;

  const ZenzContextAssemblyResult assembled_context =
      zenz_context_assembler_.Assemble(context_input);

  const std::string& left_context_for_prompt =
      assembled_context.left.prompt_context;
  const std::string& right_context_for_prompt =
      assembled_context.right.prompt_context;

  ZenzProtectedPromptInput protected_prompt_input;
  protected_prompt_input.key = live_conversion_key_;
  protected_prompt_input.protected_spans = live_conversion_protected_spans_;
  ZenzProtectedPromptResult protected_prompt =
      zenz_adoption_policy_.ProtectPromptKey(protected_prompt_input);
  const bool proper_name_proxy_active = TryApplySingleVerifiedNameProxy(
      live_conversion_key_, live_conversion_value_, left_context_for_prompt,
      right_context_for_prompt, &protected_prompt);

  std::string prompt;
  if constexpr (nagamochi::kDesktop) {
    prompt = NagamochiHistory::Query(protected_prompt.key,
                                     left_context_for_prompt,
                                     right_context_for_prompt);
  } else {
    ZenzPromptOptions options;
    options.left_context = left_context_for_prompt;
    options.right_context = right_context_for_prompt;
    options.profile = config.zenz_live_correction_profile();
    options.topic = config.zenz_live_correction_topic();
    options.style = config.zenz_live_correction_style();
    options.settings = config.zenz_live_correction_settings();
    prompt = ZenzPromptBuilder().Build(protected_prompt.key, options);
  }
  if (prompt.empty()) return false;

  ++zenz_live_generation_;

  pending_zenz_live_.local_view = context_->converter().HasLocalLexiconView();
  pending_zenz_live_.local_live =
      pending_zenz_live_.local_view && live_conversion_from_composition_;
  pending_zenz_live_.generation = zenz_live_generation_;
  pending_zenz_live_.key = live_conversion_key_;
  pending_zenz_live_.left_context = left_context_for_prompt;
  pending_zenz_live_.right_context = right_context_for_prompt;
  pending_zenz_live_.context_class = assembled_context.left.context_class;
  pending_zenz_live_.mozc_value = live_conversion_value_;
  pending_zenz_live_.symbol_style_source =
      live_conversion_preedit_.empty() ? live_conversion_key_
                                       : live_conversion_preedit_;
  pending_zenz_live_.prompt = std::move(prompt);
  pending_zenz_live_.uses_nagamochi_history =
      !bypass_automatic_feedback && MayUseNagamochi(command->input());
  pending_zenz_live_.uses_reference_text =
      !bypass_automatic_feedback && MayUseReferenceText(command->input());
  pending_zenz_live_.used_history_proxy = false;
  pending_zenz_live_.history_readings = {};
  if (pending_zenz_live_.uses_nagamochi_history && !nagamochi_history_.empty() &&
      protected_prompt.key == live_conversion_key_) {
    auto& words = pending_zenz_live_.history_readings;
    words = context_->converter().GetSelectedHistoryReadings(live_conversion_key_);
    if (forced) words.conjugating.clear();
  }
  pending_zenz_live_.prompt_reading = protected_prompt.key;
  pending_zenz_live_.proper_name_proxy_active = proper_name_proxy_active;
  pending_zenz_live_.protected_spans = protected_prompt.protected_spans;
  pending_zenz_live_.baseline_segments = BuildZenzAdoptionBaselineSegments(
      live_conversion_preedit_output_, live_conversion_key_,
      live_conversion_value_);
  pending_zenz_live_.pending = true;
  pending_zenz_live_.submitted = false;
  pending_zenz_live_.forced = forced;
  pending_zenz_live_.presentation_timeout_msec = presentation_timeout_msec;
  pending_zenz_live_.require_strict_reading =
      config.use_zenz_strict_reading_preservation();
  pending_zenz_live_.allow_manual_alternatives =
      forced && AllowManualConversionAlternatives(command->input());
  pending_zenz_live_.bypass_automatic_feedback =
      bypass_automatic_feedback;
  pending_zenz_live_.poll_count = 0;

  ZenzDebugOutput(absl::StrCat(
      "[zenz] scheduled ",
      ZenzRedactedTextStats("key", live_conversion_key_),
      " ", ZenzRedactedTextStats("mozc_value", live_conversion_value_),
      " context_class=", assembled_context.left.context_class,
      " context_allowed=",
      ZenzBool(assembled_context.left.allowed_for_prompt),
      " context_reason=", assembled_context.left.reason,
      " right_context_allowed=",
      ZenzBool(assembled_context.right.allowed_for_prompt),
      " right_context_reason=", assembled_context.right.reason,
      " protected_prompt_replacements=",
      protected_prompt.placeholder_count));

  const uint32_t delay_msec =
      forced ? 0 : GetZenzLiveCorrectionDelayMsec(config);
  if (delay_msec == 0) {
    ZenzDebugOutput("[zenz] start immediately");
    // The current command already contains the freshly generated live
    // conversion output from MaybeStartLiveConversion().  Do not call
    // Output() again in the same key-event path, because PopOutput() is
    // destructive and a second output refresh can momentarily duplicate the
    // composition text on some TSF clients.
    return AdvancePendingZenzLiveCorrection(
        command, /*refresh_output_on_submit=*/false);
  }

  AttachZenzLiveCorrectionStartCallback(command);
  command->mutable_output()->set_zenz_live_correction_pending(true);
  return true;
}

void Session::AttachZenzLiveCorrectionStartCallback(
    commands::Command* command) const {
  commands::Output::Callback* callback =
      command->mutable_output()->mutable_callback();
  commands::SessionCommand* session_command =
      callback->mutable_session_command();

  session_command->set_type(
      commands::SessionCommand::APPLY_ZENZ_LIVE_CORRECTION);
  session_command->set_live_conversion_generation(
      pending_zenz_live_.generation);
  session_command->set_live_conversion_key(pending_zenz_live_.key);

  callback->set_delay_millisec(
      GetZenzLiveCorrectionDelayMsec(context_->GetConfig()));
}

void Session::AttachZenzLiveCorrectionPollCallback(
    commands::Command* command) const {
  commands::Output::Callback* callback =
      command->mutable_output()->mutable_callback();
  commands::SessionCommand* session_command =
      callback->mutable_session_command();

  session_command->set_type(
      commands::SessionCommand::APPLY_ZENZ_LIVE_CORRECTION);
  session_command->set_live_conversion_generation(
      pending_zenz_live_.generation);
  session_command->set_live_conversion_key(pending_zenz_live_.key);

  callback->set_delay_millisec(kDefaultZenzLiveCorrectionPollMsec);
}

bool Session::IsCurrentZenzLiveCorrectionCallback(
    const commands::Command& command) const {
  if (!pending_zenz_live_.pending) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] stale reason=no_pending_zenz",
        " ", ZenzRedactedTextStats("live_key", live_conversion_key_),
        " ", ZenzRedactedTextStats("live_value", live_conversion_value_),
        " ", ZenzRedactedTextStats("zenz_key", zenz_live_key_),
        " ", ZenzRedactedTextStats("zenz_value", zenz_live_value_),
        " state=", static_cast<int>(context_->state())));
    return false;
  }

  if (!command.input().has_command()) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] stale reason=no_input_command"
        " pending_gen=", pending_zenz_live_.generation,
        " ", ZenzRedactedTextStats("pending_key", pending_zenz_live_.key),
        " ", ZenzRedactedTextStats("live_key", live_conversion_key_),
        " ", ZenzRedactedTextStats("live_value", live_conversion_value_),
        " context_class=", pending_zenz_live_.context_class,
        " state=", static_cast<int>(context_->state())));
    return false;
  }

  const commands::SessionCommand& session_command = command.input().command();

  if (!session_command.has_live_conversion_generation() ||
      session_command.live_conversion_generation() !=
          pending_zenz_live_.generation) {
    const std::string callback_gen =
        session_command.has_live_conversion_generation()
            ? absl::StrCat(session_command.live_conversion_generation())
            : "(none)";
    const std::string callback_key =
        session_command.has_live_conversion_key()
            ? session_command.live_conversion_key()
            : std::string();

    ZenzDebugOutput(absl::StrCat(
        "[zenz] stale reason=generation_mismatch"
        " callback_gen=", callback_gen,
        " pending_gen=", pending_zenz_live_.generation,
        " ", ZenzRedactedTextStats("callback_key", callback_key),
        " ", ZenzRedactedTextStats("pending_key", pending_zenz_live_.key),
        " ", ZenzRedactedTextStats("live_key", live_conversion_key_),
        " ", ZenzRedactedTextStats("live_value", live_conversion_value_),
        " ", ZenzRedactedTextStats("pending_value",
                                    pending_zenz_live_.mozc_value),
        " context_class=", pending_zenz_live_.context_class,
        " state=", static_cast<int>(context_->state())));
    return false;
  }

  if (!session_command.has_live_conversion_key() ||
      session_command.live_conversion_key() != pending_zenz_live_.key) {
    const std::string callback_key =
        session_command.has_live_conversion_key()
            ? session_command.live_conversion_key()
            : std::string();

    ZenzDebugOutput(absl::StrCat(
        "[zenz] stale reason=callback_key_mismatch"
        " ", ZenzRedactedTextStats("callback_key", callback_key),
        " ", ZenzRedactedTextStats("pending_key", pending_zenz_live_.key),
        " pending_gen=", pending_zenz_live_.generation,
        " ", ZenzRedactedTextStats("live_key", live_conversion_key_),
        " ", ZenzRedactedTextStats("live_value", live_conversion_value_),
        " ", ZenzRedactedTextStats("pending_value",
                                    pending_zenz_live_.mozc_value),
        " context_class=", pending_zenz_live_.context_class,
        " state=", static_cast<int>(context_->state())));
    return false;
  }

  if (context_->state() != ImeContext::CONVERSION) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] stale reason=state_not_conversion"
        " state=", static_cast<int>(context_->state()),
        " pending_gen=", pending_zenz_live_.generation,
        " ", ZenzRedactedTextStats("pending_key", pending_zenz_live_.key),
        " ", ZenzRedactedTextStats("live_key", live_conversion_key_),
        " ", ZenzRedactedTextStats("live_value", live_conversion_value_),
        " ", ZenzRedactedTextStats("pending_value",
                                    pending_zenz_live_.mozc_value),
        " context_class=", pending_zenz_live_.context_class));
    return false;
  }

  if (!live_conversion_active_) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] stale reason=live_conversion_not_active"
        " pending_gen=", pending_zenz_live_.generation,
        " ", ZenzRedactedTextStats("pending_key", pending_zenz_live_.key),
        " ", ZenzRedactedTextStats("live_key", live_conversion_key_),
        " ", ZenzRedactedTextStats("live_value", live_conversion_value_),
        " ", ZenzRedactedTextStats("pending_value",
                                    pending_zenz_live_.mozc_value),
        " context_class=", pending_zenz_live_.context_class,
        " state=", static_cast<int>(context_->state())));
    return false;
  }

  if (live_conversion_key_ != pending_zenz_live_.key) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] stale reason=live_key_mismatch",
        " pending_gen=", pending_zenz_live_.generation,
        " ", ZenzRedactedTextStats("live_key", live_conversion_key_),
        " ", ZenzRedactedTextStats("pending_key", pending_zenz_live_.key),
        " ", ZenzRedactedTextStats("live_value", live_conversion_value_),
        " ", ZenzRedactedTextStats("pending_value",
                                    pending_zenz_live_.mozc_value),
        " context_class=", pending_zenz_live_.context_class,
        " state=", static_cast<int>(context_->state())));
    return false;
  }

  if (live_conversion_value_ != pending_zenz_live_.mozc_value) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] stale reason=live_value_mismatch"
        " ", ZenzRedactedTextStats("live_key", live_conversion_key_),
        " ", ZenzRedactedTextStats("pending_key", pending_zenz_live_.key),
        " pending_gen=", pending_zenz_live_.generation,
        " ", ZenzRedactedTextStats("live_value", live_conversion_value_),
        " ", ZenzRedactedTextStats("pending_value",
                                    pending_zenz_live_.mozc_value),
        " context_class=", pending_zenz_live_.context_class,
        " state=", static_cast<int>(context_->state())));
    return false;
  }

  return true;
}

bool Session::OutputCurrentLiveConversionWithZenzPending(
    commands::Command* command) {
  command->mutable_output()->set_consumed(true);

  if (live_conversion_active_ && context_->state() == ImeContext::CONVERSION) {
    Output(command);

    if (command->output().has_preedit()) {
      RestorePreeditSegmentKeysForSymbolStyle(
          live_conversion_preedit_.empty()
              ? live_conversion_key_
              : live_conversion_preedit_,
          command->mutable_output()->mutable_preedit());
    }

    commands::Output* output = command->mutable_output();
    output->set_live_conversion(true);
    output->set_live_conversion_pending(false);
    output->set_zenz_live_correction_pending(true);
    AttachCachedLiveConversionSuggestionCandidateWindow(
        command->mutable_output(), &command->input());
    OverrideOutputWithDeferredZenzLivePresentation(command);
    return true;
  }

  OutputFromState(command);
  return true;
}

bool Session::OutputCurrentLiveConversionAfterZenzStop(
    commands::Command* command,
    absl::string_view debug) {
  command->mutable_output()->set_consumed(true);

  if (live_conversion_active_ && context_->state() == ImeContext::CONVERSION) {
    // A failed inference discards the deferred presentation and reveals
    // Mozc. A policy revocation retains the displayed value for Enter and
    // Undo. Draw from the same owner that will handle those commands.
    OutputActiveLiveConversion(command);
    auto* output = command->mutable_output();
    output->set_zenz_live_correction_pending(false);
    if (!debug.empty()) {
      output->set_zenz_live_correction_debug(std::string(debug));
    }
    return true;
  }

  OutputFromState(command);
  if (!debug.empty()) {
    command->mutable_output()->set_zenz_live_correction_debug(
        std::string(debug));
  }
  return true;
}

ZenzLiveCorrector* Session::EnsureZenzLiveCorrector() {
  if (zenz_live_corrector_ == nullptr) {
    zenz_live_corrector_ =
        std::make_unique<ZenzLiveCorrector>(CreateZenzClient());
  }
  return zenz_live_corrector_.get();
}

bool Session::ApplyZenzLiveCorrection(commands::Command* command) {
  ZenzDebugOutput("[zenz] ApplyZenzLiveCorrection called");
  command->mutable_output()->set_consumed(true);

  if (!IsCurrentZenzLiveCorrectionCallback(*command)) {
    ZenzDebugOutput("[zenz] stale zenz callback");
    return IgnoreStaleDelayedLiveConversion(command);
  }

  if (StaleShiftAsciiCallback(command->input())) {
    PrepareNagamochi(command->input());
    // The request belongs to the old field. Keep the visible commit payload
    // but discard its candidate IDs. Never reveal the hidden Mozc result.
    ClearLiveSuggestions();
    if (pending_zenz_live_.pending) {
      CancelPendingZenzLiveCorrection(/*preserve_presentation=*/true);
    }
    return IgnoreStaleDelayedLiveConversion(command);
  }
  PrepareNagamochi(command->input());
  if (!pending_zenz_live_.pending) {
    return OutputCurrentLiveConversionAfterZenzStop(command, "input_scope_changed");
  }
  return AdvancePendingZenzLiveCorrection(
      command, /*refresh_output_on_submit=*/true);
}

bool Session::AdvancePendingZenzLiveCorrection(
    commands::Command* command,
    const bool refresh_output_on_submit) {
  command->mutable_output()->set_consumed(true);

  if (!PendingPersonalizationAllowed(command->input()) ||
      pending_zenz_live_.local_view != context_->converter().HasLocalLexiconView() ||
      !MayUseZenzForConversion(command->input(), pending_zenz_live_.forced)) {
    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(command, "local_scope_changed");
  }
  const config::Config& config = context_->GetConfig();
  const auto now = std::chrono::steady_clock::now();
  const uint32_t timeout_msec = GetZenzLiveCorrectionTimeoutMsec(config);
  const uint32_t async_wait_msec =
      std::max<uint32_t>(timeout_msec, kZenzLiveCorrectionAsyncWaitMsec);
  const uint32_t presentation_msec = pending_zenz_live_.presentation_timeout_msec;

  if (!pending_zenz_live_.submitted) {
    pending_zenz_live_.submitted_at = now;
    pending_zenz_live_.submitted = true;
    pending_zenz_live_.poll_count = 0;

    ZenzLiveRequest request;
    request.generation = pending_zenz_live_.generation;
    request.key = pending_zenz_live_.key;
    std::string_view reference_text;
    if (pending_zenz_live_.uses_reference_text) {
      reference_text = config.nagamochi_reference_text();
    }
    if (pending_zenz_live_.uses_nagamochi_history) {
      const auto& words = pending_zenz_live_.history_readings;
      request.prompt = nagamochi_history_.WithHistory(
          pending_zenz_live_.prompt, pending_zenz_live_.key, words.conjugating,
          words.nouns, &pending_zenz_live_.used_history_proxy, reference_text);
    } else {
      request.prompt = pending_zenz_live_.prompt;
      NagamochiHistory::AddReferenceText(reference_text, &request.prompt);
    }
    if constexpr (nagamochi::kDesktop) {
      request.history_scope = nagamochi_history_.ScopeForPrompt(
          pending_zenz_live_.uses_nagamochi_history ? request.prompt
                                                    : std::string_view{});
    }
    request.left_context = pending_zenz_live_.left_context;
    request.mozc_value = pending_zenz_live_.mozc_value;
    request.pipe_name = config.zenz_live_correction_pipe_name();
    request.timeout_msec = timeout_msec;
    request.max_output_chars = 256;
    request.issued_at = Clock::GetAbslTime();
    // The worker may be blocked on the previous request or a cold scorer.
    // Its useful lifetime must not depend on the next UI poll arriving.
    const uint32_t budget_msec = presentation_msec == 0
                                     ? async_wait_msec
                                     : std::min(async_wait_msec, presentation_msec);
    request.adoption_deadline = now + std::chrono::milliseconds(budget_msec);

    ZenzPromptBuilder prompt_builder;
    request.reading_katakana = prompt_builder.HiraganaToKatakana(
        pending_zenz_live_.prompt_reading.empty()
            ? pending_zenz_live_.key
            : pending_zenz_live_.prompt_reading);

    ZenzDebugOutput(absl::StrCat(
        "[zenz] async submit pipe_configured=",
        config.zenz_live_correction_pipe_name().empty() ? "false" : "true",
        " generation=", pending_zenz_live_.generation,
        " ", ZenzRedactedTextStats("key", pending_zenz_live_.key),
        " ", ZenzRedactedTextStats("mozc_value",
                                    pending_zenz_live_.mozc_value),
        " context_class=", pending_zenz_live_.context_class,
        " ", ZenzRedactedTextStats("context",
                                    pending_zenz_live_.left_context),
        " ", ZenzRedactedTextStats("right_context",
                                    pending_zenz_live_.right_context)));

    EnsureZenzLiveCorrector()->Submit(std::move(request));

    bool result = true;
    if (refresh_output_on_submit) {
      result = OutputCurrentLiveConversionWithZenzPending(command);
    } else {
      commands::Output* output = command->mutable_output();
      output->set_live_conversion(true);
      output->set_live_conversion_pending(false);
      output->set_zenz_live_correction_pending(true);
      AttachCachedLiveConversionSuggestionCandidateWindow(
          command->mutable_output(), &command->input());
    }
    AttachZenzLiveCorrectionPollCallback(command);
    return result;
  }

  if (zenz_live_corrector_ == nullptr) {
    ZenzDebugOutput("[zenz] async corrector missing");
    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(
        command, "zenz_async_corrector_missing");
  }

  const auto elapsed = now - pending_zenz_live_.submitted_at;
  if (presentation_msec != 0 &&
      elapsed >= std::chrono::milliseconds(presentation_msec)) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] deferred presentation timeout generation=",
        pending_zenz_live_.generation,
        " presentation_timeout_msec=",
        presentation_msec,
        " ", ZenzRedactedTextStats("key", pending_zenz_live_.key),
        " ", ZenzRedactedTextStats("mozc_value",
                                    pending_zenz_live_.mozc_value),
        " context_class=", pending_zenz_live_.context_class));

    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(
        command, "zenz_deferred_presentation_timeout");
  }

  // Check the adoption deadline before consuming a reply. A paused event
  // loop can resume with a result already waiting beyond its poll window.
  const bool timed_out = elapsed >= std::chrono::milliseconds(async_wait_msec);
  std::optional<ZenzLiveResponse> response;
  if (!timed_out) {
    response = zenz_live_corrector_->TakeResult(pending_zenz_live_.generation);
  }

  if (response.has_value()) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] async response ok=", ZenzBool(response->ok),
        " timeout=", ZenzBool(response->timeout),
        " generation=", response->generation,
        " ", ZenzRedactedTextStats("value", response->value),
        " ", ZenzRedactedTextStats("debug", response->debug)));

    return ApplyZenzLiveCorrectionResult(*response, command);
  }

  ++pending_zenz_live_.poll_count;

  const uint32_t max_poll_count =
      std::max<uint32_t>(
          1,
          async_wait_msec / kDefaultZenzLiveCorrectionPollMsec + 2);

  if (timed_out || pending_zenz_live_.poll_count >= max_poll_count) {
    const std::string reason =
        timed_out ? "zenz_async_timeout" : "zenz_async_poll_exhausted";

    ZenzDebugOutput(absl::StrCat(
        "[zenz] async no result reason=", reason,
        " generation=", pending_zenz_live_.generation,
        " poll_count=", pending_zenz_live_.poll_count,
        " timeout_msec=", timeout_msec,
        " async_wait_msec=", async_wait_msec,
        " ", ZenzRedactedTextStats("key", pending_zenz_live_.key),
        " ", ZenzRedactedTextStats("mozc_value",
                                    pending_zenz_live_.mozc_value),
        " context_class=", pending_zenz_live_.context_class));

    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(command, reason);
  }

  ZenzDebugOutput(absl::StrCat(
      "[zenz] async pending generation=", pending_zenz_live_.generation,
      " poll_count=", pending_zenz_live_.poll_count,
      " ", ZenzRedactedTextStats("key", pending_zenz_live_.key),
      " context_class=", pending_zenz_live_.context_class));

  const bool result = OutputCurrentLiveConversionWithZenzPending(command);
  AttachZenzLiveCorrectionPollCallback(command);
  return result;
}

bool Session::AllowManualConversionAlternatives(
    const commands::Input& input) const {
  const auto& client = context_->client_context();
  const auto& now = input.context();
  return !SuppressSuggestion(input) && !client.suppress_suggestion() &&
         !client.is_private_input() && !now.is_private_input() &&
         !context_->GetConfig().presentation_mode() &&
         !input.config().presentation_mode() && !input.config().incognito_mode() &&
         IsZenzPersistentPersonalizationContextAllowed(*context_) &&
         client.input_field_type() == commands::Context::NORMAL &&
         now.input_field_type() == commands::Context::NORMAL &&
         context_->composer().GetInputFieldType() == commands::Context::NORMAL;
}

bool Session::ApplyZenzLiveCorrectionResult(
    const ZenzLiveResponse& response,
    commands::Command* command) {
  if (!PendingPersonalizationAllowed(command->input()) ||
      pending_zenz_live_.local_view != context_->converter().HasLocalLexiconView() ||
      !MayUseZenzForConversion(command->input(), pending_zenz_live_.forced)) {
    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(command, "local_scope_changed");
  }
  const config::Config& config = context_->GetConfig();

  if (!response.ok || response.timeout) {
    const std::string debug =
        response.debug.empty()
            ? "zenz_response_not_ok"
            : ZenzSafeDebugReason(response.debug);

    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(command, debug);
  }

  // Do not erase a matching left-context prefix blindly: it can be part of
  // the user's own reading.  Only strip an echo if the entire remainder is
  // exactly the already-computed Mozc conversion; otherwise fail closed.
  const ZenzContextPrefixDecision prefix =
      ZenzOutputValidator::ResolveLeftContextPrefix(
          response.value, pending_zenz_live_.left_context,
          pending_zenz_live_.mozc_value);
  if (!prefix.safe) {
    ZenzDebugOutput("[zenz] ambiguous left_context prefix; fallback to Mozc");
    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(
        command, "ambiguous_left_context_prefix");
  }
  std::string zenz_value = prefix.value;
  if (prefix.stripped) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] stripped verified left_context prefix ",
        ZenzRedactedTextStats("value", zenz_value),
        " context_class=", pending_zenz_live_.context_class));
  }

  // A historical proxy has no restoration target in the current conversion.
  if (pending_zenz_live_.used_history_proxy &&
      (absl::StrContains(zenz_value, NagamochiHistory::kProxySurface) ||
       absl::StrContains(zenz_value, NagamochiHistory::kProxyReading) ||
       absl::StrContains(zenz_value, "キムラ"))) {
    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(command, "history_proxy_echo");
  }

  if (pending_zenz_live_.proper_name_proxy_active) {
    // A single validated proxy must survive exactly once. The model may
    // otherwise delete or duplicate the surrogate, so fail closed.
    constexpr auto kProxySurface = NagamochiHistory::kProxySurface;
    if (CountSurfaceOccurrences(zenz_value, kProxySurface) != 1) {
      CancelPendingZenzLiveCorrection();
      return OutputCurrentLiveConversionAfterZenzStop(
          command, "natural_name_proxy_missing_or_ambiguous");
    }
    const size_t proxy_offset = zenz_value.find(kProxySurface);
    const absl::string_view after_proxy =
        absl::string_view(zenz_value).substr(proxy_offset + kProxySurface.size());
    for (absl::string_view honorific : {"さん", "さま", "様", "ちゃん",
                                       "くん", "君", "氏"}) {
      if (absl::StartsWith(after_proxy, honorific)) {
        CancelPendingZenzLiveCorrection();
        return OutputCurrentLiveConversionAfterZenzStop(
            command, "natural_name_proxy_unrequested_honorific");
      }
    }
  }

  const std::string zenz_value_before_placeholder_restore = zenz_value;
  zenz_value = zenz_adoption_policy_.RestorePlaceholders(
      zenz_value, pending_zenz_live_.protected_spans);
  if (zenz_value != zenz_value_before_placeholder_restore) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] restored protected placeholders ",
        ZenzRedactedTextStats("value", zenz_value),
        " ", ZenzRedactedTextStats(
                 "raw_value", zenz_value_before_placeholder_restore),
        " context_class=", pending_zenz_live_.context_class));
  }

  const absl::string_view zenz_symbol_style_source =
      pending_zenz_live_.symbol_style_source.empty()
          ? pending_zenz_live_.key
          : pending_zenz_live_.symbol_style_source;

  const std::string zenz_value_before_symbol_repair = zenz_value;
  zenz_value = ZenzOutputValidator::RepairUserControlledSymbols(
      zenz_symbol_style_source, pending_zenz_live_.mozc_value, zenz_value);

  const std::string zenz_display_key =
      ZenzOutputValidator::RestoreUserVisibleSymbolStyle(
          zenz_symbol_style_source,
          pending_zenz_live_.mozc_value,
          pending_zenz_live_.key);

  if (zenz_value != zenz_value_before_symbol_repair) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] repaired user-controlled symbols ",
        ZenzRedactedTextStats("value", zenz_value),
        " ", ZenzRedactedTextStats("raw_value",
                                   zenz_value_before_symbol_repair),
        " context_class=", pending_zenz_live_.context_class));
  }

  const std::string context_class =
      pending_zenz_live_.context_class.empty()
          ? BuildZenzFeedbackContextClass(pending_zenz_live_.left_context)
          : pending_zenz_live_.context_class;

  ZenzValidationInput validation_input;
  validation_input.key = pending_zenz_live_.key;
  validation_input.mozc_value = pending_zenz_live_.mozc_value;
  validation_input.zenz_value = zenz_value;
  validation_input.left_context = pending_zenz_live_.left_context;
  // The minimum reading length is an automatic-execution threshold, not
  // a validity constraint for an explicit manual invocation.
  validation_input.min_key_length =
      pending_zenz_live_.forced ? 0 : GetZenzLiveCorrectionMinKeyLength(config);
  validation_input.allow_synthetic_candidate =
      config.use_zenz_synthetic_candidate();
  validation_input.allow_zenz_emoji_changes =
      config.allow_zenz_emoji_changes();

  const ZenzValidationResult validation =
      zenz_output_validator_.Validate(validation_input);

  if (!validation.accept) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] validation rejected reason=", validation.reason,
        " ", ZenzRedactedTextStats("value", zenz_value),
        " ", ZenzRedactedTextStats("mozc_value",
                                    pending_zenz_live_.mozc_value),
        " context_class=", context_class));

    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(
        command, validation.reason);
  }

  const ZenzTextPrivacyDecision key_privacy =
      EvaluateZenzLiveKeyPrivacy(pending_zenz_live_.key);
  if (!key_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] validation rejected reason=key_privacy_",
        key_privacy.reason,
        " ",
        ZenzRedactedTextStats("key", pending_zenz_live_.key),
        " ",
        ZenzRedactedTextStats("mozc_value",
                              pending_zenz_live_.mozc_value),
        " context_class=", context_class));

    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(
        command, absl::StrCat("key_privacy_", key_privacy.reason));
  }

  const ZenzTextPrivacyDecision value_privacy =
      EvaluateZenzLiveValuePrivacy(zenz_value);
  if (!value_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] validation rejected reason=value_privacy_",
        value_privacy.reason,
        " ",
        ZenzRedactedTextStats("value", zenz_value),
        " ",
        ZenzRedactedTextStats("mozc_value",
                              pending_zenz_live_.mozc_value),
        " context_class=", context_class));

    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(
        command, absl::StrCat("value_privacy_", value_privacy.reason));
  }

  ZenzAdoptionInput adoption_input;
  adoption_input.key = pending_zenz_live_.key;
  adoption_input.mozc_value = pending_zenz_live_.mozc_value;
  adoption_input.zenz_value = zenz_value;
  adoption_input.protected_spans = pending_zenz_live_.protected_spans;
  adoption_input.baseline_segments = pending_zenz_live_.baseline_segments;

  const ZenzAdoptionResult adoption =
      zenz_adoption_policy_.Decide(adoption_input);
  if (adoption.action == ZenzAdoptionResult::Action::kReject) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] adoption rejected reason=", adoption.reason,
        " ", ZenzRedactedTextStats("value", zenz_value),
        " ", ZenzRedactedTextStats("mozc_value",
                                    pending_zenz_live_.mozc_value),
        " context_class=", context_class));

    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(
        command, adoption.reason);
  }

  zenz_value = adoption.value;
  if (context_->composer().HasShiftAscii() &&
      !PreservesShiftAscii(context_->composer().GetShiftAsciiSpans(),
                           adoption_input, zenz_value)) {
    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(command, "shift_ascii_changed");
  }

  // Repairs and restored protected spans must not bypass the emoji policy.
  if (!config.allow_zenz_emoji_changes() &&
      !ZenzOutputValidator::PreservesEmojiSequences(
          pending_zenz_live_.mozc_value, zenz_value)) {
    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(
        command, "emoji_sequence_changed_after_adoption");
  }

  // Validation already rejects a raw Zenz value that is identical to Mozc, but
  // adoption can repair an initially different candidate back to the exact
  // baseline surface. Treat that final no-op exactly like same_as_mozc: do not
  // expose it as a Zenz correction and do not feed it into feedback learning.
  if (zenz_value == pending_zenz_live_.mozc_value) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] adoption produced no-op "
        "reason=same_as_mozc_after_adoption ",
        ZenzRedactedTextStats("value", zenz_value),
        " context_class=", context_class,
        " adoption=", adoption.reason));

    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(
        command, "same_as_mozc_after_adoption");
  }

  // Zenz may correct ordinary Japanese, but it must not turn a
  // CANDIDATE_ONLY spelling into an automatic English commit.
  if (IsCandidateOnlyAutomaticEnglishValue(*context_, zenz_value)) {
    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(
        command, "candidate_only_english_requires_explicit_selection");
  }

  const ZenzTextPrivacyDecision adopted_value_privacy =
      EvaluateZenzLiveValuePrivacy(zenz_value);
  if (!adopted_value_privacy.allow) {
    ZenzDebugOutput(absl::StrCat(
        "[zenz] adoption rejected reason=adopted_value_privacy_",
        adopted_value_privacy.reason,
        " ", ZenzRedactedTextStats("value", zenz_value),
        " context_class=", context_class));

    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(
        command, absl::StrCat("adopted_value_privacy_",
                              adopted_value_privacy.reason));
  }

  if (context_->converter().IsSuppressedPair(pending_zenz_live_.key, zenz_value) ||
      !MayUseZenzForConversion(command->input(), pending_zenz_live_.forced)) {
    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(command, "candidate_veto");
  }

  bool show_ordinary_alternatives = false;
  // Honor both the user's requirement at scheduling time and any stricter
  // setting that has taken effect while the asynchronous request was pending.
  if (pending_zenz_live_.require_strict_reading ||
      config.use_zenz_strict_reading_preservation()) {
    const ZenzValidationResult reading_validation = ValidateZenzStrictReading(
        context_->mutable_converter(), pending_zenz_live_.key, zenz_value);
    if (!reading_validation.accept) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz] strict reading rejected reason=", reading_validation.reason,
          " ", ZenzRedactedTextStats("value", zenz_value),
          " context_class=", context_class));
      // A surface can have multiple readings. Never accept it on forward
      // membership alone. An explicit request may reveal the existing
      // conversion window if the user's full reading already offers it.
      show_ordinary_alternatives =
          pending_zenz_live_.allow_manual_alternatives &&
          reading_validation.reason == "reading_mismatch" &&
          AllowManualConversionAlternatives(command->input()) &&
          context_->converter().HasExactConversionAlternative(
              pending_zenz_live_.key, zenz_value);
      if (!show_ordinary_alternatives) {
        CancelPendingZenzLiveCorrection();
        return OutputCurrentLiveConversionAfterZenzStop(
            command, reading_validation.reason);
      }
    }
  }

  std::string feedback_reason = "feedback_reuse_disabled";

  // An explicit hard reject is a user instruction, not statistical reuse.
  // It remains effective even with B=OFF, including for short readings.
  // Incognito must not read persistent feedback of either kind.
  if (!config.incognito_mode() &&
      !context_->GetRequest().is_incognito_mode()) {
    ZenzFeedbackDecision feedback_decision;
    if (pending_zenz_live_.bypass_automatic_feedback) {
      // Preserve explicit user hard-blocks, but do not consult statistical
      // ranking or automatic rejection history on this invocation.
      if (zenz_feedback_store_.IsManuallyBlocked(
              pending_zenz_live_.key, context_class, zenz_value)) {
        feedback_decision.action = ZenzFeedbackAction::kReject;
        feedback_decision.reason = "feedback_hard_rejected";
        feedback_decision.hard_rejected = true;
      } else {
        feedback_decision.reason = "feedback_bypassed";
      }
    } else if (CanReuseZenzFeedbackAutomatically(*context_)) {
      feedback_decision = zenz_feedback_store_.Decide(
          pending_zenz_live_.key, context_class, zenz_value,
          GetZenzFeedbackReusePolicy(config));
    } else if (zenz_feedback_store_.IsManuallyBlocked(
                   pending_zenz_live_.key, context_class, zenz_value)) {
      feedback_decision.action = ZenzFeedbackAction::kReject;
      feedback_decision.reason = "feedback_hard_rejected";
      feedback_decision.hard_rejected = true;
    } else {
      feedback_decision.reason = "feedback_reuse_disabled";
    }

    feedback_reason = feedback_decision.reason;

    if (feedback_decision.action == ZenzFeedbackAction::kReject) {
      ZenzDebugOutput(absl::StrCat(
          "[zenz] feedback rejected reason=", feedback_decision.reason,
          " ", ZenzRedactedTextStats("value", zenz_value),
          " context_class=", context_class,
          " accepted_count=", feedback_decision.accepted_count,
          " rejected_count=", feedback_decision.rejected_count));

      // Auto-block suppresses presentation, not inference. Keep the validated,
      // adopted full-sequence result as a shadow observation and compare it
      // with the user's eventual normal commit. Manual hard rejects remain
      // absolute and do not self-recover through shadow feedback.
      if (feedback_decision.auto_blocked && !show_ordinary_alternatives) {
        SetPendingZenzFeedbackComparison(
            pending_zenz_live_.key, context_class, zenz_value,
            "auto_block_shadow_compare", true);
      }

      CancelPendingZenzLiveCorrection();
      return OutputCurrentLiveConversionAfterZenzStop(
          command, feedback_decision.reason);
    }
  }

  if (show_ordinary_alternatives) {
    // Leave live mode before exposing IDs. Selection and subsequent commits
    // belong to normal conversion; no model surface or comparison is stored.
    ClearLiveConversionState();
    context_->mutable_converter()->SetCandidateListVisible(true);
    command->mutable_output()->set_consumed(true);
    Output(command);
    command->mutable_output()->set_zenz_live_correction_debug("reading_mismatch");
    return true;
  }

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  // Check the final surface, including manual requests and repaired text.
  // Never offer an AI override whose explicit refusal could not fit. The
  // ordinary alternative list above does not present an AI override.
  if (zenz_feedback_store_.SessionBlockWouldOverflow(
          pending_zenz_live_.key, context_class, zenz_value)) {
    CancelPendingZenzLiveCorrection();
    return OutputCurrentLiveConversionAfterZenzStop(command,
                                                   "feedback_store_full");
  }
#endif
  ZenzDebugOutput(absl::StrCat(
      "[zenz] validation accepted ",
      ZenzRedactedTextStats("value", zenz_value),
      " ", ZenzRedactedTextStats("old_mozc_value",
                                  pending_zenz_live_.mozc_value),
      " context_class=", context_class,
      " adoption=", adoption.reason,
      " feedback=", feedback_reason));

  zenz_live_visible_generation_ = pending_zenz_live_.generation;
  zenz_live_key_ = pending_zenz_live_.key;
  zenz_live_display_key_ = zenz_display_key;
  zenz_live_value_ = zenz_value;
  zenz_live_mozc_value_ = pending_zenz_live_.mozc_value;
  zenz_live_context_class_ = context_class.empty() ? "empty" : context_class;
  zenz_live_left_context_ = pending_zenz_live_.left_context;
  pending_zenz_live_.pending = false;

  // Preserve previously proven reading/value boundaries across Zenz rounds.
  // A newly computed Mozc result is allowed to extend this prefix, but its
  // current segmentation must not coarsen an unchanged old boundary.
  const std::vector<StablePresentationSpan>* previous_stable_spans = nullptr;
  if (HasDeferredZenzLivePresentation() &&
      deferred_zenz_live_presentation_->continued_input_presentation
          .has_value()) {
    previous_stable_spans =
        &deferred_zenz_live_presentation_->continued_input_presentation
             ->stable_spans;
  } else if (pending_live_conversion_presentation_.has_value()) {
    previous_stable_spans =
        &pending_live_conversion_presentation_->stable_spans;
  }

  if (previous_stable_spans != nullptr) {
    zenz_live_stable_spans_ =
        MergeStablePresentationSpans(zenz_value, *previous_stable_spans);
  } else {
    zenz_live_stable_spans_ = BuildStablePresentationSpans(zenz_value);
  }

  // A Zenz response can arrive while the composer still ends in unresolved
  // romaji.  Keep the stable presentation basis from before that suffix so the
  // next key can rewrite the suffix (for example, "s" -> "す") without
  // falling back to the hidden Mozc surface.  Once the query is fully resolved,
  // the newly adopted Zenz result becomes the next stable visible basis.
  const bool has_transient_trailing_alphabet =
      context_->composer().GetQueryForPrediction() !=
      context_->composer().GetQueryForConversion();
  if (has_transient_trailing_alphabet &&
      HasDeferredZenzLivePresentation() &&
      deferred_zenz_live_presentation_->continued_input_presentation
          .has_value()) {
    pending_live_conversion_presentation_ =
        deferred_zenz_live_presentation_->continued_input_presentation;
  } else {
    pending_live_conversion_presentation_.reset();
  }
  ClearDeferredZenzLivePresentation();

  return OutputZenzLiveCorrection(zenz_value, command);
}

bool Session::OutputZenzLiveCorrection(
    absl::string_view value,
    commands::Command* command) {
  command->mutable_output()->set_consumed(true);

  commands::Output* output = command->mutable_output();
  output->clear_candidate_window();
  output->set_live_conversion(true);
  output->set_live_conversion_pending(false);
  output->set_zenz_live_correction_pending(false);
  output->set_zenz_live_correction_applied(true);

  commands::Preedit* preedit = output->mutable_preedit();
  preedit->Clear();

  const absl::string_view display_key =
      zenz_live_display_key_.empty() ? zenz_live_key_ : zenz_live_display_key_;

  AddPreeditSegment(
      display_key,
      value,
      commands::Preedit::Segment::HIGHLIGHT,
      preedit);

  MarkPendingRomanTailOnPreedit(context_->composer(), preedit);
  preedit->set_cursor(Util::CharsLen(value));

  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] output zenz correction ",
      ZenzRedactedTextStats("key", zenz_live_key_),
      " ", ZenzRedactedTextStats("value", value),
      " context_class=", zenz_live_context_class_));

  // Do not record acceptance here. Displaying a zenz correction is not the same
  // as user acceptance. Acceptance must be recorded only when the user commits
  // the visible zenz result.
  zenz_live_preedit_output_ = *preedit;

  AttachCachedLiveConversionSuggestionCandidateWindow(
      command->mutable_output(), &command->input());
  return true;
}

bool Session::BlockVisibleZenzCorrection(commands::Command* command) {
  if (!HasVisibleZenzLiveCorrection()) {
    return DoNothing(command);
  }

  const std::string key = zenz_live_key_;
  const std::string context_class =
      zenz_live_context_class_.empty() ? "empty" : zenz_live_context_class_;
  const std::string value = zenz_live_value_;

  // A deliberate user hard-block is independent of automatic recording
  // and automatic reuse, but never bypasses the privacy gate.
  const bool can_persist =
      CanPersistZenzLearningFromInput() &&
      EvaluateZenzLiveKeyPrivacy(key).allow &&
      EvaluateZenzLiveValuePrivacy(value).allow;
  const bool saved =
      can_persist &&
      zenz_feedback_store_.RecordManualBlock(key, context_class, value);
  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] manual block saved=", ZenzBool(saved),
      " allowed=", ZenzBool(can_persist),
      " ", ZenzRedactedTextStats("key", key),
      " ", ZenzRedactedTextStats("value", value),
      " context_class=", context_class));

  // Unlike Space, a hard block is already the final user decision.
  // Do not queue another statistical rejection for the same correction.
  return RevertZenzLiveCorrectionToNormalConversion(
      command, /*record_rejection=*/false);
}

bool Session::RevertZenzLiveCorrectionToNormalConversion(
    commands::Command* command, bool record_rejection) {
  if (!HasVisibleZenzLiveCorrection()) {
    return false;
  }
  // Space/explicit revert overrides the manual acceptance intent and keeps
  // the existing Mozc candidate-navigation or live-edit semantics.
  manual_zenz_commit_on_next_input_ = false;

  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] revert zenz correction to mozc normal conversion ",
      ZenzRedactedTextStats("key", zenz_live_key_),
      " ", ZenzRedactedTextStats("zenz_value", zenz_live_value_),
      " ", ZenzRedactedTextStats("mozc_value", zenz_live_mozc_value_),
      " visible_generation=", zenz_live_visible_generation_));

  if (record_rejection) {
    SetPendingZenzFeedbackRejected("space_revert_zenz_to_mozc");
  }

  const commands::Preedit live_preedit = live_conversion_preedit_output_;
  const std::string live_value = live_conversion_value_;

  // Reverting the Zenz presentation does not inherently terminate live
  // composition.  Preserve the live Mozc snapshot when the user selected
  // live conversion; manual Zenz used with live conversion disabled retains
  // the original ordinary-conversion behavior.
  const bool keep_live_conversion =
      LiveConversionEnabled(*context_) &&
      live_conversion_active_ && live_conversion_from_composition_;
  if (keep_live_conversion) {
    // Cancel stale asynchronous results but retain live Mozc key/value/preedit
    // and the converter's existing segments for continued input or Backspace.
    CancelPendingLiveConversion();
    ClearZenzLiveCorrectionState();
    live_conversion_protected_spans_.clear();
  } else {
    ClearLiveConversionState();
  }
  context_->mutable_converter()->SetCandidateListVisible(false);

  command->mutable_output()->set_consumed(true);
  OutputMode(command);

  commands::Output* output = command->mutable_output();
  output->clear_candidate_window();

  if (live_preedit.segment_size() > 0) {
    *output->mutable_preedit() = live_preedit;
    output->mutable_preedit()->set_cursor(Util::CharsLen(live_value));
  } else {
    Output(command);
    output = command->mutable_output();
    output->clear_candidate_window();
  }

  output->set_live_conversion(keep_live_conversion);
  output->set_live_conversion_pending(false);
  output->set_zenz_live_correction_pending(false);
  output->set_zenz_live_correction_applied(false);

  return true;
}

bool Session::CommitZenzLiveCorrectionResult(commands::Command* command,
                                             ZenzCommitOrigin origin) {
  if (!HasVisibleZenzLiveCorrection()) {
    return false;
  }

  if (!(context_->state() &
        (ImeContext::COMPOSITION | ImeContext::CONVERSION))) {
    return false;
  }

  const std::string key = zenz_live_key_;
  const std::string value = zenz_live_value_;
  const std::string context_class =
      zenz_live_context_class_.empty() ? "empty" : zenz_live_context_class_;

  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] CommitZenzLiveCorrectionResult ",
      ZenzRedactedTextStats("key", key),
      " ", ZenzRedactedTextStats("value", value),
      " context_class=", context_class,
      " visible_generation=", zenz_live_visible_generation_));

  const bool mixed = IsLiveCompositionConversion() &&
                     context_->composer().HasShiftAscii();
  if (mixed) PushDirectCommitUndoContext();
  SetPendingZenzFeedbackAccepted(key, context_class, value);

#if defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
  // A displayed correction bypasses converter Commit(). On explicit submit
  // restore the editable source on Undo, without reverting an unrelated
  // converter commit or reviving the old inference request. Automatic
  // commits before another key do not own that key's deletion range.
  if (origin == ZenzCommitOrigin::kSubmit) {
    PushDirectCommitUndoContext();
  }
#endif
  ClearLiveConversionState();
  CommitStringDirectly(key, value, command);
  if (MayUseNagamochi(command->input()) && command->output().has_result() &&
      command->output().result().key() == key &&
      command->output().result().value() == value) {
    command->mutable_output()->mutable_result()->set_selected_alternative(false);
  }
  if (mixed) *context_->mutable_output() = command->output();
  ApplyPendingZenzAcceptedMozcHistoryLearning();
#if defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
  if (origin == ZenzCommitOrigin::kSubmit) {
    *context_->mutable_output() = command->output();
  }
#endif
  return true;
}

namespace {

std::string PreeditValue(const commands::Preedit& preedit) {
  std::string value;
  for (const auto& segment : preedit.segment()) {
    value.append(segment.value());
  }
  return value;
}

// All views refer to the state immediately before insertion. The visible
// value can be shorter than its reading or include an unconverted suffix.
struct PunctuationText {
  absl::string_view key;
  absl::string_view raw;
  absl::string_view value;
};

struct PunctuationDisplay {
  PunctuationText whole;
  PunctuationText retained;
  PunctuationText earlier;
  const commands::Preedit& clauses;
  bool converted;
};

// Two byte offsets in different strings. Only a complete match of the old
// body counts as adoption. A surviving prefix alone cannot imply feedback.
struct PunctuationBoundary {
  size_t visible_end = 0;
  size_t text_end = 0;
  bool accepted_body = false;
};

// A pending spelling can share a segment with converted text. Check the
// actual table input, including its length, before removing it from either
// surface. The display may use a different ASCII width from the reading.
std::optional<absl::string_view> StripRomanTail(absl::string_view value,
                                                absl::string_view pending) {
  const size_t length = Util::CharsLen(value);
  if (length < pending.size()) return std::nullopt;
  const auto tail = Util::Utf8SubString(value, length - pending.size());
  if (composer::Composer::PreeditPrefixForKey(tail, pending) != tail) {
    return std::nullopt;
  }
  return value.substr(0, value.size() - tail.size());
}

// Reusing an indivisible display unit must not alter the rule's output.
// A clause like 日本です may cross the start of です！ because its overlap
// is literal. 湯 cannot stand in for the ゆ of ゆっくり。 Both callers have
// already matched the raw text against the completed rule.
bool PreservesRuleOutput(absl::string_view raw, absl::string_view visible,
                         size_t unchanged_bytes) {
  if (raw.size() <= unchanged_bytes) return true;
  const auto overlap = raw.substr(unchanged_bytes);
  return unchanged_bytes > 0 && visible.size() > overlap.size() &&
         visible.ends_with(overlap);
}

// Compare retained prefixes in the input's coordinate system. Kanji and
// their reading need not have the same length. A clause crossing the rule
// boundary is safe only when its overlap spells the new output literally.
PunctuationBoundary FindPunctuationBoundary(
    const composer::Composer& before, const PunctuationDisplay& previous,
    absl::string_view key, absl::string_view text,
    std::optional<size_t> rewrite_from) {
  PunctuationText display = previous.whole;
  const auto unchanged =
      rewrite_from ? Util::Utf8SubString(display.raw, 0, *rewrite_from)
                   : display.raw;

  if (!rewrite_from) {
    // Resolution can change the raw spelling (n -> ん) without replacing
    // anything in the converted reading. A separate client key_string can
    // instead preserve the whole raw input while changing its query.
    if (previous.converted && !display.key.empty() &&
        key.starts_with(display.key)) {
      const auto body =
          composer::Composer::PreeditPrefixForKey(text, display.key);
      if (!body.empty()) return {display.value.size(), body.size(), true};
    }
    if (text.starts_with(display.raw)) {
      return {display.value.size(), display.raw.size(), true};
    }
  } else if (key == display.key && text == display.raw &&
             display.value.ends_with(text.substr(unchanged.size()))) {
    // An already displayed literal (e.g. 。) completed without any change.
    return {display.value.size(), text.size(), true};
  }

  PunctuationBoundary best;
  const auto consider = [&](const PunctuationText& candidate) {
    if (candidate.raw.size() > best.text_end && !candidate.key.empty() &&
        !candidate.value.empty() && display.key.starts_with(candidate.key) &&
        display.raw.starts_with(candidate.raw) &&
        display.value.starts_with(candidate.value) &&
        key.starts_with(candidate.key) && text.starts_with(candidate.raw) &&
        PreservesRuleOutput(candidate.raw, candidate.value, unchanged.size())) {
      best = {candidate.value.size(), candidate.raw.size()};
    }
  };
  consider(previous.retained);
  consider(previous.earlier);

  // A displayed spelling such as GitHub or Go can precede either a
  // replacement or the resolution of pending input (e.g. n -> ん).
  // A common raw prefix is only a proposed split for spelling projection.
  // Verify both readings and the entire old display. Never reformat output.
  if (display.raw != display.value && unchanged.size() > best.text_end) {
    auto raw = absl::FindLongestCommonPrefix(unchanged, text);
    while (!raw.empty() && !Util::IsValidUtf8(raw)) raw.remove_suffix(1);
    const auto tail = display.raw.substr(raw.size());
    if (raw.size() > best.text_end && display.value.ends_with(tail)) {
      const auto shown = absl::StripSuffix(display.value, tail);
      const auto reading =
          Util::Utf8SubString(display.key, 0, Util::CharsLen(raw));
      if (composer::Composer::PreeditPrefixForKey(raw, reading) == raw &&
          before.PreferredEnglishSurface(std::string(raw)) == shown) {
        consider({reading, raw, shown});
      }
    }
  }

  const auto pending = before.GetLiteralPendingRomanInput();
  if (!pending.empty() && display.key.ends_with(pending)) {
    const auto raw_prefix = StripRomanTail(display.raw, pending);
    const auto visible_prefix = StripRomanTail(display.value, pending);
    if (raw_prefix && visible_prefix) {
      consider({absl::StripSuffix(display.key, pending), *raw_prefix,
                *visible_prefix});
    }
  }

  PunctuationBoundary prefix;
  for (const auto& segment : previous.clauses.segment()) {
    if (prefix.text_end >= unchanged.size() ||
        !segment.is_stable_mozc_clause() || segment.key().empty() ||
        segment.value().empty() ||
        !display.value.starts_with(segment.value())) {
      break;
    }
    absl::string_view reading = segment.key();
    if (!display.key.starts_with(reading)) {
      reading = Util::Utf8SubString(display.key, 0, Util::CharsLen(reading));
      if (composer::Composer::PreeditPrefixForKey(segment.key(), reading) !=
          segment.key()) {
        break;
      }
    }
    if (!key.starts_with(reading)) break;
    // The old raw tail may still show q while its reading already ends
    // in で. Verify the unaffected portion against both raw strings, and
    // the replaced portion against the actual output and the display.
    const auto part = composer::Composer::PreeditPrefixForKey(text, reading);
    const size_t left = unchanged.size() - prefix.text_end;
    if (part.empty() || !display.raw.starts_with(part.substr(0, left)) ||
        !PreservesRuleOutput(part, segment.value(), left)) {
      break;
    }
    prefix.text_end += part.size();
    prefix.visible_end += segment.value().size();
    if (part.size() >= left) break;
    display.raw.remove_prefix(part.size());
    text.remove_prefix(part.size());
    display.key.remove_prefix(reading.size());
    key.remove_prefix(reading.size());
    display.value.remove_prefix(segment.value().size());
  }
  return prefix.text_end > best.text_end ? prefix : best;
}

}  // namespace

std::pair<std::string, std::string>
Session::GetPendingLiveConversionDisplayCommitStrings() const {
  const auto& current = context_->composer();
  const auto* presentation = pending_live_conversion_presentation_
                                 ? &*pending_live_conversion_presentation_
                                 : nullptr;
  commands::Preedit preedit;
  if (!BuildPendingLivePreedit(current, presentation, &preedit, nullptr)) {
    return {current.GetQueryForConversion(), {}};
  }
  return {current.GetQueryForConversion(), PreeditValue(preedit)};
}

Session::PunctuationCommit Session::BuildPunctuationCommit(
    const composer::Composer& before, absl::string_view visible,
    bool was_pending, std::optional<size_t> rewrite_from) const {
  // Inspect only the pre-insertion display. For a pending update, use
  // exactly the same reconstruction as Enter. A deferred edit can restore
  // a different converter, so prefer the clauses saved with the visible text.
  const std::string old_key = before.GetQueryForConversion();
  const std::string old_text = before.GetStringForPreedit();
  std::string surface;
  commands::Preedit preedit;
  const commands::Preedit* displayed = &preedit;
  PendingLiveConversionPresentation stable;
  const auto* presentation = pending_live_conversion_presentation_
                                 ? &*pending_live_conversion_presentation_
                                 : nullptr;
  const LivePreeditPrefix* retained = &stable;
  bool converted = false;
  if (!visible.empty()) {
    converted = live_conversion_key_ == old_key;
    if (presentation && visible.starts_with(presentation->value)) {
      // A deferred update already proved this prefix when it built the
      // visible preedit. A complete Zenz segment may instead cover an
      // earlier, independently displayed unit.
      if (presentation->raw_preedit.size() < old_text.size()) {
        retained = presentation;
      }
      displayed = &presentation->preedit_output;
      if (presentation->key == old_key && presentation->value == visible &&
          displayed->segment_size() > 0 &&
          std::all_of(
              displayed->segment().begin(), displayed->segment().end(),
              [](const auto& s) { return s.is_stable_mozc_clause(); })) {
        converted = true;
      }
    } else if (visible == live_conversion_value_) {
      displayed = &live_conversion_preedit_output_;
    }
  } else if (was_pending) {
    if (!BuildPendingLivePreedit(before, presentation, &preedit, &stable)) {
      return {};
    }
    presentation = &stable;
    retained = &stable;
    surface = PreeditValue(preedit);
    if (surface.empty()) return {};
    visible = surface;
  } else {
    presentation = nullptr;
    surface = before.PreferredEnglishSurface(old_text);
    visible = surface;
  }

  // Zenz presents a single synthetic segment, but may have retained exact
  // clause boundaries for a prefix. Only yield the spans certified for
  // this display. Each span must still match both readings and surfaces.
  if (presentation && !presentation->stable_spans.empty() &&
      displayed->segment_size() > 0 &&
      !displayed->segment(0).is_stable_mozc_clause()) {
    preedit.Clear();
    for (const auto& span : presentation->stable_spans) {
      *preedit.add_segment() = span.preedit_segment;
    }
    displayed = &preedit;
  }

  const auto& current = context_->composer();
  const std::string text = current.GetStringForPreedit();
  const LivePreeditPrefix& earlier = presentation ? presentation->earlier
                                     : converted  ? previous_live_prefix_
                                                  : stable.earlier;
  PunctuationCommit result;
  result.key = current.GetQueryForConversion();
  const PunctuationDisplay display = {
      {old_key, old_text, visible},
      {retained->key, retained->raw_preedit, retained->value},
      {earlier.key, earlier.raw_preedit, earlier.value},
      *displayed,
      converted};
  const auto boundary =
      FindPunctuationBoundary(before, display, result.key, text, rewrite_from);
  result.accepted_body = boundary.accepted_body;
  result.value = std::string(visible.substr(0, boundary.visible_end));
  result.value.append(text, boundary.text_end);
  return result;
}

bool Session::CommitPendingLiveConversionDisplayForSubmit(
    commands::Command* command) {
  if (!live_conversion_pending_ ||
      context_->state() != ImeContext::COMPOSITION) {
    return false;
  }

  auto [key, value] = GetPendingLiveConversionDisplayCommitStrings();
  if (key.empty() || value.empty()) {
    // Handle an incompatible presentation without falling through to
    // CommitInternal(), which would commit and learn an unseen result.
    ClearLiveConversionState();
    command->mutable_output()->set_consumed(true);
    OutputComposition(command);
    return true;
  }

  // Enter accepts only the preedit already visible to the user. The pending
  // converter result is speculative and must not be materialized, committed,
  // or learned. Unlike direct-commit punctuation, Enter preserves Mozc Undo.
  PushDirectCommitUndoContext();
  ClearPendingRerankedPreeditCommitAfterConvertCancel();
  ClearLiveConversionState();
  CommitStringDirectly(key, value, command);

  // Undo() reads the committed result from context_->output() to build the
  // deletion range before restoring the pending preedit snapshot.
  *context_->mutable_output() = command->output();
  return true;
}

void Session::set_client_capability(commands::Capability capability) {
  suppress_live_conversion_ = capability.suppress_live_conversion();
  *context_->mutable_client_capability() = std::move(capability);
}

void Session::set_application_info(commands::ApplicationInfo application_info) {
  *context_->mutable_application_info() = std::move(application_info);
}

const commands::ApplicationInfo& Session::application_info() const {
  return context_->application_info();
}

absl::Time Session::create_session_time() const {
  return context_->create_time();
}

absl::Time Session::last_command_time() const {
  return context_->last_command_time();
}

void Session::ClearPendingRerankedPreeditCommitAfterConvertCancel() {
  pending_reranked_preedit_commit_after_convert_cancel_ = false;
  pending_reranked_preedit_commit_key_.clear();
  pending_reranked_preedit_commit_value_.clear();
  pending_reranked_preedit_commit_segment_keys_.clear();
}

void Session::MaybeSetPendingRerankedPreeditCommitAfterConvertCancel() {
  ClearPendingRerankedPreeditCommitAfterConvertCancel();

  const std::string key = context_->composer().GetQueryForConversion();
  const std::string value = context_->composer().GetStringForSubmission();
  if (key.empty() || value.empty()) {
    return;
  }

  pending_reranked_preedit_commit_after_convert_cancel_ = true;
  pending_reranked_preedit_commit_key_ = key;
  pending_reranked_preedit_commit_value_ = value;

  // Snapshot the visible conversion segment keys before converter->Cancel()
  // clears them.  If the user commits the restored hiragana unchanged, these
  // boundaries let user segment history learn each original conversion segment
  // separately instead of learning only the whole restored preedit string.
  std::vector<std::string> segment_keys;
  if (!context_->converter().GetConversionSegmentKeys(&segment_keys)) {
    return;
  }

  std::string joined_key;
  for (const std::string& segment_key : segment_keys) {
    if (segment_key.empty()) {
      segment_keys.clear();
      break;
    }
    joined_key.append(segment_key);
  }
  if (!segment_keys.empty() && joined_key == key) {
    pending_reranked_preedit_commit_segment_keys_ = std::move(segment_keys);
  }
}

bool Session::ShouldMarkPreeditCommitAsRerankedAfterConvertCancel() const {
  return ShouldMarkPreeditCommitAsRerankedAfterConvertCancel(
      context_->composer());
}

bool Session::ShouldMarkPreeditCommitAsRerankedAfterConvertCancel(
    const composer::Composer& composer) const {
  if (!pending_reranked_preedit_commit_after_convert_cancel_) {
    return false;
  }

  if (composer.GetInputFieldType() == commands::Context::PASSWORD) {
    return false;
  }

  const std::string key = composer.GetQueryForConversion();
  const std::string value = composer.GetStringForSubmission();
  if (key != pending_reranked_preedit_commit_key_ ||
      value != pending_reranked_preedit_commit_value_) {
    return false;
  }

  if (key != value) {
    return false;
  }

  if (Util::CharsLen(key) <
      kMinRerankedPreeditCommitCharsAfterConvertCancel) {
    return false;
  }

  return Util::IsScriptType(key, Util::HIRAGANA);
}

bool Session::CommitPendingRerankedPreeditAfterConvertCancelForDirectCommit(
    const composer::Composer& composer,
    const commands::Context& context,
    absl::string_view reason) {
  if (!pending_reranked_preedit_commit_after_convert_cancel_) {
    return false;
  }

  if (!ShouldMarkPreeditCommitAsRerankedAfterConvertCancel(composer)) {
    ClearPendingRerankedPreeditCommitAfterConvertCancel();
    return false;
  }

  const std::string key = composer.GetQueryForConversion();
  const std::string value = composer.GetStringForSubmission();

  const std::vector<std::string> segment_keys =
      pending_reranked_preedit_commit_segment_keys_;
  context_->mutable_converter()->CommitPreedit(
      composer, context, true, segment_keys);
  SetPendingDirectCommitLearning(key, value, reason);
  ClearPendingRerankedPreeditCommitAfterConvertCancel();
  return true;
}

void Session::RefreshClientContextAfterCommitForNextInput(
    commands::Command& command) {
#if defined(__linux__) && !defined(__ANDROID__)
  // ObserveNagamochi runs after the entire key. A fresh composition's
  // permissions must never authorize learning the previous result.
  if (command.output().result().has_selected_alternative() &&
      !MayUseNagamochi(command.input())) {
    command.mutable_output()->mutable_result()->clear_selected_alternative();
  }
#endif
  // Conversion + next letter can be a single physical event.
  if (std::exchange(restore_public_key_, false)) {
    command.mutable_input()->mutable_context()->set_is_private_input(false);
  }
  AdoptEnglishDictionary(command);
  // The physical key initiating the next composition may carry the document
  // context from before the result committed on this same keypress.
  if (command.input().has_context()) {
    *context_->mutable_client_context() = command.input().context();
  } else {
    context_->mutable_client_context()->Clear();
  }

  commands::Context* next_context = context_->mutable_client_context();
#if defined(__linux__) && !defined(__ANDROID__)
  if (command.input().type() == commands::Input::SEND_KEY &&
      command.input().has_key() && context_->state() == ImeContext::PRECOMPOSITION) {
    ObserveCandidatePrivacy(command.input());
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
    PrepareSessionFeedback(command.input());
#endif
    PrepareNagamochi(command.input());
  }
#endif
  if (command.output().has_result()) {
    const std::string& committed = command.output().result().value();
#if defined(__linux__) && !defined(__ANDROID__)
    // An explicitly empty extended field vetoes generic fallback. Do not
    // revive it or send a pre-commit prefix when the two windows differ.
    if (!committed.empty() && next_context->has_zenz_preceding_text() &&
        !absl::EndsWith(next_context->zenz_preceding_text(), committed)) {
      next_context->set_zenz_preceding_text("");
    }
#endif
    if (!committed.empty() &&
        (!next_context->has_preceding_text() ||
         !absl::EndsWith(next_context->preceding_text(), committed))) {
#if defined(__linux__) && !defined(__ANDROID__)
      if (next_context->has_revision()) {
        ai_restrictions_.detached_focus = next_context->revision();
      }
#endif
      next_context->clear_preceding_text();
      next_context->clear_revision();
    }
  }
}

bool Session::InsertCharacter(commands::Command* command) {
  nagamochi_last_commit_ = 0;
  nagamochi_rejected_key_.clear();
  nagamochi_rejected_value_.clear();
  if (!command->input().has_key()) {
    LOG(ERROR) << "No key event";
    return false;
  }

  AdoptEnglishDictionary(*command);
  // Keymap dispatch uses the original event. The effective insertion mode
  // chooses the mapping; the original character still drives mode transitions.
  const commands::KeyEvent& original_key = command->input().key();
  if (context_->composer().IsShiftAsciiInput() &&
      IsPureModifierKeyEvent(original_key) &&
      original_key.modifier_keys_size() == 1 &&
      original_key.modifier_keys(0) == commands::KeyEvent::SHIFT) {
    command->mutable_output()->set_consumed(true);
    context_->mutable_composer()->ResetInputMode();
    OutputAfterModeChange(command);
    return true;
  }
  commands::KeyEvent mapped_key;
  const commands::KeyEvent* insertion_key = &original_key;
  char mode_switch_character = '\0';
  const auto& layout_config = context_->GetConfig();
  if (layout_config.enable_simple_logical_layout() &&
      command->input().type() == commands::Input::SEND_KEY &&
      context_->GetRequest().special_romanji_table() ==
          commands::Request::DEFAULT_TABLE &&
      !context_->GetRequest().mixed_conversion() &&
      context_->composer().GetInputFieldType() == commands::Context::NORMAL &&
      (!command->input().has_context() ||
       !command->input().context().has_input_field_type() ||
       command->input().context().input_field_type() ==
           commands::Context::NORMAL) &&
      (!original_key.has_mode() || original_key.mode() != commands::DIRECT)) {
    const uint32_t code =
        context_->key_event_transformer().MapSimpleLogicalLayoutKeyCode(
            original_key);
    // No mode prediction for unchanged or unsupported keys. Only Japanese
    // Roman input is mapped; ASCII modes keep the original event and text.
    if (code != original_key.key_code()) {
      const auto mode =
          context_->composer().GetInputModeForAsciiKeyEvent(original_key);
      if (mode == transliteration::HIRAGANA ||
          mode == transliteration::FULL_KATAKANA ||
          mode == transliteration::HALF_KATAKANA) {
        mapped_key = original_key;
        mapped_key.set_key_code(code);
        insertion_key = &mapped_key;
        mode_switch_character = static_cast<char>(original_key.key_code());
      }
    }
  }
  const commands::KeyEvent& key = *insertion_key;

  // Most keys need no advance classification. Manual Zenz and feedback
  // comparison must decide before the previous conversion is torn down.
  // Preview only those keys, with the same table and predicate as insertion.
  const config::Config& config = context_->GetConfig();
  const bool comparing_zenz =
      pending_zenz_feedback_.pending &&
      pending_zenz_feedback_.action ==
          PendingZenzFeedback::Action::kCompareFinalCommit &&
      !pending_zenz_feedback_.has_final_committed_value;
  const bool compare_composition =
      comparing_zenz && context_->state() == ImeContext::COMPOSITION &&
      pending_zenz_feedback_.require_final_committed_key_match &&
      context_->composer().GetQueryForConversion() == pending_zenz_feedback_.key;
  const bool conversion = context_->state() == ImeContext::CONVERSION;
  bool preview_direct_commit = false;
  if (config.use_direct_commit() &&
      (compare_composition ||
       (conversion && (comparing_zenz || manual_zenz_commit_on_next_input_)))) {
    composer::Composer preview = context_->composer();
    if (conversion && !live_conversion_active_) {
      // Ordinary conversion commits the candidate before inserting this key.
      preview.Reset();
    }
    preview_direct_commit =
        preview.InsertCharacterKeyEvent(key, mode_switch_character) &&
        ShouldDirectCommitPunctuation(config, preview, key);
  }
  const bool defer_pending_zenz_comparison_for_direct_commit =
      compare_composition && preview_direct_commit;
  const bool defer_pending_zenz_comparison_for_conversion_direct_commit =
      conversion && comparing_zenz && preview_direct_commit;

  // A pending direct-commit learning entry is finalized only when the next real
  // text input starts. If the next key is Backspace/Escape, it is discarded.
  HandlePendingDirectCommitLearningForKeyEvent(key);

  // Exact kAccepted Zenz feedback and reversible generalized Mozc history are
  // already applied at commit time. The next real text input only closes that
  // rollback window. kCompareFinalCommit remains genuinely deferred until the
  // user's final committed value is known.
  if (!defer_pending_zenz_comparison_for_direct_commit) {
    HandlePendingZenzFeedbackForKeyEvent(key);
  }

  if (key.input_style() == commands::KeyEvent::DIRECT_INPUT &&
      context_->state() == ImeContext::PRECOMPOSITION) {
    // If the key event represents a half width ascii character (ie.
    // key_code is equal to key_string), that key event is not
    // consumed and done echo back.
    // We must not call |EchoBackAndClearUndoContext| for a half-width space
    // here because it should be done in Session::TestSendKey or
    // Session::InsertSpaceHalfWidth. Note that the |key| comes from
    // Session::InsertSpaceHalfWidth and Session::InsertSpaceFullWidth is
    // different from the original key event.
    // For example, when the client sends a key command like
    //   {key.special_key(): HENKAN, key.modifier_keys(): [SHIFT]},
    // Session::InsertSpaceHalfWidth replaces it with
    //   {key.key_string(): " ", key.key_code(): ' '}
    // when you assign [Shift+HENKAN] to [InsertSpaceHalfWidth].
    // So |key.key_code() == ' '| does not always mean that the original key is
    // a space key w/o any modifier.
    // This is why we cannot call |EchoBackAndClearUndoContext| when
    // |key.key_code() == ' '|. This issue was found in b/5872031.
    if (key.key_string().size() == 1 && key.key_code() == key.key_string()[0] &&
        key.key_code() != ' ') {
      return EchoBackAndClearUndoContext(command);
    }

    ClearPendingRerankedPreeditCommitAfterConvertCancel();
    context_->mutable_composer()->InsertCharacterKeyEvent(
        key, mode_switch_character);
    CommitCompositionDirectly(command);
    ClearUndoContext();  // UndoContext must be invalidated.
    return true;
  }

  command->mutable_output()->set_consumed(true);

  // Unlike automatic Zenz, an explicitly requested correction is a conversion
  // decision. The next ordinary text input accepts the *visible* result and
  // starts a fresh composition. Do this before live editing cancels the Zenz
  // layer and restores the underlying Mozc composition.
  // Keep the existing single-action punctuation/direct-commit path unchanged.
  // Detect the transition independently of the policy. Otherwise disabling
  // the legacy Shift commit makes the manual-correction path accept it.
  const bool join_shift_ascii =
      LiveConversionEnabled(*context_) &&
      !config.commit_live_conversion_on_shift_ascii_input();
  const bool starts_shift_ascii =
      (live_conversion_active_ || live_conversion_pending_) &&
      StartsShiftAsciiInput(config, context_->composer(), original_key) &&
      (!join_shift_ascii ||
       (original_key.key_string().empty() && original_key.has_key_code() &&
        original_key.key_code() < 128 &&
        context_->composer().GetInputModeForAsciiKeyEvent(original_key) ==
            transliteration::HALF_ASCII));
  if (manual_zenz_commit_on_next_input_ &&
      context_->state() == ImeContext::CONVERSION &&
      !preview_direct_commit && !starts_shift_ascii &&
      !(join_shift_ascii && context_->composer().IsShiftAsciiInput())) {
    bool committed = false;
    if (HasVisibleZenzLiveCorrection()) {
      committed = CommitZenzLiveCorrectionResult(
          command, ZenzCommitOrigin::kBeforeInput);
    } else if (HasDeferredZenzLivePresentation()) {
      // An unseen speculative Mozc result must not be silently committed.
      committed = CommitDeferredZenzLivePresentationForSubmit(command);
    } else {
      // The manual request may still be pending or may have failed. Commit
      // the Mozc conversion actually visible to the user.
      ClearLiveConversionState();
      committed = CommitNotTriggeringZeroQuerySuggest(command);
    }
    if (!committed) {
      return false;
    }
    RefreshClientContextAfterCommitForNextInput(*command);
    if (key.input_style() == commands::KeyEvent::DIRECT_INPUT) {
      context_->mutable_composer()->InsertCharacterKeyEvent(
          key, mode_switch_character);
      ClearUndoContext();
      CommitCompositionDirectly(command);
      return true;
    }
  }

  const bool was_live_conversion = live_conversion_active_;
  const bool was_pending_live_conversion = live_conversion_pending_;
  const bool was_deferred_zenz_live_presentation =
      HasDeferredZenzLivePresentation();

  // Preserve the visible zenz correction before editing cancels the temporary
  // live conversion state.
  //
  // Continuing to type after a visible zenz correction is not necessarily an
  // explicit acceptance.  Therefore do not record positive feedback here.
  // Positive feedback is recorded only on explicit commit paths such as Enter
  // and direct-commit punctuation.
  const bool had_visible_zenz_correction =
      HasVisibleZenzLiveCorrection();

  const std::string zenz_key_before_edit = zenz_live_key_;
  const std::string visible_override =
      was_deferred_zenz_live_presentation
          ? deferred_zenz_live_presentation_->visible_value
          : zenz_live_value_;
  const std::string zenz_context_class_before_edit =
      zenz_live_context_class_.empty() ? "empty" : zenz_live_context_class_;

  if (starts_shift_ascii && !join_shift_ascii) {
    ClearPendingRerankedPreeditCommitAfterConvertCancel();
    if (had_visible_zenz_correction) {
      CommitZenzLiveCorrectionResult(command, ZenzCommitOrigin::kBeforeInput);
    } else if (was_deferred_zenz_live_presentation) {
      if (!CommitDeferredZenzLivePresentationForSubmit(command)) {
        return false;
      }
    } else if (live_conversion_active_) {
      const std::string live_key =
          live_conversion_key_.empty()
              ? context_->composer().GetQueryForConversion()
              : live_conversion_key_;
      const std::string live_value =
          live_conversion_value_.empty()
              ? context_->composer().GetStringForSubmission()
              : live_conversion_value_;

      ClearLiveConversionState();
      CommitStringDirectly(live_key, live_value, command);
    } else if (live_conversion_pending_) {
      auto [key, value] = GetPendingLiveConversionDisplayCommitStrings();
      ClearLiveConversionState();
      if (key.empty() || value.empty()) {
        OutputComposition(command);
        return true;
      }
      CommitStringDirectly(key, value, command);
    }

    RefreshClientContextAfterCommitForNextInput(*command);
    context_->mutable_composer()->InsertCharacterKeyEvent(
        key, mode_switch_character);
    ClearUndoContext();
    SetSessionState(ImeContext::COMPOSITION, context_.get());
    OutputComposition(command);
    return true;
  }

  // Decide whether this key would extend the trailing unresolved Roman input
  // beyond the refresh budget before live-conversion editing tears down the
  // currently visible passive-suggestion context. Composer is copyable, so the
  // table-aware dry run does not mutate the real composition.
  PassiveSuggestionSnapshot held_pending_roman_suggestion;
  bool should_hold_pending_roman_suggestion = false;
  // Special Romanji tables are software/mobile keyboard state machines
  // (12-key, flick, mobile QWERTY, GODAN, NOTOUCH, etc.).  Their key_code
  // streams are table commands rather than physical desktop Roman input and
  // must retain the existing per-key suggestion/transliteration behavior.
  const bool uses_standard_romanji_table =
      context_->GetRequest().special_romanji_table() ==
      commands::Request::DEFAULT_TABLE;

  if ((context_->state() == ImeContext::COMPOSITION ||
       live_conversion_active_ || live_conversion_pending_) &&
      uses_standard_romanji_table &&
      IsPendingRomanSuggestionHoldKey(key)) {
    composer::Composer composer_after_insert_for_suggestion =
        context_->composer();
    composer_after_insert_for_suggestion.InsertCharacterKeyEvent(
        key, mode_switch_character);

    // Shift-triggered temporary alphanumeric input also stores its raw ASCII
    // sequence in CharChunk::pending_.  That state is not unresolved Roman
    // input and must keep refreshing suggestion for every character.
    const transliteration::TransliterationType input_mode_after_insert =
        composer_after_insert_for_suggestion.GetInputMode();
    const bool is_ascii_input_mode =
        input_mode_after_insert == transliteration::HALF_ASCII ||
        input_mode_after_insert == transliteration::FULL_ASCII;

    if (!is_ascii_input_mode) {
      should_hold_pending_roman_suggestion =
          ShouldHoldSuggestionForPendingRoman(
              composer_after_insert_for_suggestion);

      // An ambiguous Roman prefix can already represent a usable reading.
      // Refresh when DisplayAmbiguousResult changes the prediction query,
      // even if the Roman input is still pending (e.g. am -> ams).
      // Keep HOLD for raw incomplete Roman input such as a -> am, or
      // for long alphabet-only prefixes such as lt -> lts.
      if (should_hold_pending_roman_suggestion &&
          composer_after_insert_for_suggestion
              .HasTrailingDisplayedAmbiguousRomanResult() &&
          context_->composer().GetQueryForPrediction() !=
              composer_after_insert_for_suggestion.GetQueryForPrediction()) {
        should_hold_pending_roman_suggestion = false;
      }
    }

    // When a registered CANDIDATE_ONLY token becomes exact, the previous
    // Japanese suggestion is no longer the right list. Refresh *once* for the
    // whole raw token. Ordinary pending-Roman HOLD remains unchanged, and the
    // converter retains ownership of candidate IDs and selection state.
    if (should_hold_pending_roman_suggestion &&
        context_->GetConfig().enable_english_input_exceptions() &&
        context_->GetConfig().preedit_method() == config::Config::ROMAN &&
        composer_after_insert_for_suggestion.GetInputMode() ==
            transliteration::HIRAGANA &&
        composer_after_insert_for_suggestion.GetInputFieldType() !=
            commands::Context::PASSWORD &&
        !composer_after_insert_for_suggestion
             .suppress_language_aware_raw_input() &&
        composer_after_insert_for_suggestion.GetCursor() ==
            composer_after_insert_for_suggestion.GetLength()) {
      const auto* rule = composer::EnglishInputExceptions::Find(
          context_->GetConfig(),
          composer_after_insert_for_suggestion.GetRawString());
      if (rule != nullptr &&
          rule->behavior() ==
              composer::EnglishInputExceptions::Entry::CANDIDATE_ONLY) {
        should_hold_pending_roman_suggestion = false;
      }
    }

    if (should_hold_pending_roman_suggestion) {
      // Keep Japanese suggestions stable unless the list actually contains a
      // stale raw-ASCII rescue. In that case generate a fresh semantic list
      // so the candidate value, ID, and eventual commit remain consistent.
      commands::Output converter_output;
      const commands::CandidateWindow* visible = nullptr;
      if (live_conversion_active_ &&
          IsPassiveLiveSuggestionCandidateWindow(
              live_conversion_suggestion_candidate_window_)) {
        visible = &live_conversion_suggestion_candidate_window_;
      } else if (live_conversion_pending_ &&
                 IsPassiveLiveSuggestionCandidateWindow(
                     pending_live_conversion_suggestion_candidate_window_)) {
        visible = &pending_live_conversion_suggestion_candidate_window_;
      } else {
        context_->converter().FillOutput(context_->composer(),
                                         &converter_output);
        if (converter_output.has_candidate_window()) {
          visible = &converter_output.candidate_window();
        }
      }
      if (visible != nullptr &&
          HasStaleRawInputRescue(context_->composer(),
                                 composer_after_insert_for_suggestion,
                                 *visible)) {
        should_hold_pending_roman_suggestion = false;
      }
    }
    if (should_hold_pending_roman_suggestion) {
      CaptureVisiblePassiveSuggestionSnapshot(
          &held_pending_roman_suggestion);
    }
  }

  // If the current conversion was started by live conversion, ordinary
  // character input should continue editing the composition. Preserve the
  // exact presentation the user saw before canceling the temporary converter
  // state. This is especially important after an adopted Zenz result: pending
  // romaji such as a trailing consonant must extend the Zenz surface, not the
  // hidden Mozc baseline.
  std::optional<PendingLiveConversionPresentation> continued_presentation =
      CapturePendingLiveConversionPresentationForContinuedInput();
  CancelLiveConversionForEditing();
  if (continued_presentation.has_value()) {
    continued_presentation->backspace_delay_msec.reset();
    pending_live_conversion_presentation_ =
        std::move(*continued_presentation);
  }

  // Handle shortcut keys selecting a candidate from a list.
  const bool allow_shortcut_commit =
      !was_live_conversion && !was_pending_live_conversion &&
      !was_deferred_zenz_live_presentation && !had_visible_zenz_correction;
  if (MaybeSelectCandidate(command, allow_shortcut_commit)) {
    return true;
  }

  const std::string composition = context_->composer().GetQueryForConversion();
  bool should_commit = (context_->state() == ImeContext::CONVERSION);

  if (context_->GetRequest().space_on_alphanumeric() ==
          commands::Request::SPACE_OR_CONVERT_COMMITTING_COMPOSITION &&
      context_->state() == ImeContext::COMPOSITION &&
      // TODO(komatsu): Support FullWidthSpace
      composition.ends_with(' ')) {
    should_commit = true;
  }

  bool committed_conversion_before_insert = false;

  if (should_commit) {
    CommitNotTriggeringZeroQuerySuggest(command);
    committed_conversion_before_insert = context_->state() == ImeContext::PRECOMPOSITION;
    if (!committed_conversion_before_insert &&
        context_->state() == ImeContext::CONVERSION) return true;
  }
  if (committed_conversion_before_insert) {

    // HandlePendingZenzFeedbackForKeyEvent() intentionally does not confirm
    // feedback while the session is still in CONVERSION, because conversion
    // keys may still be part of selecting the result. An ordinary text input
    // normally closes the rollback window after committing the conversion.
    //
    // Direct-commit punctuation is different: the conversion commit and the
    // punctuation commit are one user action, so keep kCompareFinalCommit
    // pending through that action. Output() above has already captured the
    // suffix-free final Mozc value. A following rollback key can therefore
    // neutralize the observation before it is persisted as rejected feedback.
    if (!defer_pending_zenz_comparison_for_conversion_direct_commit) {
      ConfirmPendingZenzFeedback();
    }

    // Apply the same left-context freshness rule to every conversion commit
    // that begins a new composition on this keypress.
    RefreshClientContextAfterCommitForNextInput(*command);

    if (key.input_style() == commands::KeyEvent::DIRECT_INPUT) {
      // Do ClearUndoContext() because it is a direct input.
      ClearPendingRerankedPreeditCommitAfterConvertCancel();
      ClearUndoContext();
      context_->mutable_composer()->InsertCharacterKeyEvent(
          key, mode_switch_character);
      CommitCompositionDirectly(command);
      return true;
    }
  }

  // An implicit commit above can have installed a new dictionary and
  // released the previous Config. Reacquire it for the new composition.
  const auto& insertion_config = context_->GetConfig();
  const composer::Composer composer_before_insert = context_->composer();
  std::optional<size_t> rewrite_from;
  const bool inserted = context_->mutable_composer()->InsertCharacterKeyEvent(
      key, mode_switch_character,
      insertion_config.use_direct_commit() ? &rewrite_from : nullptr);
  ClearUndoContext();

  if (!was_live_conversion && !live_conversion_pending_ &&
      context_->composer().GetLength() == 1) {
    // A new composition must not reuse the stable prefix from a previous
    // live conversion.
    live_conversion_key_.clear();
    live_conversion_preedit_.clear();
    live_conversion_value_.clear();
    previous_live_prefix_ = {};
    live_conversion_preedit_output_.Clear();
    ClearZenzLiveCorrectionState();
  }

  if (inserted &&
      (context_->state() == ImeContext::COMPOSITION ||
       context_->state() == ImeContext::PRECOMPOSITION) &&
      ShouldDirectCommitPunctuation(insertion_config, context_->composer(),
                                    key)) {
    absl::string_view visible;
    if (had_visible_zenz_correction || was_deferred_zenz_live_presentation) {
      visible = visible_override;
    } else if (was_live_conversion) {
      visible = live_conversion_value_;
    }
    auto commit =
        BuildPunctuationCommit(composer_before_insert, visible,
                               was_pending_live_conversion, rewrite_from);
    if (commit.key.empty() || commit.value.empty()) {
      ClearLiveConversionState();
      OutputComposition(command);
      return true;
    }

    // Capture only the fully accepted body. A suffix or a partially
    // preserved clause is never part of this observation.
    if (defer_pending_zenz_comparison_for_direct_commit &&
        commit.accepted_body) {
      pending_zenz_feedback_.has_final_committed_value = true;
      pending_zenz_feedback_.final_committed_key =
          composer_before_insert.GetQueryForConversion();
      pending_zenz_feedback_.final_committed_value =
          composer_before_insert.GetStringForSubmission();
    } else if (defer_pending_zenz_comparison_for_direct_commit) {
      ConfirmPendingZenzFeedback();
    }

    const bool learned_after_cancel =
        commit.accepted_body &&
        CommitPendingRerankedPreeditAfterConvertCancelForDirectCommit(
            composer_before_insert, command->input().context(),
            "convert_cancel_direct_commit_punctuation");
    const bool accept_zenz = !learned_after_cancel &&
                             had_visible_zenz_correction &&
                             commit.accepted_body;
    if (accept_zenz) {
      SetPendingZenzFeedbackAccepted(zenz_key_before_edit,
                                     zenz_context_class_before_edit,
                                     visible_override);
    } else if (!learned_after_cancel && committed_conversion_before_insert) {
      SetPendingDirectCommitLearningFromCommittedResult(
          *command, "normal_conversion_direct_commit_punctuation");
    }

    ClearPendingRerankedPreeditCommitAfterConvertCancel();
    ClearLiveConversionState();
    CommitStringDirectly(commit.key, commit.value, command);
    if (accept_zenz) {
      if (MayUseNagamochi(command->input()) && command->output().has_result() &&
          command->output().result().key() == commit.key &&
          command->output().result().value() == commit.value) {
        command->mutable_output()->mutable_result()->set_selected_alternative(false);
      }
      ApplyPendingZenzAcceptedMozcHistoryLearning();
    }
    return true;
  }

  if (defer_pending_zenz_comparison_for_direct_commit ||
      defer_pending_zenz_comparison_for_conversion_direct_commit) {
    ConfirmPendingZenzFeedback();
  }

  ClearPendingRerankedPreeditCommitAfterConvertCancel();

  if (context_->mutable_composer()->ShouldCommit()) {
    CommitCompositionDirectly(command);
    return true;
  }
  size_t length_to_commit = 0;
  if (context_->composer().ShouldCommitHead(&length_to_commit)) {
    return CommitHead(length_to_commit, command);
  }

  SetSessionState(ImeContext::COMPOSITION, context_.get());
  if (CanStartAutoConversion(key)) {
    CancelPendingLiveConversion();
    return Convert(command);
  }

  composition_holds_passive_suggestion_ = false;
#if defined(__linux__) && !defined(__ANDROID__)
  // The worker can have released the model during an idle period. Overlap
  // loading with typing, including an unresolved first Roman consonant.
  // Do not wake it for legacy, continuation-only or simulated input. This
  // sends only a model identifier. MitsumeQuery still gates all scoring.
  const auto& input = command->input();
  if (inserted && input.type() == commands::Input::SEND_KEY &&
      !original_key.has_special_key() &&
      (original_key.key_code() >= 0x21 || !original_key.key_string().empty()) &&
      input.context().mitsume_context_policy() ==
          commands::Context::MITSUME_ALLOWED &&
      context_->composer().GetCursor() == context_->composer().GetLength() &&
      CanUseMitsume(input)) {
    mitsume_worker_->PrepareForInput(SelectedMitsumeModel(context_->GetConfig()));
  }
#endif
  PrepareMitsume(command->input());

  if (MaybeScheduleLiveConversion(
          command,
          should_hold_pending_roman_suggestion
              ? &held_pending_roman_suggestion
              : nullptr)) {
    return true;
  }

  if (should_hold_pending_roman_suggestion) {
    // Keep the converter's existing suggestion state. Output() refreshes the
    // preedit from the current Composer while avoiding StartPrediction().
    composition_holds_passive_suggestion_ =
        context_->converter().CheckState(EngineConverterInterface::SUGGESTION);
    Output(command);
    return true;
  }

  if (Suggest(command->input())) {
    Output(command);
    return true;
  }

  OutputComposition(command);
  return true;
}

bool Session::IsFullWidthInsertSpace(const commands::Input& input) const {
  // If IME is off, any space has to be half-width.
  if (context_->state() == ImeContext::DIRECT) {
    return false;
  }

  // In this method, we should not update the actual input mode stored in
  // the composer even when |input| has a new input mode. Note that this
  // method can be called from TestSendKey, where internal input mode is
  // is not expected to be changed. This is one of the reasons why this
  // method is a const method.
  // On the other hand, this method should behave as if the new input mode
  // in |input| was applied. For example, this method should behave as if
  // the current input mode was HALF_KATAKANA in the following situation.
  //   composer's input mode: HIRAGANA
  //   input.key().mode()   : HALF_KATAKANA
  // To achieve this, we create a temporary composer object to which the
  // new input mode will be stored when |input| has a new input mode.
  auto get_input_mode = [this, &input]() {
    const bool has_mode = (input.has_key() && input.key().has_mode());
    if (!has_mode) {
      return context_->composer().GetInputMode();
    }

    // Copy the current composer state just in case.
    composer::Composer temporary_composer = context_->composer();
    ApplyCompositionMode(input.key().mode(), &temporary_composer);
    // Refer to this temporary composer in this method.
    return temporary_composer.GetInputMode();
  };

  // Check the current config and the current input status.
  bool is_full_width = false;
  switch (context_->GetConfig().space_character_form()) {
    case config::Config::FUNDAMENTAL_INPUT_MODE: {
      const transliteration::TransliterationType input_mode = get_input_mode();
      if (transliteration::T13n::IsInHalfAsciiTypes(input_mode) ||
          transliteration::T13n::IsInHalfKatakanaTypes(input_mode)) {
        is_full_width = false;
      } else {
        is_full_width = true;
      }
      break;
    }
    case config::Config::FUNDAMENTAL_FULL_WIDTH:
      is_full_width = true;
      break;
    case config::Config::FUNDAMENTAL_HALF_WIDTH:
      is_full_width = false;
      break;
    default:
      LOG(WARNING) << "Unknown input mode";
      is_full_width = false;
      break;
  }

  return is_full_width;
}

bool Session::InsertSpace(commands::Command* command) {
  if (IsFullWidthInsertSpace(command->input())) {
    return InsertSpaceFullWidth(command);
  } else {
    return InsertSpaceHalfWidth(command);
  }
}

bool Session::InsertSpaceToggled(commands::Command* command) {
  if (IsFullWidthInsertSpace(command->input())) {
    return InsertSpaceHalfWidth(command);
  } else {
    return InsertSpaceFullWidth(command);
  }
}

bool Session::InsertSpaceHalfWidth(commands::Command* command,
                                   bool allow_pass_through) {
  if (!(context_->state() &
        (ImeContext::PRECOMPOSITION | ImeContext::COMPOSITION |
         ImeContext::CONVERSION))) {
    return DoNothing(command);
  }

  if (context_->state() == ImeContext::PRECOMPOSITION) {
    // TODO(komatsu): This is a hack to work around the problem with
    // the inconsistency between TestSendKey and SendKey.
    if (allow_pass_through && IsPureSpaceKey(command->input().key())) {
      return EchoBackAndClearUndoContext(command);
    }
    // UndoContext will be cleared in |InsertCharacter| in this case.
  }

  const bool has_mode = command->input().key().has_mode();
  const commands::CompositionMode mode = command->input().key().mode();
  command->mutable_input()->clear_key();
  commands::KeyEvent* key_event = command->mutable_input()->mutable_key();
  key_event->set_key_code(' ');
  key_event->set_key_string(" ");
  key_event->set_input_style(commands::KeyEvent::DIRECT_INPUT);
  if (has_mode) {
    key_event->set_mode(mode);
  }
  return InsertCharacter(command);
}

bool Session::InsertSpaceFullWidth(commands::Command* command) {
  if (!(context_->state() &
        (ImeContext::PRECOMPOSITION | ImeContext::COMPOSITION |
         ImeContext::CONVERSION))) {
    return DoNothing(command);
  }

  if (context_->state() == ImeContext::PRECOMPOSITION) {
    // UndoContext will be cleared in |InsertCharacter| in this case.

    // TODO(komatsu): make sure if
    // |context_->mutable_converter()->Reset()| is necessary here.
    context_->mutable_converter()->Reset();
  }

  const bool has_mode = command->input().key().has_mode();
  const commands::CompositionMode mode = command->input().key().mode();
  command->mutable_input()->clear_key();
  commands::KeyEvent* key_event = command->mutable_input()->mutable_key();
  key_event->set_key_code(' ');
  key_event->set_key_string("　");  // full-width space
  key_event->set_input_style(commands::KeyEvent::DIRECT_INPUT);
  if (has_mode) {
    key_event->set_mode(mode);
  }
  return InsertCharacter(command);
}

bool Session::TryCancelConvertReverse(commands::Command* command) {
  // If source_text is set, it usually means this session started by a
  // reverse conversion.
  if (context_->composer().source_text().empty()) {
    return false;
  }
  CommitSourceTextDirectly(command);
  return true;
}

bool Session::EditCancelOnPasswordField(commands::Command* command) {
  if (context_->composer().GetInputFieldType() != commands::Context::PASSWORD) {
    return false;
  }

  // In password mode, we should commit preedit and close keyboard
  // on Android.
  // TODO(matsuzakit): Remove this trick. b/5955618
  if (context_->composer().source_text().empty()) {
    CommitCompositionDirectly(command);
  } else {
    // Commits original text of reverse conversion.
    CommitSourceTextDirectly(command);
  }
  // Passes the key event through to MozcService.java
  // to continue the processes which are invoked by cancel operation.
  command->mutable_output()->set_consumed(false);

  return true;
}

bool Session::EditCancel(commands::Command* command) {
  DiscardPendingDirectCommitLearning(
      "edit_cancel_after_direct_commit_learning");
  DiscardPendingZenzFeedback("edit_cancel_after_pending_feedback");

  ClearPendingRerankedPreeditCommitAfterConvertCancel();

  if (EditCancelOnPasswordField(command)) {
    return true;
  }

  command->mutable_output()->set_consumed(true);

  TryCancelConvertReverse(command);

  SetStateToPredompositionAndCancel(context_.get());
  ClearLiveConversionState();
  Output(command);
  return true;
}

bool Session::EditCancelAndIMEOff(commands::Command* command) {
  DiscardPendingDirectCommitLearning(
      "edit_cancel_and_ime_off_after_direct_commit_learning");
  DiscardPendingZenzFeedback("edit_cancel_and_ime_off_after_pending_feedback");

  ClearPendingRerankedPreeditCommitAfterConvertCancel();

  if (EditCancelOnPasswordField(command)) {
    return true;
  }

  if (!(context_->state() &
        (ImeContext::PRECOMPOSITION | ImeContext::COMPOSITION |
         ImeContext::CONVERSION))) {
    return DoNothing(command);
  }

  command->mutable_output()->set_consumed(true);

  TryCancelConvertReverse(command);

  ClearUndoContext();

  // Reset the context.
  context_->mutable_converter()->Reset();

  SetSessionState(ImeContext::DIRECT, context_.get());
  ClearLiveConversionState();
  Output(command);
  return true;
}

bool Session::CommitInternal(commands::Command* command,
                             bool trigger_zero_query_suggest) {
  if (!CheckPrediction(command->input())) return DoNothing(command);
  if (!(context_->state() &
        (ImeContext::COMPOSITION | ImeContext::CONVERSION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);

  PushUndoContext();

  if (context_->state() == ImeContext::COMPOSITION) {
    const bool mark_preedit_as_reranked =
        ShouldMarkPreeditCommitAsRerankedAfterConvertCancel();
    std::vector<std::string> segment_keys;
    if (mark_preedit_as_reranked) {
      segment_keys = pending_reranked_preedit_commit_segment_keys_;
    }
    ClearPendingRerankedPreeditCommitAfterConvertCancel();
    context_->mutable_converter()->CommitPreedit(
        context_->composer(), command->input().context(),
        mark_preedit_as_reranked, segment_keys);
  } else {  // ImeContext::CONVERSION
    ClearPendingRerankedPreeditCommitAfterConvertCancel();
    context_->mutable_converter()->Commit(context_->composer(),
                                          command->input().context());
  }

  SetSessionState(ImeContext::PRECOMPOSITION, context_.get());

  if (trigger_zero_query_suggest) {
    Suggest(command->input());
  }

  Output(command);
  // Copy the previous output for Undo.
  *context_->mutable_output() = command->output();

  ClearLiveConversionState();
  return true;
}

bool Session::Commit(commands::Command* command) {
  ZenzDebugOutput(absl::StrCat(
      "[zenz-feedback] Commit entered live_conversion_active=",
      ZenzBool(live_conversion_active_),
      " ", ZenzRedactedTextStats("zenz_key", zenz_live_key_),
      " ", ZenzRedactedTextStats("zenz_value", zenz_live_value_),
      " state=", static_cast<int>(context_->state())));

  if ((live_conversion_pending_ || live_conversion_active_) &&
      SuppressSuggestion(command->input())) {
    SuppressLiveSuggestions();
  }
  if (CommitDeferredZenzLivePresentationForSubmit(command)) {
    return true;
  }

  if (CommitZenzLiveCorrectionResult(command, ZenzCommitOrigin::kSubmit)) {
    return true;
  }

  if (CommitPendingLiveConversionDisplayForSubmit(command)) {
    return true;
  }

  return CommitInternal(command,
                        context_->GetRequest().zero_query_suggestion());
}

bool Session::CommitNotTriggeringZeroQuerySuggest(commands::Command* command) {
  return CommitInternal(command, false);
}

bool Session::CommitHead(size_t count, commands::Command* command) {
  if (!(context_->state() &
        (ImeContext::COMPOSITION | ImeContext::PRECOMPOSITION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);

  // TODO(yamaguchi): Support undo feature.
  ClearUndoContext();

  size_t committed_size;
  context_->mutable_converter()->CommitHead(count, context_->composer(),
                                            &committed_size);
  context_->mutable_composer()->DeleteRange(0, committed_size);
  Output(command);
  return true;
}

void Session::PushLiveSuggestionUndoContext(const commands::Input& input,
                                            bool by_id) {
  const bool corrected = HasVisibleZenzLiveCorrection();
  if (corrected) {
    SetPendingZenzFeedbackRejected(
        by_id ? "suggestion_click_after_zenz"
              : "commit_visible_suggestion_after_zenz",
        ZenzOverride::kPrediction);
  }
  if (HasDeferredZenzLivePresentation()) PrepareDeferredLiveUndo(input);

  // Pending displays have an editable prefix and a separate candidate owner.
  // Keep the existing Shift+Enter behavior on materialized conversions, and
  // never restore a converter hidden behind an applied correction.
  if (live_conversion_active_ && (!by_id || corrected)) {
    PushUndoSnapshot(std::move(live_conversion_suggestion_context_));
  } else {
    PushUndoContext();
  }
  ClearLiveConversionState();
}

bool Session::CommitFirstSuggestion(commands::Command* command) {
  const bool active_live_suggestion =
      context_->state() == ImeContext::CONVERSION && live_conversion_active_ &&
      live_conversion_from_composition_ &&
      LiveConversionEnabled(*context_);
  if (!(context_->state() == ImeContext::COMPOSITION ||
        context_->state() == ImeContext::PRECOMPOSITION ||
        active_live_suggestion)) {
    return DoNothing(command);
  }

  // The live converter and the passive suggestion have different owners.
  // Never mutate either owner until the displayed suggestion has committed.
  const bool has_live_snapshot =
      live_conversion_pending_ || active_live_suggestion;
  const ImeContext* suggestion_context =
      has_live_snapshot ? VerifiedLiveSuggestion(&command->input())
                        : context_.get();

  // Commit on a detached converter. EngineConverter::CommitSuggestionByIndex()
  // can fail after changing its internal result/state; on failure we must keep
  // the original reading, candidate list, live state, Zenz feedback and Undo.
  if (suggestion_context == nullptr ||
      (!has_live_snapshot && !CurrentSuggestion(*suggestion_context,
                                                &command->input())) ||
      !suggestion_context->converter().CheckState(
          EngineConverterInterface::SUGGESTION)) {
    return DoNothing(command);
  }
  auto committed_context = std::make_unique<ImeContext>(*suggestion_context);
  constexpr int kFirstIndex = 0;
  size_t committed_key_size = 0;
  if (!committed_context->mutable_converter()->CommitSuggestionByIndex(
          kFirstIndex, committed_context->composer(),
          command->input().context(), &committed_key_size)) {
    return DoNothing(command);
  }

  // Clone() drops reversible external-learning ownership. If an ordinary
  // suggestion is being committed, move any outstanding ownership from its
  // original context to the successful successor; do not lose the handles.
  if (!has_live_snapshot &&
      !context_->mutable_converter()
           ->TransferExternalConversionLearningOwnershipTo(
               committed_context->mutable_converter())) {
    committed_context->mutable_converter()->RevertCommit();
    return DoNothing(command);
  }

  // Only a successful commit is a user decision. Keep an unmodified snapshot
  // for Undo, and reject visible Zenz only after success is established.
  if (has_live_snapshot) {
    PushLiveSuggestionUndoContext(command->input(), /*by_id=*/false);
  } else {
    PushUndoContext();
  }
  command->mutable_output()->set_consumed(true);

  context_ = std::move(committed_context);
  SetSessionState(ImeContext::PRECOMPOSITION, context_.get());

  // Get suggestion if zero_query_suggestion is set.
  // zero_query_suggestion is usually set where the client is a mobile.
  if (context_->GetRequest().zero_query_suggestion()) {
    Suggest(command->input());
  }

  Output(command);
  // Copy the previous output for Undo.
  *context_->mutable_output() = command->output();
  return true;
}

bool Session::CommitSegment(commands::Command* command) {
  if (!CheckPrediction(command->input())) return DoNothing(command);
  if (!(context_->state() & (ImeContext::CONVERSION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);

  PushUndoContext();

  size_t size;
  context_->mutable_converter()->CommitFirstSegment(
      context_->composer(), command->input().context(), &size);
  if (size > 0) {
    // Delete the key characters of the first segment from the preedit.
    context_->mutable_composer()->DeleteRange(0, size);
    // The number of segments should be more than one.
    DCHECK_GT(context_->composer().GetLength(), 0);
  }

  return FinishCandidateCommit(command);
}

void Session::CommitHeadToFocusedSegmentsInternal(
    const commands::Context& context) {
  size_t size;
  context_->mutable_converter()->CommitHeadToFocusedSegments(
      context_->composer(), context, &size);
  if (size > 0) {
    // Delete the key characters of the first segment from the preedit.
    context_->mutable_composer()->DeleteRange(0, size);
    // The number of segments should be more than one.
    DCHECK_GT(context_->composer().GetLength(), 0);
  }
}

void Session::CommitCompositionDirectly(commands::Command* command) {
  const std::string composition = context_->composer().GetQueryForConversion();
  const auto& composer = context_->composer();
  const std::string conversion =
      composer.PreferredEnglishSurface(composer.GetStringForSubmission());
  CommitStringDirectly(composition, conversion, command);
}

void Session::CommitSourceTextDirectly(commands::Command* command) {
  if (context_->composer().source_retained_in_document()) return;
  // We cannot use a reference since composer will be cleared on
  // CommitStringDirectly.
  absl::string_view copied_source_text = context_->composer().source_text();
  CommitStringDirectly(copied_source_text, copied_source_text, command);
}

void Session::CommitRawTextDirectly(commands::Command* command) {
  const std::string raw_text = context_->composer().GetRawString();
  CommitStringDirectly(raw_text, raw_text, command);
}

void Session::CommitStringDirectly(absl::string_view key,
                                   absl::string_view preedit,
                                   commands::Command* command) {
  if (key.empty() || preedit.empty()) {
    return;
  }

  command->mutable_output()->set_consumed(true);
  context_->mutable_converter()->Reset();

  commands::Result* result = command->mutable_output()->mutable_result();
  DCHECK(result != nullptr);
  // Direct input may extend an earlier conversion on the same key event.
  // Its learning marker covers only the original span, not the joined result.
  result->clear_selected_alternative();
  result->set_type(commands::Result::STRING);
  result->mutable_key()->append(key);
  result->mutable_value()->append(preedit);
  SetSessionState(ImeContext::PRECOMPOSITION, context_.get());

  // Get suggestion if zero_query_suggestion is set.
  // zero_query_suggestion is usually set where the client is a mobile.
  if (context_->GetRequest().zero_query_suggestion()) {
    Suggest(command->input());
  }

  Output(command);
}

namespace {
bool SuppressSuggestion(const commands::Input& input) {
  if (!input.has_context()) {
    return false;
  }
  if (input.context().has_suppress_suggestion() &&
      input.context().suppress_suggestion()) {
    return true;
  }
  // If the target input field is in Chrome's Omnibox or Google
  // search box, the suggest window is hidden.
  for (size_t i = 0; i < input.context().experimental_features_size(); ++i) {
    const std::string& feature = input.context().experimental_features(i);
    if (feature == "chrome_omnibox" || feature == "google_search_box") {
      return true;
    }
  }
  return false;
}

bool IsAsciiUpperAlpha(const char c) {
  return 'A' <= c && c <= 'Z';
}

bool IsAsciiLowerAlpha(const char c) {
  return 'a' <= c && c <= 'z';
}

bool LooksLikeShiftedAsciiRomanizedSuggestionContext(
    const composer::Composer& composer) {
  const transliteration::TransliterationType input_mode =
      composer.GetInputMode();
  if (input_mode == transliteration::HALF_ASCII ||
      input_mode == transliteration::FULL_ASCII) {
    return false;
  }

  const std::string raw = composer.GetRawString();
  if (raw.size() < 3 || !IsAsciiUpperAlpha(raw[0]) ||
      !IsAsciiUpperAlpha(raw[1])) {
    return false;
  }

  bool has_lower_alpha = false;
  for (const char c : raw) {
    if (static_cast<unsigned char>(c) >= 0x80) {
      return false;
    }
    if (IsAsciiLowerAlpha(c)) {
      has_lower_alpha = true;
    }
  }
  if (!has_lower_alpha) {
    return false;
  }

  // Example:
  //   raw     = "AIde"
  //   preedit = "AI + Japanese text"
  //
  // This is the ambiguity caused by the shifted ASCII sequence being reverted
  // to Japanese input.  When dictionary suggest is disabled, do not surface the
  // raw ASCII rescue candidate automatically.
  return raw != composer.GetStringForPreedit();
}

bool ShouldSuppressShiftedAsciiAutoSuggestion(
    const config::Config& config,
    const composer::Composer& composer) {
  if (config.use_dictionary_suggest()) {
    return false;
  }
  return composer.is_in_shifted_ascii_revert_context() ||
         LooksLikeShiftedAsciiRomanizedSuggestionContext(composer);
}
}  // namespace

bool Session::CurrentSuggestion(const ImeContext& source,
                                const commands::Input* event) const {
  const auto& cfg = context_->GetConfig();
  const auto& active = context_->client_context();
  const auto& saved = source.client_context();
  // A clone must not roll back even unrelated changes on a native-only hit.
  if (&source.GetConfig() != &cfg ||
      &source.GetRequest() != &context_->GetRequest() ||
      saved.has_revision() != active.has_revision() ||
      saved.revision() != active.revision() ||
      saved.is_private_input() != active.is_private_input() ||
      saved.input_field_type() != active.input_field_type()) {
    return false;
  }
  if (!source.converter().HasLocalLexiconView()) return true;
  if (cfg.incognito_mode() || cfg.presentation_mode() ||
      context_->GetRequest().is_incognito_mode() ||
      !saved.local_lexicon_normal_input() ||
      !active.local_lexicon_normal_input() || active.is_private_input() ||
      active.input_field_type() != commands::Context::NORMAL ||
      context_->composer().GetInputFieldType() != commands::Context::NORMAL ||
      !source.converter().LocalLexiconCurrent(event ? &event->config() : nullptr)) {
    return false;
  }
  if (!event) return true;
  // Renderer commands may lack a key and revision. They can only operate on
  // an already displayed ID. Never pass this check as a new lookup grant.
  const auto& now = event->context();
  const auto& veto = event->config();
  if (veto.incognito_mode() || veto.presentation_mode() ||
      now.is_private_input() || now.input_field_type() != commands::Context::NORMAL ||
      (now.has_revision() && (!active.has_revision() ||
                              now.revision() != active.revision()))) {
    return false;
  }
  if (event->type() == commands::Input::SEND_COMMAND &&
      (event->command().type() == commands::SessionCommand::APPLY_LIVE_CONVERSION ||
       event->command().type() == commands::SessionCommand::APPLY_ZENZ_LIVE_CORRECTION)) {
    return SameLocalFocus(active, *event);
  }
  return event->type() == commands::Input::SEND_COMMAND ||
         IsLocalLexiconKey(active, *event);
}

bool Session::CheckPrediction(const commands::Input& input) {
  const auto& converter = context_->converter();
  if (!converter.HasLocalLexiconView() ||
      !converter.CheckState(EngineConverterInterface::PREDICTION) ||
      CurrentSuggestion(*context_, &input)) return true;
  // An event veto alone must never cancel another focus's valid prediction.
  // On a file-only swap no SetConfig follows: explicitly retire the old IDs.
  if (!converter.LocalLexiconCurrent() &&
      (IsLocalLexiconKey(context_->client_context(), input) ||
       (input.type() == commands::Input::SEND_COMMAND &&
        SameLocalFocus(context_->client_context(), input)))) {
    InvalidateLocalWork();
  }
  return false;
}

bool Session::AllowLocalSuggestion(const commands::Input& input) const {
  return context_->GetConfig().use_dictionary_suggest() &&
         (!input.config().has_use_dictionary_suggest() ||
          input.config().use_dictionary_suggest()) &&
         IsLocalLexiconKey(context_->client_context(), input);
}

bool Session::Suggest(const commands::Input& input) {
  composition_holds_passive_suggestion_ = false;

  if (SuppressSuggestion(input)) {
    return false;
  }

  if (ShouldSuppressShiftedAsciiAutoSuggestion(context_->GetConfig(),
                                               context_->composer())) {
    live_conversion_suggestion_candidate_window_.Clear();
    pending_live_conversion_suggestion_candidate_window_.Clear();
    live_conversion_suggestion_context_.reset();
    pending_live_conversion_suggestion_context_.reset();
    return false;
  }

  // |request_suggestion| is not supposed to always ensure suppressing
  // suggestion since this field is used for performance improvement
  // by skipping interim suggestions.  However, the implementation of
  // EngineConverter::Suggest does not perform suggest
  // whenever this flag is on.  So the caller should consider whether
  // this flag should be set or not.  Because the original logic was
  // implemented in Session::InserCharacter, we check the input.type()
  // is SEND_KEY assuming SEND_KEY results InsertCharacter (in most
  // cases).
  //
  // TODO(komatsu): Move the logic into EngineConverter.
  const bool local = AllowLocalSuggestion(input);
  if ((local || input.has_request_suggestion()) &&
      input.type() == commands::Input::SEND_KEY) {
    ConversionPreferences conversion_preferences =
        context_->converter().conversion_preferences();
    conversion_preferences.local_lexicon = local;
    if (input.has_request_suggestion())
      conversion_preferences.request_suggestion = input.request_suggestion();
    return context_->mutable_converter()->Suggest(
        context_->composer(), input.context(), conversion_preferences);
  }

  return context_->mutable_converter()->Suggest(context_->composer(),
                                                input.context());
}

bool Session::CaptureVisiblePassiveSuggestionSnapshot(
    PassiveSuggestionSnapshot* snapshot) const {
  DCHECK(snapshot);

  snapshot->candidate_window.Clear();
  snapshot->context.reset();

  auto capture_live_snapshot =
      [&](const commands::CandidateWindow& candidate_window,
          const ImeContext* suggestion_context) {
        if (!IsPassiveLiveSuggestionCandidateWindow(candidate_window) ||
            suggestion_context == nullptr || !CurrentSuggestion(*suggestion_context) ||
            suggestion_context->composer().GetQueryForConversion() !=
                context_->composer().GetQueryForConversion()) {
          return false;
        }

        commands::Output suggestion_output;
        suggestion_context->converter().FillOutput(
            suggestion_context->composer(), &suggestion_output);
        if (!suggestion_output.has_candidate_window() ||
            !HaveSamePassiveSuggestionCandidates(
                candidate_window, suggestion_output.candidate_window())) {
          return false;
        }

        snapshot->candidate_window = candidate_window;
        snapshot->context =
            std::make_unique<ImeContext>(*suggestion_context);
        return true;
      };

  if (live_conversion_active_ &&
      capture_live_snapshot(
          live_conversion_suggestion_candidate_window_,
          live_conversion_suggestion_context_.get())) {
    return true;
  }

  if (live_conversion_pending_ &&
      capture_live_snapshot(
          pending_live_conversion_suggestion_candidate_window_,
          pending_live_conversion_suggestion_context_.get())) {
    return true;
  }

  // While live conversion is active or pending, only a live suggestion
  // snapshot can be visible.  The real converter may still retain a suggestion
  // for an earlier reading, which must NEVER be resurrected as a HOLD result.
  if (live_conversion_active_ || live_conversion_pending_) {
    return false;
  }

  commands::Output current_output;
  context_->converter().FillOutput(context_->composer(), &current_output);
  if (!current_output.has_candidate_window() ||
      !IsPassiveLiveSuggestionCandidateWindow(
          current_output.candidate_window())) {
    return false;
  }

  snapshot->candidate_window = current_output.candidate_window();
  snapshot->context = std::make_unique<ImeContext>(*context_);
  return true;
}

bool Session::AttachPassiveSuggestionSnapshot(
    const commands::Input& input,
    PassiveSuggestionSnapshot* snapshot,
    commands::Output* output) {
  DCHECK(snapshot);
  DCHECK(output);

  output->clear_candidate_window();

  if (!IsPassiveLiveSuggestionCandidateWindow(snapshot->candidate_window) ||
      snapshot->context == nullptr ||
      !CurrentSuggestion(*snapshot->context, &input)) {
    return false;
  }

  if (SuppressSuggestion(input) ||
      ShouldSuppressShiftedAsciiAutoSuggestion(
          context_->GetConfig(), context_->composer())) {
    snapshot->candidate_window.Clear();
    snapshot->context.reset();
    return false;
  }

  // The converter candidate state remains the exact state that produced the
  // displayed IDs. Only Composer follows the user's newer unresolved Roman
  // input. This lets FillOutput and candidate submission use the current
  // composition without running prediction again.
  *snapshot->context->mutable_composer() = context_->composer();
  snapshot->context->set_state(ImeContext::COMPOSITION);

  commands::Output suggestion_output;
  snapshot->context->converter().FillOutput(
      snapshot->context->composer(), &suggestion_output);
  if (!suggestion_output.has_candidate_window() ||
      !HaveSamePassiveSuggestionCandidates(
          snapshot->candidate_window,
          suggestion_output.candidate_window())) {
    snapshot->candidate_window.Clear();
    snapshot->context.reset();
    return false;
  }

  *output->mutable_candidate_window() = snapshot->candidate_window;
  return true;
}

bool Session::FocusDisplayedPassiveSuggestion(commands::Command* command) {
  DCHECK(command);

  // A revoked list must not fall through to a fresh prediction for the
  // same key. Explicit conversion without a displayed list is unaffected.
  if ((live_conversion_pending_ || live_conversion_active_) &&
      SuppressSuggestion(command->input()) &&
      IsPassiveLiveSuggestionCandidateWindow(LiveSuggestionWindow())) {
    return DoNothing(command);
  }

  // Ordinary (non-live) HOLD keeps the real converter in SUGGESTION state.
  // Promote that exact list directly instead of calling Predict() with the
  // newer pending-Roman composer.
  if (composition_holds_passive_suggestion_ &&
      CurrentSuggestion(*context_, &command->input()) &&
      context_->state() == ImeContext::COMPOSITION &&
      context_->converter().CheckState(EngineConverterInterface::SUGGESTION)) {
    commands::Output current_output;
    context_->converter().FillOutput(context_->composer(), &current_output);
    if (current_output.has_candidate_window() &&
        IsPassiveLiveSuggestionCandidateWindow(
            current_output.candidate_window()) &&
        current_output.candidate_window().candidate_size() > 0 &&
        current_output.candidate_window().candidate(0).has_id()) {
      const int first_id =
          current_output.candidate_window().candidate(0).id();
      if (context_->mutable_converter()
              ->FocusSuggestionCandidateWithoutPrediction(first_id)) {
        composition_holds_passive_suggestion_ = false;
        command->mutable_output()->set_consumed(true);
        SetSessionState(ImeContext::CONVERSION, context_.get());
        Output(command);
        return true;
      }
    }

    // If the held state is no longer internally serviceable, fail open to the
    // ordinary prediction path instead of repeatedly treating it as held.
    composition_holds_passive_suggestion_ = false;
  }

  const auto* suggestion_context = VerifiedLiveSuggestion(&command->input());
  if (!suggestion_context || !LiveSuggestionWindow().candidate(0).has_id()) {
    return false;
  }

  const int first_id = LiveSuggestionWindow().candidate(0).id();
  auto focused_context = std::make_unique<ImeContext>(*suggestion_context);
  if (!focused_context->mutable_converter()
           ->FocusSuggestionCandidateWithoutPrediction(first_id)) {
    return false;
  }

  // AttachPassiveSuggestionSnapshot() has already advanced the snapshot
  // Composer to the user's current composition, including the unresolved Roman
  // suffix.  Therefore Cancel can still return to the current input rather than
  // rolling the Composer back to the older suggestion query.
  if (HasVisibleZenzLiveCorrection()) {
    SetPendingZenzFeedbackRejected(
        "predict_held_suggestion_after_zenz", ZenzOverride::kPrediction);
  }

  command->mutable_output()->set_consumed(true);
  composition_holds_passive_suggestion_ = false;
  ClearLiveConversionState();
  context_ = std::move(focused_context);
  SetSessionState(ImeContext::CONVERSION, context_.get());
  Output(command);
  return true;
}

bool Session::AttachLiveConversionSuggestionCandidateWindow(
    const commands::Input& input, commands::Output* output) {
  DCHECK(output);

  // Output() from live conversion may contain the real CONVERSION candidate
  // window.  Only the passive SUGGESTION window built below is allowed to
  // remain on live-conversion output; otherwise the renderer would show the
  // ordinary conversion candidate list without an explicit Space/Down action.
  live_conversion_suggestion_candidate_window_.Clear();
  live_conversion_suggestion_context_.reset();
  output->clear_candidate_window();

  if (SuppressSuggestion(input)) {
    return false;
  }

  if (ShouldSuppressShiftedAsciiAutoSuggestion(context_->GetConfig(),
                                               context_->composer())) {
    live_conversion_suggestion_candidate_window_.Clear();
    pending_live_conversion_suggestion_candidate_window_.Clear();
    live_conversion_suggestion_context_.reset();
    pending_live_conversion_suggestion_context_.reset();
    return false;
  }

  // Live conversion intentionally keeps the real converter in CONVERSION state
  // so that Space/Down can enter the normal conversion candidate list with a
  // single key press.  EngineConverter::Suggest(), however, is defined only for
  // COMPOSITION/SUGGESTION states and resets converter state while generating
  // candidates.  Build the passive suggestion window on a cloned context and
  // copy only candidate_window to the live-conversion output.  The real
  // converter state, live_conversion_active_, selected segment, and Zenz state
  // are left untouched.
  auto suggestion_context = std::make_unique<ImeContext>(*context_);
  if (suggestion_context->converter().IsActive()) {
    suggestion_context->mutable_converter()->Cancel();
  }
  suggestion_context->set_state(ImeContext::COMPOSITION);

  bool has_suggestion = false;
  const bool local = AllowLocalSuggestion(input);
  if ((local || input.has_request_suggestion()) &&
      input.type() == commands::Input::SEND_KEY) {
    ConversionPreferences conversion_preferences =
        suggestion_context->converter().conversion_preferences();
    conversion_preferences.local_lexicon = local;
    if (input.has_request_suggestion())
      conversion_preferences.request_suggestion = input.request_suggestion();
    has_suggestion =
        suggestion_context->mutable_converter()->SuggestWithPreferences(
            suggestion_context->composer(), input.context(),
            conversion_preferences);
  } else {
    has_suggestion = suggestion_context->mutable_converter()->Suggest(
        suggestion_context->composer(), input.context());
  }

  if (!has_suggestion) {
    return false;
  }

  commands::Output suggestion_output;
  suggestion_context->mutable_converter()->PopOutput(
      suggestion_context->composer(), &suggestion_output);

  if (!suggestion_output.has_candidate_window() ||
      suggestion_output.candidate_window().candidate_size() == 0) {
    return false;
  }

  live_conversion_suggestion_candidate_window_ =
      suggestion_output.candidate_window();
  live_conversion_suggestion_context_ = std::move(suggestion_context);
  *output->mutable_candidate_window() =
      live_conversion_suggestion_candidate_window_;
  return true;
}

bool Session::AttachCachedLiveConversionSuggestionCandidateWindow(
    commands::Output* output, const commands::Input* event) {
  DCHECK(output);

  output->clear_candidate_window();

  // Undo can restore a reservation made on a restricted Enter even when
  // the platform supplies no context on the undo command.
  if ((event && SuppressSuggestion(*event)) ||
      (live_conversion_pending_ &&
       SuppressSuggestion(pending_live_conversion_input_))) {
    SuppressLiveSuggestions();
    return false;
  }
  if (ShouldSuppressShiftedAsciiAutoSuggestion(context_->GetConfig(),
                                               context_->composer())) {
    ClearLiveSuggestions();
    return false;
  }

  if (!VerifiedLiveSuggestion(event)) {
    if (live_conversion_active_) {
      live_conversion_suggestion_candidate_window_.Clear();
      live_conversion_suggestion_context_.reset();
      live_conversion_holds_passive_suggestion_ = false;
    }
    if (live_conversion_pending_) {
      pending_live_conversion_suggestion_candidate_window_.Clear();
      pending_live_conversion_suggestion_context_.reset();
      pending_live_conversion_holds_passive_suggestion_ = false;
    }
    return false;
  }
  *output->mutable_candidate_window() = LiveSuggestionWindow();
  return true;
}

bool Session::PrepareLiveCompositionTransliteration() {
  if (context_->state() != ImeContext::CONVERSION ||
      !IsLiveCompositionConversion() ||
      !context_->converter().CheckState(EngineConverterInterface::CONVERSION)) {
    return false;
  }

  // The user's action is orthographic, not a judgment on Zenz's contextual
  // choice. Drop only an uncommitted comparison, never roll back an unrelated
  // committed observation here.
  if (pending_zenz_feedback_.pending &&
      pending_zenz_feedback_.action ==
          PendingZenzFeedback::Action::kCompareFinalCommit &&
      !pending_zenz_feedback_.has_final_committed_value) {
    DiscardPendingZenzFeedback("transliteration_of_live_composition");
  }
  ClearPendingRerankedPreeditCommitAfterConvertCancel();
  ClearLiveConversionState();

  // Reuse the existing composition-wide transliteration path, including the
  // composer's original roman input and initial ASCII case semantics. Do not
  // call ConvertCancel(): that is a user-visible cancellation/learning action.
  context_->mutable_converter()->Cancel();
  SetSessionState(ImeContext::COMPOSITION, context_.get());
  return true;
}

bool Session::FinishTransliteration(commands::Command* command, bool converted,
                                    bool from_live_composition) {
  if (from_live_composition) {
    std::vector<std::string> keys;
    if (!converted ||
        !context_->converter().GetConversionSegmentKeys(&keys) ||
        keys.size() != 1) {
      // The existing whole-preedit path may fail to merge segments (e.g. a
      // resize limit). Never silently expose a first-clause-only conversion.
      // Return the original reading and leave the composer available to edit.
      LOG(WARNING) << "Whole live-composition transliteration failed";
      if (context_->converter().CheckState(
              EngineConverterInterface::CONVERSION |
              EngineConverterInterface::PREDICTION |
              EngineConverterInterface::SUGGESTION)) {
        context_->mutable_converter()->Cancel();
      }
      OutputComposition(command);
      return true;
    }
  }
  if (!converted) {
    return false;
  }
  CancelPendingLiveConversion();
  SetSessionState(ImeContext::CONVERSION, context_.get());
  Output(command);
  return true;
}

bool Session::ConvertToTransliteration(
    commands::Command* command,
    const transliteration::TransliterationType type) {
  if (!(context_->state() &
        (ImeContext::CONVERSION | ImeContext::COMPOSITION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);

  const bool from_live_composition = PrepareLiveCompositionTransliteration();
  const bool converted =
      context_->mutable_converter()->ConvertToTransliteration(
          context_->composer(), type);
  return FinishTransliteration(command, converted, from_live_composition);
}

bool Session::ConvertToHiragana(commands::Command* command) {
  return ConvertToTransliteration(command, transliteration::HIRAGANA);
}

bool Session::ConvertToFullKatakana(commands::Command* command) {
  return ConvertToTransliteration(command, transliteration::FULL_KATAKANA);
}

bool Session::ConvertToHalfKatakana(commands::Command* command) {
  return ConvertToTransliteration(command, transliteration::HALF_KATAKANA);
}

bool Session::ConvertToFullASCII(commands::Command* command) {
  return ConvertToTransliteration(command, transliteration::FULL_ASCII);
}

bool Session::ConvertToHalfASCII(commands::Command* command) {
  return ConvertToTransliteration(command, transliteration::HALF_ASCII);
}

bool Session::SwitchKanaType(commands::Command* command) {
  if (!(context_->state() &
        (ImeContext::CONVERSION | ImeContext::COMPOSITION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);

  const bool from_live_composition = PrepareLiveCompositionTransliteration();
  const bool converted =
      context_->mutable_converter()->SwitchKanaType(context_->composer());
  return FinishTransliteration(command, converted, from_live_composition);
}

bool Session::DisplayAsHiragana(commands::Command* command) {
  command->mutable_output()->set_consumed(true);
  if (context_->state() == ImeContext::CONVERSION) {
    return ConvertToHiragana(command);
  } else {  // context_->state() == ImeContext::COMPOSITION
    CancelPendingLiveConversion();
    context_->mutable_composer()->SetOutputMode(transliteration::HIRAGANA);
    OutputComposition(command);
    return true;
  }
}

bool Session::DisplayAsFullKatakana(commands::Command* command) {
  command->mutable_output()->set_consumed(true);
  if (context_->state() == ImeContext::CONVERSION) {
    return ConvertToFullKatakana(command);
  } else {  // context_->state() == ImeContext::COMPOSITION
    CancelPendingLiveConversion();
    context_->mutable_composer()->SetOutputMode(transliteration::FULL_KATAKANA);
    OutputComposition(command);
    return true;
  }
}

bool Session::DisplayAsHalfKatakana(commands::Command* command) {
  command->mutable_output()->set_consumed(true);
  if (context_->state() == ImeContext::CONVERSION) {
    return ConvertToHalfKatakana(command);
  } else {  // context_->state() == ImeContext::COMPOSITION
    CancelPendingLiveConversion();
    context_->mutable_composer()->SetOutputMode(transliteration::HALF_KATAKANA);
    OutputComposition(command);
    return true;
  }
}

bool Session::TranslateFullASCII(commands::Command* command) {
  command->mutable_output()->set_consumed(true);
  if (context_->state() == ImeContext::CONVERSION) {
    return ConvertToFullASCII(command);
  } else {  // context_->state() == ImeContext::COMPOSITION
    CancelPendingLiveConversion();
    context_->mutable_composer()->SetOutputMode(
        transliteration::T13n::ToggleFullAsciiTypes(
            context_->composer().GetOutputMode()));
    OutputComposition(command);
    return true;
  }
}

bool Session::TranslateHalfASCII(commands::Command* command) {
  command->mutable_output()->set_consumed(true);
  if (context_->state() == ImeContext::CONVERSION) {
    return ConvertToHalfASCII(command);
  } else {  // context_->state() == ImeContext::COMPOSITION
    CancelPendingLiveConversion();
    context_->mutable_composer()->SetOutputMode(
        transliteration::T13n::ToggleHalfAsciiTypes(
            context_->composer().GetOutputMode()));
    OutputComposition(command);
    return true;
  }
}

void Session::OutputAfterModeChange(commands::Command* command) {
  // TSF and IMK retain a posted timer until it fires or is superseded by an
  // edit. Reposting the full delay here would move the original deadline.
  if (context_->composer().HasShiftAscii() &&
      RedisplayLiveConversion(command, /*rearm=*/false)) return;
  OutputFromState(command);
}

bool Session::CompositionModeHiragana(commands::Command* command) {
  if (!context_->composer().HasShiftAscii()) CancelLiveBackspace();
  command->mutable_output()->set_consumed(true);
  EnsureIMEIsOn();

  const composer::Composer& composer = context_->composer();
  const bool explicit_ascii_to_japanese =
      !composer.Empty() &&
      (composer.GetInputMode() == transliteration::HALF_ASCII ||
       composer.GetInputMode() == transliteration::FULL_ASCII);
  if (explicit_ascii_to_japanese) {
    // This is an intentional switch, unlike the automatic Shift-key return.
    // Do not re-interpret the preceding ASCII as an accidental Roman input.
    context_->mutable_composer()->SuppressLanguageAwareRawInput();
  }
  SwitchInputMode(transliteration::HIRAGANA, context_->mutable_composer());

  if (explicit_ascii_to_japanese) {
    // An old suggestion belongs to the previous input mode. Drop its semantic
    // candidate list together with any passive snapshot; never hide only its
    // renderer surface while keeping an obsolete clickable candidate ID.
    composition_holds_passive_suggestion_ = false;
    live_conversion_holds_passive_suggestion_ = false;
    pending_live_conversion_holds_passive_suggestion_ = false;
    live_conversion_suggestion_candidate_window_.Clear();
    pending_live_conversion_suggestion_candidate_window_.Clear();
    live_conversion_suggestion_context_.reset();
    pending_live_conversion_suggestion_context_.reset();
    if (context_->converter().CheckState(
            EngineConverterInterface::SUGGESTION)) {
      context_->mutable_converter()->Cancel();
    }
  }

  OutputAfterModeChange(command);
  return true;
}

bool Session::CompositionModeFullKatakana(commands::Command* command) {
  if (!context_->composer().HasShiftAscii()) CancelLiveBackspace();
  command->mutable_output()->set_consumed(true);
  EnsureIMEIsOn();
  // The temporary mode should not be overridden.
  SwitchInputMode(transliteration::FULL_KATAKANA, context_->mutable_composer());
  OutputAfterModeChange(command);
  return true;
}

bool Session::CompositionModeHalfKatakana(commands::Command* command) {
  if (!context_->composer().HasShiftAscii()) CancelLiveBackspace();
  command->mutable_output()->set_consumed(true);
  EnsureIMEIsOn();
  // The temporary mode should not be overridden.
  SwitchInputMode(transliteration::HALF_KATAKANA, context_->mutable_composer());
  OutputAfterModeChange(command);
  return true;
}

bool Session::CompositionModeFullASCII(commands::Command* command) {
  if (!context_->composer().HasShiftAscii()) CancelLiveBackspace();
  command->mutable_output()->set_consumed(true);
  EnsureIMEIsOn();
  // The temporary mode should not be overridden.
  SwitchInputMode(transliteration::FULL_ASCII, context_->mutable_composer());
  OutputAfterModeChange(command);
  return true;
}

bool Session::CompositionModeHalfASCII(commands::Command* command) {
  if (!context_->composer().HasShiftAscii()) CancelLiveBackspace();
  command->mutable_output()->set_consumed(true);
  EnsureIMEIsOn();
  // The temporary mode should not be overridden.
  SwitchInputMode(transliteration::HALF_ASCII, context_->mutable_composer());
  OutputAfterModeChange(command);
  return true;
}

bool Session::CompositionModeSwitchKanaType(commands::Command* command) {
  if (context_->state() != ImeContext::PRECOMPOSITION) {
    return DoNothing(command);
  }

  command->mutable_output()->set_consumed(true);

  transliteration::TransliterationType current_type =
      context_->composer().GetInputMode();
  transliteration::TransliterationType next_type;

  switch (current_type) {
    case transliteration::HIRAGANA:
      next_type = transliteration::FULL_KATAKANA;
      break;

    case transliteration::FULL_KATAKANA:
      next_type = transliteration::HALF_KATAKANA;
      break;

    case transliteration::HALF_KATAKANA:
      next_type = transliteration::HIRAGANA;
      break;

    case transliteration::HALF_ASCII:
    case transliteration::FULL_ASCII:
      next_type = current_type;
      break;

    default:
      LOG(ERROR) << "Unknown input mode: " << current_type;
      // don't change input mode
      next_type = current_type;
      break;
  }

  // The temporary mode should not be overridden.
  SwitchInputMode(next_type, context_->mutable_composer());
  OutputFromState(command);
  return true;
}

bool Session::ConvertToHalfWidth(commands::Command* command) {
  if (!(context_->state() &
        (ImeContext::CONVERSION | ImeContext::COMPOSITION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);

  const bool from_live_composition = PrepareLiveCompositionTransliteration();
  const bool converted =
      context_->mutable_converter()->ConvertToHalfWidth(context_->composer());
  return FinishTransliteration(command, converted, from_live_composition);
}

bool Session::TranslateHalfWidth(commands::Command* command) {
  command->mutable_output()->set_consumed(true);
  if (context_->state() == ImeContext::CONVERSION) {
    return ConvertToHalfWidth(command);
  } else {  // context_->state() == ImeContext::COMPOSITION
    const transliteration::TransliterationType type =
        context_->composer().GetOutputMode();
    if (type == transliteration::HIRAGANA ||
        type == transliteration::FULL_KATAKANA ||
        type == transliteration::HALF_KATAKANA) {
      context_->mutable_composer()->SetOutputMode(
          transliteration::HALF_KATAKANA);
    } else if (type == transliteration::FULL_ASCII) {
      context_->mutable_composer()->SetOutputMode(transliteration::HALF_ASCII);
    } else if (type == transliteration::FULL_ASCII_UPPER) {
      context_->mutable_composer()->SetOutputMode(
          transliteration::HALF_ASCII_UPPER);
    } else if (type == transliteration::FULL_ASCII_LOWER) {
      context_->mutable_composer()->SetOutputMode(
          transliteration::HALF_ASCII_LOWER);
    } else if (type == transliteration::FULL_ASCII_CAPITALIZED) {
      context_->mutable_composer()->SetOutputMode(
          transliteration::HALF_ASCII_CAPITALIZED);
    } else {
      // transliteration::HALF_ASCII_something
      return TranslateHalfASCII(command);
    }
    CancelPendingLiveConversion();
    OutputComposition(command);
    return true;
  }
}

bool Session::LaunchConfigDialog(commands::Command* command) {
  command->mutable_output()->set_launch_tool_mode(
      commands::Output::CONFIG_DIALOG);
  return DoNothing(command);
}

bool Session::LaunchDictionaryTool(commands::Command* command) {
  command->mutable_output()->set_launch_tool_mode(
      commands::Output::DICTIONARY_TOOL);
  return DoNothing(command);
}

bool Session::LaunchWordRegisterDialog(commands::Command* command) {
  command->mutable_output()->set_launch_tool_mode(
      commands::Output::WORD_REGISTER_DIALOG);
  return DoNothing(command);
}

bool Session::UndoOrRewind(commands::Command* command) {
  // Undo is prioritized over rewind otherwise the undo operation for
  // partial commit doesn't work (rewind always consumes the event).
  if (HasUndoContext()) {
    return Undo(command);
  }

  // Rewind if the state is in composition.
  if (!(context_->state() & ImeContext::COMPOSITION)) {
    // Mozc decoder doesn't do anything for UNDO_OR_REWIND.
    // Echo back the event to the client to give it a chance to delegate
    // undo operation to the app.
    return EchoBack(command);
  }

  command->mutable_output()->set_consumed(true);
  context_->mutable_composer()->InsertCommandCharacter(
      composer::Composer::REWIND);
  ClearUndoContext();

  // InsertCommandCharacter method updates the preedit text
  // so we need to update suggest candidates.
  if (Suggest(command->input())) {
    Output(command);
    return true;
  }
  OutputComposition(command);
  return true;
}

bool Session::StopKeyToggling(commands::Command* command) {
  if (!(context_->state() & ImeContext::COMPOSITION)) {
    return DoNothing(command);
  }

  command->mutable_output()->set_consumed(true);
  context_->mutable_composer()->InsertCommandCharacter(
      composer::Composer::STOP_KEY_TOGGLING);
  ClearUndoContext();

  // Since the output should not be changed on STOP_KEY_TOGGLING,
  // The last output is used instead of calling the converter operations.
  Output(command);
  return true;
}

bool Session::ToggleAlphanumericMode(commands::Command* command) {
  command->mutable_output()->set_consumed(true);
  context_->mutable_composer()->ToggleInputMode();

  OutputAfterModeChange(command);
  return true;
}

bool Session::DeleteCandidateFromHistory(commands::Command* command) {
  if (!CanEditCandidateData()) return DoNothing(command);
  std::optional<int> id = std::nullopt;
  if (command->input().has_command() && command->input().command().has_id()) {
    id = command->input().command().id();
  }
  if (!context_->mutable_converter()->DeleteCandidateFromHistory(id)) {
    return DoNothing(command);
  }
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  ClearSessionFeedback();
#endif
  ClearNagamochiHistory();
  if (mitsume_worker_) mitsume_worker_->Reset();
  return ConvertCancel(command);
}

bool Session::DeleteSelectedCandidate(commands::Command* command) {
  using Removal = EngineConverterInterface::CandidateRemoval;
  const auto& action = command->input().command();
  Removal mode = Removal::kFromKeymap;
  std::optional<int> id;
  if (action.type() == commands::SessionCommand::SUPPRESS_CANDIDATE) {
    if (command->input().type() != commands::Input::SEND_COMMAND ||
        !action.composition_events().empty() ||
        !MatchesCandidateAction(action)) {
      return DoNothing(command);
    }
    mode = Removal::kSuppressOnly;
    id = action.id();
  } else {
    if (!CanEditCandidateData()) return DoNothing(command);
    if (action.has_id()) id = action.id();
  }
  if (!context_->mutable_converter()->DeleteOrSuppressCandidate(id, mode)) {
    return DoNothing(command);
  }
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  ClearSessionFeedback();
#endif
  ClearNagamochiHistory();
  if (mitsume_worker_) mitsume_worker_->Reset();
  const bool restored = ConvertCancel(command);
  if (restored && mode == Removal::kSuppressOnly) {
    command->mutable_output()->set_candidate_suppressed(true);
  }
  return restored;
}

bool Session::Convert(commands::Command* command, bool explicit_key) {
  const auto entered = mitsume::Worker::Clock::now();
  // An explicit conversion can change boundaries and spelling. Do not
  // consume a protected live menu or wait for its scores on this route.
  if (pending_mitsume_ && !pending_mitsume_->query.literals.empty())
    DiscardMitsume();
  if (prepare_on_space_ && explicit_key &&
      IsPureSpaceKey(command->input().key()) &&
      context_->state() == ImeContext::COMPOSITION) {
    PrepareMitsume(command->input(), true);
  }
  mitsume::Worker::Deadline deadline{};
  if (pending_mitsume_ && explicit_key && IsPureSpaceKey(command->input().key())) {
    deadline = entered + MitsumeBudget(pending_mitsume_->query.model);
  }
  CancelPendingLiveConversion();
  command->mutable_output()->set_consumed(true);
  const std::string composition = context_->composer().GetQueryForConversion();
  const bool should_show_candidate_window_on_initial_conversion =
      context_->state() == ImeContext::COMPOSITION &&
      ((context_->GetConfig().show_candidate_window_on_initial_conversion() &&
        !LiveConversionEnabled(*context_)) ||
       (LiveConversionEnabled(*context_) &&
        context_->GetConfig().use_zip_code_conversion() &&
        (composition.size() == 7 || composition.size() == 8) &&
        HasExplicitPostalCodeToken(composition)));

  // TODO(komatsu): Make a function like ConvertOrSpace.
  // Handle a space key on the ASCII composition mode.
  if (context_->state() == ImeContext::COMPOSITION &&
      (context_->composer().GetInputMode() == transliteration::HALF_ASCII ||
       context_->composer().GetInputMode() == transliteration::FULL_ASCII) &&
      command->input().key().has_special_key() &&
      command->input().key().special_key() == commands::KeyEvent::SPACE) {
    // TODO(komatsu): Consider FullWidth Space too.
    if (!composition.ends_with(' ') ||
        context_->composer().GetLength() != context_->composer().GetCursor()) {
      if (context_->GetRequest().space_on_alphanumeric() ==
          commands::Request::COMMIT) {
        // Space is committed with the composition
        context_->mutable_composer()->InsertCharacterPreedit(" ");
        // Don't push the context to the undo context here.
        // It'll be done in Commit() below.
        return Commit(command);
      } else {
        // SPACE_OR_CONVERT_KEEPING_COMPOSITION or
        // SPACE_OR_CONVERT_COMMITTING_COMPOSITION.

        // If the last character is not space, space is inserted to the
        // composition.
        command->mutable_input()->mutable_key()->set_key_code(' ');
        return InsertCharacter(command);
      }
    }

    if (!composition.empty()) {
      DCHECK_EQ(' ', composition[composition.size() - 1]);
      // Delete the last space.
      context_->mutable_composer()->Backspace();
      ClearUndoContext();
    }
  }

  ConversionPreferences explicit_preferences =
      context_->converter().conversion_preferences();
  TakeMitsume(command->input(), &explicit_preferences, deadline);
  // The stored context is normally from composition start. Check the key
  // that actually triggers conversion as well, without copying its text.
  explicit_preferences.local_lexicon =
      explicit_key &&
      context_->state() == ImeContext::COMPOSITION &&
      IsLocalLexiconKey(context_->client_context(), command->input());
  explicit_preferences.prefer_zipcode_literal_top =
      LiveConversionEnabled(*context_);
  if (!context_->mutable_converter()->Convert(
          context_->composer(), context_->client_context(),
          explicit_preferences)) {
    LOG(ERROR) << "Conversion failed for some reasons.";
    OutputComposition(command);
    return true;
  }

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  if (explicit_key) {
    MaybePromoteSessionFeedback(command->input(), explicit_preferences);
  }
#endif
  // Re-conversion supersedes the hiragana choice implied by an earlier Cancel.
  ClearPendingRerankedPreeditCommitAfterConvertCancel();
  SetSessionState(ImeContext::CONVERSION, context_.get());
  if (should_show_candidate_window_on_initial_conversion) {
    context_->mutable_converter()->SetCandidateListVisible(true);
  }
  Output(command);
  return true;
}

bool Session::ConvertWithoutHistory(commands::Command* command) {
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  ClearSessionFeedback();
#endif
  ai_restrictions_.history = true;
  ai_restrictions_.reference = true;
  nagamochi_history_.InvalidateScope();
  if (zenz_live_corrector_) zenz_live_corrector_->CancelPreparation();
  CancelPendingLiveConversion();
  command->mutable_output()->set_consumed(true);

  ConversionPreferences preferences =
      context_->converter().conversion_preferences();
  preferences.use_history = false;
  preferences.prefer_zipcode_literal_top =
      LiveConversionEnabled(*context_);
  if (!context_->mutable_converter()->Convert(
          context_->composer(), context_->client_context(), preferences)) {
    LOG(ERROR) << "Conversion failed for some reasons.";
    OutputComposition(command);
    return true;
  }

  // The new conversion replaces a previous cancel-to-hiragana decision.
  ClearPendingRerankedPreeditCommitAfterConvertCancel();
  SetSessionState(ImeContext::CONVERSION, context_.get());
  Output(command);
  return true;
}

bool Session::CommitIfPassword(commands::Command* command) {
  if (context_->composer().GetInputFieldType() == commands::Context::PASSWORD) {
    CommitCompositionDirectly(command);
    return true;
  }
  return false;
}

bool Session::MoveCursorRight(commands::Command* command) {
  // In future, we may want to change the strategy of committing, to support
  // more flexible behavior.
  // - If the composing text has some "pending toggling character(s) at the
  //   end", we'd like to "fix" the toggling state, but not to commit.
  // - Otherwise (i.e. if there is no such character(s)), we'd like to commit
  //   (considering the use cases, probably we'd like to apply it only for
  //   alphabet mode).
  // Before supporting it, we'll need to support auto fixing by waiting
  // a period. Also, it is necessary to support displaying the current toggling
  // state (otherwise, users would be confused).
  // So, to keep users out from such confusion, we only commit if the current
  // composing mode doesn't has toggling state. Clients has the responsibility
  // to check if the keyboard has toggling state or not. Note that the server
  // should know the current table has toggling state or not. However,
  // a client may NOT want to auto committing even if the composition mode
  // doesn't have the toggling state, so the server just relies on the flag
  // passed from the client.
  // TODO(hidehiko): Support it, when it is prioritized.
  if (context_->GetRequest().crossing_edge_behavior() ==
          commands::Request::COMMIT_WITHOUT_CONSUMING &&
      context_->composer().GetLength() == context_->composer().GetCursor()) {
    Commit(command);

    // Do not consume.
    command->mutable_output()->set_consumed(false);
    return true;
  }

  command->mutable_output()->set_consumed(true);
  if (CommitIfPassword(command)) {
    return true;
  }
  if (live_conversion_pending_) ClearLiveConversionState();
  context_->mutable_composer()->MoveCursorByVisibleStep(/*right=*/true);
  ClearUndoContext();
  if (Suggest(command->input())) {
    Output(command);
    return true;
  }
  OutputComposition(command);
  return true;
}

bool Session::MoveCursorLeft(commands::Command* command) {
  if (context_->GetRequest().crossing_edge_behavior() ==
          commands::Request::COMMIT_WITHOUT_CONSUMING &&
      context_->composer().GetCursor() == 0) {
    CommitNotTriggeringZeroQuerySuggest(command);

    // Move the cursor to the beginning of the values.
    command->mutable_output()->mutable_result()->set_cursor_offset(
        -static_cast<int32_t>(
            Util::CharsLen(command->output().result().value())));

    // Do not consume.
    command->mutable_output()->set_consumed(false);
    return true;
  }

  command->mutable_output()->set_consumed(true);
  if (CommitIfPassword(command)) {
    return true;
  }
  if (live_conversion_pending_) ClearLiveConversionState();
  context_->mutable_composer()->MoveCursorByVisibleStep(/*right=*/false);
  ClearUndoContext();
  if (Suggest(command->input())) {
    Output(command);
    return true;
  }
  OutputComposition(command);
  return true;
}

bool Session::MoveCursorToEnd(commands::Command* command) {
  return MoveCursorToEndInternal(command, true);
}

bool Session::MoveCursorToEndInternal(commands::Command* command,
                                      bool clear_undo) {
  command->mutable_output()->set_consumed(true);
  if (CommitIfPassword(command)) {
    return true;
  }
  if (live_conversion_pending_) ClearLiveConversionState();
  context_->mutable_composer()->MoveCursorToEnd();
  if (clear_undo) {
    ClearUndoContext();
  }
  if (Suggest(command->input())) {
    Output(command);
    return true;
  }
  OutputComposition(command);
  return true;
}

namespace {

// MOVE_CURSOR addresses the displayed preedit in code points. Segments are
// the only known alignment between the reading and a contracted surface.
// Within a changed clause use the nearest proportional reading position.
// A synthetic AI overlay may cover multiple clauses, including a literal.
std::optional<size_t> LiveReadingCursor(
    const commands::Preedit& shown, const commands::Preedit& baseline,
    absl::string_view baseline_key, size_t length, size_t position) {
  size_t reading = 0;
  size_t visible = 0;
  std::optional<size_t> mapped;
  const auto visit = [&](absl::string_view key, absl::string_view value) {
    const size_t k = Util::CharsLen(key);
    const size_t v = Util::CharsLen(value);
    if (!mapped && v && position >= visible && position <= visible + v) {
      mapped = reading + ((position - visible) * k + v / 2) / v;
    }
    visible += v;
    reading += k;
  };
  for (int i = 0; i < shown.segment_size(); ++i) {
    const auto& part = shown.segment(i);
    if (i == 0 && baseline.segment_size() > 1 &&
        part.key() == baseline_key) {
      const auto projection = ProjectZenzValueToMozcSegments(
          BuildZenzBaselineSegmentsFromPreedit(baseline), baseline_key,
          part.value());
      if (projection.success) {
        for (const auto& unit : projection.segments) {
          visit(unit.key, unit.zenz_value);
        }
        continue;
      }
    }
    visit(part.key().empty() ? part.value() : part.key(), part.value());
  }
  if (position >= visible) return length;
  if (reading != length) return std::nullopt;
  return mapped;
}

}  // namespace

bool Session::MoveCursorTo(commands::Command* command) {
  if (context_->state() == ImeContext::PRECOMPOSITION) {
    return EchoBack(command);
  }
  const auto& composer = context_->composer();
  const bool mixed_view = composer.HasShiftAscii() &&
      (live_conversion_pending_ || IsLiveCompositionConversion());
  if (!mixed_view && context_->state() != ImeContext::COMPOSITION) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);
  if (CommitIfPassword(command)) {
    return true;
  }
  size_t position = command->input().command().cursor_position();
  if (mixed_view) {
    if (!RedisplayLiveConversion(command, /*rearm=*/false)) {
      return DoNothing(command);
    }
    const auto mapped = LiveReadingCursor(
        command->output().preedit(), live_conversion_preedit_output_,
        live_conversion_key_, composer.GetLength(), position);
    if (!mapped || *mapped == composer.GetCursor()) return true;
    position = *mapped;
    command->mutable_output()->Clear();
    command->mutable_output()->set_consumed(true);
    CancelLiveConversionForEditing();
    ClearLiveConversionState();
  } else {
    composer.PreferredEnglishSurface(composer.GetStringForPreedit(), &position,
                                     /*inverse=*/true);
    if (live_conversion_pending_) ClearLiveConversionState();
  }
  context_->mutable_composer()->MoveCursorTo(position);
  ClearUndoContext();
  if (Suggest(command->input())) {
    Output(command);
    return true;
  }
  OutputComposition(command);
  return true;
}

bool Session::MoveCursorToBeginning(commands::Command* command) {
  command->mutable_output()->set_consumed(true);
  if (CommitIfPassword(command)) {
    return true;
  }
  if (live_conversion_pending_) ClearLiveConversionState();
  context_->mutable_composer()->MoveCursorToBeginning();
  ClearUndoContext();
  if (Suggest(command->input())) {
    Output(command);
    return true;
  }
  OutputComposition(command);
  return true;
}

bool Session::Delete(commands::Command* command) {
  if (context_->composer().HasShiftAscii() &&
      context_->composer().GetCursor() == context_->composer().GetLength() &&
      (live_conversion_pending_ || IsLiveCompositionConversion())) {
    return DoNothing(command);
  }
  DiscardPendingDirectCommitLearning(
      "delete_after_direct_commit_learning");
  DiscardPendingZenzFeedback("delete_after_pending_feedback");
  ClearPendingRerankedPreeditCommitAfterConvertCancel();

  command->mutable_output()->set_consumed(true);
  CancelLiveConversionForEditing();
  const size_t length = context_->composer().GetLength();
  context_->mutable_composer()->Delete();
  ClearUndoContext();
  if (context_->mutable_composer()->Empty()) {
    SetStateToPredompositionAndCancel(context_.get());
    Output(command);
  } else if (length != context_->composer().GetLength()
                 ? ScheduleEditedReading(command)
                 : MaybeStartLiveConversionAfterEditing(command)) {
    return true;
  } else if (Suggest(command->input())) {
    Output(command);
  } else {
    OutputComposition(command);
  }
  return true;
}

bool Session::IsLiveBackspacePending() const {
  return live_conversion_pending_ && pending_live_conversion_presentation_ &&
         pending_live_conversion_presentation_->backspace_delay_msec.has_value();
}

void Session::CancelLiveBackspace() {
  if (IsLiveBackspacePending()) CancelPendingLiveConversion();
}

std::optional<Session::PendingLiveConversionPresentation>
Session::PrepareLiveBackspace(const commands::Context& input_context,
                              std::string* expected_key,
                              std::string* expected_raw) {
  const auto& config = context_->GetConfig();
  const auto& composer = context_->composer();
  const bool continuing = IsLiveBackspacePending();
  if ((!config.use_live_backspace_reading() &&
       (!mitsume_model_available_ || !config.use_mitsume_unified_ranking())) ||
      !LiveConversionEnabled(*context_) ||
      (!continuing && !IsLiveCompositionConversion()) ||
      context_->state() !=
          (continuing ? ImeContext::COMPOSITION : ImeContext::CONVERSION) ||
      HasVisibleZenzLiveCorrection() || HasDeferredZenzLivePresentation() ||
      manual_zenz_commit_on_next_input_ || input_context.is_private_input() ||
      context_->client_context().is_private_input() ||
      input_context.input_field_type() != commands::Context::NORMAL ||
      context_->client_context().input_field_type() !=
          commands::Context::NORMAL ||
      composer.GetInputFieldType() != commands::Context::NORMAL ||
      !composer.source_text().empty() ||
      !composer.GetHandwritingCompositions().empty() ||
      composer.GetInputMode() != transliteration::HIRAGANA ||
      composer.GetCursor() != composer.GetLength() ||
      composer.GetLength() <= 1 || composer.GetPendingRomanDisplayLength()) {
    return std::nullopt;
  }

  // Predict a single final kana deletion for the reading hold. The
  // actual edit may still preserve the prefix if the last unit changes.
  const std::string key = composer.GetQueryForConversion();
  const std::string raw = composer.GetStringForPreedit();
  absl::string_view shorter_key, shorter_raw;
  char32_t kana, displayed;
  if (key != (continuing ? pending_live_conversion_key_ : live_conversion_key_) ||
      !Util::SplitLastChar32(key, &shorter_key, &kana) ||
      !Util::SplitLastChar32(raw, &shorter_raw, &displayed) ||
      displayed != kana || (kana != U'ー' && (kana < U'ぁ' || kana > U'ゖ')) ||
      (composer.GetPendingRomanInputLength() != 0 &&
       composer.GetQueryForPrediction() != key)) {
    return std::nullopt;
  }

  PendingLiveConversionPresentation p;
  if (continuing) {
    p = std::move(*pending_live_conversion_presentation_);
  } else {
    if (raw != live_conversion_preedit_ ||
        !context_->converter().BuildLiveBackspacePreedit(
            live_conversion_preedit_output_, &p.preedit_output)) {
      return std::nullopt;
    }
    ExtractPreeditKeyAndValue(p.preedit_output, &p.key, &p.value);
    if (p.key != key || p.value != live_conversion_value_) return std::nullopt;
    p.raw_preedit = raw;
  }

  // The stack contains only the unedited prefix. On the first deletion in
  // each unit expose the remainder as raw text. Further deletions can only
  // shrink this prefix, never restore a unit or reuse a deleted character.
  bool reading = p.backspace_delay_msec.value_or(0) != 0;
  if (p.key == key) {
    const int n = p.preedit_output.segment_size();
    if (n == 0) return std::nullopt;
    const auto& unit = p.preedit_output.segment(n - 1);
    if (!p.key.ends_with(unit.key()) || !p.value.ends_with(unit.value()) ||
        !p.raw_preedit.ends_with(unit.key())) {
      return std::nullopt;
    }
    reading = unit.key() != unit.value();
    p.key.resize(p.key.size() - unit.key().size());
    p.raw_preedit.resize(p.raw_preedit.size() - unit.key().size());
    p.value.resize(p.value.size() - unit.value().size());
    p.preedit_output.mutable_segment()->RemoveLast();
    p.preedit_output.set_cursor(Util::CharsLen(p.value));
  }
  // CancelLiveConversionForEditing drops the view and its revision. Do
  // not carry converted text from that view into the detached prefix.
  if (!continuing && context_->converter().HasLocalLexiconView() &&
      !p.key.empty()) {
    p = PendingLiveConversionPresentation{};
  }
  if (!shorter_key.starts_with(p.key) || !shorter_raw.starts_with(p.raw_preedit) ||
      shorter_key.substr(p.key.size()) != shorter_raw.substr(p.raw_preedit.size())) {
    return std::nullopt;
  }
  p.backspace_delay_msec = 0;
  if (reading && shorter_key.size() > p.key.size() &&
      config.resume_live_conversion_after_backspace() &&
      !ShouldSkipLiveConversionForCompositionKey(
          shorter_key, GetLiveConversionMinKeyLength(config))) {
    p.backspace_delay_msec =
        std::clamp<uint32_t>(config.live_backspace_delay_msec(), 100, 10000);
  }
  *expected_key = std::string(shorter_key);
  *expected_raw = std::string(shorter_raw);
  return p;
}

bool Session::Backspace(commands::Command* command) {
  DiscardPendingDirectCommitLearning(
      "backspace_after_direct_commit_learning");
  DiscardPendingZenzFeedback("backspace_after_pending_feedback");
  ClearPendingRerankedPreeditCommitAfterConvertCancel();

  command->mutable_output()->set_consumed(true);
  std::string expected_key, expected_raw;
  // A later deletion may arrive without the field restriction, even if
  // the first deletion only removed a particle and scheduled no timer.
  const bool was_suppressed =
      IsLiveBackspacePending() &&
      SuppressSuggestion(pending_live_conversion_input_);
  auto edit = PrepareLiveBackspace(command->input().context(), &expected_key,
                                   &expected_raw);
  const bool mixed = context_->composer().HasShiftAscii();
  auto visible = mixed && !edit
                     ? CapturePendingLiveConversionPresentationForContinuedInput()
                     : std::nullopt;
  CancelLiveConversionForEditing();
  context_->mutable_composer()->Backspace();
  ClearUndoContext();
  // The exact one-kana edit controls the reading hold and its timer.
  // A table rewrite can invalidate that prediction without touching any
  // of the complete units already separated by PrepareLiveBackspace.
  const auto& composer = context_->composer();
  bool verified_edit = false;
  bool keep_prefix = false;
  if (edit && composer.GetCursor() == composer.GetLength()) {
    const std::string key = composer.GetQueryForConversion();
    const std::string raw = composer.GetStringForPreedit();
    verified_edit = key == expected_key && raw == expected_raw;
    // Only the Shift-literal path debounces a mismatched edit with a
    // raw fallback. Plain input must retain its immediate conversion path
    // even when Mitsume rejects an unresolved Roman suffix.
    keep_prefix = !verified_edit && mixed && composer.HasShiftAscii() &&
                  !edit->key.empty() && !edit->raw_preedit.empty() &&
                  key.starts_with(edit->key) && raw.starts_with(edit->raw_preedit);
  }
  const bool hold_reading = context_->GetConfig().use_live_backspace_reading();
  if (verified_edit && hold_reading) {
    // Invalidate both the previous conversion and any pending Zenz request.
    ClearLiveConversionState();
    // Reuse the delayed suggestion path without retaining the key or text.
    // With no restriction, leave the input empty so the callback can impose
    // its own policy. A request to skip prediction applies to this key only.
    const auto& input = command->input();
    if (was_suppressed || SuppressSuggestion(input)) {
      pending_live_conversion_input_.set_type(commands::Input::SEND_KEY);
      pending_live_conversion_input_.mutable_context()->set_suppress_suggestion(
          true);
    } else if (input.has_request_suggestion() && !input.request_suggestion()) {
      pending_live_conversion_input_.set_type(commands::Input::SEND_KEY);
      pending_live_conversion_input_.set_request_suggestion(false);
    }
    live_conversion_pending_ = true;
    pending_live_conversion_generation_ = live_conversion_generation_;
    pending_live_conversion_key_ = std::move(expected_key);
    pending_live_conversion_presentation_ = std::move(edit);
    if (OutputPendingLiveConversion(command)) {
      const uint32_t resume_ms =
          pending_live_conversion_presentation_->backspace_delay_msec.value_or(
              0);
      if (resume_ms != 0) {
        PrepareMitsume(command->input());
        ScheduleMitsumePreview(resume_ms);
      } else {
        DiscardMitsume();
        prepare_on_space_ = CanUseMitsume(command->input());
      }
      AttachDelayedLiveConversionCallback(command);
      return true;
    }
    CancelPendingLiveConversion();
  }
  if (context_->mutable_composer()->Empty()) {
    SetStateToPredompositionAndCancel(context_.get());
    Output(command);
    return true;
  }
  if ((verified_edit && !hold_reading) || keep_prefix) {
    // Reuse the prefix only for display. Schedule the actual edited query.
    edit->backspace_delay_msec.reset();
    pending_live_conversion_presentation_ = std::move(edit);
  }
  if (mixed) {
    // The explicit Backspace reading hold above has priority. For ordinary
    // deletions the delay belongs to this edit, including a literal deletion.
    if (visible) {
      visible->backspace_delay_msec.reset();
      pending_live_conversion_presentation_ = std::move(visible);
    }
    PrepareMitsume(command->input());
    if (MaybeScheduleLiveConversion(command)) return true;
  } else if (ScheduleEditedReading(command)) {
    return true;
  }
  // Below the live minimum, use the ordinary suggestion path.
  pending_live_conversion_presentation_.reset();
  if (Suggest(command->input())) {
    Output(command);
  } else {
    OutputComposition(command);
  }
  return true;
}

bool Session::SegmentFocusRight(commands::Command* command) {
  if (!(context_->state() & (ImeContext::CONVERSION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);
  context_->mutable_converter()->SegmentFocusRight();
  Output(command);
  return true;
}

bool Session::SegmentFocusLast(commands::Command* command) {
  if (!(context_->state() & (ImeContext::CONVERSION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);
  context_->mutable_converter()->SegmentFocusLast();
  Output(command);
  return true;
}

bool Session::SegmentFocusLeft(commands::Command* command) {
  if (!(context_->state() & (ImeContext::CONVERSION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);
  context_->mutable_converter()->SegmentFocusLeft();
  Output(command);
  return true;
}

bool Session::SegmentFocusLeftEdge(commands::Command* command) {
  if (!(context_->state() & (ImeContext::CONVERSION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);
  context_->mutable_converter()->SegmentFocusLeftEdge();
  Output(command);
  return true;
}

bool Session::SegmentWidthExpand(commands::Command* command) {
  if (!(context_->state() & (ImeContext::CONVERSION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);
  context_->mutable_converter()->ResizeAtKey(
      context_->composer(), /*expand=*/true,
      IsLocalLexiconKey(context_->client_context(), command->input()));
  Output(command);
  return true;
}

bool Session::SegmentWidthShrink(commands::Command* command) {
  if (!(context_->state() & (ImeContext::CONVERSION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);
  context_->mutable_converter()->ResizeAtKey(
      context_->composer(), /*expand=*/false,
      IsLocalLexiconKey(context_->client_context(), command->input()));
  Output(command);
  return true;
}

bool Session::ReportBug(commands::Command* command) {
  return DoNothing(command);
}

bool Session::ConvertNext(commands::Command* command) {
  if (!CheckPrediction(command->input())) return DoNothing(command);
  command->mutable_output()->set_consumed(true);
  const auto& input = command->input();
  context_->mutable_converter()->CandidateNextAtKey(
      context_->composer(), IsLocalLexiconKey(context_->client_context(), input)
                                ? &input.context() : nullptr);
  Output(command);
  return true;
}

bool Session::ConvertNextPage(commands::Command* command) {
  if (!CheckPrediction(command->input())) return DoNothing(command);
  if (!(context_->state() & (ImeContext::CONVERSION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);
  context_->mutable_converter()->CandidateNextPage();
  Output(command);
  return true;
}

bool Session::ConvertPrev(commands::Command* command) {
  if (!CheckPrediction(command->input())) return DoNothing(command);
  command->mutable_output()->set_consumed(true);
  context_->mutable_converter()->CandidatePrev();
  Output(command);
  return true;
}

bool Session::ConvertPrevPage(commands::Command* command) {
  if (!CheckPrediction(command->input())) return DoNothing(command);
  if (!(context_->state() & (ImeContext::CONVERSION))) {
    return DoNothing(command);
  }
  command->mutable_output()->set_consumed(true);
  context_->mutable_converter()->CandidatePrevPage();
  Output(command);
  return true;
}

bool Session::ConvertCancel(commands::Command* command) {
  DiscardPendingDirectCommitLearning(
      "convert_cancel_after_direct_commit_learning");
  DiscardPendingZenzFeedback("convert_cancel_after_pending_feedback");

  command->mutable_output()->set_consumed(true);

  MaybeSetPendingRerankedPreeditCommitAfterConvertCancel();
  ClearLiveConversionState();

  SetSessionState(ImeContext::COMPOSITION, context_.get());
  context_->mutable_converter()->Cancel();
  if (Suggest(command->input())) {
    Output(command);
  } else {
    OutputComposition(command);
  }
  return true;
}

bool Session::PredictAndConvertFromLiveConversion(commands::Command* command) {
  DCHECK(command);

  if (FocusDisplayedPassiveSuggestion(command)) {
    return true;
  }

  CancelPendingLiveConversion();
  command->mutable_output()->set_consumed(true);

  if (context_->state() != ImeContext::CONVERSION || !live_conversion_active_) {
    return PredictAndConvert(command);
  }

  // Selecting prediction candidates is an explicit user override of the
  // currently visible live conversion result.  If a zenz correction is visible,
  // remember it as rejected before removing the speculative layer.
  if (HasVisibleZenzLiveCorrection()) {
    SetPendingZenzFeedbackRejected(
        "predict_after_zenz", ZenzOverride::kPrediction);
  }
  ClearZenzLiveCorrectionState();

  // Passive suggestions shown during live conversion are generated from a cloned
  // context and are not the real converter's current suggestion state.  Reset the
  // real converter before entering prediction selection so stale previous
  // suggestions from an older prefix, e.g. "ふ" before "ふる", are not reused.
  ClearLiveConversionState();
  SetSessionState(ImeContext::COMPOSITION, context_.get());
  context_->mutable_converter()->Cancel();

  if (PredictWithLocalPermission(command->input(), true)) {
    SetSessionState(ImeContext::CONVERSION, context_.get());
    Output(command);
  } else {
    // EngineConverter::Predict() resets its internal state on a first-prediction
    // failure.  Keep Session and EngineConverter aligned and fall back to the
    // same composition output that ordinary PredictAndConvert() uses on failure.
    OutputComposition(command);
  }
  return true;
}

bool Session::PredictWithLocalPermission(const commands::Input& input, bool live) {
  if (IsLocalLexiconKey(context_->client_context(), input)) {
    auto preferences = context_->converter().conversion_preferences();
    preferences.local_lexicon = true;
    return context_->mutable_converter()->Predict(
        context_->composer(), context_->client_context(), preferences);
  }
  if (live) return context_->mutable_converter()->Predict(context_->composer());
  return context_->mutable_converter()->Predict(context_->composer(),
                                                context_->client_context());
}

bool Session::PredictAndConvert(commands::Command* command) {
  if (FocusDisplayedPassiveSuggestion(command)) {
    return true;
  }

  const bool was_pending_live_conversion = live_conversion_pending_;
  CancelPendingLiveConversion();

  // Do not seed a fresh prediction with stale real-converter suggestions that
  // belonged to an earlier reading and were not displayed during pending live
  // conversion.  Only the validated visible snapshot may be promoted above.
  if (was_pending_live_conversion &&
      context_->converter().CheckState(EngineConverterInterface::SUGGESTION)) {
    context_->mutable_converter()->Cancel();
  }

  if (context_->state() == ImeContext::CONVERSION) {
    return ConvertNext(command);
  }

  command->mutable_output()->set_consumed(true);
  if (PredictWithLocalPermission(command->input(), false)) {
    SetSessionState(ImeContext::CONVERSION, context_.get());
    Output(command);
  } else {
    OutputComposition(command);
  }
  return true;
}

void Session::OutputFromState(commands::Command* command) {
  if (context_->state() == ImeContext::DIRECT) {
    OutputMode(command);
    return;
  }
  Output(command);
}

void Session::Output(commands::Command* command) {
  OutputMode(command);
  // A rejected command can still flow through DoNothing and Output. Render
  // the composition without committing, clearing Undo or disclosing old IDs.
  if (context_->converter().HasLocalLexiconView() &&
      context_->converter().CheckState(EngineConverterInterface::SUGGESTION |
                                       EngineConverterInterface::PREDICTION) &&
      !CurrentSuggestion(*context_, &command->input())) {
    if (!context_->composer().Empty()) {
      engine::output::FillPreedit(context_->composer(),
                                  command->mutable_output()->mutable_preedit());
    }
    return;
  }
  context_->mutable_converter()->PopOutput(context_->composer(),
                                           command->mutable_output());
  MaybeUpdateCandidateActionFooter(command->mutable_output());
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
  // Issue only on actual output. TEST_SEND_KEY may preview the list, but
  // must neither issue nor invalidate the displayed page's generation.
  const auto& window = command->output().candidate_window();
  if (context_->state() == ImeContext::CONVERSION &&
      window.category() == commands::CONVERSION &&
      !window.pin_reading().empty() && !live_conversion_pending_ &&
      !live_conversion_active_) {
    if (const uint64_t generation = NextCandidatePage()) {
      command->mutable_output()
          ->mutable_candidate_window()
          ->set_candidate_page_generation(generation);
    }
  }
#endif

  // Once live conversion materializes, EngineConverter::FillConversion()
  // rebuilds the preedit from converter segments and therefore no longer passes
  // through output::FillPreedit(), where pending roman metadata is normally
  // attached. Restore only the presentation metadata here; key/value text and
  // converter state remain unchanged.
  if (context_->state() == ImeContext::CONVERSION &&
      command->output().has_preedit()) {
    MarkPendingRomanTailOnPreedit(
        context_->composer(), command->mutable_output()->mutable_preedit());
  }

  command->mutable_output()->set_pre_live_conversion_reading(
      command->output().has_preedit() &&
      ShouldExposePreLiveConversionReading(*context_));

  ObservePendingZenzFeedbackCommittedResult(*command, "output_result");
}

void Session::MaybeUpdateCandidateActionFooter(
    commands::Output* output) const {
  if (output == nullptr || !output->has_candidate_window()) {
    return;
  }

  commands::CandidateWindow* candidate_window =
      output->mutable_candidate_window();
  if (!CanEditCandidateData()) {
    candidate_window->clear_pin_reading();
    for (auto& item : *candidate_window->mutable_candidate()) {
      if (!item.has_annotation()) continue;
      auto* annotation = item.mutable_annotation();
      if (item.index() == candidate_window->focused_index() &&
          (annotation->deletable() || annotation->suppressible()) &&
          candidate_window->has_footer()) {
        candidate_window->mutable_footer()->clear_label();
      }
      annotation->clear_deletable();
      annotation->clear_suppressible();
    }
    return;
  }
  if (!candidate_window->has_focused_index()) {
    return;
  }

  const commands::CandidateWindow_Candidate* focused_candidate = nullptr;
  for (const commands::CandidateWindow_Candidate& candidate :
       candidate_window->candidate()) {
    if (candidate.index() == candidate_window->focused_index()) {
      focused_candidate = &candidate;
      break;
    }
  }
  if (focused_candidate == nullptr || !focused_candidate->has_annotation()) {
    return;
  }

  const commands::Annotation& annotation = focused_candidate->annotation();
  const bool deletable = annotation.deletable();
  const bool suppressible = annotation.suppressible();
  if (!deletable && !suppressible) {
    return;
  }

  const keymap::KeyMapManager& keymap = context_->GetKeyMapManager();
  constexpr keymap::ConversionState::Commands kCommand =
      keymap::ConversionState::DELETE_SELECTED_CANDIDATE;

  std::vector<std::string> bindings;
  switch (candidate_window->category()) {
    case commands::PREDICTION:
      bindings = keymap.GetKeyBindingsForPredictionCommand(kCommand);
      break;
    case commands::CONVERSION:
      bindings = keymap.GetKeyBindingsForConversionCommand(kCommand);
      break;
    default:
      bindings.clear();
      break;
  }

  commands::Footer* footer = candidate_window->mutable_footer();
  // Keep the compact action footer free of the legacy logo area.
  footer->set_logo_visible(false);
  if (bindings.empty()) {
    // Do not advertise the engine fallback when the action is unbound.
    footer->clear_label();
    return;
  }

  footer->set_label(
      key_display::CandidateActionLabel(bindings.front(), deletable));
}

void Session::OutputMode(commands::Command* command) const {
  const commands::CompositionMode mode =
      ToCompositionMode(context_->composer().GetInputMode());
  const commands::CompositionMode comeback_mode =
      ToCompositionMode(context_->composer().GetComebackInputMode());

  commands::Output* output = command->mutable_output();
  commands::Status* status = output->mutable_status();
  if (context_->state() == ImeContext::DIRECT) {
    output->set_mode(commands::DIRECT);
    status->set_activated(false);
  } else {
    output->set_mode(mode);
    status->set_activated(true);
  }
  status->set_mode(mode);
  status->set_comeback_mode(comeback_mode);
}

void Session::OutputComposition(commands::Command* command) const {
  OutputMode(command);
  commands::Output* output = command->mutable_output();
  context_->converter().FillPreedit(
      context_->composer(), output->mutable_preedit());
  output->set_pre_live_conversion_reading(
      output->has_preedit() &&
      ShouldExposePreLiveConversionReading(*context_));
}

void Session::OutputKey(commands::Command* command) const {
  OutputMode(command);
  commands::KeyEvent* key = command->mutable_output()->mutable_key();
  *key = command->input().key();
}

namespace {

bool MatchesString(absl::string_view value,
                   std::initializer_list<absl::string_view> candidates) {
  for (const absl::string_view s : candidates) {
    if (value == s) {
      return true;
    }
  }
  return false;
}

// Auto conversion helper.
// NOTE: This checks the last character in preedit, not key_event.key_string().
bool IsValidAutoConversionKey(const config::Config& config,
                              const uint32_t key_code,
                              absl::string_view last_char) {
  return (((key_code == static_cast<uint32_t>('.') && last_char.empty()) ||
           last_char == "." || last_char == "．" || last_char == "。" ||
           last_char == "｡") &&
          (config.auto_conversion_key() &
           config::Config::AUTO_CONVERSION_KUTEN)) ||
         (((key_code == static_cast<uint32_t>(',') && last_char.empty()) ||
           last_char == "," || last_char == "，" || last_char == "、" ||
           last_char == "､") &&
          (config.auto_conversion_key() &
           config::Config::AUTO_CONVERSION_TOUTEN)) ||
         (((key_code == static_cast<uint32_t>('?') && last_char.empty()) ||
           last_char == "?" || last_char == "？") &&
          (config.auto_conversion_key() &
           config::Config::AUTO_CONVERSION_QUESTION_MARK)) ||
         (((key_code == static_cast<uint32_t>('!') && last_char.empty()) ||
           last_char == "!" || last_char == "！") &&
          (config.auto_conversion_key() &
           config::Config::AUTO_CONVERSION_EXCLAMATION_MARK));
}

bool IsKutenOrToutenChar(absl::string_view ch) {
  absl::string_view rest;
  char32_t codepoint = 0;
  if (!Util::SplitLastChar32(ch, &rest, &codepoint) || !rest.empty()) {
    return false;
  }
  switch (codepoint) {
    case 0x002E:  // ASCII full stop
    case 0xFF0E:  // Fullwidth full stop
    case 0x3002:  // Ideographic full stop
    case 0xFF61:  // Halfwidth ideographic full stop
    case 0x002C:  // ASCII comma
    case 0xFF0C:  // Fullwidth comma
    case 0x3001:  // Ideographic comma
    case 0xFF64:  // Halfwidth ideographic comma
      return true;
    default:
      return false;
  }
}

bool IsValidDirectCommitChar(const config::Config& config,
                             absl::string_view last_char) {
  return
      (MatchesString(last_char, {".", "．", "。", "｡"}) &&
       (config.direct_commit_key() &
        config::Config::DIRECT_COMMIT_KUTEN)) ||

      (MatchesString(last_char, {",", "，", "、", "､"}) &&
       (config.direct_commit_key() &
        config::Config::DIRECT_COMMIT_TOUTEN)) ||

      (MatchesString(last_char, {"?", "？"}) &&
       (config.direct_commit_key() &
        config::Config::DIRECT_COMMIT_QUESTION_MARK)) ||

      (MatchesString(last_char, {"!", "！"}) &&
       (config.direct_commit_key() &
        config::Config::DIRECT_COMMIT_EXCLAMATION_MARK)) ||

      (MatchesString(last_char, {"(", "（"}) &&
       (config.direct_commit_key() &
        config::Config::DIRECT_COMMIT_OPEN_PARENTHESIS)) ||

      (MatchesString(last_char, {")", "）"}) &&
       (config.direct_commit_key() &
        config::Config::DIRECT_COMMIT_CLOSE_PARENTHESIS)) ||

      (MatchesString(last_char, {"[", "［", "「"}) &&
       (config.direct_commit_key() &
        config::Config::DIRECT_COMMIT_OPEN_BRACKET)) ||

      (MatchesString(last_char, {"]", "］", "」"}) &&
       (config.direct_commit_key() &
        config::Config::DIRECT_COMMIT_CLOSE_BRACKET)) ||

      (MatchesString(last_char, {"・", "･"}) &&
       (config.direct_commit_key() &
        config::Config::DIRECT_COMMIT_MIDDLE_DOT));
}

// Decide from the completed output, irrespective of the physical key or
// number of keystrokes in the rule. A displayed ambiguous result may still
// be replaced by a longer rule. Do not use the optional dimming attribute.
bool ShouldDirectCommitPunctuation(const config::Config& config,
                                   const composer::Composer& composer,
                                   const commands::KeyEvent& key) {
  if (composer.IsShiftAsciiInput() || !config.use_direct_commit() ||
      config.use_auto_conversion() ||
      key.input_style() != commands::KeyEvent::FOLLOW_MODE ||
      key.mode() == commands::HALF_ASCII || key.mode() == commands::FULL_ASCII ||
      composer.GetCursor() != composer.GetLength()) {
    return false;
  }

  const std::string text = composer.GetStringForPreedit();
  absl::string_view body;
  if (!Util::SplitLastChar32(text, &body, nullptr)) return false;
  const absl::string_view last = absl::string_view(text).substr(body.size());
  if (!IsValidDirectCommitChar(config, last) || composer.CanExtendTrailingInput()) {
    return false;
  }

  // Decimal and grouping separators must remain editable.
  char32_t previous;
  return !IsKutenOrToutenChar(last) ||
         !Util::SplitLastChar32(body, nullptr, &previous) ||
         Util::GetScriptType(previous) != Util::NUMBER;
}

}  // namespace

bool Session::CanStartAutoConversion(
    const commands::KeyEvent& key_event) const {
  if (!context_->GetConfig().use_auto_conversion()) {
    return false;
  }

  // Disable if the input comes from non-standard user keyboards, like numpad.
  if (key_event.input_style() != commands::KeyEvent::FOLLOW_MODE) {
    return false;
  }

  // We simply disable the auto conversion feature if the mode is ASCII.
  // We conclude that disabling this feature is better in this situation.
  // TODO(taku): fix the behavior. Converter module needs to be fixed.
  if (key_event.mode() == commands::HALF_ASCII ||
      key_event.mode() == commands::FULL_ASCII) {
    return false;
  }

  // We should NOT check key_string.
  // http://b/issue?id=3217992
  // Auto conversion is not triggered if the composition is empty or
  // only one character, or the cursor is not in the end of the
  // composition.
  const size_t length = context_->composer().GetLength();
  if (length <= 1 || length != context_->composer().GetCursor()) {
    return false;
  }

  const uint32_t key_code = key_event.key_code();
  const std::string preedit = context_->composer().GetStringForPreedit();
  const absl::string_view last_char = Util::Utf8SubString(preedit, length - 1, 1);
  if (last_char.empty()) {
    return false;
  }

  if (!IsValidAutoConversionKey(context_->GetConfig(), key_code, last_char)) {
    return false;
  }

  // Check the previous character of last_character.
  // when |last_prev_char| is number, we don't invoke auto_conversion
  // if the same invoke key is repeated, do not conversion.
  // http://b/issue?id=2932118
  const absl::string_view last_prev_char =
      Util::Utf8SubString(preedit, length - 2, 1);
  if (last_prev_char.empty() || last_prev_char == last_char ||
      Util::NUMBER == Util::GetScriptType(last_prev_char)) {
    return false;
  }
  return true;
}

void Session::UpdateTime() {
  context_->set_last_command_time(Clock::GetAbslTime());
}

void Session::TransformInput(commands::Input* input) {
  if (!input->has_key()) {
    return;
  }

  context_->key_event_transformer().TransformKeyEvent(input->mutable_key());

  if (!input->has_context() || !input->context().vertical_writing()) {
    return;
  }

  VerticalWritingKeyState vertical_key_state = VerticalWritingKeyState::kOther;
  if (context_->state() == ImeContext::COMPOSITION &&
      context_->converter().CheckState(EngineConverterInterface::SUGGESTION)) {
    vertical_key_state = VerticalWritingKeyState::kSuggestion;
  } else if (context_->state() == ImeContext::CONVERSION) {
    vertical_key_state =
        context_->converter().CheckState(EngineConverterInterface::PREDICTION)
            ? VerticalWritingKeyState::kPrediction
            : VerticalWritingKeyState::kConversion;
  }

  TransformVerticalWritingCandidateArrowKey(
      /*vertical_writing=*/true, vertical_key_state,
      context_->GetKeyMapManager(), input->mutable_key());
}

bool Session::SwitchInputFieldType(commands::Command* command) {
  CancelLiveBackspace();
  command->mutable_output()->set_consumed(true);
  context_->mutable_composer()->SetInputFieldType(
      command->input().context().input_field_type());
  Output(command);
  return true;
}

bool Session::HandleIndirectImeOnOff(commands::Command* command) {
  const commands::KeyEvent& key = command->input().key();
  if (!key.has_activated()) {
    return true;
  }
  const ImeContext::State state = context_->state();
  if (state == ImeContext::DIRECT && key.activated()) {
    // Indirect IME On found.
    commands::Command on_command;
    on_command = *command;
    if (!IMEOn(&on_command)) {
      return false;
    }
  } else if (state != ImeContext::DIRECT && !key.activated()) {
    // Indirect IME Off found.
    commands::Command off_command;
    off_command = *command;
    if (!IMEOff(&off_command)) {
      return false;
    }
  }
  return true;
}

bool Session::ImeAction(commands::Command* command) {
  if (context_->state() != ImeContext::PRECOMPOSITION ||
      context_->composer().GetInputFieldType() != commands::Context::NORMAL) {
    return false;
  }

  // ImeAction is triggered when the mobile-specific IME action buttons such as
  // Search, Go, or Next, are tapped. After a user finishes an IME session, they
  // might still perform manual edits using the Backspace key. To sync these
  // edits with the converter, we call CommitContext. Typical use case is the
  // partial-revert on user history training.
  context_->mutable_converter()->CommitContext(context_->composer(),
                                               command->input().context());

  return true;
}

bool Session::CommitRawText(commands::Command* command) {
  if (context_->composer().GetLength() == 0) {
    return false;
  }
  CommitRawTextDirectly(command);
  return true;
}

// TODO(komatsu): delete this function.
composer::Composer* Session::get_internal_composer_only_for_unittest() {
  return context_->mutable_composer();
}

const ImeContext& Session::context() const { return *context_; }

}  // namespace session
}  // namespace mozc

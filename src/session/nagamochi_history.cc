// Copyright 2026. Licensed under the same terms as Mozc.
#include "session/nagamochi_history.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "base/strings/grapheme_boundary.h"
#include "base/util.h"
#include "session/zenz_prompt_builder.h"
#include "session/zenz_text_privacy_analyzer.h"
#include "zenz/nagamochi.h"

namespace mozc::session {
namespace {

constexpr size_t kMaxContext = 40;
constexpr char kReading[] = "\uEE00";
constexpr char kSurface[] = "\uEE01";

bool Safe(std::string_view text, size_t limit = nagamochi::kMaxInputBytes) {
  if (text.size() > limit || !Util::IsValidUtf8(text)) {
    return false;
  }
  for (ConstChar32Iterator it(text); !it.Done(); it.Next()) {
    const char32_t c = it.Get();
    if (c < 0x20 || (c >= 0x7f && c <= 0x9f) ||
        (c >= 0xee00 && c <= 0xeeff) || (c >= 0xd800 && c <= 0xdfff) ||
        c > 0x10ffff) {
      return false;
    }
  }
  // The pinned server parses special tokens inside strings.
  for (const char* special : {"<s>", "</s>", "[UNK]", "[PAD]", "<unk>",
                              "<pad>", "<|endoftext|>"}) {
    if (text.find(special) != std::string_view::npos) return false;
  }
  return true;
}

std::string Normalize(std::string_view text) {
  std::string normalized;
  for (char c : text) {
    if (c == ' ') {
      normalized += "\u3000";
    } else {
      normalized += c;
    }
  }
  return normalized;
}

std::string SurfaceTail(std::string text) {
  constexpr size_t kBudget = nagamochi::kMaxRecordBytes - 1;  // EOS
  auto tail = strings::CompleteSuffix(text, kBudget);
  // Preserve the history policy for isolated Hangul medial/final jamo,
  // including those not attached to a valid L/V/T sequence in the source.
  while (!tail.empty() && tail.size() < text.size()) {
    const char32_t first = Util::Utf8ToCodepoint(tail);
    if (first < 0x1160 || first > 0x11FF) break;
    tail = strings::CompleteSuffix(text, tail.size() - 1);
  }
  text.erase(0, text.size() - tail.size());
  return text;
}

bool ContainsProxy(std::string_view text) {
  return text.find(NagamochiHistory::kProxySurface) != text.npos ||
         text.find(NagamochiHistory::kProxyReading) != text.npos ||
         text.find("キムラ") != text.npos;
}

}  // namespace

bool NagamochiHistory::IsValidReferenceText(std::string_view text) {
  return Safe(text, 4 * kMaxReferenceChars) &&
         Util::CharsLen(text) <= kMaxReferenceChars &&
         !ZenzTextPrivacyAnalyzer()
              .Analyze(text, ZenzTextPrivacyPolicy::kContext)
              .sensitive();
}

void NagamochiHistory::AddReferenceText(std::string_view text,
                                        std::string* prompt) {
  if (text.empty() || prompt->empty() || !IsValidReferenceText(text) ||
      (ContainsProxy(text) && ContainsProxy(*prompt))) {
    return;
  }
  const std::string sample = Normalize(text);
  ConstChar32Iterator it(sample);
  while (!it.Done() && it.Get() == U'\u3000') it.Next();
  if (it.Done()) return;
  constexpr std::string_view kTopic = "\uEE04";
  if (prompt->size() + kTopic.size() + sample.size() >
      nagamochi::kMaxInputBytes) {
    return;
  }
  // EOS is represented by NUL until the scorer encodes the JSON array.
  const size_t eos = prompt->rfind(nagamochi::kBoundary);
  const size_t pos = eos == prompt->npos ? 0 : eos + 1;
  prompt->insert(pos, std::string(kTopic) + sample);
}

bool NagamochiHistory::StartsWithHonorific(std::string_view suffix) {
  return suffix.starts_with("さん") || suffix.starts_with("さま") ||
         suffix.starts_with("ちゃん") || suffix.starts_with("くん");
}

std::string NagamochiHistory::Query(std::string_view reading,
                                    std::string_view left,
                                    std::string_view right) {
  if (reading.empty() || !Safe(reading)) return {};
  std::string query;
  // The model has a second, independent 40-codepoint budget per side.
  // Check both original fields before shortening. Never emit a context
  // marker by itself if the available part contains no complete unit.
  if (!left.empty() && Safe(left)) {
    const size_t n = Util::CharsLen(left);
    const auto selected =
        Util::Utf8SubString(left, n > kMaxContext ? n - kMaxContext : 0);
    const auto whole = strings::CompleteSuffix(left, selected.size());
    if (!whole.empty()) {
      query += "\uEE02";
      query += Normalize(whole);
    }
  }
  if (!right.empty() && Safe(right)) {
    const auto selected = Util::Utf8SubString(right, 0, kMaxContext);
    const auto whole = strings::CompletePrefix(right, selected.size());
    if (!whole.empty()) {
      query += "\uEE07";
      query += Normalize(whole);
    }
  }
  query += kReading;
  query += ZenzPromptBuilder().HiraganaToKatakana(Normalize(reading));
  query += kSurface;
  if (query.size() > nagamochi::kMaxInputBytes) return {};
  return query;
}

uint64_t NagamochiHistory::RecordCommit(
    std::string_view surface, std::string_view reading, bool corrected,
    std::string_view personal_name) {
  if (surface.empty() || (corrected && reading.empty())) return 0;
  // Inspect both complete fields before masking, dropping a reading or
  // shortening anything. A sensitive prefix invalidates the entire record.
  for (const auto text : {surface, reading}) {
    if (!Safe(text, 4 * kMaxCommitChars) ||
        Util::CharsLen(text) > kMaxCommitChars ||
        (!text.empty() && ZenzTextPrivacyAnalyzer()
                              .Analyze(text, ZenzTextPrivacyPolicy::kLiveText)
                              .sensitive())) {
      return 0;
    }
  }

  Kind kind = Kind::kText;
  size_t proxy_suffix_bytes = 0;
  std::string value(surface);
  if (!personal_name.empty()) {
    const size_t offset = surface.find(personal_name);
    if (offset == surface.npos || offset != surface.rfind(personal_name) ||
        !Util::IsScriptType(personal_name, Util::KANJI)) return 0;
    if (personal_name == surface) {
      kind = Kind::kStandaloneName;
    } else {
      if (ContainsProxy(surface) || ContainsProxy(reading)) return 0;
      // Do not teach the model a fictitious correspondence (サクラ → 木村).
      proxy_suffix_bytes =
          Normalize(surface.substr(offset + personal_name.size())).size();
      value.replace(offset, personal_name.size(), kProxySurface);
      kind = Kind::kProxiedText;
      corrected = false;
    }
  }

  // An oversized correction becomes a surface confirmation. Never cut the
  // reading and the spelling independently or split a control token.
  std::string record = Normalize(value);
  size_t surface_offset = 0;
  if (corrected && Util::CharsLen(reading) <= kMaxCorrectionReadingChars &&
      Util::CharsLen(surface) <= kMaxCorrectionSurfaceChars) {
    const auto prefix = Query(reading, {}, {});
    if (!prefix.empty() &&
        prefix.size() + record.size() + 1 <= nagamochi::kMaxRecordBytes) {
      record.insert(0, prefix);
      surface_offset = prefix.size();
    }
  }
  if (record.size() >= nagamochi::kMaxRecordBytes) {
    if (kind == Kind::kStandaloneName) return 0;
    record = SurfaceTail(std::move(record));
    if (record.empty()) return 0;
    if (kind == Kind::kProxiedText && record.find(kProxySurface) == record.npos) {
      // The left edge may have fallen between the two proxy characters.
      if (record.size() > proxy_suffix_bytes) {
        record.erase(0, record.size() - proxy_suffix_bytes);
      }
      kind = Kind::kText;
    }
  }
  record += nagamochi::kBoundary;
  std::string kanji_reading;
  if (kind != Kind::kProxiedText &&
      reading.size() <= nagamochi::kMaxRecordBytes &&
      Util::CharsLen(reading) >= 2 &&
      Util::IsScriptType(reading, Util::HIRAGANA) &&
      Util::IsScriptType(surface, Util::KANJI)) {
    kanji_reading.assign(reading);
  }
  if (kind == Kind::kStandaloneName && kanji_reading.empty()) return 0;
  records_.push_back({++serial_, std::move(record), std::move(kanji_reading),
                      kind, surface_offset});
  if (records_.size() > nagamochi::kMaxRecords) {
    records_.pop_front();
    InvalidateScope();
  }
  return serial_;
}

void NagamochiHistory::Undo(uint64_t id) {
  if (id && !empty() && records_.back().id == id) {
    records_.pop_back();
    InvalidateScope();
  }
}

uint64_t NagamochiHistory::ScopeForPrompt(std::string_view prompt) {
  const size_t end = prompt.rfind(nagamochi::kBoundary);
  if (end == prompt.npos || end + 1 >= prompt.size() ||
      end + 1 > nagamochi::kMaxHistoryBytes) {
    InvalidateScope();
    return 0;
  }
  const std::string_view history = prompt.substr(0, end + 1);
  if (!scope_ || !history.starts_with(prefix_)) {
    // Not a capability or a session ID. Keep epochs distinct across sessions
    // and seed on startup in case a scorer outlives its Mozc server.
    static std::atomic<uint64_t> next{static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count())};
    do {
      scope_ = next.fetch_add(1, std::memory_order_relaxed);
    } while (!scope_);
  }
  prefix_.assign(history);
  return scope_;
}

std::string NagamochiHistory::WithHistory(
    std::string_view query, std::string_view reading,
    std::span<const std::string> conjugating_words,
    std::span<const std::string> noun_words, bool* used_proxy,
    std::string_view reference_text) const {
  if (used_proxy) *used_proxy = false;
  if (query.empty() || query.size() > nagamochi::kMaxInputBytes ||
      query.find(nagamochi::kBoundary) != std::string_view::npos) return {};
  // The sample belongs to this query, never to the reusable history prefix.
  // Reserve its normalized bytes (including the marker) before selecting EOSes.
  std::string tagged;
  if (!reference_text.empty()) {
    tagged.assign(query);
    AddReferenceText(reference_text, &tagged);
  }
  const std::string_view request = tagged.empty() ? query : std::string_view(tagged);
  size_t bytes = 0;
  auto start = records_.end();
  while (start != records_.begin()) {
    auto previous = start - 1;
    const size_t next = bytes + previous->text.size();
    if (next > nagamochi::kMaxHistoryBytes ||
        next + request.size() > nagamochi::kMaxInputBytes) break;
    start = previous;
    bytes = next;
  }
  struct Entry {
    std::string_view correction;
    std::string_view surface;
  };
  std::array<Entry, nagamochi::kMaxRecords> selected;
  size_t count = 0;
  // Filter within the original bounded window. Skipping a collision must
  // never bring an older, previously out-of-budget record back into scope.
  for (; start != records_.end(); ++start) {
    const std::string_view key = start->kanji_reading;
    if (start->kind == Kind::kProxiedText) {
      if (ContainsProxy(query) || ContainsProxy(reading)) continue;
      if (used_proxy) *used_proxy = true;
    }
    bool keep_reading = true;
    if (start->kind == Kind::kStandaloneName) {
      // Only an exact, unique selected noun can use this record. Without
      // an honorific retain context but withhold the spelling correction.
      const size_t pos = reading.find(key);
      if (pos == reading.npos || pos != reading.rfind(key) ||
          std::find(noun_words.begin(), noun_words.end(), key) ==
              noun_words.end()) {
        continue;
      }
      keep_reading = StartsWithHonorific(reading.substr(pos + key.size()));
    } else if (!key.empty() && reading.find(key) != reading.npos &&
               reading.find(key) == reading.rfind(key) &&
               std::any_of(conjugating_words.begin(), conjugating_words.end(),
                           [key](const std::string& word) {
                             return word.size() > key.size() &&
                                    word.find(key) != word.npos;
                           })) {
      continue;
    }
    const std::string_view text = start->text;
    selected[count++] = {keep_reading ? text.substr(0, start->surface_offset)
                                      : std::string_view{},
                         text.substr(start->surface_offset)};
  }

  // Compare the encoded, normalized reading only with the latest eligible
  // correction for that exact reading. Keep all surfaces and the stored
  // records intact so that Undo can restore the previous preference.
  std::string result;
  result.reserve(bytes + request.size());
  for (size_t i = 0; i < count; ++i) {
    auto [correction, surface] = selected[i];
    if (!correction.empty()) {
      for (size_t j = count - 1; j > i; --j) {
        if (selected[j].correction != correction) continue;
        if (selected[j].surface != surface) correction = {};
        break;
      }
    }
    result.append(correction);
    result.append(surface);
  }
  // A sample mentioning the name proxy must not collide with a retained
  // proxy or a literal occurrence in the replayed text.
  if (request.size() != query.size() && ContainsProxy(reference_text) &&
      ContainsProxy(result)) {
    result.append(query);
  } else {
    result.append(request);
  }
  return result;
}

}  // namespace mozc::session

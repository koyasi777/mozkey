// Copyright 2026. Licensed under the same terms as Mozc.
#ifndef MOZC_SESSION_NAGAMOCHI_HISTORY_H_
#define MOZC_SESSION_NAGAMOCHI_HISTORY_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <string>
#include <string_view>

namespace mozc::session {

// Per Session, IME thread only. Never copy this into an undo snapshot, the
// user dictionary or a log. Replay complete records into a fresh RWKV state.
class NagamochiHistory {
 public:
  // Only for inspecting a complete commit. Model input limits are independent.
  static constexpr size_t kMaxCommitChars = 256;
  static constexpr size_t kMaxCorrectionReadingChars = 64;
  static constexpr size_t kMaxCorrectionSurfaceChars = 128;
  // A fixed writing sample is a setting, never a history record.
  static constexpr size_t kMaxReferenceChars = 64;
  static bool IsValidReferenceText(std::string_view text);
  // Add Topic after history selection. Do not evict context or replay a
  // partial example if the complete sample does not fit.
  static void AddReferenceText(std::string_view text, std::string* prompt);

  static bool StartsWithHonorific(std::string_view suffix);
  static constexpr std::string_view kProxyReading = "きむら";
  static constexpr std::string_view kProxySurface = "木村";

  // A confirmation always replays as a surface only. A short reading may
  // also be retained locally to detect collisions with inflecting words.
  uint64_t Record(std::string_view surface, std::string_view correction = {}) {
    return RecordCommit(surface, correction, !correction.empty());
  }
  uint64_t RecordCommit(std::string_view surface, std::string_view reading,
                        bool corrected, std::string_view personal_name = {});
  void Undo(uint64_t id);
  void Clear() { records_.clear(); }
  bool empty() const { return records_.empty(); }

  // A standalone query has no EOS. Invalid input fails closed.
  static std::string Query(std::string_view reading, std::string_view left,
                           std::string_view right);
  std::string WithHistory(
      std::string_view query, std::string_view reading = {},
      std::span<const std::string> conjugating_words = {},
      std::span<const std::string> noun_words = {},
      bool* used_proxy = nullptr) const;

 private:
  enum class Kind { kText, kStandaloneName, kProxiedText };
  struct RecordData {
    uint64_t id;
    std::string text;
    std::string kanji_reading;
    Kind kind;
    size_t surface_offset;
  };
  std::deque<RecordData> records_;
  uint64_t serial_ = 0;
};

}  // namespace mozc::session
#endif  // MOZC_SESSION_NAGAMOCHI_HISTORY_H_

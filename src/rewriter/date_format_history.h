// Date preferences contain only bounded counts of built-in formats.
#ifndef MOZC_REWRITER_DATE_FORMAT_HISTORY_H_
#define MOZC_REWRITER_DATE_FORMAT_HISTORY_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <string_view>

namespace mozc::date_rewriter_internal {

// Persistent indices. Never renumber or reuse a slot in the v1 file.
enum class DateFormat : uint8_t {
  kNone = 0,
  kSlash = 1,
  kSlashHalf = 2,
  kSlashFull = 3,
  kHyphen = 4,
  kWestern = 5,
  kWesternHalf = 6,
  kWesternFull = 7,
  kEra = 8,
  kEraHalf = 9,
  kEraFull = 10,
  kMonthDay = 11,
  kMonthDayHalf = 12,
  kMonthDayFull = 13,
  kShortSlash = 14,
  kWeekday = 15,
  kKanjiWestern = 16,
  kKanjiEra = 17,
  kKanjiMonthDay = 18,
};

class DateFormatHistory {
 public:
  static constexpr size_t kSlots = 19;
  static constexpr size_t kBytes = 2 * kSlots;
  using Counts = std::array<char, kBytes>;

  int Score(DateFormat format, bool vertical) const {
    return counts_[Offset(vertical) + static_cast<size_t>(format)];
  }

  // Decay a busy profile independently so recent preferences can take over.
  bool Record(uint8_t id, bool vertical, uint64_t revert_id) {
    if (id == 0 || id >= kSlots) return false;
    if (revert_id == 0 || revert_id != last_id_) {
      previous_ = counts_;
      last_id_ = revert_id;
    }
    auto first = counts_.begin() + Offset(vertical);
    if (std::accumulate(first, first + kSlots, 0) >= kLimit) {
      for (size_t i = 1; i < kSlots; ++i) first[i] /= 2;
    }
    ++first[id];
    return true;
  }

  // Only the most recent date commit can be restored. A stale undo must
  // never overwrite a more recent choice made in another session.
  bool Revert(uint64_t id) {
    if (id == 0 || id != last_id_) return false;
    counts_ = previous_;
    last_id_ = 0;
    return true;
  }

  void Discard(uint64_t id) {
    if (id == last_id_) last_id_ = 0;
  }

  const Counts& counts() const { return counts_; }

  bool Load(std::string_view bytes) {
    if (bytes.size() != kBytes) return false;
    for (size_t offset : {size_t{0}, kSlots}) {
      if (bytes[offset] != 0) return false;
      int total = 0;
      for (unsigned char value : bytes.substr(offset, kSlots)) total += value;
      if (total > kLimit) return false;
    }
    std::copy(bytes.begin(), bytes.end(), counts_.begin());
    last_id_ = 0;
    return true;
  }

 private:
  static constexpr int kLimit = 16;
  static size_t Offset(bool vertical) { return vertical ? kSlots : 0; }

  Counts counts_{};
  Counts previous_{};
  uint64_t last_id_ = 0;
};

}  // namespace mozc::date_rewriter_internal
#endif  // MOZC_REWRITER_DATE_FORMAT_HISTORY_H_

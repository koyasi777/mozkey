#ifndef MOZC_DICTIONARY_LEXICON_TSV_H_
#define MOZC_DICTIONARY_LEXICON_TSV_H_

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mozc::dictionary {

// Manual restore of our own UTF-8 exports only. Linked dictionaries and
// the other text formats keep their smaller limits.
inline constexpr size_t kMaxRestoreRows = 1000000;
inline constexpr size_t kMaxRestoreBytes = 64 * 1024 * 1024;

// Three columns plus an optional behavior override. No path resolution or watcher here.
class LexiconTsv final {
 public:
  static constexpr size_t kMaxBytes = 8 * 1024 * 1024;
  static constexpr size_t kMaxRows = 100000;
  struct Row {
    std::string_view key;
    std::string_view value;
    std::string_view pos;
    std::string_view mode = {};
  };

  // Consumers write to an unpublished batch. Discard it on any failure.
  using Block = std::function<bool(const std::vector<Row>&)>;
  static constexpr size_t kBlockRows = 512;
  static bool Visit(std::string_view bytes, size_t remaining,
                    const Block& consume);

  // Structural check only. Views borrow bytes until OrdinaryLexicon::Build,
  // which checks UTF-8, POS and inflected forms and copies accepted tokens.
  static std::optional<std::vector<Row>> Split(std::string_view bytes,
                                               size_t remaining);
};

}  // namespace mozc::dictionary

#endif  // MOZC_DICTIONARY_LEXICON_TSV_H_

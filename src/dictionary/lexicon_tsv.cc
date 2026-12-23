#include "dictionary/lexicon_tsv.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "config/local_lexicon_id.h"

namespace mozc::dictionary {
namespace {
constexpr std::string_view kBom = "\xef\xbb\xbf";

bool ValidField(std::string_view s) {
  return !s.empty() && s.size() <= 255 &&
         s.find(kBom) == std::string_view::npos &&
         std::none_of(s.begin(), s.end(), [](unsigned char c) {
           return c < 0x20 || c == 0x7f;
         });
}
}  // namespace

std::optional<std::vector<LexiconTsv::Row>> LexiconTsv::Split(
    std::string_view bytes, size_t remaining) {
  std::vector<Row> result;
  if (!Visit(bytes, remaining, [&](const std::vector<Row>& rows) {
        result.insert(result.end(), rows.begin(), rows.end());
        return true;
      })) return std::nullopt;
  return result;
}

bool LexiconTsv::Visit(std::string_view bytes, size_t remaining,
                       const Block& consume) {
  size_t count = 0;
  if (bytes.size() > kMaxBytes) return false;
  if (bytes.starts_with(kBom)) bytes.remove_prefix(kBom.size());
  std::vector<Row> rows;
  while (!bytes.empty()) {
    if (count >= remaining || count >= kMaxRows) {
      return false;
    }
    const size_t end = bytes.find('\n');
    auto line = bytes.substr(0, end);
    if (end == std::string_view::npos) {
      bytes = {};
    } else {
      bytes.remove_prefix(end + 1);
      if (line.ends_with('\r')) line.remove_suffix(1);
    }
    const size_t first = line.find('\t');
    if (first == std::string_view::npos) return false;
    const size_t second = line.find('\t', first + 1);
    if (second == std::string_view::npos) return false;
    const auto tail = line.substr(second + 1);
    const size_t third = tail.find('\t');
    Row row{line.substr(0, first), line.substr(first + 1, second - first - 1),
            tail.substr(0, third)};
    if (third != std::string_view::npos) {
      row.mode = tail.substr(third + 1);
      if (!config::ValidLexiconMode(row.mode)) return false;
    }
    if (!ValidField(row.key) || !ValidField(row.value) || !ValidField(row.pos)) {
      return false;
    }
    rows.push_back(row);
    ++count;
    if (rows.size() == kBlockRows) {
      if (!consume(rows)) return false;
      rows.clear();
    }
  }
  return rows.empty() || consume(rows);
}

}  // namespace mozc::dictionary

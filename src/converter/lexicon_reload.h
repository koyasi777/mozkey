// Copyright 2026 Mozkey contributors.
#ifndef MOZC_CONVERTER_LEXICON_RELOAD_H_
#define MOZC_CONVERTER_LEXICON_RELOAD_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "dictionary/dictionary_token.h"
#include "dictionary/ordinary_lexicon.h"
#include "dictionary/user_pos.h"

namespace mozc {

// Worker-local. Keep validated originals for independent removal and recovery.
// Exactly one Finish per scan. No reader, publication lock or async tickets.
class LexiconReload final {
 public:
  using Index = std::shared_ptr<const dictionary::OrdinaryLexicon>;
  explicit LexiconReload(const dictionary::UserPos& pos) : pos_(pos) {}

  bool Replace(uint64_t id, std::string bytes, std::string_view mode = "normal",
               std::string_view format = {}, std::string_view charset = {},
               std::string_view missing_pos = {});
  size_t Rows(uint64_t id) const {
    const auto it = sources_.find(id);
    return it == sources_.end() ? 0 : it->second.rows;
  }
  void Remove(uint64_t id);
  bool HasRows(uint64_t id) const { return sources_.contains(id); }
  // False withdraws the entire over-budget set. Next scan must read all IDs.
  [[nodiscard]] bool Finish(Index* published);

 private:
  struct Source {
    std::string bytes;
    std::string mode;
    std::string format;
    std::string charset;
    std::string missing_pos;
    size_t rows = 0;
    size_t forms = 0;
    size_t words = 0;
  };
  const dictionary::UserPos& pos_;
  std::map<uint64_t, Source> sources_;
  bool dirty_ = false;
  bool overflow_ = false;
  size_t bytes_ = 0;
  // Changed sources are already expanded. Keep only one bounded batch.
  std::map<uint64_t, dictionary::OrdinaryLexicon::Batch> prepared_;
  size_t prepared_size_ = 0;
};

}  // namespace mozc
#endif  // MOZC_CONVERTER_LEXICON_RELOAD_H_

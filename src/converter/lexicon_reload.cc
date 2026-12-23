// Copyright 2026 Mozkey contributors.
#include "converter/lexicon_reload.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "config/local_lexicon_id.h"
#include "dictionary/lexicon_tsv.h"
#include "dictionary/dictionary_text.h"
#include "dictionary/user_dictionary_util.h"

namespace mozc {
namespace {
using Lexicon = dictionary::OrdinaryLexicon;
using Tsv = dictionary::LexiconTsv;
using Forms = Lexicon::Batch;

bool ExpandSource(const dictionary::UserPos& pos, const std::string& bytes,
                  std::string_view mode, std::string_view format,
                  std::string_view charset, std::string_view missing_pos,
                  size_t* count, Forms* forms) {
  std::vector<Lexicon::Entry> entries;
  const auto flush = [&] {
    Forms part;
    if (!Lexicon::Expand(pos, entries, &part) ||
        part.size() > Lexicon::kMaxForms - forms->size()) return false;
    if (forms->size() == 0 && forms->words.capacity() == 0)
      *forms = std::move(part);
    else
      forms->Merge(std::move(part));
    return true;
  };
  if (!format.empty()) {
    // Never publish the valid prefix of a damaged file. Keep the approved
    // decoder fixed for the lifetime of this registration.
    if (charset.empty() || !config::KnownDictionaryCharset(charset) ||
        !config::KnownDictionaryFormat(format)) return false;
    if (bytes.empty()) { *count = 0; return true; }
    // Expand directly into this scan's unpublished batch. Comments and
    // entry protos live for at most one block, even with 100,000 rows.
    const auto expand = [&](const std::vector<dictionary::FileWord>& words) {
      entries.clear();
      entries.reserve(words.size());
      for (const auto& word : words) {
        const auto& e = word.entry;
        entries.push_back({e.key(), e.value(),
            dictionary::UserPos::GetStringPosType(user_dictionary::GrammarOf(e)),
            Lexicon::kWordCost, word.mode(), true, e.locale()});
      }
      return flush();
    };
    const auto parsed = dictionary::ParseDictionaryText(bytes, format, charset, mode, expand, missing_pos);
    if (!parsed.complete()) return false;
    *count = parsed.accepted;
    return true;
  }
  *count = 0;
  // Count rows without materializing a second full array. Reserve for
  // homogeneous three-column word lists only, never for rule-only sources.
  if (!bytes.empty() && mode != "suppress" && mode != "suggest") {
    const size_t lines = std::count(bytes.begin(), bytes.end(), '\n') +
                         (bytes.back() != '\n');
    if (lines > Tsv::kMaxRows) return false;
    if (lines > Tsv::kBlockRows &&
        static_cast<size_t>(std::count(bytes.begin(), bytes.end(), '\t')) == 2 * lines)
      forms->words.reserve(lines);
  }
  return Tsv::Visit(bytes, Tsv::kMaxRows, [&](const std::vector<Tsv::Row>& rows) {
    *count += rows.size();
    entries.clear();
    entries.reserve(rows.size());
    for (const auto& row : rows) {
      entries.push_back({row.key, row.value, row.pos, Lexicon::kWordCost,
                         row.mode.empty() ? mode : row.mode});
    }
    return flush();
  });
}
}  // namespace

bool LexiconReload::Replace(uint64_t id, std::string bytes, std::string_view mode,
                            std::string_view format, std::string_view charset,
                            std::string_view missing_pos) {
  if (!missing_pos.empty() && format != "mozc") return false;
  if (!config::ValidLexiconMode(mode) || format.empty() != charset.empty())
    return false;
  if (id == 0 || bytes.size() > Tsv::kMaxBytes ||
      (!sources_.contains(id) && sources_.size() >= config::kMaxLocalLexicons)) {
    return false;
  }
  const auto it = sources_.find(id);
  if (it != sources_.end() && it->second.mode == mode &&
      it->second.format == format && it->second.charset == charset &&
      it->second.missing_pos == missing_pos && it->second.bytes == bytes) return true;
  Forms tokens;
  size_t rows;
  if (!ExpandSource(pos_, bytes, mode, format, charset, missing_pos, &rows, &tokens)) return false;
  Remove(id);
  if (tokens.size() == 0) return true;
  dirty_ = true;
  // At most one old and one new batch during a simultaneous shrink/grow.
  // Each source is visited once per scan. No partial set on overflow.
  if (bytes_ + bytes.size() > 2 * Tsv::kMaxBytes ||
      tokens.size() > Lexicon::kMaxForms - prepared_size_) {
    overflow_ = true;
    return true;
  }
  bytes_ += bytes.size();
  prepared_size_ += tokens.size();
  sources_.emplace(id, Source{std::move(bytes), std::string(mode),
                              std::string(format), std::string(charset),
                              std::string(missing_pos), rows, tokens.size(),
                              tokens.words.size()});
  prepared_.emplace(id, std::move(tokens));
  return true;
}

void LexiconReload::Remove(uint64_t id) {
  auto it = sources_.find(id);
  if (it == sources_.end()) return;
  bytes_ -= it->second.bytes.size();
  if (prepared_.erase(id)) prepared_size_ -= it->second.forms;
  sources_.erase(it);
  dirty_ = true;
}

bool LexiconReload::Finish(Index* published) {
  if (!dirty_) return true;
  dirty_ = false;
  size_t rows = 0, forms = 0, words = 0;
  for (const auto& item : sources_) {
    rows += item.second.rows;
    forms += item.second.forms;
    words += item.second.words;
  }
  const auto withdraw = [&] {
    published->reset();
    prepared_.clear();
    sources_.clear();
    bytes_ = prepared_size_ = 0;
    overflow_ = false;
    return false;
  };
  if (overflow_ || bytes_ > Tsv::kMaxBytes || rows > Tsv::kMaxRows ||
      forms > Lexicon::kMaxForms) return withdraw();

  Forms all;
  for (const auto& [id, source] : sources_) {
    Forms part;
    if (auto it = prepared_.find(id); it != prepared_.end()) {
      part = std::move(it->second);
    } else {
      size_t count;
      if (!ExpandSource(pos_, source.bytes, source.mode, source.format,
                        source.charset, source.missing_pos, &count, &part)) return withdraw();
    }
    if (all.size() == 0) {
      all = std::move(part);
      all.words.reserve(words);
    } else {
      all.Merge(std::move(part));
    }
  }
  prepared_.clear();
  prepared_size_ = 0;
  *published = Lexicon::FromBatch(std::move(all));
  return true;
}
}  // namespace mozc

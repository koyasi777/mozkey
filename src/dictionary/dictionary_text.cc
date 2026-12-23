// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "dictionary/dictionary_text.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <tuple>
#include <string>
#include <string_view>
#include <utility>

#include "config/local_lexicon_id.h"
#include "dictionary/lexicon_tsv.h"
#include "dictionary/user_dictionary_importer.h"
#include "dictionary/user_dictionary_util.h"
#include "dictionary/user_pos.h"
#include "dictionary/dictionary_encoding.h"

namespace mozc::dictionary {
namespace {
namespace ud = ::mozc::user_dictionary;
using Pos = ud::UserDictionary;
using Policy = ud::EntryPolicy;

std::string_view Detect(std::string_view first) {
  if (first == kMozkeyHeader) return "mozkey";
  switch (ud::GuessIMEType(first)) {
    case ud::MOZC: return "mozc";
    case ud::MSIME: return "msime";
    case ud::ATOK: return "atok";
    case ud::KOTOERI: return "kotoeri";
    case ud::GBOARD_V1: return "gboard";
    default: return {};
  }
}

ud::IMEType Ime(std::string_view format) {
  if (format == "msime") return ud::MSIME;
  if (format == "atok") return ud::ATOK;
  if (format == "kotoeri") return ud::KOTOERI;
  if (format == "gboard") return ud::GBOARD_V1;
  return ud::MOZC;
}

bool ApplyMode(std::string_view override_mode, std::string_view fallback,
               FileWord* word) {
  auto& entry = word->entry;
  if (ud::SpecialPos(entry.pos()) || entry.contextual()) {
    word->explicit_mode = true;
  } else {
    word->explicit_mode = !override_mode.empty();
    const std::string_view mode = word->explicit_mode ? override_mode : fallback;
    word->pin = mode == "pin";
    const Policy policy = mode == "normal" ? Policy::kContext :
                          mode == "suggest" ? Policy::kSuggest :
                          mode == "expand" ? Policy::kExpand :
                          mode == "suppress" ? Policy::kSuppress : Policy::kPersonal;
    ud::SetPolicy(policy, entry.pos(), &entry);
  }
  return ud::ValidateEntry(entry).ok();
}

bool ParseWord(std::string& line, std::string_view format,
               std::string_view fallback, FileWord* word) {
  const auto type = Ime(format);
  const int tabs = static_cast<int>(std::count(line.begin(), line.end(), '\t'));
  std::string override_mode;
  if (format == "legacy" || format == "mozkey") {
    const int last = format == "legacy" ? 3 : 4;
    if (tabs < 2 || tabs > last) return false;
    if (tabs == last) {
      const auto at = line.rfind('\t');
      override_mode = line.substr(at + 1);
      if (!config::ValidLexiconMode(override_mode)) return false;
      line.resize(at);
    }
  } else if (type == ud::MOZC && tabs >= 4 &&
             (tabs != 4 || !line.ends_with("\tmozkey:context"))) {
    return false;
  } else if (type == ud::KOTOERI && (line.front() != '"' || line.back() != '"')) {
    return false;
  }
  if (type == ud::KOTOERI) {
    // The legacy CSV splitter is intentionally permissive. A linked file
    // must not silently discard a truncated or extra field.
    int fields = 0;
    size_t at = 0;
    while (at < line.size()) {
      while (at < line.size() && line[at] == ' ') ++at;
      if (at >= line.size() || line[at++] != '"') return false;
      ++fields;
      for (;;) {
        at = line.find('"', at);
        if (at == std::string::npos) return false;
        ++at;
        if (at == line.size() || line[at] != '"') break;
        ++at;
      }
      while (at < line.size() && line[at] == ' ') ++at;
      if (at < line.size() && line[at++] != ',') return false;
    }
    if (fields < 3 || fields > 4) return false;
  }
  ud::RawEntry raw;
  if (!ud::ParseTextColumns(type, line, &raw)) return false;
  auto& entry = word->entry;
  if (format == "legacy" || format == "mozkey") {
    if (format == "mozkey") {
      const auto colon = raw.pos.find(':');
      if (colon != std::string::npos) {
        if (colon + 1 == raw.pos.size()) return false;
        entry.set_locale(raw.pos.substr(colon + 1));
        raw.pos.resize(colon);
      }
    }
    auto grammar = UserPos::ToPosType(raw.pos);
    if (!Pos::PosType_IsValid(grammar) || ud::SpecialPos(grammar)) return false;
    entry.set_pos(grammar);
    entry.set_key(ud::NormalizeReading(raw.key));
    entry.set_value(raw.value);
    if (!raw.comment.empty()) entry.set_comment(raw.comment);
  } else if (!ud::ConvertEntry(raw, &entry)) {
    return false;
  }
  return ApplyMode(override_mode, fallback, word);
}
std::string_view EntryMode(const Pos::Entry& entry) {
  switch (ud::PolicyOf(entry)) {
    case Policy::kPersonal: return "prefer";
    case Policy::kContext: return "normal";
    case Policy::kSuggest: return "suggest";
    case Policy::kExpand: return "expand";
    case Policy::kSuppress: return "suppress";
    default: return {};
  }
}

}  // namespace

std::string_view FileWord::mode() const {
  return pin ? std::string_view("pin") : EntryMode(entry);
}

std::string MozkeyLine(const Pos::Entry& entry) {
  const auto pos = UserPos::GetStringPosType(ud::GrammarOf(entry));
  if (pos.empty() || !ud::ValidateEntry(entry).ok() ||
      entry.locale().find_first_of("\t\r\n") != std::string::npos ||
      entry.locale().find('\0') != std::string::npos) return {};
  std::string line = entry.key() + "\t" + entry.value() + "\t";
  line.append(pos.data(), pos.size());
  if (!entry.locale().empty()) line += ":" + entry.locale();
  line += "\t" + entry.comment() + "\t";
  line.append(EntryMode(entry));
  line.push_back('\n');
  return line;
}

std::vector<size_t> SelectImportRows(const DictionaryText& data,
                                     const Pos* target) {
  std::vector<size_t> rows;
  rows.reserve(data.words.size());
  const bool native = data.format == "mozkey";
  const bool restore = native && !target &&
      std::none_of(data.words.begin(), data.words.end(),
                   [](const FileWord& w) { return w.pin; });
  // The v1 writer never emits shared pins. For an unmodified export, even
  // identical rows and their order are data. Appending remains idempotent.
  using Key = std::tuple<std::string, std::string_view, int, std::string_view,
                         bool, int, std::string_view>;
  const auto key = [native](const Pos::Entry& e) -> Key {
    return {ud::NormalizeReading(e.key()), e.value(), e.pos(), e.locale(),
            e.contextual(), native ? static_cast<int>(ud::GrammarOf(e)) : 0,
            native ? std::string_view(e.comment()) : std::string_view()};
  };
  // Pin requests may not turn a skipped duplicate into a shared setting.
  // Only create the extra guard for files that explicitly request pins.
  const bool pins = native && !restore &&
      std::any_of(data.words.begin(), data.words.end(),
                  [](const FileWord& w) { return w.pin; });
  std::set<Key> seen, prior;
  const auto insert = [&](const Pos::Entry& e, bool pin) {
    auto id = key(e);
    if (pins) {
      auto coarse = id;
      std::get<5>(coarse) = 0;
      std::get<6>(coarse) = std::string_view();
      if (!prior.insert(std::move(coarse)).second && pin) return false;
    }
    return seen.insert(std::move(id)).second;
  };
  if (target) {
    for (const auto& entry : target->entries()) insert(entry, false);
  }
  for (size_t i = 0; i < data.words.size(); ++i) {
    if (restore || insert(data.words[i].entry, data.words[i].pin)) {
      rows.push_back(i);
    }
  }
  return rows;
}

bool CanRestoreExport(const Pos& dictionary, bool crlf) {
  if (dictionary.entries().empty() ||
      static_cast<size_t>(dictionary.entries_size()) > kMaxRestoreRows)
    return false;
  size_t size = kMozkeyHeader.size() + 1 + crlf;
  for (const auto& entry : dictionary.entries()) {
    auto line = MozkeyLine(entry);
    if (line.empty() || line.size() > 16385 ||
        !IsValidDecodedDictionaryText(line)) {
      return false;
    }
    size += line.size() + crlf;
    if (size > kMaxRestoreBytes) return false;
    const std::string original = line;
    line.pop_back();
    FileWord parsed;
    if (!ParseWord(line, "mozkey", "normal", &parsed) ||
        MozkeyLine(parsed.entry) != original) return false;
  }
  return true;
}

DictionaryText PreviewProfileLexicon(std::string_view bytes,
                                      std::string_view mode) {
  DictionaryText data;
  data.format = "legacy";
  data.charset = "utf8";
  if (bytes.size() > LexiconTsv::kMaxBytes) {
    data.error = DictionaryText::kLimit;
    return data;
  }
  // This reader has no comment syntax. In particular, '#' is a valid
  // first byte of a reading. Validate structure with the worker's reader.
  const auto append = [&](const std::vector<LexiconTsv::Row>& rows) {
    for (const auto& row : rows) {
      FileWord word;
      word.line = data.words.size() + 1;
      const auto grammar = UserPos::ToPosType(row.pos);
      if (!Pos::PosType_IsValid(grammar) || ud::SpecialPos(grammar)) {
        data.first_bad_line = word.line;
        return false;
      }
      word.entry.set_pos(grammar);
      word.entry.set_key(ud::NormalizeReading(row.key));
      word.entry.set_value(std::string(row.value));
      if (!ApplyMode(row.mode, mode, &word)) {
        data.first_bad_line = word.line;
        return false;
      }
      data.words.push_back(std::move(word));
    }
    return true;
  };
  if (!config::ValidLexiconMode(mode) ||
      !LexiconTsv::Visit(bytes, LexiconTsv::kMaxRows, append)) {
    data.words.clear();
    data.error = DictionaryText::kFormat;
  } else if (data.words.empty()) {
    data.error = DictionaryText::kEmpty;
  } else {
    data.accepted = data.words.size();
  }
  return data;
}

DictionaryText ParseDictionaryText(std::string_view bytes, std::string_view format,
                                   std::string_view charset, std::string_view mode,
                                   const WordBlock& consume, std::string_view missing_pos,
                                   bool manual_import) {
  DictionaryText result;
  using Text = DictionaryText;
  const auto reject = [&](Text::Error error) {
    result.words.clear();
    result.error = error;
    return std::move(result);
  };
  if (bytes.empty()) return reject(Text::kEmpty);
  const bool restore = manual_import && (format.empty() || format == "mozkey") &&
      (charset.empty() || charset == "utf8") && bytes.starts_with(kMozkeyHeader) &&
      bytes.size() > kMozkeyHeader.size() &&
      (bytes[kMozkeyHeader.size()] == '\r' || bytes[kMozkeyHeader.size()] == '\n');
  const size_t max_rows = restore ? kMaxRestoreRows : LexiconTsv::kMaxRows;
  if (bytes.size() > (restore ? kMaxRestoreBytes : LexiconTsv::kMaxBytes))
    return reject(Text::kLimit);
  if (!config::ValidLexiconMode(mode)) return reject(Text::kFormat);
  if (!missing_pos.empty()) {
    const auto pos = UserPos::ToPosType(missing_pos);
    if (!Pos::PosType_IsValid(pos) || ud::SpecialPos(pos)) return reject(Text::kFormat);
  }
  std::string text;
  result.charset = charset;
  if (!DecodeDictionaryBytes(bytes, &result.charset, &text)) return reject(Text::kEncoding);
  ud::StringTextLineIterator lines(text);
  std::string line;
  size_t number = 0;
  while (lines.Next(&line)) {
    ++number;
    if (number > 2 * max_rows) return reject(Text::kLimit);
    if (line.empty()) continue;
    if (line.size() > 16384)
      return reject(Text::kLimit);
    if (result.format.empty()) {
      if (format.empty() && line.starts_with("//")) continue;
      const auto detected = Detect(line);
      result.format = format.empty() ? detected : format;
      if (!config::KnownDictionaryFormat(result.format) ||
          (result.format == "mozkey") != (line == kMozkeyHeader) ||
          (line.starts_with("# Mozkey User Dictionary") && line != kMozkeyHeader) ||
          (!detected.empty() && detected != "mozc" && detected != result.format) ||
          ((line.starts_with("!Microsoft") || line.starts_with("!!")) && detected.empty()))
        return reject(Text::kFormat);
    }
    const auto type = Ime(result.format);
    if (((type == ud::MSIME || type == ud::ATOK) && line.front() == '!') ||
        ((type == ud::MOZC || type == ud::GBOARD_V1) && line.front() == '#' &&
         (result.format != "mozkey" || line.find('\t') == std::string::npos)) ||
        (type == ud::KOTOERI && line.starts_with("//"))) continue;
    if (format.empty() && result.format == "mozc" &&
        std::count(line.begin(), line.end(), '\t') == 3 &&
        config::ValidLexiconMode(std::string_view(line).substr(line.rfind('\t') + 1))) {
      result.first_bad_line = number;
      return reject(Text::kAmbiguous);
    }
    if (result.accepted + result.skipped >= max_rows)
      return reject(Text::kLimit);
    // Only opt-in Mozc TSV. Vendor, legacy and headered formats retain their
    // own column contracts. Never repair a non-empty unknown POS.
    bool filled = false;
    if (result.format == "mozc" && !missing_pos.empty()) {
      const auto first = line.find('\t');
      if (first != std::string::npos) {
        const auto second = line.find('\t', first + 1);
        if (second == std::string::npos) {
          line.push_back('\t');
          line.append(missing_pos);
          filled = true;
        } else if (second + 1 == line.size() || line[second + 1] == '\t') {
          line.insert(second + 1, missing_pos);
          filled = true;
        }
      }
    }
    FileWord word;
    word.line = number;
    if (!ParseWord(line, result.format, mode, &word)) {
      if (!result.skipped++) result.first_bad_line = number;
      if (manual_import && result.format == "mozkey")
        return reject(Text::kFormat);  // No partially restored native exports.
      continue;
    }
    result.words.push_back(std::move(word));
    ++result.accepted;
    if (filled) ++result.supplied_pos;
    if (consume && result.words.size() == LexiconTsv::kBlockRows) {
      if (!consume(result.words)) return reject(Text::kFormat);
      result.words.clear();
    }
  }
  if (consume && !result.words.empty()) {
    if (!consume(result.words)) return reject(Text::kFormat);
    result.words.clear();
  }
  if (result.accepted == 0) result.error = Text::kEmpty;
  return result;
}
}  // namespace mozc::dictionary

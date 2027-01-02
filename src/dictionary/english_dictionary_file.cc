// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "dictionary/english_dictionary_file.h"

#include <charconv>
#include <cstddef>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "absl/container/flat_hash_set.h"
#include "absl/strings/match.h"
#include "base/strings/unicode.h"
#include "composer/english_input_exceptions.h"
#include "dictionary/local_lexicon_file.h"
#include "protocol/config.pb.h"

namespace mozc::dictionary {
namespace {

using Entry = config::Config::EnglishInputException;
using Problem = EnglishDictionaryFile::Problem;

EnglishDictionaryFile Failure(Problem problem, size_t line = 0) {
  EnglishDictionaryFile result;
  result.problem = problem;
  result.line = line;
  return result;
}

// Parse into a private batch. Every error discards even a valid prefix.
class Parser final {
 public:
  explicit Parser(std::string_view bytes) : rest_(bytes) {}

  EnglishDictionaryFile Parse(bool json) {
    if (!(json ? Json() : Tsv())) return Failure(problem_, line_);
    if (output_.entries.empty()) return Failure(Problem::kEmpty);
    return std::move(output_);
  }

 private:
  bool Fail(Problem problem) {
    problem_ = problem;
    return false;
  }

  bool Add(Entry rule) {
    if (output_.entries.size() >= kMaxEnglishFileEntries) {
      return Fail(Problem::kLimit);
    }
    if (!composer::EnglishInputExceptions::IsValidEntry(rule)) {
      return Fail(Problem::kInvalid);
    }
    if (!seen_.insert(rule.input()).second) return Fail(Problem::kDuplicate);
    output_.entries.push_back(std::move(rule));
    return true;
  }

  static bool SetMode(std::string_view mode, Entry* rule) {
    if (mode != "auto" && mode != "candidate") return false;
    rule->set_behavior(mode == "auto" ? Entry::AUTO_ASCII
                                      : Entry::CANDIDATE_ONLY);
    return true;
  }

  bool Tsv() {
    for (; !rest_.empty(); ++line_) {
      const size_t end = rest_.find('\n');
      std::string_view line = rest_.substr(0, end);
      rest_.remove_prefix(end == rest_.npos ? rest_.size() : end + 1);
      if (line.ends_with('\r')) line.remove_suffix(1);
      if (line_ == 1) {
        if (line != "input\tpreferred\tmode\tenabled") return false;
        continue;
      }
      if (line.empty()) continue;
      std::string_view fields[3];
      for (auto& field : fields) {
        const size_t tab = line.find('\t');
        if (tab == line.npos) return false;
        field = line.substr(0, tab);
        line.remove_prefix(tab + 1);
      }
      Entry rule;
      if (!SetMode(fields[2], &rule) || (line != "true" && line != "false")) {
        return false;
      }
      if (fields[0].size() > 64 || fields[1].size() > 128) {
        return Fail(Problem::kInvalid);
      }
      rule.set_input(std::string(fields[0]));
      rule.set_preferred(std::string(fields[1]));
      rule.set_enabled(line == "true");
      if (!Add(std::move(rule))) return false;
    }
    return true;
  }

  // Only the fixed JSON v1 grammar is accepted. No recursive parsing, generic
  // object tree, implicit conversions, unknown fields or duplicate keys.
  void Space() {
    while (!rest_.empty()) {
      const char c = rest_.front();
      if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
      if (c == '\n') ++line_;
      rest_.remove_prefix(1);
    }
  }

  bool Take(std::string_view token) {
    Space();
    if (!rest_.starts_with(token)) return false;
    rest_.remove_prefix(token.size());
    return true;
  }

  bool String(std::string* out) {
    if (!Take("\"")) return false;
    out->clear();
    while (!rest_.empty()) {
      char c = rest_.front();
      rest_.remove_prefix(1);
      if (c == '"') return true;
      if (c == '\\') {
        if (rest_.empty()) return false;
        c = rest_.front();
        rest_.remove_prefix(1);
        if (c == 'u') {
          if (rest_.size() < 4) return false;
          unsigned int code;
          const char* end = rest_.data() + 4;
          auto [ptr, ec] = std::from_chars(rest_.data(), end, code, 16);
          if (ec != std::errc() || ptr != end) return false;
          rest_.remove_prefix(4);
          if (code < 0x20 || code > 0x7e) return Fail(Problem::kInvalid);
          c = static_cast<char>(code);
        } else if (c != '\\' && c != '/' && c != '"') {
          return false;  // Other escapes encode disallowed control characters.
        }
      }
      if (c < 0x20 || c > 0x7e || out->size() >= 128) {
        return Fail(Problem::kInvalid);
      }
      out->push_back(c);
    }
    return false;
  }

  bool Rule() {
    if (!Take("{")) return false;
    Entry rule;
    std::string key, value;
    for (int i = 0; i < 4; ++i) {
      if (i && !Take(",")) return false;
      if (!String(&key) || !Take(":")) return false;
      if (key == "input" && !rule.has_input()) {
        if (!String(&value)) return false;
        rule.set_input(value);
      } else if (key == "preferred" && !rule.has_preferred()) {
        if (!String(&value)) return false;
        rule.set_preferred(value);
      } else if (key == "mode" && !rule.has_behavior()) {
        if (!String(&value) || !SetMode(value, &rule)) return false;
      } else if (key == "enabled" && !rule.has_enabled()) {
        const bool enabled = Take("true");
        if (!enabled && !Take("false")) return false;
        rule.set_enabled(enabled);
      } else {
        return false;
      }
    }
    return Take("}") && Add(std::move(rule));
  }

  bool Json() {
    if (!Take("{")) return false;
    bool version = false, rules = false;
    std::string key;
    for (int i = 0; i < 2; ++i) {
      if (i && !Take(",")) return false;
      if (!String(&key) || !Take(":")) return false;
      if (key == "schema_version" && !version) {
        if (!Take("1")) return false;
        version = true;
      } else if (key == "rules" && !rules) {
        if (!Take("[")) return false;
        if (!Take("]")) {
          do {
            if (!Rule()) return false;
          } while (Take(","));
          if (!Take("]")) return false;
        }
        rules = true;
      } else {
        return false;
      }
    }
    if (!Take("}")) return false;
    Space();
    return rest_.empty();
  }

  std::string_view rest_;
  size_t line_ = 1;
  Problem problem_ = Problem::kFormat;
  absl::flat_hash_set<std::string> seen_;
  EnglishDictionaryFile output_;
};

}  // namespace

EnglishDictionaryFile ParseEnglishDictionaryFile(std::string_view bytes,
                                                 bool json) {
  if (bytes.size() > kMaxEnglishFileBytes) return Failure(Problem::kLimit);
  if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
  if (bytes.empty()) return Failure(Problem::kEmpty);
  if (!strings::IsValidUtf8(bytes)) {
    size_t line = 1;
    for (;;) {
      const size_t end = bytes.find('\n');
      if (end == bytes.npos || !strings::IsValidUtf8(bytes.substr(0, end))) {
        return Failure(Problem::kEncoding, line);
      }
      bytes.remove_prefix(end + 1);
      ++line;
    }
  }
  return Parser(bytes).Parse(json);
}

EnglishDictionaryFile ReadEnglishDictionaryFile(
    const std::string& path, const LocalLexiconFile::Stamp* previous) {
  if (path.empty() || path.size() > 4096 || !strings::IsValidUtf8(path)) {
    return Failure(Problem::kFile);
  }
  const bool json = absl::EndsWithIgnoreCase(path, ".json");
  if (!json && !absl::EndsWithIgnoreCase(path, ".tsv")) {
    return Failure(Problem::kFormat);
  }
  LocalLexiconFile file =
      ReadDictionaryFile(path, previous, DictionaryFileUse::kEnglish);
  EnglishDictionaryFile result;
  result.stamp = file.stamp;
  switch (file.state) {
    case LocalLexiconFile::kUnchanged:
      result.unchanged = true;
      break;
    case LocalLexiconFile::kRead:
      result = ParseEnglishDictionaryFile(file.bytes, json);
      result.stamp = file.stamp;
      result.complete = true;
      if (result.problem == Problem::kNone)
        result.bytes = std::move(file.bytes);
      break;
    case LocalLexiconFile::kTooLarge:
      result.problem = Problem::kLimit;
      break;
    case LocalLexiconFile::kRetry:
      result.problem = Problem::kChanged;
      break;
    case LocalLexiconFile::kRevoked:
      result.problem = Problem::kFile;
      break;
  }
  return result;
}

}  // namespace mozc::dictionary

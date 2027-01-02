// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_DICTIONARY_ENGLISH_DICTIONARY_FILE_H_
#define MOZC_DICTIONARY_ENGLISH_DICTIONARY_FILE_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "dictionary/local_lexicon_file.h"
#include "protocol/config.pb.h"

namespace mozc::dictionary {

inline constexpr size_t kMaxEnglishFileEntries = 4096;

// A linked file is accepted in its entirety. Errors never contain file paths,
// input text or partially parsed rules. Line numbers are 1-based, 0 if absent.
struct EnglishDictionaryFile {
  enum class Problem {
    kNone,
    kFile,
    kChanged,
    kEncoding,
    kFormat,
    kLimit,
    kDuplicate,
    kInvalid,
    kEmpty,
  };
  Problem problem = Problem::kNone;
  size_t line = 0;
  std::vector<config::Config::EnglishInputException> entries;
  // Read only. An unchanged stamp means the worker can keep its snapshot.
  bool unchanged = false;
  // A complete, stable read can have a deterministic parse error. Neither
  // a short read nor a transient I/O error may be cached by its stamp.
  bool complete = false;
  LocalLexiconFile::Stamp stamp = {};
  std::string bytes;  // Only populated by a successful full read.
};

EnglishDictionaryFile ParseEnglishDictionaryFile(std::string_view bytes,
                                                 bool json);

EnglishDictionaryFile ReadEnglishDictionaryFile(
    const std::string& path, const LocalLexiconFile::Stamp* previous = nullptr);

}  // namespace mozc::dictionary
#endif  // MOZC_DICTIONARY_ENGLISH_DICTIONARY_FILE_H_

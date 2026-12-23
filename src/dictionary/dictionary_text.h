// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_DICTIONARY_DICTIONARY_TEXT_H_
#define MOZC_DICTIONARY_DICTIONARY_TEXT_H_

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "protocol/user_dictionary_storage.pb.h"

namespace mozc::dictionary {

// Owned only while decoding, previewing or importing. No comment or path
// enters a conversion token, a model request or a history record.
struct FileWord {
  user_dictionary::UserDictionary::Entry entry;
  size_t line = 0;
  bool explicit_mode = false;
  bool pin = false;
  std::string_view mode() const;
};

inline constexpr std::string_view kMozkeyHeader = "# Mozkey User Dictionary v1";
// Preserve the underlying word policy. Shared pins are separate preferences.
std::string MozkeyLine(const user_dictionary::UserDictionary::Entry& entry);

struct DictionaryText {
  std::string format;
  std::string charset;
  std::vector<FileWord> words;
  size_t accepted = 0;
  size_t skipped = 0;
  size_t supplied_pos = 0;
  size_t first_bad_line = 0;
  enum Error { kNone, kLimit, kEncoding, kFormat, kAmbiguous, kEmpty };
  Error error = kNone;
  bool complete() const { return error == kNone && skipped == 0 && accepted != 0; }
};

// For the original profile-relative lexicon-<id>.tsv reader only.
// Explicitly linked dictionaries keep their registered decoder.
DictionaryText PreviewProfileLexicon(std::string_view bytes,
                                      std::string_view mode);

// Row indices in original order. A null target means a new dictionary.
std::vector<size_t> SelectImportRows(
    const DictionaryText& data, const user_dictionary::UserDictionary* target);
bool CanRestoreExport(const user_dictionary::UserDictionary& dictionary,
                      bool crlf);

// Empty format/charset means detect now. A watch always passes the explicit
// pair approved in the preview. Only a manual import may accept skipped rows.
// A worker can consume blocks of at most 512 entries instead of retaining
// proto objects for the whole file. Discard all blocks on any error.
using WordBlock = std::function<bool(const std::vector<FileWord>&)>;
DictionaryText ParseDictionaryText(std::string_view bytes, std::string_view format,
                                   std::string_view charset, std::string_view mode,
                                   const WordBlock& consume = {},
                                   std::string_view missing_pos = {},
                                   bool manual_import = false);

}  // namespace mozc::dictionary
#endif  // MOZC_DICTIONARY_DICTIONARY_TEXT_H_

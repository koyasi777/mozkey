// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_DICTIONARY_DICTIONARY_ENCODING_H_
#define MOZC_DICTIONARY_DICTIONARY_ENCODING_H_

#include <string>
#include <string_view>

namespace mozc::dictionary {
// Validate the payload after removal of the optional file signature.
bool IsValidDecodedDictionaryText(std::string_view text);

// An empty code selects BOM, valid UTF-8, then Shift_JIS. On success
// code holds the resolved encoding. Never call this on the lookup path.
bool DecodeDictionaryBytes(std::string_view raw, std::string* code,
                           std::string* text);
}  // namespace mozc::dictionary
#endif  // MOZC_DICTIONARY_DICTIONARY_ENCODING_H_

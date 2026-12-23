// Copyright 2026 Mozkey contributors.
#ifndef MOZC_CONFIG_LOCAL_LEXICON_ID_H_
#define MOZC_CONFIG_LOCAL_LEXICON_ID_H_

#include <algorithm>
#include <array>
#include <string_view>

namespace mozc::config {
// Stable wire and TSV names. No numeric costs, POS IDs or flags from files.
inline constexpr std::array<std::string_view, 6> kLexiconModes = {
    "normal", "prefer", "pin", "suggest", "expand", "suppress"};
inline bool ValidLexiconMode(std::string_view mode) {
  return std::find(kLexiconModes.begin(), kLexiconModes.end(), mode) !=
         kLexiconModes.end();
}

inline bool KnownDictionaryFormat(std::string_view format) {
  return format == "mozkey" || format == "legacy" || format == "mozc" ||
         format == "msime" || format == "atok" || format == "kotoeri" ||
         format == "gboard";
}

inline bool KnownDictionaryCharset(std::string_view charset) {
  return charset == "utf8" || charset == "utf16" || charset == "sjis";
}

inline constexpr int kMaxLocalLexicons = 16;
inline bool ValidLocalLexiconId(std::string_view id) {
  return !id.empty() && id.size() <= 48 &&
         std::all_of(id.begin(), id.end(), [](unsigned char c) {
           return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_';
         });
}
}  // namespace mozc::config
#endif  // MOZC_CONFIG_LOCAL_LEXICON_ID_H_

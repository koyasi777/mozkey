// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "dictionary/dictionary_encoding.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "base/strings/unicode.h"
#include "base/util.h"
#include "gui/base/encoding_util.h"

namespace mozc::dictionary {
namespace {
constexpr std::string_view kBom = "\xef\xbb\xbf";

bool Decode16(std::string_view in, std::string* out) {
  if (in.size() % 2) return false;
  const bool be = in.starts_with("\xfe\xff");
  if (be || in.starts_with("\xff\xfe")) in.remove_prefix(2);
  const auto read = [&]() {
    const auto hi = static_cast<uint8_t>(in[be ? 0 : 1]);
    const auto lo = static_cast<uint8_t>(in[be ? 1 : 0]);
    in.remove_prefix(2);
    return static_cast<char32_t>((hi << 8) | lo);
  };
  while (!in.empty()) {
    char32_t c = read();
    if (c == 0) return false;
    if (c >= 0xd800 && c <= 0xdfff) {
      if (c >= 0xdc00 || in.empty()) return false;
      const auto low = read();
      if (low < 0xdc00 || low > 0xdfff) return false;
      c = 0x10000 + (c - 0xd800) * 1024 + low - 0xdc00;
    }
    Util::CodepointToUtf8Append(c, out);
  }
  return true;
}

}  // namespace

bool IsValidDecodedDictionaryText(std::string_view text) {
  return strings::IsValidUtf8(text) && text.find('\0') == text.npos &&
         text.find(kBom) == text.npos;
}

bool DecodeDictionaryBytes(std::string_view raw, std::string* code, std::string* text) {
  text->clear();
  const bool bom16 = raw.starts_with("\xff\xfe") || raw.starts_with("\xfe\xff");
  if (code->empty()) {
    if (bom16) *code = "utf16";
    else if (raw.starts_with(kBom) || strings::IsValidUtf8(raw)) *code = "utf8";
    else *code = "sjis";
  }
  if (bom16 && *code != "utf16") return false;
  if (raw.starts_with(kBom) && *code != "utf8") return false;
  if (*code == "utf16") {
    if (!Decode16(raw, text)) return false;
  } else if (*code == "utf8") {
    if (raw.starts_with(kBom)) raw.remove_prefix(3);
    text->assign(raw);
  } else if (*code == "sjis") {
    if (raw.find('\0') != raw.npos) return false;
    *text = EncodingUtil::SjisToUtf8(raw);
    if (!raw.empty() && text->empty()) return false;
  } else {
    return false;
  }
  return IsValidDecodedDictionaryText(*text);
}
}  // namespace mozc::dictionary

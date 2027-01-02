// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/evidence.h"

#include <algorithm>
#include <cmath>
#include <string_view>

#include "base/japanese_util.h"
#include "base/util.h"

namespace mozc::mitsume {
namespace {
bool Kana(char32_t c) {
  return (c >= 0x3041 && c <= 0x3096) || c == 0x30fc;
}
}  // namespace

bool ValidReading(std::string_view text, const Literals& literals) {
  if (text.empty() || text.size() > kMaxReading * 4 ||
      !Util::IsValidUtf8(text) || Util::CharsLen(text) > kMaxReading)
    return false;
  // Allow one short quantity inside a kana reading, e.g. くるま1だい.
  // Don't submit a number on its own, at the cursor, or in an identifier.
  const auto chars = Util::Utf8ToUtf32(text);
  auto next = literals.begin();
  bool has_kana = false;
  size_t digits = 0;
  for (size_t i = 0; i < chars.size(); ++i) {
    if (next != literals.end() && next->start == i) {
      // Keys are folded ASCII, so each key byte occupies one reading
      // position. Check against the actual query before skipping a range.
      const auto& key = next->key;
      const auto& value = next->value;
      if (key.empty() || key.size() > chars.size() - i ||
          value.size() > 4 * key.size() || !Util::IsValidUtf8(value) ||
          Util::CharsLen(value) != key.size() ||
          japanese_util::FullWidthAsciiToHalfWidthAscii(value) != key)
        return false;
      for (size_t j = 0; j < key.size(); ++j) {
        const unsigned char c = key[j];
        if (c < 0x20 || c > 0x7e || chars[i + j] != c) return false;
      }
      i += key.size() - 1;
      ++next;
      continue;
    }
    const char32_t ch = chars[i];
    if (Kana(ch)) {
      has_kana = true;
      continue;
    }
    const bool narrow = ch >= U'0' && ch <= U'9';
    if (!narrow && (ch < U'０' || ch > U'９')) return false;
    if (i == 0 || i + 1 == chars.size() || ++digits > 3) return false;
    if (digits == 1 && !Kana(chars[i - 1])) return false;
    if (digits > 1) {
      const char32_t zero = narrow ? U'0' : U'０';
      if (chars[i - 1] < zero || chars[i - 1] > zero + 9) return false;
    }
    // Check the original neighbors. Removing literals first could turn
    // a digit adjacent to an identifier into a valid quantity.
    if (next != literals.end() && next->start == i + 1) return false;
  }
  return has_kana && next == literals.end();
}

bool ValidLeftContext(std::string_view text) {
  return text.size() <= kMaxLeftContext * 4 && Util::IsValidUtf8(text) &&
         Util::CharsLen(text) <= kMaxLeftContext &&
         text.find('\0') == std::string_view::npos;
}

std::u32string AsciiSpelling(std::string_view text) {
  std::u32string spelling;
  for (char32_t c : Util::Utf8ToUtf32(text)) {
    if ((c >= 0x20 && c <= 0x7e) || (c >= 0xff01 && c <= 0xff5e) ||
        c == 0x3000) {
      spelling.push_back(c);
    }
  }
  return spelling;
}

bool ValidSurfaces(const std::vector<std::string>& surfaces,
                   const Literals& literals) {
  if (surfaces.size() < 2 || surfaces.size() > kMaxPaths) return false;
  std::u32string spelling;
  for (auto it = surfaces.begin(); it != surfaces.end(); ++it) {
    if (it->empty() || it->size() > 4 * kMaxReading ||
        !Util::IsValidUtf8(*it) || Util::CharsLen(*it) > kMaxReading ||
        it->find_first_of("\0\r\n", 0, 3) != std::string::npos ||
        std::find(surfaces.begin(), it, *it) != it)
      return false;
    if (literals.empty()) continue;
    // Defense in depth at the transport boundary. The ranker separately
    // validates exact reading offsets against the native segments.
    size_t pos = 0;
    for (const auto& literal : literals) {
      pos = it->find(literal.value, pos);
      if (pos == std::string::npos) return false;
      pos += literal.value.size();
    }
    if (it == surfaces.begin()) {
      spelling = AsciiSpelling(*it);
    } else if (AsciiSpelling(*it) != spelling) {
      return false;
    }
  }
  return true;
}

bool Evidence::Matches(std::string_view key,
                       const std::vector<std::string>& expected) const {
  return reading == key && surfaces == expected &&
         scores.size() == surfaces.size() &&
         std::all_of(scores.begin(), scores.end(),
                     [](double x) { return std::isfinite(x); });
}
}  // namespace mozc::mitsume

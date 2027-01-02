// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/evidence.h"

#include <algorithm>
#include <cmath>
#include <string_view>

#include "base/util.h"

namespace mozc::mitsume {
bool ValidReading(std::string_view text) {
  if (text.empty() || text.size() > kMaxReading * 4 ||
      !Util::IsValidUtf8(text) || Util::CharsLen(text) > kMaxReading)
    return false;
  // Allow one short quantity inside a kana reading, e.g. くるま1だい.
  // Don't submit a number on its own, at the cursor, or in an identifier.
  const auto chars = Util::Utf8ToUtf32(text);
  size_t digits = 0;
  for (size_t i = 0; i < chars.size(); ++i) {
    const char32_t ch = chars[i];
    if ((ch >= 0x3041 && ch <= 0x3096) || ch == 0x30fc) continue;
    const bool narrow = ch >= U'0' && ch <= U'9';
    if (!narrow && (ch < U'０' || ch > U'９')) return false;
    if (i == 0 || i + 1 == chars.size() || ++digits > 3) return false;
    if (digits > 1) {
      const char32_t zero = narrow ? U'0' : U'０';
      if (chars[i - 1] < zero || chars[i - 1] > zero + 9) return false;
    }
  }
  return true;
}

bool ValidLeftContext(std::string_view text) {
  return text.size() <= kMaxLeftContext * 4 && Util::IsValidUtf8(text) &&
         Util::CharsLen(text) <= kMaxLeftContext &&
         text.find('\0') == std::string_view::npos;
}

bool ValidSurfaces(const std::vector<std::string>& surfaces) {
  if (surfaces.size() < 2 || surfaces.size() > kMaxPaths) return false;
  for (auto it = surfaces.begin(); it != surfaces.end(); ++it) {
    if (it->empty() || it->size() > 4 * kMaxReading ||
        !Util::IsValidUtf8(*it) || Util::CharsLen(*it) > kMaxReading ||
        it->find_first_of("\0\r\n", 0, 3) != std::string::npos ||
        std::find(surfaces.begin(), it, *it) != it)
      return false;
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

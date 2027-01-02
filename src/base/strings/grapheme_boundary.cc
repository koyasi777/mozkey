// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "base/strings/grapheme_boundary.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string_view>

#include "base/strings/unicode.h"

namespace mozc::strings {
namespace {

enum class Gcb : uint8_t {
  kOther, kCR, kLF, kControl, kExtend, kZWJ, kRegionalIndicator,
  kPrepend, kSpacingMark, kL, kV, kT, kLV, kLVT,
};
enum class Incb : uint8_t { kNone, kExtend, kLinker, kConsonant };

struct Properties {
  Gcb gcb = Gcb::kOther;
  Incb incb = Incb::kNone;
  bool pictograph = false;
};

struct Interval {
  char32_t first;
  char32_t last;
  Properties properties;
};

#include "base/strings/grapheme_data.inc"

Properties Lookup(char32_t c) {
  // Common ASCII, hiragana, katakana and unified ideographs. The kana
  // combining marks U+3099/U+309A must still go through the property table.
  if ((0x20 <= c && c <= 0x7E) || (0x3041 <= c && c <= 0x3096) ||
      (0x30A0 <= c && c <= 0x30FF) || (0x4E00 <= c && c <= 0x9FFF)) {
    return {};
  }
  if (0xAC00 <= c && c <= 0xD7A3) {
    return {((c - 0xAC00) % 28 == 0) ? Gcb::kLV : Gcb::kLVT};
  }
  const auto* it = std::lower_bound(
      std::begin(kIntervals), std::end(kIntervals), c,
      [](const Interval& r, char32_t cp) { return r.last < cp; });
  return it != std::end(kIntervals) && it->first <= c ? it->properties
                                                       : Properties{};
}

Properties Pop(std::string_view& before) {
  // Only called with a nonempty, validated UTF-8 prefix.
  size_t start = before.size() - 1;
  while ((before[start] & 0xC0) == 0x80) --start;
  const auto cp = Utf8AsChars32(before.substr(start)).front();
  before = before.substr(0, start);
  return Lookup(cp);
}

bool IsControl(Gcb g) {
  return g == Gcb::kControl || g == Gcb::kCR || g == Gcb::kLF;
}

// GB9c. A linker must occur between two consonants. Scan exactly the
// contiguous InCB run, even when it crosses a fixed-size context budget.
bool InConjunct(std::string_view before) {
  bool linker = false;
  while (!before.empty()) {
    switch (Pop(before).incb) {
      case Incb::kExtend:
        break;
      case Incb::kLinker:
        linker = true;
        break;
      case Incb::kConsonant:
        return linker;
      case Incb::kNone:
        return false;
    }
  }
  return false;
}

}  // namespace

bool IsGraphemeBoundary(std::string_view text, size_t offset) {
  // GB1, GB2. Byte offsets inside a code point never qualify.
  if (offset == 0 || offset == text.size()) return true;
  if (offset > text.size() || (text[offset] & 0xC0) == 0x80) return false;
  return IsGraphemeBoundaryBetween(text.substr(0, offset), text.substr(offset));
}

bool IsGraphemeBoundaryBetween(std::string_view prefix, std::string_view suffix) {
  using enum Gcb;
  if (prefix.empty() || suffix.empty()) return true;
  auto before = prefix;
  const Properties left = Pop(before);
  const Properties right = Lookup(Utf8AsChars32(suffix).front());
  const Gcb a = left.gcb;
  const Gcb b = right.gcb;

  // GB3–GB5 take precedence even over extending marks.
  if (a == kCR && b == kLF) return false;
  if (IsControl(a) || IsControl(b)) return true;
  // GB6–GB8. Hangul syllable sequences.
  if (a == kL && (b == kL || b == kV || b == kLV || b == kLVT)) return false;
  if ((a == kLV || a == kV) && (b == kV || b == kT)) return false;
  if ((a == kLVT || a == kT) && b == kT) return false;
  // GB9, GB9a, GB9b, GB9c.
  if (b == kExtend || b == kZWJ || b == kSpacingMark || a == kPrepend) {
    return false;
  }
  if (right.incb == Incb::kConsonant && InConjunct(prefix)) {
    return false;
  }
  // GB11. Only a pictographic ZWJ sequence joins the next pictograph.
  if (a == kZWJ && right.pictograph) {
    while (!before.empty()) {
      const auto p = Pop(before);
      if (p.gcb != kExtend) return !p.pictograph;
    }
  }
  // GB12, GB13. Regional indicators pair from the start of each run.
  if (a == kRegionalIndicator && b == kRegionalIndicator) {
    bool odd = true;
    while (!before.empty() && Pop(before).gcb == kRegionalIndicator) {
      odd = !odd;
    }
    return !odd;
  }
  return true;  // GB999
}

std::string_view CompletePrefix(std::string_view text, size_t max_bytes) {
  if (text.size() <= max_bytes) return text;
  size_t cut = max_bytes;
  while (!IsGraphemeBoundary(text, cut)) --cut;
  return text.substr(0, cut);
}

std::string_view CompleteSuffix(std::string_view text, size_t max_bytes) {
  if (text.size() <= max_bytes) return text;
  size_t cut = text.size() - max_bytes;
  while (!IsGraphemeBoundary(text, cut)) ++cut;
  return text.substr(cut);
}

}  // namespace mozc::strings

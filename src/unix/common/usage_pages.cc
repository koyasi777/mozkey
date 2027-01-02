// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/common/usage_pages.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "base/strings/grapheme_boundary.h"
#include "base/strings/unicode.h"
#include "unix/common/japanese_break.h"

namespace mozc::unix_frontend {
namespace {

struct Gloss {
  // Views live only while formatting the local, validated line. Pages
  // and preview own their strings after formatting is complete.
  std::vector<std::string_view> parts;
  std::vector<size_t> headings;
};

enum class Numbering { kNone, kAscii, kWide, kCircled };

// Match a complete grapheme for each digit. A keycap, a variation selector
// or an inline number must never turn example text into a navigation key.
struct Marker {
  Numbering style = Numbering::kNone;
  std::string digits;
  size_t text = 0;
};

bool Blank(std::string_view cluster) {
  return cluster == " " || cluster == "　";
}

Marker ReadMarker(const std::vector<std::string_view>& parts, size_t pos) {
  const auto single = [](std::string_view part) -> char32_t {
    const auto chars = Utf8AsChars32(part);
    return ++chars.begin() == chars.end() ? chars.front() : 0;
  };
  const char32_t first = single(parts[pos]);
  if (first >= U'①' && first <= U'⑳') {
    ++pos;
    if (pos < parts.size() && Blank(parts[pos])) ++pos;
    return {Numbering::kCircled, std::to_string(first - U'①' + 1), pos};
  }
  const bool wide = first >= U'０' && first <= U'９';
  const char32_t zero = wide ? U'０' : U'0';
  std::string digits;
  while (pos < parts.size()) {
    const char32_t c = single(parts[pos]);
    if (c < zero || c > zero + 9) break;
    digits.push_back(static_cast<char>('0' + (c - zero)));
    ++pos;
  }
  if (digits.empty() || pos + 1 >= parts.size() ||
      parts[pos] != (wide ? "．" : ".") || !Blank(parts[pos + 1])) {
    return {};
  }
  return {wide ? Numbering::kWide : Numbering::kAscii, digits, pos + 2};
}

bool HasText(const std::vector<std::string_view>& parts, size_t pos) {
  return pos < parts.size() && !Blank(parts[pos]) && parts[pos] != "\n";
}

// Only line-initial, consecutive senses in one notation enable navigation.
// Preserve the dictionary's original notation in every displayed string.
Gloss SplitGloss(std::string_view line, size_t body, size_t limit) {
  Gloss gloss;
  size_t start = 0;
  for (size_t end = 1; end <= line.size(); ++end) {
    if (!strings::IsGraphemeBoundary(line.substr(start), end - start)) continue;
    if (start == body || (start > body && line[start - 1] == '\n')) {
      gloss.headings.push_back(gloss.parts.size());
    }
    gloss.parts.emplace_back(line.substr(start, end - start));
    if (gloss.parts.size() == limit) break;
    start = end;
  }
  Numbering style = Numbering::kNone;
  size_t count = 0;
  for (const size_t pos : gloss.headings) {
    const Marker marker = ReadMarker(gloss.parts, pos);
    if (marker.style == Numbering::kNone) continue;
    if ((count && marker.style != style) ||
        marker.digits != std::to_string(count + 1) ||
        !HasText(gloss.parts, marker.text)) {
      count = 0;
      break;
    }
    style = marker.style;
    gloss.headings[count++] = pos;
  }
  gloss.headings.resize(count >= 2 ? count : 0);
  return gloss;
}

// Keep a marker together with its explanation even in unnumbered glosses.
size_t SenseTextStart(const std::vector<std::string_view>& parts, size_t pos) {
  if (pos && !Blank(parts[pos - 1])) return pos;
  const auto marker = ReadMarker(parts, pos);
  return marker.style != Numbering::kNone && HasText(parts, marker.text)
             ? marker.text : pos;
}

constexpr size_t kUsageWidth = 32;

// Prefer a new sense, sentence or clause in the second half of a page. Avoid
// separating brackets or placing punctuation at the start of the next page
// where possible. Always advance, even for runs of punctuation.
size_t UsagePageEnd(const std::vector<std::string_view>& parts, size_t start,
                    size_t limit) {
  if (limit - start <= kUsageWidth) return limit;
  size_t end = start + kUsageWidth;
  int best = -1;
  // Scan forward so a marker straddling the lower bound is still recognized.
  for (size_t i = start; i <= start + kUsageWidth; ++i) {
    const size_t text = SenseTextStart(parts, i);
    if (text != i) {
      if (i >= start + kUsageWidth / 2) {
        end = i;
        best = 3;
      }
      i = text;
      continue;
    }
    if (i < start + kUsageWidth / 2) continue;
    const auto first = [&](size_t pos) {
      return Utf8AsChars32(parts[pos]).front();
    };
    const auto prev = first(i - 1);
    const auto next = first(i);
    if (!japanese_break::Allowed(prev, next) ||
        japanese_break::Contains(japanese_break::kPauses, next) ||
        japanese_break::NumericTriple(first(i - 2), prev, next) ||
        (i + 1 < limit && japanese_break::NumericTriple(prev, next, first(i + 1)))) {
      continue;
    }
    const int score = japanese_break::After(prev);
    if (score >= best) {
      end = i;
      best = score;
    }
  }
  return end;
}

void SplitUsage(const Gloss& gloss, UsagePages& usage) {
  size_t start = 0;
  const auto append_until = [&](size_t limit) {
    while (start < limit) {
      const size_t end = UsagePageEnd(gloss.parts, start, limit);
      auto& page = usage.text.emplace_back();
      while (start < end) page += gloss.parts[start++];
    }
  };
  for (const size_t heading : gloss.headings) {
    // Keep a short headword or introductory note on the first page. Give
    // every subsequent sense its own start, even when two fit on a page.
    if (heading >= kUsageWidth / 2 || !usage.headings.empty()) {
      append_until(heading);
    }
    usage.headings.push_back(static_cast<int>(usage.text.size()));
  }
  append_until(gloss.parts.size());
}

}  // namespace

bool IsUsageText(std::string_view title, std::string_view description) {
  constexpr size_t kMaxUsageBytes = 4096;
  if (description.empty() || title.size() > kMaxUsageBytes ||
      description.size() > kMaxUsageBytes - title.size()) {
    return false;
  }
  for (const auto field : {title, description}) {
    if (!strings::IsValidUtf8(field)) return false;
    for (char32_t c : Utf8AsChars32(field)) {
      if (c == 0 || c == 0x061c || c == 0x200e || c == 0x200f ||
          (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069)) {
        return false;
      }
    }
  }
  return true;
}

std::string FormatUsage(std::string_view title, std::string_view surface,
                        std::string_view description, UsagePages* pages) {
  if (pages) *pages = {};
  // Limit allocation before copying or splitting untrusted dictionary text.
  // Keep the headword when it differs from the inflected surface. Validate
  // fields separately so a broken sequence can never span their boundary.
  if (!IsUsageText(title, description)) return {};
  std::string line;
  auto append = [&](std::string_view field) {
    for (char32_t c : Utf8AsChars32(field)) {
      // Native panels have one line. Map C0/C1, DEL and line/paragraph
      // separators to spaces, preserving dictionary punctuation and joiners.
      // Preserve LF only until SplitGloss has located dictionary headings.
      if ((c < 0x20 && c != U'\n') || (c >= 0x7f && c <= 0x9f) ||
          c == 0x2028 || c == 0x2029) {
        c = U' ';
      }
      strings::StrAppendChar32(&line, c);
    }
  };
  if (!title.empty() && title != surface) {
    append(title);
    line += "  ";
  }
  const size_t body = line.size();
  append(description);
  constexpr size_t kPreview = 48;
  // Only the first excess cluster is needed to decide on the ellipsis.
  // Scan the full line for validation above, even for preview-only calls.
  const auto gloss = SplitGloss(line, body, pages ? line.size() : kPreview + 1);
  // Newlines identify senses during segmentation. In-place substitution
  // preserves all view offsets and makes the panel a single line.
  std::replace(line.begin(), line.end(), '\n', ' ');
  std::string preview;
  for (size_t i = 0; i < std::min(kPreview, gloss.parts.size()); ++i) {
    preview += gloss.parts[i];
  }
  if (gloss.parts.size() > kPreview) preview += "…";
  if (pages) SplitUsage(gloss, *pages);
  return preview;
}

}  // namespace mozc::unix_frontend

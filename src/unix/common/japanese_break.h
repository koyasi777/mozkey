// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_COMMON_JAPANESE_BREAK_H_
#define MOZC_UNIX_COMMON_JAPANESE_BREAK_H_

#include <string_view>

namespace mozc::unix_frontend::japanese_break {

// Local preferences for a forced break between two already shaped units.
// Never split a cluster or discard text when no preferred break fits.
inline constexpr std::u32string_view kOpening = U"「『（【〈《〔［｛｢〖〘〚〝‘“([{";
inline constexpr std::u32string_view kClosing = U"」』）】〉》〕］｝｣〗〙〛〞〟’”)]}";
inline constexpr std::u32string_view kStops = U"。．！？!?｡";
inline constexpr std::u32string_view kPauses = U"、，；：,;: 　､・･";

constexpr bool Contains(std::u32string_view set, char32_t c) {
  return set.find(c) != set.npos;
}

constexpr bool AttachesToPrevious(char32_t c) {
  // A small subset of JLREQ cl-09..11, plus halfwidth kana. Prefer
  // keeping the entire mora or iteration with the preceding character.
  constexpr std::u32string_view kAttached =
      U"々〻ゝゞヽヾーｰぁぃぅぇぉっゃゅょゎゕゖァィゥェォッャュョヮヵヶ"
      U"ｧｨｩｪｫｯｬｭｮﾞﾟㇰㇱㇲㇳㇴㇵㇶㇷㇸㇹㇺㇻㇼㇽㇾㇿ";
  return kAttached.find(c) != kAttached.npos;
}

constexpr bool IsDigit(char32_t c) {
  return (c >= U'0' && c <= U'9') || (c >= U'０' && c <= U'９');
}

// Keep the separators in amounts, dates and times with their digits,
// without changing the role of sentence punctuation outside numbers.
constexpr bool NumericTriple(char32_t left, char32_t mid, char32_t right) {
  return IsDigit(left) && Contains(U".．,，:：/／", mid) && IsDigit(right);
}

constexpr bool Allowed(char32_t prev, char32_t next) {
  // Keep prices and percentages together when a different break fits.
  // A forced break is still possible for runs longer than a page/column.
  if (IsDigit(next) && (IsDigit(prev) || Contains(U"¥￥$＄", prev))) {
    return false;
  }
  if (IsDigit(prev) && Contains(U"%％‰", next)) return false;
  return !Contains(kOpening, prev) && !Contains(kClosing, next) &&
         !Contains(kStops, next) &&
         !Contains(U"、，；：,;:､・･", next) && !AttachesToPrevious(next) &&
         !(prev == next && (next == U'…' || next == U'―'));
}

// Prefer a completed sentence over a shorter pause in a gloss.
constexpr int After(char32_t c) {
  if (Contains(kStops, c)) return 2;
  return Contains(kPauses, c) || Contains(kClosing, c) ? 1 : 0;
}

}  // namespace mozc::unix_frontend::japanese_break
#endif  // MOZC_UNIX_COMMON_JAPANESE_BREAK_H_

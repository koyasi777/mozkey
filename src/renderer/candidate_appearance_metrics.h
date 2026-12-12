#ifndef MOZC_RENDERER_CANDIDATE_APPEARANCE_METRICS_H_
#define MOZC_RENDERER_CANDIDATE_APPEARANCE_METRICS_H_

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mozc::renderer::candidate_appearance {

// Refined v7 metrics in logical pixels at 96 DPI. Native renderers scale
// them for the target monitor; settings previews use logical coordinates.
inline constexpr int kInformationMarkerThickness = 3;
inline constexpr int kInformationMarkerTrailingGap = 4;
inline constexpr int kInformationMarkerTextGap = 2;
inline constexpr int kInformationMarkerCrossInset = 2;
inline constexpr int kFooterSeparatorHeight = 1;
inline constexpr int kHorizontalConversionPadding = 4;
inline constexpr int kBodyEdgePadding = 3;
inline constexpr int kCompactBodyEdgePadding = 1;
inline constexpr int kFooterHorizontalPadding = 4;
inline constexpr int kFooterVerticalPadding = 2;
inline constexpr int kScrollbarInset = 1;
inline constexpr int kScrollbarExtraWidth = 2;
inline constexpr int kScrollbarMinimumVisibleWidth = 4;
inline constexpr double kFrameContrast = 1.7;
inline constexpr double kFooterSeparatorContrast = 1.5;
inline constexpr double kScrollbarThumbContrast = 3.0;
inline constexpr int kAccentGutter = 8;
inline constexpr int kSelectionRadius = 6;
inline constexpr int kSelectionHorizontalInset = 2;
inline constexpr int kSelectionVerticalInset = 1;
inline constexpr int kSelectionAccentMargin = 2;
inline constexpr int kSelectionAccentThickness = 3;
inline constexpr int kSelectionTextGap = 1;
inline constexpr double kSelectionAccentContrast = 4.0;
inline constexpr double kSelectionOutlineContrast = 3.0;
inline constexpr double kFooterLabelFontScale = 0.80;

// Standard conversion density is independently calibrated for each writing
// direction. The user adjustment is still shared and relative to that baseline.
inline constexpr int kHorizontalCandidateStandardAdjustment = -2;
inline constexpr int kVerticalCandidateStandardAdjustment = 1;
inline constexpr int CandidateStandardSpacingAdjustment(bool vertical,
                                                         bool conversion) {
  if (!conversion) return 0;
  return vertical ? kVerticalCandidateStandardAdjustment
                  : kHorizontalCandidateStandardAdjustment;
}

inline constexpr int kMinSpacingAdjustment = -4;
inline constexpr int kMaxSpacingAdjustment = 8;
inline constexpr uint32_t kDefaultCustomSelectionColor = 0x929ba3;

enum class SelectionMode { kAccent = 0, kBackground = 1, kOutline = 2 };

inline constexpr SelectionMode NormalizeSelectionMode(int value) {
  switch (value) {
    case 1:
      return SelectionMode::kBackground;
    case 2:
      return SelectionMode::kOutline;
    default:
      return SelectionMode::kAccent;
  }
}

inline constexpr int ClampSpacingAdjustment(int value) {
  return std::clamp(value, kMinSpacingAdjustment, kMaxSpacingAdjustment);
}

// Base padding is already in the caller's drawing units. Only the signed
// user adjustment is DPI-scaled here. Keep a small text/outline clearance.
inline int AdjustCandidateSpacing(int base_padding, int adjustment,
                                  double dpi_scale, SelectionMode mode,
                                  int standard_adjustment = 0) {
  const int delta = static_cast<int>(std::lround(
      (standard_adjustment + ClampSpacingAdjustment(adjustment)) * dpi_scale));
  const int stroke = std::max(1, static_cast<int>(std::lround(dpi_scale)));
  const int minimum = mode == SelectionMode::kOutline ? 2 * stroke : 0;
  return std::max(minimum, base_padding + delta);
}

// Without an accent gutter, keep horizontal text inside the rounded selection.
// Round each metric independently, as the native drawing path does.
inline int CandidateSelectionHorizontalPadding(int base_padding,
                                               double dpi_scale,
                                               SelectionMode mode) {
  if (mode == SelectionMode::kAccent) {
    return base_padding;
  }
  const int inset = static_cast<int>(std::lround(kSelectionHorizontalInset * dpi_scale));
  const int stroke = mode == SelectionMode::kOutline
      ? std::max(1, static_cast<int>(std::lround(dpi_scale))) : 0;
  return std::max(base_padding, inset + stroke);
}

}  // namespace mozc::renderer::candidate_appearance

#endif  // MOZC_RENDERER_CANDIDATE_APPEARANCE_METRICS_H_

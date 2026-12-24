#ifndef MOZC_RENDERER_CANDIDATE_SELECTION_LAYOUT_H_
#define MOZC_RENDERER_CANDIDATE_SELECTION_LAYOUT_H_

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "base/coordinates.h"
#include "renderer/candidate_appearance_metrics.h"

namespace mozc::renderer::candidate_appearance {

struct CandidateSelectionGeometry {
  Rect background;
  Rect accent;
  int radius = 0;
};

// Shift the accent after sizing it. Compact rows must retain their original
// thickness even when the DPI-rounded gutter barely fits the marker.
inline void ExtendHorizontalSelection(CandidateSelectionGeometry& selection,
                                      double dpi_scale) {
  if (selection.background.IsRectEmpty()) return;
  const int extension =
      static_cast<int>(std::lround(kSelectionLeftExtension * dpi_scale));
  selection.background.origin.x -= extension;
  selection.background.size.width += extension;
  if (!selection.accent.IsRectEmpty()) {
    selection.accent.origin.x -= extension;
  }
}

// Geometry only. The caller supplies a body rectangle and the first text
// boundary along the writing direction. Never extend into neighboring cards,
// text, the scrollbar or the footer. The input is in physical pixels.
inline CandidateSelectionGeometry MakeCandidateSelectionGeometry(
    const Rect& body, bool vertical, int leading_content_start,
    int horizontal_inset, int vertical_inset, int accent_margin,
    int accent_thickness, int text_gap, int preferred_radius) {
  CandidateSelectionGeometry result;
  if (body.IsRectEmpty()) {
    return result;
  }
  result.background = body;
  result.background.DeflateRect(
      std::clamp(horizontal_inset, 0, (body.Width() - 1) / 2),
      std::clamp(vertical_inset, 0, (body.Height() - 1) / 2));
  const Rect& bg = result.background;
  result.radius = std::clamp(preferred_radius, 0,
                             std::min(bg.Width(), bg.Height()) / 2);
  const int leading = vertical ? bg.Top() : bg.Left();
  const int extent = vertical ? bg.Height() : bg.Width();
  const int cross_extent = vertical ? bg.Width() : bg.Height();
  const int content_offset = std::clamp(leading_content_start, leading,
                                       leading + extent) - leading;
  const int margin = std::clamp(accent_margin, 0, extent);
  const int available = std::max(0, content_offset - margin) -
                        std::clamp(text_gap, 0, extent);
  const int thickness = std::min(available, accent_thickness);
  if (thickness <= 0 || cross_extent < 4) {
    return result;
  }
  // Round the symmetric end margins, not the length. The accent and
  // background then have exactly the same center for odd and even extents.
  // A margin of 20% at each end gives approximately 60% accent coverage.
  const int cross_offset = cross_extent / 5 + (cross_extent % 5 >= 3);
  const int length = cross_extent - 2 * cross_offset;
  // Keep the accent in the straight part of the rounded edge, including
  // when a narrow column or a large corner radius is requested.
  result.radius = std::min(result.radius, cross_offset);
  result.accent = vertical
      ? Rect(bg.Left() + cross_offset, bg.Top() + margin, length, thickness)
      : Rect(bg.Left() + margin, bg.Top() + cross_offset, thickness, length);
  return result;
}

// Paint a filled outer shape, then a filled inset shape. This avoids native
// pen alignment differences and keeps the outline wholly inside selection.
inline CandidateSelectionGeometry MakeCandidateSelectionInterior(
    const CandidateSelectionGeometry& outer, int stroke) {
  CandidateSelectionGeometry result;
  if (outer.background.IsRectEmpty()) return result;
  const int inset = std::clamp(stroke, 0,
      (std::min(outer.background.Width(), outer.background.Height()) - 1) / 2);
  result.background = outer.background;
  result.background.DeflateRect(inset, inset);
  result.radius = std::max(0, outer.radius - inset);
  return result;
}

// Colors are packed as 0xRRGGBB, independent of the native drawing API.
inline double SelectionLinearChannel(uint32_t channel) {
  const double value = static_cast<double>(channel) / 255.0;
  return value <= 0.04045 ? value / 12.92
                         : std::pow((value + 0.055) / 1.055, 2.4);
}

inline double SelectionLuminance(uint32_t rgb) {
  return 0.2126 * SelectionLinearChannel((rgb >> 16) & 0xff) +
         0.7152 * SelectionLinearChannel((rgb >> 8) & 0xff) +
         0.0722 * SelectionLinearChannel(rgb & 0xff);
}

inline double SelectionContrast(double a, double b) {
  return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

// Retain a sufficiently visible theme color verbatim. Otherwise find the
// smallest of 16 monotone blend steps toward black or white that meets the
// contrast target. No palette mutation, allocations, or persistent state.
inline uint32_t ResolveSelectionContrastColor(uint32_t preferred,
                                              uint32_t background,
                                              double target_contrast) {
  const double bg = SelectionLuminance(background);
  if (SelectionContrast(SelectionLuminance(preferred), bg) >= target_contrast) {
    return preferred & 0xffffff;
  }
  const uint32_t target = SelectionContrast(1.0, bg) >=
                                  SelectionContrast(0.0, bg)
                              ? 255
                              : 0;
  const auto blend = [preferred, target](int step) {
    const auto channel = [step, target](uint32_t value) {
      return (value * (16 - step) + target * step + 8) / 16;
    };
    return (channel((preferred >> 16) & 0xff) << 16) |
           (channel((preferred >> 8) & 0xff) << 8) |
           channel(preferred & 0xff);
  };
  int low = 1;
  int high = 16;
  // The preferred color can be on the opposite side of the background's
  // luminance. It already failed the target, so the passing predicate is
  // monotone as the blend moves toward the higher-contrast endpoint.
  while (low < high) {
    const int mid = low + (high - low) / 2;
    if (SelectionContrast(SelectionLuminance(blend(mid)), bg) >=
        target_contrast) {
      high = mid;
    } else {
      low = mid + 1;
    }
  }
  return blend(low);
}

inline uint32_t ResolveSelectionAccent(uint32_t preferred, uint32_t background) {
  return ResolveSelectionContrastColor(preferred, background, kSelectionAccentContrast);
}

}  // namespace mozc::renderer::candidate_appearance

#endif  // MOZC_RENDERER_CANDIDATE_SELECTION_LAYOUT_H_

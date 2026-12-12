#ifndef MOZC_RENDERER_WIN32_CANDIDATE_TEXT_ALIGNMENT_H_
#define MOZC_RENDERER_WIN32_CANDIDATE_TEXT_ALIGNMENT_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

#include "base/coordinates.h"

namespace mozc::renderer::win32 {

// DirectWrite overhangs are signed distances outside the layout edges.
// For a centered one-line reference layout, ink is [-top, height+bottom].
// Use a small, stable font-level offset instead of chasing individual glyphs.
inline float CandidateOpticalOffset(float top, float bottom, float height,
                                    float em) {
  if (!std::isfinite(top) || !std::isfinite(bottom) ||
      !std::isfinite(height) || !std::isfinite(em) || height <= 0.0f ||
      em <= 0.0f) {
    return 0.0f;
  }
  const double ink_height = static_cast<double>(height) + top + bottom;
  if (ink_height <= 0.0 || ink_height > height) {
    return 0.0f;
  }
  const double offset = (static_cast<double>(top) - bottom) / 2.0;
  const double limit = static_cast<double>(em) / 8.0;
  return static_cast<float>(std::clamp(offset, -limit, limit));
}

// Move only the text rectangle. Preserve its width, height, x coordinate,
// the row's geometry and all hit targets. Use available row padding and keep
// the text rectangle inside the highlight's cross-axis inset.
inline Rect OffsetCandidateTextRect(Rect text, const Rect& row,
                                    int selection_inset, float offset) {
  if (text.IsRectEmpty() || row.IsRectEmpty() || !std::isfinite(offset)) {
    return text;
  }
  const int64_t inset = std::max(0, selection_inset);
  const int64_t top = static_cast<int64_t>(row.Top()) + inset;
  const int64_t bottom = static_cast<int64_t>(row.Top()) + row.Height() - inset;
  const int64_t text_top = text.Top();
  const int64_t text_bottom = text_top + text.Height();
  if (top > text_top || bottom < text_bottom ||
      top < std::numeric_limits<int>::min() ||
      bottom > std::numeric_limits<int>::max()) {
    return text;
  }
  const double bounded = std::clamp(static_cast<double>(offset),
                                    static_cast<double>(top - text_top),
                                    static_cast<double>(bottom - text_bottom));
  text.origin.y = static_cast<int>(text_top +
                                  static_cast<int64_t>(std::round(bounded)));
  return text;
}

}  // namespace mozc::renderer::win32

#endif  // MOZC_RENDERER_WIN32_CANDIDATE_TEXT_ALIGNMENT_H_

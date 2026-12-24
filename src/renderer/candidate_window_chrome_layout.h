#ifndef MOZC_RENDERER_CANDIDATE_WINDOW_CHROME_LAYOUT_H_
#define MOZC_RENDERER_CANDIDATE_WINDOW_CHROME_LAYOUT_H_

#include <algorithm>
#include <cstdint>

#include "base/coordinates.h"

namespace mozc::renderer::candidate_appearance {

// The alpha mask is applied after drawing. Reserve a rectangular content
// area fully inside its inner rounded rectangle, including one pixel of
// coverage slack at the corner. ceil(0.3 * r) is a conservative integer
// approximation of r * (1 - 1/sqrt(2)). The border is counted only once.
inline int CandidateChromeSafeInset(int radius, int border) {
  const int stroke = std::max(0, border);
  const int inner_radius = std::max(0, radius - stroke);
  if (inner_radius == 0) {
    return stroke;
  }
  return stroke + static_cast<int>((3LL * inner_radius + 9) / 10) + 1;
}

// Reserve more space, rather than painting over the row or footer. The
// existing scrollbar width is scaled by the user's display size and DPI.
inline int CandidateScrollbarReservation(int existing, int extra,
                                         int minimum_visible, int inset) {
  if (existing <= 0) {
    return 0;
  }
  return std::max(existing + extra, minimum_visible + inset);
}

// Reserve the marker, an independent scrollbar-side gap, and text clearance.
// The horizontal table already reserves row padding after the final cell;
// credit it once. Vertical layout uses the full trailing reservation.
inline int CandidateInformationMarkerReservation(int thickness,
                                                 int trailing_gap,
                                                 int text_gap, int existing) {
  return std::max(0, std::max(0, thickness) + std::max(0, trailing_gap) +
                         std::max(0, text_gap) - std::max(0, existing));
}

// Anchor to the actual row/card edge (including footer-induced surplus width).
// The marker never consumes the scrollbar-side gap, even in narrow geometry.
inline Rect MakeCandidateInformationMarkerRect(const Rect& body, bool vertical,
                                               int thickness, int trailing_gap,
                                               int cross_inset) {
  if (body.IsRectEmpty() || thickness <= 0) {
    return Rect();
  }
  const int extent = vertical ? body.Height() : body.Width();
  const int cross = vertical ? body.Width() : body.Height();
  const int gap = std::max(0, trailing_gap);
  if (gap >= extent || thickness > extent - gap) {
    return Rect();
  }
  const int inset = std::clamp(cross_inset, 0, (cross - 1) / 2);
  const int start = extent - gap - thickness;
  return vertical
             ? Rect(body.Left() + inset, body.Top() + start,
                    cross - 2 * inset, thickness)
             : Rect(body.Left() + start, body.Top() + inset,
                    thickness, cross - 2 * inset);
}

// Metrics are physical pixels, scaled by the caller. The separator and body
// margins are independent of the footer text padding.
inline Size PadCandidateFooter(Size content, int horizontal, int vertical,
                               int separator) {
  if (content.height <= 0) {
    return Size();
  }
  return Size(content.width + 2 * horizontal,
              content.height + 2 * vertical + separator);
}

inline Rect InsetCandidateFooter(Rect content, int horizontal, int vertical) {
  if (content.IsRectEmpty()) {
    return Rect();
  }
  content.DeflateRect(std::clamp(horizontal, 0, (content.Width() - 1) / 2),
                      std::clamp(vertical, 0, (content.Height() - 1) / 2));
  return content;
}

// The rounded window reserves space below the footer. Center the content
// between the separator and the inner frame, using only the footer's own
// bottom padding so text and logos stay inside the safe rectangle.
inline Rect CandidateFooterContentRect(const Rect& background, int horizontal,
                                       int vertical, int bottom_space) {
  Rect content = InsetCandidateFooter(background, horizontal, vertical);
  if (!content.IsRectEmpty()) {
    const int padding = background.Bottom() - content.Bottom();
    content.origin.y += std::min(padding, std::max(0, bottom_space) / 2);
  }
  return content;
}

// Expand the outer extent by exactly the added reservations. Keep the old
// wrapping extent rather than stealing space from text when radius changes.
inline int ExpandInfolistExtent(int extent, int old_border, int safe_border,
                                int extra_content_space) {
  return std::max(1, extent - 2 * std::max(0, old_border)) +
         2 * std::max(0, safe_border) + std::max(0, extra_content_space);
}

// Shared by measurement and drawing. The caller supplies the full row width;
// left/right style padding and the accent gutter must not consume text twice.
inline Rect InfolistTextRect(const Rect& row, int padding, int gutter,
                             int left, int right, int top, int height) {
  const int width = std::max(0, row.Width());
  const int start = std::clamp(std::max(0, padding) + std::max(0, gutter) +
                                   std::max(0, left), 0, width);
  const int end = std::clamp(std::max(0, padding) + std::max(0, right),
                            0, width - start);
  return Rect(row.Left() + start, row.Top() + top, width - start - end,
              std::max(0, height));
}

struct CandidateFooterGeometry {
  Rect logo;
  Rect label;
  Rect index;
};

// Allocate in local coordinates, not by mixing absolute x and used widths.
// If unexpectedly constrained, prioritize the index and omit a non-fitting
// logo. The measured normal layout reserves enough space for all three.
inline CandidateFooterGeometry MakeCandidateFooterGeometry(
    const Rect& content, const Size& logo, int index_width) {
  CandidateFooterGeometry result;
  if (content.IsRectEmpty()) {
    return result;
  }
  const int right = std::clamp(index_width, 0, content.Width());
  if (right > 0) {
    result.index = Rect(content.Right() - right, content.Top(), right,
                        content.Height());
  }
  int left = 0;
  if (logo.width > 0 && logo.height > 0 &&
      logo.width <= content.Width() - right &&
      logo.height <= content.Height()) {
    result.logo = Rect(content.Left(),
                       content.Top() + (content.Height() - logo.height) / 2,
                       logo.width, logo.height);
    left = logo.width;
  }
  result.label = Rect(content.Left() + left, content.Top(),
                      content.Width() - left - right, content.Height());
  return result;
}

struct CandidateScrollbarGeometry {
  Rect track;
  Rect thumb;
};

// Keep the layout's reserved track untouched. Only the painted track is
// inset. Vertical writing runs right-to-left; horizontal writing downwards.
// For vertical writing, the reserved track includes the outer body margins.
inline CandidateScrollbarGeometry MakeCandidateScrollbarGeometry(
    Rect reserved, bool vertical, int body_edge, int inset, int begin_index,
    int end_index, int total) {
  CandidateScrollbarGeometry result;
  if (reserved.IsRectEmpty() || total <= 0 || begin_index < 0 ||
      end_index < begin_index || end_index >= total) {
    return result;
  }
  const int length = vertical ? reserved.Width() : reserved.Height();
  const int thickness = vertical ? reserved.Height() : reserved.Width();
  const int edge = std::clamp(body_edge, 0, (length - 1) / 2);
  const int along = edge + std::clamp(inset, 0, (length - 1) / 2 - edge);
  // Preserve at least two pixels when the reserved thickness permits it.
  const int outer = std::clamp(inset, 0, std::max(0, thickness - 2));
  if (vertical) {
    reserved.DeflateRect(along, 0, along, outer);
  } else {
    reserved.DeflateRect(0, along, outer, along);
  }
  result.track = reserved;
  const int extent = vertical ? reserved.Width() : reserved.Height();
  const auto scale = [extent, total](int count) {
    return static_cast<int>((static_cast<int64_t>(extent) * count +
                             total / 2) / total);
  };
  const int thumb = std::max(1, scale(end_index - begin_index + 1));
  const int offset = std::min(scale(begin_index), extent - thumb);
  result.thumb = vertical
      ? Rect(reserved.Right() - offset - thumb, reserved.Top(), thumb,
             reserved.Height())
      : Rect(reserved.Left(), reserved.Top() + offset, reserved.Width(), thumb);
  return result;
}

inline int CandidateScrollbarRadius(const Rect& rect) {
  return rect.IsRectEmpty() ? 0 : std::min(rect.Width(), rect.Height()) / 2;
}

}  // namespace mozc::renderer::candidate_appearance

#endif  // MOZC_RENDERER_CANDIDATE_WINDOW_CHROME_LAYOUT_H_

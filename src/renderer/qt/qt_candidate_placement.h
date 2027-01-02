// Copyright 2026 Mozkey contributors.
#ifndef MOZC_RENDERER_QT_QT_CANDIDATE_PLACEMENT_H_
#define MOZC_RENDERER_QT_QT_CANDIDATE_PLACEMENT_H_

#include <algorithm>
#include <cstdint>

#include "base/coordinates.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/window_util.h"

namespace mozc::renderer {

// Normalize device coordinates before subtracting endpoints, measuring the
// distance to screens, or translating between device and logical pixels.
// Use Qt's QWidget size limit as the maximum meaningful screen extent.
inline Rect QtNativePreeditRect(const commands::RendererCommand& command) {
  const auto& r = command.preedit_rectangle();
  const auto bound = [](int value) {
    constexpr int kMaxExtent = (1 << 24) - 1;
    return std::clamp(value, -kMaxExtent, kMaxExtent);
  };
  const int x = bound(r.left());
  const int y = bound(r.top());
  return Rect(x, y, std::max(0, bound(r.right()) - x),
              std::max(0, bound(r.bottom()) - y));
}

// Keep the page as one logical selection surface. Cropping the model would
// change shortcut numbers and click targets. Constrain only its viewport.
inline Size QtCandidateCapacity(const Rect& caret, const Rect& work,
                                bool vertical) {
  const auto span = [](int start, int end, int lo, int hi) {
    const int room = std::max(std::clamp(start, lo, hi) - lo,
                              hi - std::clamp(end, lo, hi));
    // A full-screen composition has no unobstructed side.
    return room > 0 ? room : hi - lo;
  };
  if (work.Width() <= 0 || work.Height() <= 0) return Size();
  return vertical
             ? Size(span(caret.Left(), caret.Right(), work.Left(), work.Right()),
                    work.Height())
             : Size(work.Width(),
                    span(caret.Top(), caret.Bottom(), work.Top(), work.Bottom()));
}

struct QtCandidateColumns {
  int shortcut;
  int value;
  int description;
  int footer_index;

  // Retain short annotations and the footer count. On a narrow monitor
  // allow the value at least two thirds of the remaining space unless it
  // fits naturally. Never add padding to an already fitting page.
  QtCandidateColumns Fit(int available) const {
    if (available <= 0 ||
        static_cast<int64_t>(shortcut) + value + description <= available) {
      return *this;
    }
    const int keys = std::min(shortcut, std::max(1, available / 4));
    const int room = std::max(2, available - keys);
    const int index = std::clamp(footer_index, 1, std::max(1, room / 2));
    const int reserve = std::clamp(description, index,
                                   std::max(index, room / 3));
    const int text = std::clamp(value, 1, room - reserve);
    return {keys, text, std::clamp(description, 1, room - text), index};
  }
};

// Work exclusively in logical pixels after the screen has been selected.
// The Qt list stays horizontal. In a vertical document its first row aligns
// with the top of the current column, so there is no shortcut column offset.
inline Point QtCandidatePosition(const commands::RendererCommand& command,
                                 const Rect& preedit, const Size& size,
                                 const Rect& work_area, int shortcut_width) {
  const bool vertical =
      command.application_info().composition_target().vertical_writing();
  const Point anchor(preedit.Left(), vertical ? preedit.Top() : preedit.Bottom());
  const Point offset(vertical ? 0 : shortcut_width, 0);
  return WindowUtil::GetWindowRectForMainWindowFromTargetPointAndPreedit(
             anchor, preedit, size, offset, work_area, vertical)
      .origin;
}

// First try either side of the text itself. Near a screen edge the list
// may have moved to the only side with room. Keep the text's top alignment
// and gap, but consider the outside of the pair as a second choice.
inline bool QtVerticalRubyPosition(const Rect& text, const Size& size,
                                   int top_offset, int gap, const Rect& work,
                                   const Rect* candidate, Rect* position) {
  const auto place = [&](const Rect& span) {
    return WindowUtil::GetRubyWindowRectForVerticalWriting(
        span, size, top_offset, gap, work, candidate, position);
  };
  if (place(text)) return true;
  if (!candidate || text.Width() <= 0 || candidate->Width() <= 0 ||
      candidate->Height() <= 0) {
    return false;
  }
  const int left = std::min(text.Left(), candidate->Left());
  const int right = std::max(text.Right(), candidate->Right());
  return place(Rect(left, text.Top(), right - left, text.Height()));
}

// Measure wrapped text with the space that can actually be used. Prefer
// a readable side column, then a scrollable viewport above or below the
// pair. The caller can omit the preview if no line fits.
inline Size QtInfolistCapacity(const Rect& preedit, const Rect& candidate,
                               const Rect& work_area, Size limit,
                               int min_width) {
  if (work_area.Width() <= 0 || work_area.Height() <= 0) {
    return limit;
  }
  const int side = std::max(
      std::min(preedit.Left(), candidate.Left()) - work_area.Left(),
      work_area.Right() - std::max(preedit.Right(), candidate.Right()));
  if (side >= std::min(min_width, limit.width)) {
    limit.width = std::min(limit.width, side);
  } else {
    const int end = std::max(
        std::min(preedit.Top(), candidate.Top()) - work_area.Top(),
        work_area.Bottom() - std::max(preedit.Bottom(), candidate.Bottom()));
    limit.height = std::clamp(end, 0, limit.height);
  }
  return limit;
}

inline Rect QtInfolistPosition(const commands::RendererCommand& command,
                               const Rect& preedit, const Rect& candidate,
                               const Size& size, const Rect& work_area) {
  const bool vertical =
      command.application_info().composition_target().vertical_writing();
  // Match the envelope used for wrapping. Clamping a wide horizontal
  // infolist after positioning can move it back over the candidate list.
  // Retain the right-first convention for horizontal text and the existing
  // candidate-relative placement when the monitor is unknown.
  const bool known = work_area.Width() > 0 && work_area.Height() > 0;
  const int left = std::min(preedit.Left(), candidate.Left());
  const int right = std::max(preedit.Right(), candidate.Right());
  Rect result;
  if (!vertical && (!known || work_area.Right() - right >= size.width)) {
    const Rect span = known ? Rect(left, candidate.Top(), right - left,
                                  candidate.Height())
                            : candidate;
    result = WindowUtil::GetWindowRectForInfolistWindow(size, span, work_area);
  } else {
    result = WindowUtil::GetWindowRectForInfolistWindowAvoidingRect(
        size, candidate, preedit, work_area);
  }
  // When neither side fits, the traditional left fallback can be offscreen.
  if (work_area.Width() > 0) {
    result.origin.x = std::clamp(
        result.Left(), work_area.Left(),
        std::max(work_area.Left(), work_area.Right() - size.width));
  }
  if (work_area.Height() > 0) {
    result.origin.y = std::clamp(
        result.Top(), work_area.Top(),
        std::max(work_area.Top(), work_area.Bottom() - size.height));
  }
  return result;
}

}  // namespace mozc::renderer
#endif  // MOZC_RENDERER_QT_QT_CANDIDATE_PLACEMENT_H_

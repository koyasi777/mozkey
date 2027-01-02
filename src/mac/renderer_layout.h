// Copyright 2026, Mozkey authors.
// Licensed under the same terms as Mozc.

#ifndef MOZC_MAC_RENDERER_LAYOUT_H_
#define MOZC_MAC_RENDERER_LAYOUT_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace mozc::mac {

// Points in the renderer protocol's primary-display, top-left coordinate
// system. Keep headroom for subtraction, margins and Y inversion downstream.
struct LayoutRect {
  int left, top, right, bottom;
  bool operator==(const LayoutRect&) const = default;
};

inline bool ValidCoordinate(double x) {
  return std::isfinite(x) && std::abs(x) < (1 << 26);
}

inline std::optional<LayoutRect> MakeAnchor(double x, double y, double width,
                                            double height) {
  if (!ValidCoordinate(x) || !ValidCoordinate(y) ||
      !ValidCoordinate(width) || !ValidCoordinate(height) ||
      !ValidCoordinate(x + width) || !ValidCoordinate(y - height) ||
      width < 0 || height < 0 || (width < 1 && height < 1)) {
    return std::nullopt;
  }
  // Maintain Mozc's truncation convention, including a zero-width caret.
  const int left = static_cast<int>(x);
  const int bottom = static_cast<int>(y);
  return LayoutRect{left, bottom - static_cast<int>(height),
                    left + static_cast<int>(width), bottom};
}

// IMK supplies a line-height anchor separately from the document-range
// query. Determine which *edge* the horizontal range origin denotes, never
// a screen position to reuse. Require the same column, line height and a
// unique edge match, allowing one point for integral renderer coordinates.
enum class RangeEdge { kUnknown, kLower, kUpper };

inline RangeEdge MatchRangeEdge(const LayoutRect& raw, const LayoutRect& line) {
  const int h = raw.bottom - raw.top;
  if (h <= 2 || std::abs(raw.left - line.left) > 1 ||
      std::abs((line.bottom - line.top) - h) > 1) {
    return RangeEdge::kUnknown;
  }
  const bool lower = std::abs(raw.bottom - line.bottom) <= 1;
  const bool upper = std::abs(raw.bottom - line.top) <= 1;
  if (lower == upper) return RangeEdge::kUnknown;
  return upper ? RangeEdge::kUpper : RangeEdge::kLower;
}

// A vertical line-height rectangle is a horizontal caret. Its column may
// be reported from either X edge. Compare its Y with the two possible tops
// of the same glyph, not with the bottom of the entire marked column.
inline RangeEdge MatchVerticalCaret(const LayoutRect& raw, double advance,
                                    const LayoutRect& caret) {
  if (!ValidCoordinate(advance) || advance <= 3 ||
      caret.bottom < caret.top || caret.bottom - caret.top > 2 ||
      std::abs((caret.right - caret.left) - (raw.right - raw.left)) > 1 ||
      std::min(std::abs(caret.left - raw.left),
               std::abs(caret.left - raw.right)) > 1) {
    return RangeEdge::kUnknown;
  }
  const auto matches = [&](double y) {
    return y >= caret.top - 1 && y <= caret.bottom + 1;
  };
  const bool lower = matches(raw.top);
  const bool upper = matches(raw.top + advance);
  if (lower == upper) return RangeEdge::kUnknown;
  return upper ? RangeEdge::kUpper : RangeEdge::kLower;
}

// For top-to-bottom text, a glyph and a longer fragment starting there
// share the same top. Compare in raw client points before conversion.
// If neither representation fits, retain the normal range convention.
inline RangeEdge MatchVerticalFragment(double x, double y, double w, double h,
                                       double fx, double fy, double fw, double fh) {
  if (!ValidCoordinate(x) || !ValidCoordinate(y) || !ValidCoordinate(w) ||
      !ValidCoordinate(h) || !ValidCoordinate(fx) || !ValidCoordinate(fy) ||
      !ValidCoordinate(fw) || !ValidCoordinate(fh) || std::abs(w) < 1 ||
      std::abs(fw) < 1 || h < 0 || fh <= h + 2 ||
      std::abs(std::min(x, x + w) - std::min(fx, fx + fw)) > 1 ||
      std::abs(std::abs(w) - std::abs(fw)) > 1) {
    return RangeEdge::kUnknown;
  }
  const bool lower = std::abs(y + h - fy - fh) <= 1;
  const bool upper = std::abs(y - fy) <= 1;
  if (lower == upper) return RangeEdge::kUnknown;
  return upper ? RangeEdge::kUpper : RangeEdge::kLower;
}

// Normalise *each* rectangle before taking a union. Lines can have different
// heights. A negative advance is unrelated to the origin of a horizontal line.
inline double RangeLowerY(double y, double height, RangeEdge edge) {
  return edge == RangeEdge::kUpper && height > 0 ? y - height
                                                : std::min(y, y + height);
}

inline std::optional<LayoutRect> RangeAnchor(double x, double y, double width,
                                             double height, double primary_top,
                                             bool vertical,
                                             RangeEdge edge = RangeEdge::kUnknown) {
  if (!ValidCoordinate(x) || !ValidCoordinate(y) || !ValidCoordinate(width) ||
      !ValidCoordinate(height) || !ValidCoordinate(x + width) ||
      !ValidCoordinate(y + height) || !ValidCoordinate(primary_top)) {
    return std::nullopt;
  }
  if (vertical) {
    // The renderer aligns the top of the candidate with the top of the
    // vertical segment and uses the column width for horizontal clearance.
    if (std::abs(width) < 1) return std::nullopt;
    const double top = RangeLowerY(y, height, edge) + std::abs(height);
    return MakeAnchor(std::min(x, x + width), primary_top - top,
                      std::abs(width), 0);
  }
  // Keep the logical leading edge (negative advances are permitted). The
  // width of a glyph must not widen the existing thin insertion anchor.
  if (std::abs(height) < 1) return std::nullopt;
  return MakeAnchor(x, primary_top - RangeLowerY(y, height, edge),
                    width == 0 ? 0 : 1, std::abs(height));
}

// Each display is expressed in global Cocoa points. A caret can have zero
// width and can sit precisely on the boundary between two displays.
inline bool TouchesDisplay(const LayoutRect& rect, double primary_height,
                           double left, double bottom, double width, double height) {
  return rect.right >= left && rect.left <= left + width &&
         primary_height - rect.top >= bottom &&
         primary_height - rect.bottom <= bottom + height;
}

// A thin horizontal anchor can survive reflow even when the host has
// invalidated its document rects. On a simple left-to-right run a large
// backwards step *on the same row* is inconsistent. Protect either adjacent
// row. This is an exclusion margin, never a measured line advance.
inline int WrapClearance(const LayoutRect& head, const LayoutRect& tail) {
  const int h = head.bottom - head.top;
  if (h < 4 || h > 256 || head.right < head.left || head.right - head.left > 2 ||
      tail.right < tail.left || tail.right - tail.left > 2 ||
      std::abs(tail.top - head.top) > 1 || std::abs(tail.bottom - head.bottom) > 1 ||
      head.left - tail.left < 2 * h ||
      !ValidCoordinate(head.top - 2 * h) || !ValidCoordinate(head.bottom + 2 * h)) {
    return 0;
  }
  // Allow up to one text height of additional leading. This bound cannot
  // reconstruct arbitrary page movement or the number of wrapped rows.
  return 2 * h;
}

// A pair of thin inline carets can bound the vertical span even when
// the application cannot supply document rectangles. A same-row backwards
// caret remains ambiguous. Do not infer a measured height from that case.
// Restrict the fallback to a plausible contiguous horizontal text run.
inline int InlineDescent(const LayoutRect& head, const LayoutRect& tail,
                         uint64_t units) {
  const int h = head.bottom - head.top;
  if (units < 2 || units > 1024 || h < 4 || h > 256 ||
      head.right < head.left || head.right - head.left > 2 ||
      tail.right < tail.left || tail.right - tail.left > 2 ||
      std::abs((tail.bottom - tail.top) - h) > 1) {
    return 0;
  }
  const int dy = tail.bottom - head.bottom;
  const int limit = 2 * h * static_cast<int>(std::min<uint64_t>(units - 1, 4));
  return dy >= h && dy <= limit ? dy : 0;
}

struct WrapGuard {
  uint64_t start;
  int clearance;
  int below;
  bool operator==(const WrapGuard&) const = default;
};

struct RendererAnchors {
  LayoutRect candidate;
  std::optional<LayoutRect> ruby;
  std::optional<bool> vertical;
  std::optional<uint64_t> marked_start = std::nullopt;
  RangeEdge edge = RangeEdge::kUnknown;
  // Keep compatibility evidence separate from a verified document lock.
  std::optional<WrapGuard> guard = std::nullopt;
  bool operator==(const RendererAnchors&) const = default;

  LayoutRect Placement(LayoutRect r) const {
    if (guard && !marked_start && !vertical.value_or(false)) {
      r.top -= guard->clearance;
      r.bottom += guard->below;
    }
    return r;
  }
};

// Do not wait for a window drag to stop. Two consecutive displacements
// along the same path are also evidence that the change is real. Reject
// reversals (especially a single bogus point followed by the old position).
inline bool ContinuesMotion(const LayoutRect& a, const LayoutRect& b,
                            const LayoutRect& c) {
  const double x = b.left - a.left;
  const double y = b.bottom - a.bottom;
  const double u = c.left - b.left;
  const double v = c.bottom - b.bottom;
  const double dot = x * u + y * v;
  return dot > 0 && std::abs(x * v - y * u) <= dot;
}

class RendererLayout {
 public:
  enum class Action { kHold, kPublish, kHide };

  // Never carry an unconfirmed observation across two different outputs.
  // The current confirmed anchor remains a reference during the composition.
  void NewOutput(bool same_run = false) {
    // A repeated callback may change candidate metadata dozens of times
    // during one composition. Reuse only a confirmed safety margin after
    // re-reading the current head and validating the current marked range.
    repeat_ = same_run && (!dirty_ || repeat_) && !pending_ && !misses_ &&
              current_ && current_->guard.has_value();
    pending_bounds_.reset();
    marked_start_.reset();
    pending_.reset();
    quiet_ = 0;
    unstable_ = 0;
    dirty_ = true;
    immediate_ = false;
  }

  Action Observe(const std::optional<RendererAnchors>& sample) {
    immediate_ = false;
    if (!sample || sample != current_) pending_bounds_.reset();
    // After a confirmed document sample, loss or replacement of the marked
    // range must not switch this output back to a potentially cached baseline.
    if (!sample || (marked_start_ && marked_start_ != sample->marked_start)) {
      pending_.reset();
      quiet_ = 0;
      misses_ = std::min(misses_ + 1, 6);
      if (misses_ >= 3 && current_) {
        current_.reset();
        return Action::kHide;
      }
      return Action::kHold;
    }
    misses_ = 0;
    if (sample == current_) {
      pending_.reset();
      quiet_ = std::min(quiet_ + 1, 3);
      if (quiet_ == 3) unstable_ = 0;
      if (!dirty_) return Action::kHold;
    } else {
      quiet_ = 0;
      if (sample != pending_ && !MovingTogether(*sample)) {
        // Only the first differing sample gets a next-turn confirmation.
        // Persistently inconsistent clients must not spin the run loop.
        immediate_ = dirty_ && !pending_ && unstable_ == 0;
        unstable_ = std::min(unstable_ + 1, 6);
        pending_ = sample;
        // Never leave an obsolete candidate list clickable indefinitely
        // when a new output coincides with oscillating geometry.
        if (dirty_ && current_ && unstable_ >= 4) {
          current_.reset();
          return Action::kHide;
        }
        return Action::kHold;
      }
    }
    unstable_ = 0;
    current_ = sample;
    marked_start_ = sample->marked_start;
    locked_edge_ = sample->edge;
    pending_.reset();
    dirty_ = false;
    return Action::kPublish;
  }

  // One-shot checks: new output is dispatched on the next run-loop turn.
  // Confirm cold starts promptly, back off on a stationary or failing host.
  // Slow synchronous IMK/renderer calls must not create a busy loop.
  double NextDelay(double elapsed) const {
    double delay;
    if (misses_) {
      delay = std::min(1.0, 0.05 * (1 << (misses_ - 1)));
    } else if (unstable_ >= 4) {
      delay = 0.25;
    } else if (immediate_) {
      delay = 0;
    } else {
      delay = std::min(0.25, 0.04 * (1 << quiet_));
    }
    return std::max(delay, std::min(2.0, 10 * std::max(0.0, elapsed - 0.002)));
  }

  RangeEdge edge() const { return marked_start_ ? locked_edge_ : RangeEdge::kUnknown; }
  std::optional<uint64_t> marked_start() const { return marked_start_; }
  // A wrap at the far end can change while the head stays still. Confirm
  // this independently on the next normal tick, without a new rendering
  // timer or a round trip to the engine.
  bool checking_bounds() const { return pending_bounds_.has_value(); }
  bool ConfirmBounds(std::optional<LayoutRect> changed) {
    const bool confirmed = changed && changed == pending_bounds_;
    // Limit each audit to one additional read even for oscillating hosts.
    pending_bounds_ = pending_bounds_ ? std::nullopt : changed;
    return confirmed;
  }

  // Decimate only a confirmed observation within the same output.
  // A change to the exclusion alone also needs a second independent read.
  bool ReuseWrapCheck(const LayoutRect& head, uint64_t start) const {
    return (!dirty_ || repeat_) && !pending_ && !misses_ && current_ &&
           !current_->marked_start &&
           current_->candidate == head &&
           (!current_->guard || current_->guard->start == start);
  }

  bool stationary() const { return quiet_ == 3 && !pending_ && !dirty_; }
  const std::optional<RendererAnchors>& current() const { return current_; }

 private:
  bool MovingTogether(const RendererAnchors& next) const {
    if (!current_ || !pending_ || next.marked_start != pending_->marked_start ||
        next.marked_start != current_->marked_start || next.vertical != pending_->vertical ||
        next.guard != pending_->guard || next.guard != current_->guard ||
        next.edge != pending_->edge || next.edge != current_->edge ||
        next.ruby.has_value() != pending_->ruby.has_value() ||
        !ContinuesMotion(current_->candidate, pending_->candidate,
                         next.candidate)) {
      return false;
    }
    return !next.ruby || next.ruby == pending_->ruby ||
           (current_->ruby && ContinuesMotion(*current_->ruby, *pending_->ruby,
                                              *next.ruby));
  }

  RangeEdge locked_edge_ = RangeEdge::kUnknown;
  std::optional<uint64_t> marked_start_;
  std::optional<LayoutRect> pending_bounds_;
  std::optional<RendererAnchors> current_;
  std::optional<RendererAnchors> pending_;
  int quiet_ = 0;
  int misses_ = 0;
  int unstable_ = 0;
  bool dirty_ = true;
  bool repeat_ = false;
  bool immediate_ = false;
};

}  // namespace mozc::mac

#endif  // MOZC_MAC_RENDERER_LAYOUT_H_

// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#import "renderer/mac/CandidateView.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "base/coordinates.h"
#include "protocol/commands.pb.h"
#include "renderer/mac/CandidateController.h"
#include "renderer/mac/CandidateWindow.h"
#include "renderer/mac/ConversionStatusWindow.h"
#include "config/config_handler.h"
#include "renderer/mac/InfolistWindow.h"
#include "renderer/mac/RubyWindow.h"
#include "renderer/mac/mac_candidate_interaction.h"
#include "renderer/mac/mac_view_util.h"
#include "renderer/renderer_style_handler.h"
#include "renderer/window_util.h"

namespace mozc {
using client::SendCommandInterface;
using commands::RendererCommand;

namespace renderer {
namespace mac {

namespace {
const int kHideWindowDelay = 500;       // msec
const int kWindowMargin = 10;             // pixel; legacy horizontal path
const int kVerticalWindowMargin = 6;      // pixel
const int kVerticalRubyGapAdjustment = 2; // pixel

// In Cocoa's coordinate system the origin point is left-bottom and the Y-axis
// points up. But in Mozc's coordinate system the Y-axis points down. So we use
// OriginPointInCocoaCoord and RectInMozcCoord to convert the coordinate system.
NSPoint OriginPointInCocoaCoord(const mozc::Rect &rect) {
  return NSMakePoint(rect.Left(), -rect.Bottom());
}

mozc::Rect RectInMozcCoord(const NSRect &rect) {
  return mozc::Rect(rect.origin.x, -rect.origin.y - rect.size.height, rect.size.width,
                    rect.size.height);
}

// Find the display including the specified point and if it fails to
// find it, pick up the nearest display.  Returns the geometry of the
// found display.
NSScreen *GetNearestScreen(const mozc::Rect &rect) {
  NSPoint point = OriginPointInCocoaCoord(rect);
  float nearest_distance = FLT_MAX;
  NSRect result_rect = NSMakeRect(0, 0, 0, 0);
  for (NSScreen *screen in [NSScreen screens]) {
    NSRect rect = [screen frame];
    CGFloat distance = 0;
    if (point.x < rect.origin.x) {
      distance += rect.origin.x - point.x;
    } else if (point.x > rect.origin.x + rect.size.width) {
      distance += point.x - rect.origin.x - rect.size.width;
    }
    if (point.y < rect.origin.y) {
      distance += rect.origin.y - point.y;
    } else if (point.y > rect.origin.y + rect.size.height) {
      distance += point.y - rect.origin.y - rect.size.height;
    }

    if (distance < nearest_distance) {
      nearest_distance = distance;
      result_rect = rect;
    }
  }
  for (NSScreen *screen in [NSScreen screens]) {
    if (NSEqualRects([screen frame], result_rect)) {
      return screen;
    }
  }
  return [NSScreen mainScreen];
}

mozc::Rect GetNearestDisplayRect(const mozc::Rect &rect) {
  NSScreen *screen = GetNearestScreen(rect);
  return screen != nil ? RectInMozcCoord([screen frame])
                       : mozc::Rect(0, 0, 0, 0);
}

// Keep the inline position of the selected segment or reading. Only the
// perpendicular exclusion span may expand. Reject unrelated or single-line boxes.
mozc::Rect CompositionExclusion(const mozc::Rect &anchor,
                                const mozc::Rect &bounds, bool vertical) {
  if (bounds.IsRectEmpty() || bounds.Left() > anchor.Left() + 1 ||
      bounds.Right() < anchor.Right() - 1 || bounds.Top() > anchor.Top() + 1 ||
      bounds.Bottom() < anchor.Bottom() - 1) {
    return anchor;
  }
  if (vertical) {
    if (bounds.Left() >= anchor.Left() - 1 && bounds.Right() <= anchor.Right() + 1)
      return anchor;
    const int left = std::min(anchor.Left(), bounds.Left());
    return mozc::Rect(left, anchor.Top(), std::max(anchor.Right(), bounds.Right()) - left,
                      anchor.Height());
  }
  if (bounds.Top() >= anchor.Top() - 1 && bounds.Bottom() <= anchor.Bottom() + 1)
    return anchor;
  const int top = std::min(anchor.Top(), bounds.Top());
  return mozc::Rect(anchor.Left(), top, anchor.Width(),
                    std::max(anchor.Bottom(), bounds.Bottom()) - top);
}

// An insertion bar has no advance. Without the end of a vertical marked
// range, placing a badge just below that bar can cover the text. Reserve
// the unmeasured continuation for collision checks only. Do not invent
// full bounds or move the candidate, ruby or a fixed reading window.
mozc::Rect StatusAnchor(const mozc::Rect &anchor, const mozc::Rect &display,
                        bool vertical, bool has_bounds, bool at_start) {
  if (!vertical || has_bounds || anchor.Width() <= 0 || display.IsRectEmpty()) {
    return anchor;
  }
  const int top = at_start ? anchor.Top() : std::min(anchor.Top(), display.Top());
  const int bottom = std::max(anchor.Bottom(), display.Bottom());
  return mozc::Rect(anchor.Left(), top, anchor.Width(), bottom - top);
}

// Returns the height of the base screen.
int GetBaseScreenHeight() {
  NSRect baseFrame = NSZeroRect;
  for (NSScreen *baseScreen in [NSScreen screens]) {
    baseFrame = [baseScreen frame];
    if (baseFrame.origin.x == 0 && baseFrame.origin.y == 0) {
      break;
    }
  }
  return baseFrame.size.height;
}

// All following windows use the same measured extent in renderer coordinates.
mozc::Rect MarkedBounds(const RendererCommand &command) {
  if (!command.has_conversion_status_preedit_bounds()) {
    return mozc::Rect(0, 0, 0, 0);
  }
  const auto &box = command.conversion_status_preedit_bounds();
  if (box.right() <= box.left() || box.bottom() <= box.top()) {
    return mozc::Rect(0, 0, 0, 0);
  }
  return mozc::Rect(box.left(), box.top() - GetBaseScreenHeight(),
                    box.right() - box.left(), box.bottom() - box.top());
}

}  // namespace

CandidateController::CandidateController()
    : candidate_window_(new mac::CandidateWindow),
      cascading_window_(new mac::CandidateWindow),
      infolist_window_(new mac::InfolistWindow),
      ruby_window_(new mac::RubyWindow),
      conversion_status_window_(new mac::ConversionStatusWindow) {
  candidate_window_->SetWindowLevel(NSPopUpMenuWindowLevel);
  // Cascading window should be over the normal candidate window.
  cascading_window_->SetWindowLevel(NSPopUpMenuWindowLevel + 1);
  // Infolist window should be under the normal candidate window.
  infolist_window_->SetWindowLevel(NSPopUpMenuWindowLevel - 1);
  ruby_window_->SetWindowLevel(NSPopUpMenuWindowLevel + 2);
  conversion_status_window_->SetWindowLevel(NSPopUpMenuWindowLevel + 3);
}

CandidateController::~CandidateController() {
  delete candidate_window_;
  delete cascading_window_;
  delete infolist_window_;
  delete ruby_window_;
  delete conversion_status_window_;
}

bool CandidateController::Activate() {
  // Do nothing
  return true;
}

bool CandidateController::IsAvailable() const { return true; }

void CandidateController::SetSendCommandInterface(SendCommandInterface *send_command_interface) {
  candidate_window_->SetSendCommandInterface(send_command_interface);
  cascading_window_->SetSendCommandInterface(send_command_interface);
  infolist_window_->SetSendCommandInterface(send_command_interface);
}

bool CandidateController::ExecCommand(const RendererCommand &command) {
  if (command.type() != RendererCommand::UPDATE) {
    return false;
  }
  // A geometry refresh carries the full output because the Mac server
  // can coalesce IPC messages. Reposition the usage window but preserve
  // its existing show/hide deadline until the candidate state changes.
  const bool keep_usage_deadline =
      command.visible() && command_.visible() &&
      !command_.output().live_conversion() &&
      !command_.output().pre_live_conversion_reading() &&
      command.output().candidate_window().has_usages() &&
      command_.output().candidate_window().has_usages() &&
      command.output().candidate_window().SerializePartialAsString() ==
          command_.output().candidate_window().SerializePartialAsString();
  command_.CopyFrom(command);
  // Resolve the host writing direction before any candidate window performs
  // layout, then propagate that exact snapshot to both candidate windows.
  writing_direction_ = ResolveWritingDirection(command_);
  candidate_window_->SetWritingDirection(writing_direction_);
  cascading_window_->SetWritingDirection(writing_direction_);
  infolist_window_->SetWritingDirection(writing_direction_);
  ruby_window_->SetWritingDirection(writing_direction_);

  // The screen is selected from the active composition, as in the placement
  // path. Bounds must be installed before RubyWindow::Update measures text.
  const auto placement = config::ConfigHandler::GetSharedConfig();
  if (placement != nullptr &&
      placement->ruby_window_placement_mode() ==
          config::Config::RUBY_WINDOW_FIXED_SCREEN) {
    NSScreen *screen = [NSScreen mainScreen];
    if (command_.has_ruby_preedit_rectangle() ||
        command_.has_preedit_rectangle()) {
      const RendererCommand::Rectangle &anchor =
          command_.has_ruby_preedit_rectangle()
              ? command_.ruby_preedit_rectangle()
              : command_.preedit_rectangle();
      const mozc::Rect preedit(
          anchor.left(), anchor.top() - GetBaseScreenHeight(),
          anchor.right() - anchor.left(),
          anchor.bottom() - anchor.top());
      screen = GetNearestScreen(preedit);
    }
    if (screen != nil) {
      const NSRect area = [screen visibleFrame];
      const uint32_t width_percent = std::clamp(
          placement->ruby_window_fixed_wrap_width_percent(), 40u, 100u);
      const int32_t maximum_width = static_cast<int32_t>(
          std::floor(NSWidth(area) * width_percent / 100.0));
      const int32_t maximum_height = static_cast<int32_t>(
          std::floor(NSHeight(area) * 0.90));
      ruby_window_->SetFixedLayoutBounds(
          std::max<int32_t>(1, maximum_width),
          std::max<int32_t>(1, maximum_height));
    } else {
      ruby_window_->SetFixedLayoutBounds(0, 0);
    }
  } else {
    ruby_window_->SetFixedLayoutBounds(0, 0);
  }

  if (!command_.visible()) {
    candidate_window_->Hide();
    cascading_window_->Hide();
    infolist_window_->Hide();
    ruby_window_->Hide();
    conversion_status_window_->Hide();
    has_candidate_rect_ = false;
    return true;
  }

  if (command_.has_output() && command_.output().live_conversion()) {
    const bool has_passive_suggestion =
        command_.output().has_candidate_window() &&
        IsPassiveSuggestionCandidateWindow(
            command_.output().candidate_window());

    cascading_window_->Hide();
    infolist_window_->Hide();

    if (has_passive_suggestion) {
      candidate_window_->SetCandidateWindow(
          command_.output().candidate_window());
      AlignWindows();
      candidate_window_->Show();
    } else {
      candidate_window_->Hide();
      has_candidate_rect_ = false;
    }

    const mozc::Rect *ruby_avoid_rect =
        has_passive_suggestion && has_candidate_rect_
            ? &candidate_rect_
            : nullptr;

    const RendererStyleHandler::RubyWindowStyle ruby_style =
        RendererStyleHandler::GetRubyWindowStyle();
    if (ruby_style.enabled && ruby_window_->Update(command_) &&
        AlignRubyWindow(ruby_avoid_rect)) {
      ruby_window_->Show();
    } else {
      ruby_window_->Hide();
    }
    UpdateConversionStatus();
    return true;
  }

  if (command_.has_output() &&
      command_.output().pre_live_conversion_reading()) {
    candidate_window_->Hide();
    cascading_window_->Hide();
    infolist_window_->Hide();
    has_candidate_rect_ = false;

    const RendererStyleHandler::RubyWindowStyle ruby_style =
        RendererStyleHandler::GetRubyWindowStyle();
    if (ruby_style.enabled && ruby_window_->Update(command_) &&
        AlignRubyWindow(nullptr)) {
      ruby_window_->Show();
    } else {
      ruby_window_->Hide();
    }
    UpdateConversionStatus();
    return true;
  }

  ruby_window_->Hide();

  if (!command_.has_output() ||
      !command_.output().has_candidate_window() ||
      command_.output().candidate_window().candidate_size() == 0) {
    candidate_window_->Hide();
    cascading_window_->Hide();
    infolist_window_->Hide();
    has_candidate_rect_ = false;
    UpdateConversionStatus();
    return true;
  }

  candidate_window_->SetCandidateWindow(command_.output().candidate_window());

  bool cascading_visible = false;
  if (command_.output().has_candidate_window() &&
      command_.output().candidate_window().has_sub_candidate_window()) {
    cascading_window_->SetCandidateWindow(command_.output().candidate_window().sub_candidate_window());
    cascading_visible = true;
  }

  bool infolist_visible = false;
  if (command_.output().has_candidate_window() &&
      command_.output().candidate_window().has_usages() &&
      command_.output().candidate_window().usages().information_size() > 0) {
    infolist_window_->SetCandidateWindow(command_.output().candidate_window());
    infolist_visible = true;
  }

  AlignWindows();
  candidate_window_->Show();
  if (cascading_visible) {
    cascading_window_->Show();
  } else {
    cascading_window_->Hide();
  }

  if (infolist_visible && !cascading_visible && !keep_usage_deadline) {
    const commands::CandidateWindow &candidate_window = command_.output().candidate_window();
    if (candidate_window.has_focused_index() && candidate_window.candidate_size() > 0) {
      const int focused_row =
          candidate_window.focused_index() - candidate_window.candidate(0).index();
      if (focused_row >= 0 && focused_row < candidate_window.candidate_size() &&
          candidate_window.candidate(focused_row).has_information_id()) {
        infolist_window_->DelayShow(candidate_window.usages().delay());
      } else {
        infolist_window_->DelayHide(kHideWindowDelay);
      }
    } else {
      infolist_window_->DelayHide(kHideWindowDelay);
    }
  } else if (!infolist_visible || cascading_visible) {
    // Hide infolist window immediately.
    infolist_window_->Hide();
  }

  UpdateConversionStatus();
  return true;
}

void CandidateController::UpdateConversionStatus() {
  // Match the ruby overlay: passive suggestions may accompany live
  // composition, but focused candidate lists take precedence.
  if (candidate_window_->IsVisible() &&
      (!command_.has_output() ||
       ShouldHideConversionStatusForCandidate(command_.output(), true))) {
    conversion_status_window_->Hide();
    return;
  }
  if (!conversion_status_window_->Update(
          command_, IsVerticalWriting(writing_direction_)) ||
      !command_.has_preedit_rectangle()) {
    conversion_status_window_->Hide();
    return;
  }
  const auto& cfg = config::ConfigHandler::GetSharedConfig();
  const auto& style = cfg->conversion_status_indicator_style();
  const mozc::Rect preedit(
      command_.preedit_rectangle().left(),
      command_.preedit_rectangle().top() - GetBaseScreenHeight(),
      command_.preedit_rectangle().right() - command_.preedit_rectangle().left(),
      command_.preedit_rectangle().bottom() - command_.preedit_rectangle().top());
  const mozc::Rect full_preedit = MarkedBounds(command_);
  const mozc::Rect *full_preedit_ptr =
      full_preedit.IsRectEmpty() ? nullptr : &full_preedit;
  mozc::Rect ruby_rect;
  const mozc::Rect *ruby_ptr = nullptr;
  if (ruby_window_->IsVisible()) {
    // RubyWindow uses Cocoa bottom-left coordinates.
    const NSRect frame = ruby_window_->GetWindowFrame();
    ruby_rect = RectInMozcCoord(frame);
    ruby_ptr = &ruby_rect;
  }
  const mozc::Rect display = GetNearestDisplayRect(preedit);
  const mozc::Size size = conversion_status_window_->GetWindowSize();
  // AlignWindows() stores the actual candidate geometry in candidate_rect_.
  // Do not pass a fresh empty rectangle: passive suggestions remain visible
  // with the status and must be excluded from placement.
  const mozc::Rect* obstacle = has_candidate_rect_ && candidate_window_->IsVisible()
      ? &candidate_rect_ : nullptr;
  mozc::Rect target;
  const bool vertical = IsVerticalWriting(writing_direction_);
  const mozc::Rect status_anchor = StatusAnchor(
      preedit, display, vertical, full_preedit_ptr != nullptr,
      command_.output().candidate_window().position() == 0);
  if (!PlaceConversionStatusIndicator(status_anchor, ruby_ptr, obstacle, display,
        size, vertical, style, &target, full_preedit_ptr)) {
    conversion_status_window_->Hide();
    return;
  }
  const NSPoint next_origin = OriginPointInCocoaCoord(target);
  const NSPoint old_origin = conversion_status_window_->GetWindowFrame().origin;
  if (old_origin.x != next_origin.x || old_origin.y != next_origin.y) {
    conversion_status_window_->MoveWindow(next_origin);
  }
  if (!conversion_status_window_->IsVisible()) {
    conversion_status_window_->Show();
  }
}

void CandidateController::AlignWindows() {
  has_candidate_rect_ = false;

  // If candidate window is not visible, we do nothing for aligning.
  if (!command_.has_preedit_rectangle()) {
    return;
  }
  const mozc::Size preedit_size(
      command_.preedit_rectangle().right() - command_.preedit_rectangle().left(),
      command_.preedit_rectangle().bottom() - command_.preedit_rectangle().top());
  // The origin point of command_.preedit_rectangle() is the left-top of the
  // base screen which is set in MozcImkInputController. It is
  // unnecessary calculation but to support older version of GoogleJapaneseInput
  // process we should not change it. So we minus the height of the screen here.
  mozc::Rect preedit_rect(mozc::Point(command_.preedit_rectangle().left(),
                                      command_.preedit_rectangle().top() - GetBaseScreenHeight()),
                          preedit_size);

  const bool is_vertical = IsVerticalWriting(writing_direction_);

  // Select the display from the active character, not a different line.
  const mozc::Rect display_rect = GetNearestDisplayRect(preedit_rect);
  preedit_rect =
      CompositionExclusion(preedit_rect, MarkedBounds(command_), is_vertical);

  // Expand the placement obstacle to keep the candidate/suggestion window a
  // readable distance away from the composition.  Vertical writing can place
  // the window on either side, so use the same clearance on both sides.
  if (is_vertical) {
    preedit_rect = WindowUtil::GetVerticalCandidatePlacementPreeditRectWithMargin(
        preedit_rect, kVerticalWindowMargin);
  } else {
    // Preserve the historical horizontal-writing clearance.
    preedit_rect.DeflateRect(0, -kWindowMargin, 0, 0);  // (dx, dy, dw, dh)
  }

  // Align candidate window.
  // Initialize the position.  We use (left, bottom) of preedit as
  // the top-left position of the window because we want to show the
  // window just below of the preedit.
  const mozc::Point candidate_zero_point =
      candidate_window_->GetCandidateAnchorOffset();

  const mozc::Point target_point(preedit_rect.Left(), preedit_rect.Bottom());
  const mozc::Rect candidate_rect = WindowUtil::GetWindowRectForMainWindowFromTargetPointAndPreedit(
      target_point, preedit_rect, candidate_window_->GetWindowSize(), candidate_zero_point,
      display_rect, is_vertical);
  candidate_rect_ = candidate_rect;
  has_candidate_rect_ = true;
  candidate_window_->MoveWindow(OriginPointInCocoaCoord(candidate_rect));

  // Align infolist window. In vertical writing, keep the usage window on
  // the outside of the candidate/preedit pair so it cannot cover the active
  // composition. Horizontal writing preserves the historical placement.
  const mozc::Rect infolist_rect =
      is_vertical
          ? WindowUtil::GetWindowRectForInfolistWindowAvoidingRect(
                infolist_window_->GetWindowSize(), candidate_rect,
                preedit_rect, display_rect)
          : WindowUtil::GetWindowRectForInfolistWindow(
                infolist_window_->GetWindowSize(), candidate_rect,
                display_rect);
  infolist_window_->MoveWindow(OriginPointInCocoaCoord(infolist_rect));

  // If there is no need to show cascading window, we just finish the
  // function here.
  if (!command_.output().has_candidate_window() ||
      !(command_.output().candidate_window().candidate_size() > 0) ||
      !command_.output().candidate_window().has_sub_candidate_window()) {
    return;
  }

  // Fix cascading window position
  // 1. starting position is at the focused row
  const commands::CandidateWindow &candidate_window = command_.output().candidate_window();
  const int focused_row = candidate_window.focused_index() - candidate_window.candidate(0).index();
  mozc::Rect focused_rect =
      candidate_window_->GetCascadingAnchorRect(focused_row);
  // move the focused_rect to the monitor's coordinates
  focused_rect.origin.x += candidate_rect.origin.x;
  focused_rect.origin.y += candidate_rect.origin.y;

  const mozc::Rect cascading_rect =
      is_vertical
          ? WindowUtil::GetWindowRectForCascadingWindowForVerticalWriting(
                focused_rect, candidate_rect,
                cascading_window_->GetWindowSize(), mozc::Point(0, 0),
                preedit_rect, display_rect)
          : WindowUtil::GetWindowRectForCascadingWindow(
                focused_rect, cascading_window_->GetWindowSize(),
                mozc::Point(0, 0), display_rect);
  cascading_window_->MoveWindow(OriginPointInCocoaCoord(cascading_rect));
}

bool CandidateController::AlignRubyWindow(
    const mozc::Rect *avoid_rect) {
  const auto placement_config = config::ConfigHandler::GetSharedConfig();
  if (placement_config != nullptr &&
      placement_config->ruby_window_placement_mode() ==
          config::Config::RUBY_WINDOW_FIXED_SCREEN) {
    const mozc::Size size = ruby_window_->GetWindowSize();
    NSScreen *screen = [NSScreen mainScreen];
    if (command_.has_ruby_preedit_rectangle() ||
        command_.has_preedit_rectangle()) {
      const RendererCommand::Rectangle &anchor =
          command_.has_ruby_preedit_rectangle()
              ? command_.ruby_preedit_rectangle()
              : command_.preedit_rectangle();
      const mozc::Rect preedit(
          anchor.left(), anchor.top() - GetBaseScreenHeight(),
          anchor.right() - anchor.left(),
          anchor.bottom() - anchor.top());
      screen = GetNearestScreen(preedit);
    }
    if (screen == nil) {
      return false;
    }
    const mozc::Rect area = RectInMozcCoord([screen visibleFrame]);
    mozc::Rect placement;
    if (!WindowUtil::GetFixedRubyWindowRect(
            area, size,
            placement_config->ruby_window_fixed_x_percent(),
            placement_config->ruby_window_fixed_y_percent(),
            mozc::Point(placement_config->ruby_window_fixed_offset_x(),
                        placement_config->ruby_window_fixed_offset_y()),
            &placement)) {
      return false;
    }
    ruby_window_->MoveWindow(OriginPointInCocoaCoord(placement));
    return true;
  }

  if (!command_.has_preedit_rectangle()) {
    return false;
  }

  const mozc::Size ruby_size = ruby_window_->GetWindowSize();
  if (ruby_size.width <= 0 || ruby_size.height <= 0) {
    return false;
  }

  const RendererCommand::Rectangle &anchor =
      command_.has_ruby_preedit_rectangle()
          ? command_.ruby_preedit_rectangle()
          : command_.preedit_rectangle();

  const mozc::Size preedit_size(
      anchor.right() - anchor.left(),
      anchor.bottom() - anchor.top());

  const mozc::Rect preedit_rect(
      mozc::Point(anchor.left(),
                  anchor.top() - GetBaseScreenHeight()),
      preedit_size);

  const mozc::Rect display_rect =
      GetNearestDisplayRect(preedit_rect);

  mozc::Rect ruby_rect;
  const bool is_vertical = IsVerticalWriting(writing_direction_);
  // Choose the screen from the head. Clear all measured rows or columns
  // even when the preferred side has no room and placement must flip.
  const mozc::Rect span =
      CompositionExclusion(preedit_rect, MarkedBounds(command_), is_vertical);
  const int ruby_gap = ruby_window_->GetCompositionGap();
  const bool placement_succeeded =
      is_vertical
          ? WindowUtil::GetRubyWindowRectForVerticalWriting(
                span, ruby_size,
                ruby_window_->GetTextTopOffset(),
                ruby_gap + kVerticalRubyGapAdjustment,
                display_rect, avoid_rect, &ruby_rect)
          : WindowUtil::GetRubyWindowRect(
                span, ruby_size,
                ruby_gap,
                display_rect, avoid_rect, &ruby_rect);
  if (!placement_succeeded) {
    return false;
  }

  ruby_window_->MoveWindow(
      OriginPointInCocoaCoord(ruby_rect));
  return true;
}

}  // namespace mozc::renderer::mac
}  // namespace mozc::renderer
}  // namespace mozc

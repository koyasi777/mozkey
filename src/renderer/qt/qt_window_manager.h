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

#ifndef MOZC_RENDERER_QT_QT_WINDOW_MANAGER_H_
#define MOZC_RENDERER_QT_QT_WINDOW_MANAGER_H_

#include <string>

#include <QtWidgets>

#include <array>

#include <utility>

#include "base/coordinates.h"
#include "client/client_interface.h"
#include "protocol/config.pb.h"
#include "protocol/renderer_command.pb.h"
#include "protocol/renderer_style.pb.h"
#include "renderer/qt/qt_candidate_placement.h"
#include "renderer/renderer_style_handler.h"

namespace mozc {
namespace renderer {

// Candidate rows share one visual focus frame, and the footer is a gradient.
// The source of truth for colors remains RendererStyle, not a Qt theme preset.
class CandidateTableDelegate : public QStyledItemDelegate {
 public:
  explicit CandidateTableDelegate(QObject* parent)
      : QStyledItemDelegate(parent) {}
  void SetColors(QColor top, QColor bottom, QList<QColor> separators,
                 QColor focused_border, QColor information_marker) {
    footer_top_ = top;
    footer_bottom_ = bottom;
    separators_ = std::move(separators);
    focused_border_ = focused_border;
    information_marker_ = information_marker;
  }
  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override;

 private:
  QColor footer_top_;
  QColor footer_bottom_;
  QList<QColor> separators_;
  QColor focused_border_;
  QColor information_marker_;
};

// Passive visual indication of the currently displayed subset of candidates.
// Mouse and keyboard navigation continue to be owned by the IME engine.
class CandidatePageIndicator : public QWidget {
 public:
  explicit CandidatePageIndicator(QWidget* parent);
  void Configure(int total, int first, int visible, QColor track,
                 QColor thumb);

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  int total_ = 0;
  int first_ = 0;
  int visible_ = 0;
  QColor track_;
  QColor thumb_;
};

// Compositor-backed, input-transparent shadow. Caches its ARGB image until
// size, DPI, or shadow settings change; a native Qt scrollbar is never used.
class QtWindowShadow : public QWidget {
 public:
  QtWindowShadow();
  void UpdateFor(const QWidget* owner, uint32_t corner_radius,
                 const RendererStyleHandler::WindowShadowStyle& style);

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  QImage image_;
  std::array<int, 8> cache_key_{};
  bool has_cache_ = false;
};

// Paint the complete table via Qt's graphics-effect pipeline, then use a
// high-DPI antialiased clip mask. This avoids QRegion's staircase-shaped edge.
class QtRoundedClipEffect : public QGraphicsEffect {
 public:
  explicit QtRoundedClipEffect(QObject* parent = nullptr)
      : QGraphicsEffect(parent) {}
  void SetRadius(int radius);

 protected:
  void draw(QPainter* painter) override;

 private:
  int radius_ = 0;
};

class QtStatusWindow;
#if defined(__linux__) && !defined(__ANDROID__)
class QtReadingWindow;
struct QtReadingPlacement {
  bool enabled = false;
  bool fixed = false;
  uint32_t x = 50;
  uint32_t y = 50;
  Point offset{0, 0};
  uint32_t wrap = 90;
};
#endif

class QtWindowManager {
 public:
  QtWindowManager();
  QtWindowManager(const QtWindowManager &) = delete;
  QtWindowManager &operator=(const QtWindowManager &) = delete;
  ~QtWindowManager() = default;

  void Initialize();
  // Repaint an already visible window after the platform theme changes.
  void RefreshCurrentStyle();
#if defined(__linux__) && !defined(__ANDROID__)
  void SetConversionStatusStyle(
      const config::Config::ConversionStatusIndicatorStyle& style) {
    status_style_ = style;
  }
  void SetReadingPlacement(const config::Config& config) {
    reading_placement_ = {
        config.linux_ibus_ruby_window() && config.show_live_conversion_ruby_window(),
        config.ruby_window_placement_mode() == config::Config::RUBY_WINDOW_FIXED_SCREEN,
        config.ruby_window_fixed_x_percent(), config.ruby_window_fixed_y_percent(),
        Point(config.ruby_window_fixed_offset_x(), config.ruby_window_fixed_offset_y()),
        config.ruby_window_fixed_wrap_width_percent()};
  }
#endif

  void HideAllWindows();
  void ShowAllWindows();
  void UpdateLayout(const commands::RendererCommand &command,
                    bool refresh_style = false);
  bool Activate();
  bool IsAvailable() const;
  bool ExecCommand(const commands::RendererCommand &command);
  bool SetSendCommandInterface(
      client::SendCommandInterface *send_command_interface);
  void SetWindowPos(int x, int y);

 protected:
  // If this function returns true, we should show/reload candidate window.
  bool ShouldShowCandidateWindow(const commands::RendererCommand &command);

  // Judges whether infolist should be shown or not.
  bool ShouldShowInfolistWindow(const commands::RendererCommand &command);

  // Both windows use the same logical caret and screen for each update.
  Rect UpdateCandidateWindow(const commands::RendererCommand &command,
                             const Rect &preedit, const Rect &monitor_rect,
                             bool refill);
  void UpdateInfolistWindow(const commands::RendererCommand &command,
                            const Rect &candidate_window_rect,
                            const Rect &preedit, const Rect &monitor_rect,
                            bool refresh_style);

  void OnClicked(int row, int column);

 private:
  void ApplyStyleToWidgets();
  Size PopulateInfolist(const commands::InformationList& info, Size capacity);
  void ShowInfolist(const commands::RendererCommand &command,
                    const Rect &candidate_window_rect, const Rect &preedit,
                    const Rect &monitor_rect, bool same_page);

  QTableWidget *candidates_ = nullptr;
  QTableWidget *infolist_ = nullptr;
  QSize measured_capacity_;
  QRect measured_area_;
  qreal measured_dpr_ = 0;
  int measured_dpi_ = 0;
  CandidateTableDelegate *candidate_delegate_ = nullptr;
  CandidatePageIndicator *page_indicator_ = nullptr;
  QtWindowShadow *candidate_shadow_ = nullptr;
  QtWindowShadow *infolist_shadow_ = nullptr;
  QtRoundedClipEffect *candidate_clip_ = nullptr;
  QtRoundedClipEffect *infolist_clip_ = nullptr;

  // Keep natural sizes. Moving to a wider screen must restore elided cells
  // without rebuilding the page or changing any candidate identifiers.
  QtCandidateColumns natural_columns_{};
  int natural_height_ = 0;
  RendererStyle style_;
  RendererStyleHandler::RendererStyleType active_style_type_ =
      RendererStyleHandler::RendererStyleType::kCandidate;
  commands::RendererCommand prev_command_;
#if defined(__linux__) && !defined(__ANDROID__)
  void OnInfolistTimeout();
  QTimer infolist_timer_;
  QtStatusWindow* status_ = nullptr;
  QtReadingWindow* reading_ = nullptr;
  QtReadingPlacement reading_placement_;
  config::Config::ConversionStatusIndicatorStyle status_style_;
  std::string pressed_page_;
  int pressed_row_ = -1;
  int wheel_delta_ = 0;
  bool wheel_pixels_ = false;
#endif
  client::SendCommandInterface *send_command_interface_ = nullptr;
};

}  // namespace renderer
}  // namespace mozc
#endif  // MOZC_RENDERER_QT_QT_WINDOW_MANAGER_H_

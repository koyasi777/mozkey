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

#include "renderer/qt/qt_window_manager.h"

#if defined(__linux__) && !defined(__ANDROID__)
#include <QApplication>
#include <QWheelEvent>

#include <functional>
#include <optional>

#include "renderer/qt/qt_conversion_badge.h"
#include "renderer/qt/qt_reading_layout.h"

#include "unix/common/candidate_click.h"
#include "unix/common/output_util.h"
#endif

#include <QPainterPath>
#include <QGraphicsEffect>
#include <QImage>
#include <QScreen>
#include <QPolygon>
#include <QRegion>
#include <QScrollBar>
#include <QStyle>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>
#include <limits>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/coordinates.h"
#include "client/client_interface.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "renderer/qt/qt_candidate_footer.h"
#include "renderer/qt/qt_candidate_placement.h"
#include "renderer/renderer_style_handler.h"
#include "renderer/window_util.h"
#include "renderer/window_effect_util.h"

namespace mozc {
namespace renderer {

namespace {
constexpr int kMarginHeight = 5;
constexpr int kMarginWidth = 20;
constexpr int kColumn0Width = 20;
constexpr int kColumn3Width = 6;
// A passive page marker; not QScrollBar (which would desynchronize selection).
constexpr int kPageIndicatorWidth = 6;
constexpr int kInfolistMinWidth = 220;
constexpr int kInfolistMaxWidth = 520;
constexpr int kInfolistScreenMargin = 12;
constexpr int kInfolistTextPadding = 20;

constexpr int kHasInformationRole = Qt::UserRole;
constexpr int kIsFocusedRole = Qt::UserRole + 1;
constexpr int kIsFooterRole = Qt::UserRole + 2;

#if defined(__linux__) && !defined(__ANDROID__)
// QAbstractScrollArea otherwise scrolls the viewport independently of the
// engine, even when both scrollbar widgets are hidden.
class CandidateTable final : public QTableWidget {
 public:
  std::function<void(QWheelEvent*)> on_wheel;

 protected:
  void wheelEvent(QWheelEvent* event) override {
    event->accept();
    if (on_wheel) on_wheel(event);
  }
};
#endif

int GetFocusedRow(const commands::CandidateWindow& candidate_window) {
  if (candidate_window.has_focused_index()) {
    return candidate_window.focused_index() -
           candidate_window.candidate(0).index();
  }
  return -1;  // No focused row
}

QString QStr(absl::string_view str) {
  return QString::fromUtf8(str.data(), str.size());
}

QColor QColorFromRGBAColor(RendererStyle::RGBAColor rgba) {
  return QColor(rgba.r(), rgba.g(), rgba.b(), 255 * rgba.a());
}

// The renderer style uses logical text pixels (not points). Explicitly set the
// per-cell font before computing metrics, otherwise window size controls have
// no effect in Qt and the computed table width/height clips larger fonts.
void ApplyTextStyle(QTableWidgetItem* item,
                    const RendererStyle::TextStyle& text_style,
                    const QFont& base_font) {
  QFont font = base_font;
  if (!text_style.font_name().empty()) {
    font.setFamily(QString::fromStdString(text_style.font_name()));
  }
  if (text_style.font_size() > 0) {
    font.setPixelSize(std::max(1, static_cast<int>(
                                      std::lround(text_style.font_size()))));
  }
  font.setWeight(static_cast<QFont::Weight>(
      std::clamp(text_style.font_weight(), 100, 900)));
  item->setFont(font);
}

// The Qt graphics effect handles the smooth visual clip. Removing the old
// binary QRegion mask is essential: a native region would clip even the
// antialiased edge pixels. For popup windows, clicks near the tiny transparent
// corners are still checked by the table's normal hit-testing logic.
void ApplyCandidateWindowShape(QTableWidget* table,
                               QtRoundedClipEffect* effect,
                               uint32_t corner_radius,
                               uint32_t opacity_percent) {
  if (!table || !effect) return;
  const qreal opacity =
      static_cast<qreal>(std::clamp(opacity_percent, 20u, 100u)) / 100.0;
  if (std::abs(table->windowOpacity() - opacity) > 0.001) {
    table->setWindowOpacity(opacity);
  }
  const int radius = std::min({static_cast<int>(std::min(corner_radius, 24u)),
                               table->width() / 2, table->height() / 2});
  effect->SetRadius(radius);
  if (!table->mask().isEmpty()) table->clearMask();
}

}  // namespace

void QtRoundedClipEffect::SetRadius(int radius) {
  radius = std::clamp(radius, 0, 24);
  if (radius_ == radius) return;
  radius_ = radius;
  update();
}

void QtRoundedClipEffect::draw(QPainter* painter) {
  if (radius_ <= 0) {
    drawSource(painter);
    return;
  }
  QPoint offset;
  const QPixmap source = sourcePixmap(Qt::LogicalCoordinates, &offset,
                                     QGraphicsEffect::NoPad);
  if (source.isNull()) return;
  // Render to a premultiplied image at the source's native DPR, preserving
  // subpixel coverage at 125%, 150%, and 200% monitor scaling.
  QImage clipped(source.size(), QImage::Format_ARGB32_Premultiplied);
  clipped.setDevicePixelRatio(source.devicePixelRatio());
  clipped.fill(Qt::transparent);
  QPainter clip(&clipped);
  clip.setRenderHint(QPainter::Antialiasing);
  QPainterPath rounded;
  const qreal dpr = source.devicePixelRatio();
  rounded.addRoundedRect(QRectF(0, 0, source.width() / dpr,
                                source.height() / dpr), radius_, radius_);
  clip.setClipPath(rounded);
  clip.drawPixmap(QPoint(0, 0), source);
  clip.end();
  painter->drawImage(offset, clipped);
}

QtWindowShadow::QtWindowShadow()
    : QWidget(nullptr, Qt::ToolTip | Qt::FramelessWindowHint |
                            Qt::WindowStaysOnTopHint |
                            Qt::WindowTransparentForInput) {
  setAttribute(Qt::WA_TranslucentBackground);
  setAttribute(Qt::WA_NoSystemBackground);
  setAttribute(Qt::WA_ShowWithoutActivating);
  setAttribute(Qt::WA_TransparentForMouseEvents);
  hide();
}

void QtWindowShadow::UpdateFor(
    const QWidget* owner, uint32_t corner_radius,
    const RendererStyleHandler::WindowShadowStyle& style) {
  if (!owner || style.size == 0 || style.opacity_percent == 0) {
    hide();
    return;
  }
  const QScreen* screen = owner->screen();
  const qreal dpr = std::clamp(screen ? screen->devicePixelRatio() : 1.0,
                               1.0, 4.0);
  const int physical_width = std::max(1, qRound(owner->width() * dpr));
  const int physical_height = std::max(1, qRound(owner->height() * dpr));
  const int physical_size = qRound(std::min(style.size, 96u) * dpr);
  const int physical_distance = qRound(std::min(style.distance, 96u) * dpr);
  const int physical_radius = qRound(std::min(corner_radius, 24u) * dpr);
  const std::array<int, 8> key = {
      physical_width, physical_height, physical_size, physical_distance,
      physical_radius, static_cast<int>(style.angle_degrees % 360u),
      static_cast<int>(std::min(style.opacity_percent, 100u)), qRound(dpr * 1000)};
  const WindowShadowGeometry shadow_geometry = ComputeWindowShadowGeometry(
      physical_width, physical_height, physical_size, physical_distance,
      style.angle_degrees, physical_radius);
  constexpr int64_t kMaxPixels = 6000000;
  const int64_t pixel_count =
      static_cast<int64_t>(shadow_geometry.width) * shadow_geometry.height;
  if (!shadow_geometry.enabled() || pixel_count <= 0 || pixel_count > kMaxPixels) {
    hide();
    return;
  }
  const bool image_changed = !has_cache_ || cache_key_ != key;
  if (image_changed) {
    std::vector<uint8_t> mask(static_cast<size_t>(pixel_count));
    if (!RenderWindowShadowAlphaMask(
            shadow_geometry, style.opacity_percent, mask.data(), mask.size())) {
      hide();
      return;
    }
    QImage image(shadow_geometry.width, shadow_geometry.height,
                 QImage::Format_ARGB32_Premultiplied);
    if (image.isNull()) {
      hide();
      return;
    }
    image.setDevicePixelRatio(dpr);
    for (int y = 0; y < image.height(); ++y) {
      auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
      for (int x = 0; x < image.width(); ++x) {
        row[x] = qRgba(0, 0, 0, mask[static_cast<size_t>(y) * image.width() + x]);
      }
    }
    image_ = std::move(image);
    cache_key_ = key;
    has_cache_ = true;
  }
  const QSize target_size(qCeil(shadow_geometry.width / dpr),
                          qCeil(shadow_geometry.height / dpr));
  const QPoint target_pos = owner->pos() -
      QPoint(qRound(shadow_geometry.owner_left / dpr),
             qRound(shadow_geometry.owner_top / dpr));
  const QRect target_geometry(target_pos, target_size);
  const bool geometry_changed = geometry() != target_geometry;
  if (geometry_changed) setGeometry(target_geometry);
  if (!isVisible()) show();
  if (image_changed || geometry_changed) update();
}

void QtWindowShadow::paintEvent(QPaintEvent*) {
  if (image_.isNull()) return;
  QPainter painter(this);
  painter.setRenderHint(QPainter::SmoothPixmapTransform);
  painter.drawImage(QPoint(0, 0), image_);
}

void CandidateTableDelegate::paint(QPainter* painter,
                                  const QStyleOptionViewItem& option,
                                  const QModelIndex& index) const {
  const QRect rect = option.rect;
  if (index.data(kIsFooterRole).toBool()) {
    QRect content = rect;
    for (int i = 0; i < separators_.size() && i < content.height(); ++i) {
      painter->fillRect(content.left(), content.top() + i, content.width(), 1,
                        separators_[i]);
    }
    const int separator_height =
        std::min(static_cast<int>(separators_.size()), content.height());
    content.adjust(0, separator_height, 0, 0);
    if (content.height() > 0) {
      QLinearGradient gradient(content.topLeft(), content.bottomLeft());
      gradient.setColorAt(0.0, footer_top_);
      gradient.setColorAt(1.0, footer_bottom_);
      painter->fillRect(content, gradient);
    }
  }
  QStyledItemDelegate::paint(painter, option, index);
  if (index.data(kIsFocusedRole).toBool()) {
    painter->fillRect(rect.left(), rect.top(), rect.width(), 1,
                      focused_border_);
    painter->fillRect(rect.left(), rect.bottom(), rect.width(), 1,
                      focused_border_);
    if (index.column() == 0) {
      painter->fillRect(rect.left(), rect.top(), 1, rect.height(),
                        focused_border_);
    }
    if (index.column() == index.model()->columnCount() - 1) {
      painter->fillRect(rect.right(), rect.top(), 1, rect.height(),
                        focused_border_);
    }
  }
  if (index.data(kHasInformationRole).toBool()) {
    const QRect marker_rect = rect.adjusted(0, 2, -2, -2);
    if (marker_rect.width() > 0 && marker_rect.height() > 0) {
      painter->fillRect(marker_rect, information_marker_);
    }
  }
}

CandidatePageIndicator::CandidatePageIndicator(QWidget* parent)
    : QWidget(parent) {
  setAttribute(Qt::WA_TransparentForMouseEvents);
  setAttribute(Qt::WA_NoSystemBackground);
  hide();
}

void CandidatePageIndicator::Configure(int total, int first, int visible,
                                      QColor track, QColor thumb) {
  total_ = std::max(0, total);
  first_ = std::clamp(first, 0, std::max(0, total_ - 1));
  visible_ = std::clamp(visible, 0, total_);
  track_ = track;
  thumb_ = thumb;
  setVisible(total_ > visible_ && visible_ > 0);
  update();
}

void CandidatePageIndicator::paintEvent(QPaintEvent* event) {
  Q_UNUSED(event);
  if (total_ <= visible_ || visible_ <= 0 || height() <= 0) return;
  QPainter painter(this);
  painter.fillRect(rect(), track_);
  const int thumb_height = std::clamp(
      static_cast<int>((static_cast<double>(visible_) / total_) * height()),
      std::min(3, height()), height());
  const int range = std::max(1, total_ - visible_);
  const int y = static_cast<int>(
      static_cast<int64_t>(height() - thumb_height) * std::min(first_, range) /
      range);
  painter.fillRect(0, y, width(), thumb_height, thumb_);
}

QtWindowManager::QtWindowManager() {
  RendererStyleHandler::GetRendererStyle(&style_);
}

void QtWindowManager::OnClicked(int row, int column) {
  DLOG(INFO) << "OnClicked: (" << row << ", " << column << ")";
  const auto& window = prev_command_.output().candidate_window();
  if (row < 0 || row >= window.candidate_size() ||
      !window.candidate(row).has_id()) {
    return;
  }
#if defined(__linux__) && !defined(__ANDROID__)
  const auto& info = prev_command_.application_info();
  if (info.input_framework() == commands::RendererCommand::ApplicationInfo::IBus &&
      info.has_linux_candidate_page()) {
    if (candidates_->isVisible() && std::exchange(pressed_row_, -1) == row &&
        pressed_page_ == info.linux_candidate_page()) {
      unix_frontend::SendClick(info.process_id(), pressed_page_, row);
    }
    pressed_page_.clear();
    return;
  }
#endif
  if (send_command_interface_ == nullptr) {
    return;
  }
  const int cand_id = window.candidate(row).id();
  commands::SessionCommand command;
  command.set_type(commands::SessionCommand::SELECT_CANDIDATE);
  command.set_id(cand_id);
  commands::Output output;
  send_command_interface_->SendCommand(command, &output);
}

#if defined(__linux__) && !defined(__ANDROID__)
// Uses the same resolved palette and geometry as the desktop renderers.
// The IPC field is display-only. Do not use it for click routing or document
// edits, nor put the reading in a window title or parse it as rich text.
class QtReadingWindow final : public QWidget {
 public:
  QtReadingWindow()
      : QWidget(nullptr, Qt::ToolTip | Qt::FramelessWindowHint |
                             Qt::WindowStaysOnTopHint |
                             Qt::WindowTransparentForInput |
                             Qt::WindowDoesNotAcceptFocus) {
    setObjectName(QStringLiteral("mozkeyLiveReading"));
    setWindowTitle(QStringLiteral("Mozkey reading"));
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
  }

  void Retire() {
    layout_ = {};
    hide();
  }

  bool Present(const std::string& reading, const QtReadingPlacement& placement,
               const Rect& preedit, const Rect& work, const Rect* candidate,
               bool vertical, Rect* position) {
    style_ = RendererStyleHandler::GetRubyWindowStyle();
    if (!style_.enabled || work.Width() < 1 || work.Height() < 1) return false;
    QFont face = font();
    if (!style_.font_name.empty()) {
      face.setFamily(QString::fromStdString(style_.font_name));
    }
    face.setPixelSize(std::clamp(qRound(14.0 * style_.size_percent / 100), 6, 96));
    face.setWeight(static_cast<QFont::Weight>(style_.font_weight));
    // Shared spacing values use a 144-dpi design baseline. Convert to
    // logical pixels once. Qt applies the device scale when painting.
    const auto spacing = [this](uint32_t value) {
      return value ? std::max(1, qRound(value * style_.size_percent / 150.0)) : 0;
    };
    const int x = 1 + spacing(vertical ? style_.vertical_padding
                                       : style_.horizontal_padding);
    const int y = 1 + spacing(vertical ? style_.horizontal_padding
                                       : style_.vertical_padding);
    const int gap = spacing(style_.composition_gap);
    const double fraction =
        placement.fixed ? std::clamp(placement.wrap, 1u, 100u) / 100.0 : 1.0;
    const int width = qRound(work.Width() * (vertical ? 1.0 : fraction)) - 2 * x;
    const int height = qRound(work.Height() * (vertical ? fraction : 1.0)) - 2 * y;
    if (width < 1 || height < 1) return false;
    const QString text = QString::fromStdString(reading);
    const QSize limit(width, height);
    if (!(vertical ? layout_.LayoutVertical(text, face, limit)
                   : layout_.LayoutHorizontal(text, face, limit))) {
      return false;
    }
    const QSize ink = layout_.size();
    const Size size(ink.width() + 2 * x, ink.height() + 2 * y);
    bool placed = false;
    if (placement.fixed) {
      placed = WindowUtil::GetFixedRubyWindowRect(
          work, size, placement.x, placement.y, placement.offset, position);
      const auto intersects = [position](const Rect& other) {
        return position->Left() < other.Right() && other.Left() < position->Right() &&
               position->Top() < other.Bottom() && other.Top() < position->Bottom();
      };
      if (placed && (intersects(preedit) || (candidate && intersects(*candidate)))) {
        placed = false;
      }
    }
    if (!placed) {
      placed = vertical
          ? QtVerticalRubyPosition(
                preedit, size, y, gap, work, candidate, position)
          : WindowUtil::GetRubyWindowRect(
                preedit, size, gap, work, candidate, position);
    }
    if (!placed) return false;
    origin_ = QPoint(x, y);
    setGeometry(position->Left(), position->Top(), size.width, size.height);
    if (!isVisible()) show();
    update();
    return true;
  }

 private:
  void paintEvent(QPaintEvent*) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(style_.opacity_percent / 100.0);
    p.setPen(QColor::fromRgb(style_.border_color));
    p.setBrush(QColor::fromRgb(style_.background_color));
    const double radius = std::min<double>(
        style_.corner_radius, std::min(width(), height()) * 0.5);
    p.drawRoundedRect(QRectF(rect()).adjusted(.5, .5, -.5, -.5), radius, radius);
    p.setPen(QColor::fromRgb(style_.text_color));
    layout_.Paint(&p, origin_);
  }

  RendererStyleHandler::RubyWindowStyle style_;
  QtReadingLayout layout_;
  QPoint origin_;
};

class QtStatusWindow final : public QWidget {
 public:
  QtStatusWindow()
      : QWidget(nullptr, Qt::ToolTip | Qt::FramelessWindowHint |
                             Qt::WindowStaysOnTopHint |
                             Qt::WindowTransparentForInput |
                             Qt::WindowDoesNotAcceptFocus) {
    setObjectName(QStringLiteral("mozkeyConversionStatus"));
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
  }

  void Present(const commands::RendererCommand& command,
               const config::Config::ConversionStatusIndicatorStyle& style,
               const Rect& preedit, const Rect& work, const Rect* obstacle,
               const Rect* ruby) {
    using Info = commands::RendererCommand::ApplicationInfo;
    using Status = ConversionDisplayStatus;
    const auto& info = command.application_info();
    const auto state = info.linux_conversion_status();
    Status status;
    switch (state) {
      case Info::BADGE_READING:
      case Info::BADGE_READING_JA: status = Status::kReading; break;
      case Info::BADGE_MOZC: status = Status::kMozc; break;
      case Info::BADGE_AI_PENDING: status = Status::kZenzPending; break;
      case Info::BADGE_AI: status = Status::kZenz; break;
      default: return hide();
    }
    const bool vertical = info.composition_target().vertical_writing();
    badge_.emplace(style, status, font(), vertical, state == Info::BADGE_READING_JA);
    const QRect ink = badge_->bounds();
    Rect position;
    if (!PlaceConversionStatusIndicator(
            preedit, ruby, obstacle, work, Size(ink.width(), ink.height()),
            vertical, style, &position)) {
      return hide();
    }
    setGeometry(position.Left(), position.Top(), position.Width(), position.Height());
    if (!isVisible()) show();
    update();
  }

 private:
  void paintEvent(QPaintEvent*) override {
    if (!badge_) return;
    QPainter p(this);
    p.translate(-badge_->bounds().topLeft());
    badge_->Draw(p);
  }

  std::optional<QtConversionBadge> badge_;
};
#endif

void QtWindowManager::Initialize() {
#if defined(__linux__) && !defined(__ANDROID__)
  infolist_timer_.setSingleShot(true);
  infolist_timer_.setTimerType(Qt::PreciseTimer);
  QObject::connect(&infolist_timer_, &QTimer::timeout,
                   [this] { OnInfolistTimeout(); });
  status_ = new QtStatusWindow;
  reading_ = new QtReadingWindow;
#endif
  const auto initialize_table = [](QTableWidget* table) {
    table->setWindowFlags(Qt::ToolTip | Qt::FramelessWindowHint |
                          Qt::WindowStaysOnTopHint);
    // The rounded clip runs on an ARGB top-level surface.
    table->setAttribute(Qt::WA_TranslucentBackground);
    table->setAttribute(Qt::WA_NoSystemBackground);
    table->setSelectionMode(QTableWidget::NoSelection);
    table->setShowGrid(false);
    table->setWordWrap(false);

    table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    table->horizontalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table->horizontalHeader()->setMinimumSectionSize(1);

    table->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    table->verticalHeader()->hide();
    table->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table->verticalHeader()->setMinimumSectionSize(1);
  };

#if defined(__linux__) && !defined(__ANDROID__)
  auto* table = new CandidateTable();
  table->on_wheel = [this](QWheelEvent* event) {
    const auto& info = prev_command_.application_info();
    const auto& page = prev_command_.output().candidate_window();
    if (!candidates_->isVisible() || !info.has_linux_candidate_page() ||
        event->buttons() || event->modifiers() || event->angleDelta().x() ||
        event->pixelDelta().x() || event->phase() == Qt::ScrollMomentum ||
        page.candidate_size() == 0) {
      wheel_delta_ = 0;
      return;
    }
    // A device may report both units. Keep existing detent semantics when
    // an angle is supplied, and never add a pixel residual to an angle.
    const bool pixels = event->angleDelta().isNull() && event->pixelDelta().y();
    if (event->phase() == Qt::ScrollBegin ||
        ((!event->angleDelta().isNull() || pixels) && pixels != wheel_pixels_)) {
      wheel_delta_ = 0;
    }
    if (!event->angleDelta().isNull() || pixels) wheel_pixels_ = pixels;
    const auto step = unix_frontend::AccumulateWheel(
        pixels ? event->pixelDelta().y() : event->angleDelta().y(),
        wheel_delta_, pixels ? candidates_->rowHeight(0) : 120);
    if (event->phase() == Qt::ScrollEnd) wheel_delta_ = 0;
    if (!step) return;
    const bool backward = *step == unix_frontend::PageStep::kPrevious;
    const uint32_t first = page.candidate(0).index();
    const uint32_t last = page.candidate(page.candidate_size() - 1).index();
    if (first > last || last >= page.size()) return;
    // A page may be taller than the viewport even when it is the only
    // page. Move the engine highlight through those rows, never scroll the
    // widget away from what Enter will commit. Exclude the footer.
    const int end = page.candidate_size() - 1;
    const bool clipped = candidates_->rowViewportPosition(0) < 0 ||
        candidates_->rowViewportPosition(end) + candidates_->rowHeight(end) >
            candidates_->viewport()->height();
    const int focus = GetFocusedRow(page);
    if (clipped && end > 0 &&
        (!page.has_focused_index() ||
         (focus >= 0 && focus <= end && (backward ? focus > 0 : focus < end)))) {
      using unix_frontend::PageStep;
      unix_frontend::SendPageStep(info.process_id(), info.linux_candidate_page(),
                                  backward ? PageStep::kPreviousRow
                                           : PageStep::kNextRow);
      return;
    }
    if (page.size() <= static_cast<uint32_t>(page.candidate_size()) ||
        (backward ? first == 0 : last == page.size() - 1)) return;
    unix_frontend::SendPageStep(info.process_id(), info.linux_candidate_page(),
                                *step);
  };
  candidates_ = table;
#else
  candidates_ = new QTableWidget();
#endif
  initialize_table(candidates_);
  candidate_delegate_ = new CandidateTableDelegate(candidates_);
  candidates_->setItemDelegate(candidate_delegate_);
  page_indicator_ = new CandidatePageIndicator(candidates_);
  candidate_clip_ = new QtRoundedClipEffect(candidates_);
  candidates_->setGraphicsEffect(candidate_clip_);
  candidate_shadow_ = new QtWindowShadow;
#if defined(__linux__) && !defined(__ANDROID__)
  QObject::connect(candidates_, &QTableWidget::cellPressed,
                   [this](int row, int) {
    pressed_row_ = QApplication::mouseButtons() == Qt::LeftButton ? row : -1;
    pressed_page_ = prev_command_.application_info().linux_candidate_page();
  });
#endif
  QObject::connect(candidates_, &QTableWidget::cellClicked,
                   [&](int row, int col) { OnClicked(row, col); });

  infolist_ = new QTableWidget();
  initialize_table(infolist_);
  infolist_->setColumnCount(1);
  infolist_->setRowCount(3);
  infolist_->setColumnWidth(0, kInfolistMinWidth);
  infolist_->setWordWrap(true);
  infolist_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  infolist_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  infolist_clip_ = new QtRoundedClipEffect(infolist_);
  infolist_->setGraphicsEffect(infolist_clip_);
  infolist_shadow_ = new QtWindowShadow;
  ApplyStyleToWidgets();
}

void QtWindowManager::ApplyStyleToWidgets() {
  if (candidates_ == nullptr || infolist_ == nullptr) return;
  measured_capacity_ = {};
  auto apply = [](QTableWidget* table, const QColor& background,
                  const QColor& foreground) {
    QPalette palette = table->palette();
    palette.setColor(QPalette::Window, background);
    palette.setColor(QPalette::Base, background);
    palette.setColor(QPalette::Text, foreground);
    table->setPalette(palette);
    table->viewport()->setAutoFillBackground(true);
  };
  apply(candidates_,
        QColorFromRGBAColor(style_.candidate_style().background_color()),
        QColorFromRGBAColor(style_.candidate_style().foreground_color()));
  apply(infolist_,
        QColorFromRGBAColor(style_.infolist_style().title_style().background_color()),
        QColorFromRGBAColor(style_.infolist_style().title_style().foreground_color()));

  // A stylesheet (not only palette) is required for Qt to honor a custom
  // frame and to avoid stale system colors after switching dark/light themes.
  const auto apply_frame = [](QTableWidget* table, int thickness,
                              const QColor& border, const QColor& background,
                              const QColor& foreground) {
    table->setStyleSheet(QStringLiteral(
        "QTableWidget { border: %1px solid %2; background-color: %3; "
        "color: %4; }")
        .arg(thickness)
        .arg(border.name())
        .arg(background.name())
        .arg(foreground.name()));
  };
  apply_frame(candidates_, std::clamp(style_.window_border(), 0, 4),
              QColorFromRGBAColor(style_.border_color()),
              QColorFromRGBAColor(style_.candidate_style().background_color()),
              QColorFromRGBAColor(style_.candidate_style().foreground_color()));
  apply_frame(infolist_,
              std::clamp(style_.infolist_style().window_border(), 0, 4),
              QColorFromRGBAColor(style_.infolist_style().border_color()),
              QColorFromRGBAColor(
                  style_.infolist_style().title_style().background_color()),
              QColorFromRGBAColor(
                  style_.infolist_style().title_style().foreground_color()));
  if (candidate_delegate_ != nullptr) {
    QList<QColor> separators;
    for (const auto& color : style_.footer_border_colors()) {
      separators.push_back(QColorFromRGBAColor(color));
    }
    candidate_delegate_->SetColors(
        QColorFromRGBAColor(style_.footer_top_color()),
        QColorFromRGBAColor(style_.footer_bottom_color()),
        std::move(separators),
        QColorFromRGBAColor(style_.focused_border_color()),
        QColorFromRGBAColor(style_.scrollbar_indicator_color()));
  }
}

void QtWindowManager::RefreshCurrentStyle() {
  if (!candidates_) return;
  bool visible = candidates_->isVisible();
#if defined(__linux__) && !defined(__ANDROID__)
  visible = visible || reading_->isVisible() || status_->isVisible();
#endif
  if (!visible) return;
  // Refreshing appearance must not mint a new page, restart a dictionary
  // delay or lose its scroll position. UpdateLayout may retire the command.
  const commands::RendererCommand last = prev_command_;
  UpdateLayout(last, /*refresh_style=*/true);
}

void QtWindowManager::HideAllWindows() {
#if defined(__linux__) && !defined(__ANDROID__)
  infolist_timer_.stop();
  status_->hide();
  reading_->Retire();
  pressed_row_ = -1;
  pressed_page_.clear();
  wheel_delta_ = 0;
#endif
  prev_command_ = commands::RendererCommand();
  candidates_->hide();
  infolist_->hide();
  candidate_shadow_->hide();
  infolist_shadow_->hide();
  // A hidden QTableWidget keeps its items (including their user data).
  // Retire the model along with its view when the input context leaves.
  candidates_->setRowCount(0);
  infolist_->setRowCount(0);
}

void QtWindowManager::ShowAllWindows() {
  // The shadow windows are intentionally not shown without their owner.
  candidates_->show();
  infolist_->show();
}

// static
bool QtWindowManager::ShouldShowCandidateWindow(
    const commands::RendererCommand& command) {
  if (!command.visible()) {
    return false;
  }

  if (!command.has_output()) return false;
  const commands::Output& output = command.output();

  if (!output.has_candidate_window()) {
    return false;
  }

  const commands::CandidateWindow& candidate_window = output.candidate_window();
  if (candidate_window.candidate_size() == 0) {
    return false;
  }

  return true;
}

namespace {
// Copied from unix/candidate_window.cc
void GetDisplayString(const commands::CandidateWindow::Candidate& candidate,
                      std::string& shortcut, std::string& value,
                      std::string& description) {
  shortcut.clear();
  value.clear();
  description.clear();

  if (!candidate.has_value()) {
    return;
  }
#if defined(__linux__) && !defined(__ANDROID__)
  // IBus prepares the localized, visible-only renderer copy.
  shortcut = candidate.annotation().shortcut();
  value = unix_frontend::CandidateText(candidate);
  description = candidate.annotation().description();
#else
  value.assign(candidate.value());

  if (!candidate.has_annotation()) {
    return;
  }

  const commands::Annotation& annotation = candidate.annotation();

  if (annotation.has_shortcut()) {
    shortcut.assign(annotation.shortcut());
  }

  if (annotation.has_description()) {
    description.assign(annotation.description());
  }

  if (annotation.has_prefix()) {
    value.assign(annotation.prefix());
    value.append(candidate.value());
  }

  if (annotation.has_suffix()) {
    value.append(annotation.suffix());
  }
#endif
}

Rect GetRect(const QRect& qrect) {
  return Rect(qrect.x(), qrect.y(), qrect.width(), qrect.height());
}

bool IsUpdated(const commands::RendererCommand& prev_command,
               const commands::RendererCommand& new_command) {
  if (!prev_command.has_output() || !new_command.has_output()) {
    return true;
  }
  const commands::CandidateWindow& prev_cands =
      prev_command.output().candidate_window();
  const commands::CandidateWindow& new_cands =
      new_command.output().candidate_window();
  // Comparing only the first candidate misses updated text/annotations farther
  // down the page, new footer hints, and total-count changes.
  if (prev_cands.candidate_size() != new_cands.candidate_size() ||
      prev_cands.size() != new_cands.size() ||
      prev_cands.category() != new_cands.category() ||
      // A passive suggestion can become focused without a wire change to
      // Footer. An index-only footer then needs its own non-selectable row.
      GetQtCandidateFooter(prev_cands).visible !=
          GetQtCandidateFooter(new_cands).visible ||
      prev_cands.footer().SerializeAsString() !=
          new_cands.footer().SerializeAsString()) {
    return true;
  }
  for (int i = 0; i < new_cands.candidate_size(); ++i) {
    if (prev_cands.candidate(i).SerializeAsString() !=
        new_cands.candidate(i).SerializeAsString()) {
      return true;
    }
  }
  return false;
}

int GetItemWidth(const QTableWidgetItem& item) {
  QFontMetrics metrics(item.font());
  return metrics.horizontalAdvance(item.text()) + kMarginWidth;
}

int GetItemHeight(const QTableWidgetItem& item) {
  QFontMetrics metrics(item.font());
  return metrics.height() + kMarginHeight;
}

// Width of the longest explicit line, measured with the actual configured
// per-row font. Wrapped text is constrained separately by the display width.
int GetInfolistNaturalWidth(const QTableWidgetItem& item) {
  const QFontMetrics metrics(item.font());
  int max_width = 0;
  for (const QString& line : item.text().split(QLatin1Char('\n'))) {
    max_width = std::max(max_width, metrics.horizontalAdvance(line));
  }
  return max_width + kInfolistTextPadding;
}

// Use Qt text layout metrics instead of estimating line count from the full
// string width. This accounts for explicit newlines and wrapping in Japanese.
int GetInfolistWrappedHeight(const QTableWidgetItem& item, int text_width) {
  const QFontMetrics metrics(item.font());
  const QRect bounds = metrics.boundingRect(
      QRect(0, 0, std::max(1, text_width), 1000000),
      Qt::TextWordWrap | Qt::TextWrapAnywhere, item.text());
  return std::max(metrics.height(), bounds.height()) + 2 * kMarginHeight;
}

void FillCandidateHighlight(const commands::CandidateWindow& candidate_window,
                            const int row, const RendererStyle& style,
                            QTableWidget* table) {
  if (row < 0 || row >= candidate_window.candidate_size() ||
      row >= table->rowCount()) {
    return;
  }

  // Decoration is handled by CandidateTableDelegate so the border is a
  // continuous frame across all four cells, not four independent boxes.
  table->item(row, 3)->setData(
      kHasInformationRole,
      candidate_window.candidate(row).has_information_id());
  const bool focused = row == GetFocusedRow(candidate_window);
  for (int col = 0; col < table->columnCount(); ++col) {
    table->item(row, col)->setData(kIsFocusedRole, focused);
  }
  if (focused) {
    const QBrush highlight =
        QBrush(QColorFromRGBAColor(style.focused_background_color()));
    for (int col = 0; col < table->columnCount(); ++col) {
      table->item(row, col)->setBackground(highlight);
    }
    return;
  }

  const QBrush background = QBrush(
      QColorFromRGBAColor(style.candidate_style().background_color()));
  if (table->item(row, 0)->text().isEmpty()) {
    table->item(row, 0)->setBackground(background);
  } else {
    table->item(row, 0)->setBackground(
        QBrush(QColorFromRGBAColor(style.shortcut_style().background_color())));
  }
  for (int col = 1; col < table->columnCount(); ++col) {
    table->item(row, col)->setBackground(background);
  }
}

QtCandidateColumns FillCandidateWindow(
    const commands::CandidateWindow& candidate_window,
    const RendererStyle& style, QTableWidget* table, int* height_out) {
  const size_t cands_size = candidate_window.candidate_size();
  table->clearSpans();
  table->clear();
  const QtCandidateFooter footer = GetQtCandidateFooter(candidate_window);
  table->setRowCount(cands_size + (footer.visible ? 1 : 0));
  table->setColumnCount(4);
  table->setColumnWidth(0, kColumn0Width);  // shortcut
  table->setColumnWidth(3, kColumn3Width);  // infolist indicator

  int max_width0 = kColumn0Width;
  int max_width1 = 0;
  int max_width2 = 0;
  int footer_width = 0;
  int total_height = 0;

  const QBrush shortcut_brush =
      QBrush(QColorFromRGBAColor(style.shortcut_style().foreground_color()));
  const QBrush candidate_brush =
      QBrush(QColorFromRGBAColor(style.candidate_style().foreground_color()));
  const QBrush description_brush =
      QBrush(QColorFromRGBAColor(style.description_style().foreground_color()));
  const QBrush footer_text_brush =
      QBrush(QColorFromRGBAColor(style.footer_style().foreground_color()));

  // Fill the candidates
  std::string shortcut, value, description;
  for (size_t i = 0; i < cands_size; ++i) {
    const commands::CandidateWindow::Candidate& candidate =
        candidate_window.candidate(i);
    GetDisplayString(candidate, shortcut, value, description);

    // shortcut
    auto item0 = new QTableWidgetItem(QStr(shortcut));
    ApplyTextStyle(item0, style.shortcut_style(), table->font());
    item0->setForeground(shortcut_brush);
    item0->setTextAlignment(Qt::AlignCenter);
    table->setItem(i, 0, item0);

    // value
    auto item1 = new QTableWidgetItem(QStr(value));
    ApplyTextStyle(item1, style.candidate_style(), table->font());
    item1->setForeground(candidate_brush);
    table->setItem(i, 1, item1);

    // description
    auto item2 = new QTableWidgetItem(QStr(description));
    ApplyTextStyle(item2, style.description_style(), table->font());
    item2->setForeground(description_brush);
    table->setItem(i, 2, item2);

    // indicator
    auto item3 = new QTableWidgetItem();
    table->setItem(i, 3, item3);
    FillCandidateHighlight(candidate_window, i, style, table);

    max_width0 = std::max(max_width0, GetItemWidth(*item0));
    max_width1 = std::max(max_width1, GetItemWidth(*item1));
    max_width2 = std::max(max_width2, GetItemWidth(*item2));
    const int height = std::max({GetItemHeight(*item0), GetItemHeight(*item1),
                                 GetItemHeight(*item2)});
    table->setRowHeight(i, height);
    total_height += height;
  }

  // A passive suggestion must have no footer whatsoever, not even an
  // empty gradient row. This is the same rule used by Windows and macOS.
  if (footer.visible) {
    for (int i = 0; i < table->columnCount(); ++i) {
      auto* footer_item = new QTableWidgetItem();
      ApplyTextStyle(footer_item, style.footer_style(), table->font());
      footer_item->setForeground(footer_text_brush);
      footer_item->setData(kIsFooterRole, true);
      table->setItem(cands_size, i, footer_item);
    }
    auto* footer0 = table->item(cands_size, 0);
    footer0->setText(QStr(footer.label));
    if (footer.is_sub_label) {
      ApplyTextStyle(footer0, style.footer_sub_label_style(), table->font());
    }
    footer0->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table->setSpan(cands_size, 0, 1, 2);
    if (!footer.label.empty()) {
      const int left_width = std::min(360, GetItemWidth(*footer0) + kMarginWidth);
      max_width1 += std::max(0, left_width - (max_width0 + max_width1));
    }
    auto* footer2 = table->item(cands_size, 2);
    footer2->setText(QStr(footer.index));
    footer2->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    // Merge the unused information-marker column only in the footer.
    // Without this, a blank six-pixel strip sits to the right of "1/101".
    table->setSpan(cands_size, 2, 1, 2);
    const QFontMetrics footer_metrics(footer2->font());
    constexpr int kFooterIndexRightPadding = 5;
    // Focus can cross a decimal boundary or arrive after the label.
    // Reserve the widest index once for this list, independent of focus.
    if (candidate_window.footer().index_visible() && candidate_window.size()) {
      int digit_width = 0;
      for (char c = '0'; c <= '9'; ++c) {
        digit_width = std::max(
            digit_width, footer_metrics.horizontalAdvance(QChar::fromLatin1(c)));
      }
      const QString suffix = QStringLiteral("/") +
                             QString::number(candidate_window.size());
      const int index_width = footer_metrics.horizontalAdvance(suffix) +
                              (static_cast<int>(suffix.size()) - 1) * digit_width;
      footer_width = index_width + kFooterIndexRightPadding - kColumn3Width;
      max_width2 = std::max(max_width2, footer_width);
    }
    const int footer_height =
        std::max(GetItemHeight(*footer0), GetItemHeight(*footer2)) +
        style.footer_border_colors_size();
    table->setRowHeight(cands_size, footer_height);
    total_height += footer_height;
  }

  *height_out = total_height;
  return {max_width0, max_width1, max_width2, footer_width};
}

class VirtualRect {
 public:
  static VirtualRect FromNativeRect(const Rect& native_rect) {
    for (const QScreen* screen : QGuiApplication::screens()) {
      const Rect rect = TranslateToVirtual(screen, native_rect);
      const QRect screen_rect = screen->geometry();

      // Use top left to locate a screen
      if (screen_rect.contains(rect.Left(), rect.Top())) {
        return VirtualRect(rect, mozc::renderer::GetRect(screen->availableGeometry()));
      }
    }

    // If the caret is just outside a monitor (or mixed-DPI conversion is
    // ambiguous), pick the closest available working area, not the primary
    // monitor unconditionally.
    const QScreen* screen = QGuiApplication::primaryScreen();
    qint64 best_distance = std::numeric_limits<qint64>::max();
    for (const QScreen* candidate : QGuiApplication::screens()) {
      const Rect rect = TranslateToVirtual(candidate, native_rect);
      const QRect area = candidate->availableGeometry();
      const qint64 dx = std::max<qint64>(
          {static_cast<qint64>(area.left()) - rect.Left(), 0,
           static_cast<qint64>(rect.Left()) - area.right()});
      const qint64 dy = std::max<qint64>(
          {static_cast<qint64>(area.top()) - rect.Top(), 0,
           static_cast<qint64>(rect.Top()) - area.bottom()});
      const qint64 distance = dx * dx + dy * dy;
      if (distance < best_distance) {
        best_distance = distance;
        screen = candidate;
      }
    }
    if (screen == nullptr) return VirtualRect(native_rect, native_rect);
    const Rect rect = TranslateToVirtual(screen, native_rect);
    return VirtualRect(rect, mozc::renderer::GetRect(screen->availableGeometry()));
  }

  Rect GetRect() const { return rect_; }

  Rect GetMonitorRect() const { return monitor_rect_; }

 private:
  VirtualRect(const Rect& rect, const Rect& monitor_rect)
      : rect_(rect), monitor_rect_(monitor_rect) {}

  static Rect TranslateToVirtual(const QScreen* screen,
                                 const Rect& native_rect) {
    const double device_pixel_ratio = screen->devicePixelRatio();
    // screen_left, screen_top have the same value in both virtual and native
    // coordinate
    const int screen_left = screen->geometry().x();
    const int screen_top = screen->geometry().y();
    const int dx = native_rect.Left() - screen_left;
    const int dy = native_rect.Top() - screen_top;
    const int vx =
        static_cast<int>(std::floor(dx / device_pixel_ratio)) + screen_left;
    const int vy =
        static_cast<int>(std::floor(dy / device_pixel_ratio)) + screen_top;

    return Rect(vx, vy, native_rect.Width() / device_pixel_ratio,
                native_rect.Height() / device_pixel_ratio);
  }

  Rect rect_;
  Rect monitor_rect_;
};
}  // namespace

Rect QtWindowManager::UpdateCandidateWindow(
    const commands::RendererCommand& command, const Rect& preedit,
    const Rect& monitor_rect, bool refill) {
  const commands::CandidateWindow& candidate_window =
      command.output().candidate_window();

  RendererStyle selected_style;
  const auto kind =
      RendererStyleHandler::GetRendererStyleTypeForCandidateWindow(candidate_window);
  if (RendererStyleHandler::GetRendererStyleForWindowType(kind,
                                                         &selected_style) &&
      (kind != active_style_type_ ||
       selected_style.SerializeAsString() != style_.SerializeAsString())) {
    style_ = std::move(selected_style);
    active_style_type_ = kind;
    ApplyStyleToWidgets();
    refill = true;
  }

  refill = refill || IsUpdated(prev_command_, command);
  if (refill) {
    natural_columns_ = FillCandidateWindow(candidate_window, style_,
                                            candidates_, &natural_height_);
  } else {
    // Reset the previous focused highlight
    const int prev_focused =
        GetFocusedRow(prev_command_.output().candidate_window());
    FillCandidateHighlight(candidate_window, prev_focused, style_, candidates_);
  }

  const QRect former = candidates_->geometry();
  const int old_scroll = candidates_->verticalScrollBar()->value();
  const int border = std::clamp(style_.window_border(), 0, 4);
  const Size limit = QtCandidateCapacity(
      preedit, monitor_rect,
      command.application_info().composition_target().vertical_writing());
  const bool clipped = limit.height > 0 && natural_height_ + 2 * border > limit.height;
  const bool paged = candidate_window.size() > candidate_window.candidate_size();
  const int chrome = 2 * border + kColumn3Width +
                     (paged || clipped ? kPageIndicatorWidth : 0);
  const auto columns = natural_columns_.Fit(
      limit.width > 0 ? std::max(3, limit.width - chrome) : 0);
  candidates_->setColumnWidth(0, columns.shortcut);
  candidates_->setColumnWidth(1, columns.value);
  candidates_->setColumnWidth(2, columns.description);
  const int natural = natural_height_ + 2 * border;
  const int height = limit.height > 0 ? std::min(natural, limit.height) : natural;
  candidates_->resize(chrome + columns.shortcut + columns.value +
                          columns.description, height);

  // Window shape and position must be recomputed even for focus-only updates.
  // The same candidate list can move when the text caret or monitor changes.
  const auto effects =
      RendererStyleHandler::GetCandidateWindowEffectStyle(active_style_type_);
  const uint32_t corner_radius =
      RendererStyleHandler::GetCandidateWindowCornerRadius(active_style_type_);
  ApplyCandidateWindowShape(candidates_, candidate_clip_, corner_radius,
                            effects.opacity_percent);
  const Size win_size(candidates_->width(), candidates_->height());
  const Point win_pos = QtCandidatePosition(
      command, preedit, win_size, monitor_rect, columns.shortcut);
  candidates_->move(win_pos.x, win_pos.y);

  // Set the focused highlight
  FillCandidateHighlight(candidate_window, GetFocusedRow(candidate_window),
                         style_, candidates_);

  // Footer index. Keep the page indicator outside the selectable rows; a
  // native Qt scrollbar would scroll the table independently of Mozc's pages.
  const QtCandidateFooter footer = GetQtCandidateFooter(candidate_window);
  if (footer.visible) {
    candidates_->item(candidates_->rowCount() - 1, 2)
        ->setText(QStr(footer.index));
  }
  candidate_shadow_->UpdateFor(candidates_, corner_radius, effects.shadow);
  candidates_->show();
  candidates_->raise();
  // The engine owns selection. Never give a hidden scrollbar an independent
  // wheel action, but keep the current row reachable when a large font or a
  // tall page exceeds the work area.
  const int focus = GetFocusedRow(candidate_window);
  if (height < natural && focus >= 0 && focus < candidate_window.candidate_size()) {
    candidates_->scrollToItem(candidates_->item(focus, 1));
  } else if (old_scroll) {
    candidates_->verticalScrollBar()->setValue(0);
  }
  // A large configured page can span several viewports. Report the actual
  // candidate range after Qt has laid out and scrolled the rows. A footer
  // only consumes track space to the extent that it is currently visible.
  const int count = candidate_window.candidate_size();
  const int viewport = candidates_->viewport()->height();
  const int first = std::clamp(candidates_->rowAt(0), 0, count - 1);
  const int bottom = candidates_->rowAt(std::max(0, viewport - 1));
  const int last = bottom < 0 ? count - 1 : std::min(bottom, count - 1);
  const int footer_height =
      footer.visible ? std::clamp(viewport - candidates_->rowViewportPosition(count),
                                  0, candidates_->rowHeight(count)) : 0;
  page_indicator_->setGeometry(
      candidates_->width() - border - kPageIndicatorWidth, border,
      kPageIndicatorWidth,
      std::max(0, candidates_->height() - 2 * border - footer_height));
  page_indicator_->Configure(
      candidate_window.size(), candidate_window.candidate(first).index(),
      last - first + 1, QColorFromRGBAColor(style_.scrollbar_background_color()),
      QColorFromRGBAColor(style_.scrollbar_indicator_color()));
  page_indicator_->raise();
#if defined(__linux__) && !defined(__ANDROID__)
  // Hit regions can move during a style change, even on the same page.
  if (refill || former != candidates_->geometry() ||
      old_scroll != candidates_->verticalScrollBar()->value() ||
      prev_command_.application_info().linux_candidate_page() !=
                    command.application_info().linux_candidate_page()) {
    wheel_delta_ = 0;
    pressed_row_ = -1;
    pressed_page_.clear();
  }
#endif
  return GetRect(candidates_->geometry());
}

bool QtWindowManager::ShouldShowInfolistWindow(
    const commands::RendererCommand& command) {
  if (!command.output().has_candidate_window()) {
    return false;
  }

  const commands::CandidateWindow& candidate_window =
      command.output().candidate_window();
#if defined(__linux__) && !defined(__ANDROID__)
  return unix_frontend::HasRenderableUsageList(candidate_window);
#else
  if (candidate_window.candidate_size() <= 0) {
    return false;
  }

  if (!candidate_window.has_usages() || !candidate_window.has_focused_index()) {
    return false;
  }

  if (candidate_window.usages().information_size() <= 0) {
    return false;
  }

  // Converts candidate's index to column row index.
  const int focused_row =
      candidate_window.focused_index() - candidate_window.candidate(0).index();
  if (focused_row < 0 || focused_row >= candidate_window.candidate_size()) {
    return false;
  }

  if (!candidate_window.candidate(focused_row).has_information_id()) {
    return false;
  }

  return true;
#endif
}

#if defined(__linux__) && !defined(__ANDROID__)
// Read only the current page. A caret update can change the screen or the
// available space during the delay. The timer owns no command or text.
void QtWindowManager::OnInfolistTimeout() {
  if (!candidates_->isVisible() || !ShouldShowCandidateWindow(prev_command_) ||
      !ShouldShowInfolistWindow(prev_command_)) {
    return;
  }
  const VirtualRect placement =
      VirtualRect::FromNativeRect(QtNativePreeditRect(prev_command_));
  ShowInfolist(prev_command_, GetRect(candidates_->geometry()),
               placement.GetRect(), placement.GetMonitorRect(),
               /*same_page=*/false);
  if (infolist_->isVisible()) {
    reading_->Retire();
    status_->hide();
  }
}
#endif

void QtWindowManager::UpdateInfolistWindow(
    const commands::RendererCommand& command,
    const Rect& candidate_window_rect, const Rect& preedit,
    const Rect& monitor_rect, bool refresh_style) {
  const bool show = ShouldShowInfolistWindow(command);
#if defined(__linux__) && !defined(__ANDROID__)
  const auto& ticket = command.application_info().linux_candidate_page();
  const auto& window = command.output().candidate_window();
  const auto& previous = prev_command_.output().candidate_window();
  // Internal style refresh always replays the current command, including
  // display-only sessions without click tickets. New client commands still
  // require a matching ticket to retain the timer and scroll position.
  const bool same = refresh_style ||
      (!ticket.empty() &&
       ticket == prev_command_.application_info().linux_candidate_page() &&
       window.focused_index() == previous.focused_index() &&
       window.usages().SerializeAsString() == previous.usages().SerializeAsString());
  const uint32_t delay = window.usages().delay();
  if (!show || delay == 0) {
    infolist_timer_.stop();
  } else if (!same || (!infolist_->isVisible() && !infolist_timer_.isActive())) {
    infolist_timer_.start(static_cast<int>(
        std::min<uint32_t>(delay, std::numeric_limits<int>::max())));
  }
  const bool ready = show && !infolist_timer_.isActive();
#else
  const bool ready = show;
  const bool same = false;
#endif
  if (!ready) {
    infolist_->hide();
    infolist_->setRowCount(0);
    infolist_shadow_->hide();
    return;
  }
  if (refresh_style) measured_capacity_ = {};
  ShowInfolist(command, candidate_window_rect, preedit, monitor_rect, same);
}

Size QtWindowManager::PopulateInfolist(const commands::InformationList& info,
                                       Size capacity) {
  infolist_->clear();

  const size_t size = info.information_size();

  infolist_->setColumnCount(1);
  infolist_->setRowCount(size * 2 + 1);  // +1 is for the caption title.

  const int border = std::clamp(style_.infolist_style().window_border(), 0, 4);
  int natural_width = kInfolistMinWidth;

  // Caption title
  absl::string_view caption = style_.infolist_style().caption_string();
  QTableWidgetItem* infolist_title = new QTableWidgetItem(QStr(caption));
  ApplyTextStyle(infolist_title, style_.infolist_style().caption_style(),
                 infolist_->font());
  infolist_title->setBackground(QBrush(
      QColorFromRGBAColor(style_.infolist_style().caption_background_color())));
  infolist_title->setForeground(QBrush(
      QColorFromRGBAColor(style_.infolist_style().caption_style().foreground_color())));
  infolist_->setItem(0, 0, infolist_title);
  natural_width = std::max(natural_width, GetInfolistNaturalWidth(*infolist_title));

  for (int i = 0; i < size; ++i) {
    const int title_row = i * 2 + 1;
    const int desc_row = i * 2 + 2;
    const std::string title = info.information(i).title();
    const std::string desc = info.information(i).description();
    auto* qtitle = new QTableWidgetItem(QString::fromUtf8(title.c_str()));
    auto* qdesc = new QTableWidgetItem(QString::fromUtf8(desc.c_str()));
    ApplyTextStyle(qtitle, style_.infolist_style().title_style(),
                   infolist_->font());
    ApplyTextStyle(qdesc, style_.infolist_style().description_style(),
                   infolist_->font());
    qtitle->setForeground(QBrush(QColorFromRGBAColor(
        style_.infolist_style().title_style().foreground_color())));
    qdesc->setForeground(QBrush(QColorFromRGBAColor(
        style_.infolist_style().description_style().foreground_color())));
    // The infolist has a translucent top-level surface for rounded corners.
    // Paint every row explicitly; otherwise unfocused rows remain transparent.
    // The focused row below overrides these base colors as intended.
    qtitle->setBackground(QBrush(QColorFromRGBAColor(
        style_.infolist_style().title_style().background_color())));
    qdesc->setBackground(QBrush(QColorFromRGBAColor(
        style_.infolist_style().description_style().background_color())));

    // setItem(row, column, item): preserve the existing title/description order.
    infolist_->setItem(title_row, 0, qtitle);
    infolist_->setItem(desc_row, 0, qdesc);
    natural_width = std::max({natural_width,
                              GetInfolistNaturalWidth(*qtitle),
                              GetInfolistNaturalWidth(*qdesc)});

    if (info.focused_index() == i) {
      const QBrush highlight = QBrush(
          QColorFromRGBAColor(style_.infolist_style().focused_background_color()));
      qtitle->setBackground(highlight);
      qdesc->setBackground(highlight);
    }
  }

  const int width = std::min(
      std::max(kInfolistMinWidth, natural_width + 2 * border), capacity.width);
  const int max_screen_height = capacity.height;

  // A vertical scrollbar reduces the width available for text. Measure once
  // without it, then remeasure with the scrollbar if clipping is necessary.
  const auto measure_rows = [&](int scrollbar_width) {
    const int text_width = std::max(
        1, width - 2 * border - scrollbar_width - kInfolistTextPadding);
    int height = 12;  // Preserve the existing outer vertical margin.
    for (int row = 0; row < infolist_->rowCount(); ++row) {
      const QTableWidgetItem* item = infolist_->item(row, 0);
      const int row_height = GetInfolistWrappedHeight(*item, text_width);
      infolist_->setRowHeight(row, row_height);
      height += row_height;
    }
    return height + 2 * border;
  };

  int scrollbar_width = 0;
  int content_height = measure_rows(0);
  if (content_height > max_screen_height) {
    scrollbar_width = infolist_->style()->pixelMetric(
        QStyle::PM_ScrollBarExtent, nullptr, infolist_);
    content_height = measure_rows(scrollbar_width);
  }
  const int height = std::min(content_height, max_screen_height);
  infolist_->setColumnWidth(
      0, std::max(1, width - 2 * border - scrollbar_width));
  return Size(width, height);
}

void QtWindowManager::ShowInfolist(
    const commands::RendererCommand& command,
    const Rect& candidate_window_rect, const Rect& preedit,
    const Rect& monitor_rect, bool same_page) {
  const bool keep_scroll = same_page && infolist_->isVisible();
  const int scroll = infolist_->verticalScrollBar()->value();
  // A narrow monitor may be smaller than the nominal minimum width.
  Size capacity = QtInfolistCapacity(
      preedit, candidate_window_rect, monitor_rect,
      Size(std::max(1, monitor_rect.Width() - 2 * kInfolistScreenMargin),
           std::max(1, monitor_rect.Height() - 2 * kInfolistScreenMargin)),
      kInfolistMinWidth);
  capacity.width = std::min(capacity.width, kInfolistMaxWidth);
  const int border = std::clamp(style_.infolist_style().window_border(), 0, 4);
  if (capacity.height < infolist_->fontMetrics().height() + 2 * border) {
    infolist_->hide();
    infolist_->setRowCount(0);
    infolist_shadow_->hide();
    return;
  }

  const auto& info = command.output().candidate_window().usages();
  // Caret-only updates can reuse the current wrapped rows. Do not retain
  // another copy of the text. Always recompute placement and shadow.
  const QRect area(monitor_rect.Left(), monitor_rect.Top(),
                   monitor_rect.Width(), monitor_rect.Height());
  const QSize room(capacity.width, capacity.height);
  Size infolist_size(infolist_->width(), infolist_->height());
  if (!keep_scroll || room != measured_capacity_ || area != measured_area_ ||
      measured_dpr_ != infolist_->devicePixelRatioF() ||
      measured_dpi_ != infolist_->logicalDpiY()) {
    infolist_size = PopulateInfolist(info, capacity);
    measured_capacity_ = room;
    measured_area_ = area;
    measured_dpr_ = infolist_->devicePixelRatioF();
    measured_dpi_ = infolist_->logicalDpiY();
  }
  const Rect infolist_rect = QtInfolistPosition(
      command, preedit, candidate_window_rect, infolist_size, monitor_rect);

  infolist_->move(infolist_rect.Left(), infolist_rect.Top());
  infolist_->resize(infolist_size.width, infolist_size.height);
  infolist_->verticalScrollBar()->setValue(keep_scroll ? scroll : 0);
  // The infolist currently inherits the candidate window effect; its palette
  // remains independent, as defined in RendererStyle::InfolistStyle.
  const auto effects =
      RendererStyleHandler::GetCandidateWindowEffectStyle(active_style_type_);
  const uint32_t radius =
      RendererStyleHandler::GetCandidateWindowCornerRadius(active_style_type_);
  ApplyCandidateWindowShape(infolist_, infolist_clip_, radius,
                            effects.opacity_percent);
  infolist_shadow_->UpdateFor(infolist_, radius, effects.shadow);
  infolist_->show();
#if defined(__linux__) && !defined(__ANDROID__)
  if (!keep_scroll) {
    // Start at the caption unless the focused headword would be offscreen.
    const int title = 1 + 2 * info.focused_index();
    if (infolist_->rowViewportPosition(title + 1) >=
        infolist_->viewport()->height()) {
      infolist_->scrollToItem(infolist_->item(title, 0),
                              QAbstractItemView::PositionAtTop);
    }
  }
#endif
  infolist_->raise();
}

void QtWindowManager::UpdateLayout(const commands::RendererCommand& command,
                                   bool refresh_style) {
  const bool page = ShouldShowCandidateWindow(command);
  bool decoration = false;
#if defined(__linux__) && !defined(__ANDROID__)
  const auto& info = command.application_info();
  const bool eligible = command.visible() && command.has_preedit_rectangle() &&
      info.input_framework() == commands::RendererCommand::ApplicationInfo::IBus &&
      !ShouldHideConversionStatusForCandidate(command.output(), page);
  const bool badge = eligible && info.has_linux_conversion_status();
  const bool ruby = eligible && reading_placement_.enabled &&
      !command.output().has_result() && !command.output().has_deletion_range() &&
      !command.output().candidate_window().has_focused_index() &&
      unix_frontend::IsPanelReading(info.linux_live_reading());
  decoration = badge || ruby;
#endif
  if (!page) {
    if (!decoration || candidates_->isVisible()) HideAllWindows();
    if (!decoration) return;
  }

  // IBus reports device pixels. The exclusive right edge of the candidate
  // window can already be on a different screen with a different scale.
  const VirtualRect placement =
      VirtualRect::FromNativeRect(QtNativePreeditRect(command));
  const Rect preedit = placement.GetRect();
  const Rect work_area = placement.GetMonitorRect();
  Rect candidate;
  if (page) {
    candidate = UpdateCandidateWindow(command, preedit, work_area, refresh_style);
    UpdateInfolistWindow(command, candidate, preedit, work_area, refresh_style);
  }
#if defined(__linux__) && !defined(__ANDROID__)
  // The toolkit may expose a zero-width insertion caret in a vertical
  // field. Give that line one logical pixel only for decoration placement,
  // after scaling. Keep the original rectangle for candidate positioning.
  Rect anchor = preedit;
  if (info.composition_target().vertical_writing() && anchor.Width() == 0 &&
      anchor.Height() > 0) {
    anchor.size.width = 1;
  }
  const Rect* obstacle = page ? &candidate : nullptr;
  Rect bounds;
  const bool shown = ruby && !infolist_->isVisible() &&
      reading_->Present(info.linux_live_reading(), reading_placement_, anchor,
                        work_area, obstacle,
                        info.composition_target().vertical_writing(), &bounds);
  if (!shown) reading_->Retire();
  if (badge && !infolist_->isVisible()) {
    status_->Present(command, status_style_, anchor, work_area,
                     obstacle, shown ? &bounds : nullptr);
  } else {
    status_->hide();
  }
#endif
  prev_command_ = command;
#if defined(__linux__) && !defined(__ANDROID__)
  if (!shown && info.has_linux_live_reading()) {
    prev_command_.mutable_application_info()->clear_linux_live_reading();
  }
#endif
}

bool QtWindowManager::Activate() {
  DLOG(INFO) << "Activate";
  return true;
}

bool QtWindowManager::IsAvailable() const {
  DLOG(INFO) << "IsAvailable";
  return true;
}

bool QtWindowManager::ExecCommand(const commands::RendererCommand& command) {
  switch (command.type()) {
    case commands::RendererCommand::NOOP:
      break;
    case commands::RendererCommand::SHUTDOWN:
      // TODO(nona): Implement shutdown command.
      DLOG(ERROR) << "Shutdown command is not implemented.";
      return false;
      break;
    case commands::RendererCommand::UPDATE:
      if (!command.visible()) {
        HideAllWindows();
      } else {
        UpdateLayout(command);
      }
      return true;
      break;
    default:
      LOG(WARNING) << "Unknown command: " << command.type();
      break;
  }
  return true;
}

bool QtWindowManager::SetSendCommandInterface(
    client::SendCommandInterface* send_command_interface) {
  send_command_interface_ = send_command_interface;
  return true;
}

void QtWindowManager::SetWindowPos(int x, int y) { candidates_->move(x, y); }

}  // namespace renderer
}  // namespace mozc

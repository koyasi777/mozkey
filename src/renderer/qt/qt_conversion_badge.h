// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_RENDERER_QT_QT_CONVERSION_BADGE_H_
#define MOZC_RENDERER_QT_QT_CONVERSION_BADGE_H_

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QString>

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "protocol/config.pb.h"
#include "renderer/conversion_status_indicator.h"

namespace mozc::renderer {

// A single measuring and painting path for the preferences preview and the
// live widget. All lengths are logical pixels. No user input or markup.
class QtConversionBadge {
  using Config = config::Config;
  using Status = ConversionDisplayStatus;

 public:
  QtConversionBadge(const Config::ConversionStatusIndicatorStyle& style,
                    Status status, QFont font, bool vertical, bool japanese)
      : font_(font), color_(ConversionStatusColor(status, style)),
        foreground_(style.text_color()), border_(style.border_color()),
        stroke_(std::min(style.border_width(), 5u)),
        opacity_(std::clamp(style.opacity_percent(), 20u, 100u) / 100.0),
        shadow_(std::min(style.shadow_size(), 24u)),
        shadow_alpha_(std::min(style.shadow_opacity_percent(), 100u)) {
    const bool circle = style.shape() == Config::CONVERSION_STATUS_CIRCLE;
    dot_ = !circle && style.label() == Config::CONVERSION_STATUS_FULL_LABEL;
    if (style.label() != Config::CONVERSION_STATUS_COLOR_ONLY) {
      switch (status) {
        case Status::kReading:
          title_ = dot_ ? (japanese ? QStringLiteral("入力中")
                                   : QStringLiteral("Composing"))
                        : QStringLiteral("あ");
          break;
        case Status::kMozc: title_ = dot_ ? QStringLiteral("Mozc") : QStringLiteral("M"); break;
        case Status::kZenzPending: title_ = dot_ ? QStringLiteral("AI…") : QStringLiteral("…"); break;
        case Status::kZenz: title_ = dot_ ? QStringLiteral("AI") : QStringLiteral("A"); break;
        case Status::kHidden: break;
      }
    }
    if (!style.font_family().empty() && style.font_family().size() <= 256) {
      font_.setFamily(QString::fromStdString(style.font_family()));
    }
    font_.setPointSize(std::clamp(style.font_size(), 8u, 24u));
    font_.setWeight(QFont::Medium);
    const int reduction = ConversionStatusVerticalFullLabelFontReduction(style, vertical);
    if (reduction) {
      font_.setPixelSize(std::max(1, qRound(font_.pointSizeF() *
          QFontMetrics(font_).fontDpi() / 72.0) - reduction));
    }
    const int h = std::clamp(style.height(), 12u, 100u);
    int w = std::clamp(ConversionStatusHorizontalMinimumWidth(status, style), 12, 240);
    if (circle) {
      w = h;
    } else if (!title_.isEmpty()) {
      w = std::max(w, QFontMetrics(font_).horizontalAdvance(title_) + 28);
    }
    radius_ = style.shape() == Config::CONVERSION_STATUS_ROUNDED_RECT
                  ? std::min<int>(std::min(50u, style.corner_radius()), h / 2)
                  : h / 2;
    const double angle = (style.shadow_angle_degrees() % 360) * 3.141592653589793 / 180;
    const double distance = std::min(style.shadow_distance(), 24u);
    shift_ = QPointF(std::cos(angle) * distance, std::sin(angle) * distance);
    chip_ = QRectF(-w / 2.0, -h / 2.0, w, h);
    QRectF ink = chip_.adjusted(-stroke_/2., -stroke_/2., stroke_/2., stroke_/2.);
    if (shadow_ && shadow_alpha_) {
      ink |= chip_.adjusted(-shadow_/2., -shadow_/2., shadow_/2., shadow_/2.)
                 .translated(shift_);
    }
    bounds_ = ink.toAlignedRect();
  }

  QRect bounds() const { return bounds_; }

  // Origin is the center of the colored chip, independent of its shadow.
  void Draw(QPainter& p) const {
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    if (shadow_alpha_) {
      for (int i = shadow_; i > 0; --i) {
        const int alpha = shadow_alpha_ * (shadow_ - i + 1) / (shadow_ * 2);
        p.setBrush(QColor(0, 0, 0, alpha));
        p.drawRoundedRect(chip_.adjusted(-i/2., -i/2., i/2., i/2.).translated(shift_),
                          radius_ + i/2., radius_ + i/2.);
      }
    }
    p.setOpacity(opacity_);
    QLinearGradient gradient(chip_.topLeft(), chip_.bottomLeft());
    gradient.setColorAt(0, color_.lighter(113));
    gradient.setColorAt(1, color_);
    p.setBrush(gradient);
    if (stroke_) p.setPen(QPen(border_, stroke_));
    p.drawRoundedRect(chip_, radius_, radius_);
    if (!title_.isEmpty()) {
      QRectF label = chip_;
      if (dot_) {
        p.setPen(Qt::NoPen);
        QColor dot = foreground_;
        dot.setAlpha(215);
        p.setBrush(dot);
        p.drawEllipse(QPointF(label.left() + 12, 0), 2.5, 2.5);
        label.adjust(17, 0, -3, 0);
      }
      p.setPen(foreground_);
      p.setFont(font_);
      // A small circle or a short custom chip must not trim a glyph.
      const QFontMetrics metrics(font_);
      const qreal scale = std::min({1.0,
          std::max(1.0, label.width() - stroke_) /
              std::max(1, metrics.horizontalAdvance(title_)),
          (label.height() - stroke_) / std::max(1, metrics.height())});
      p.translate(label.center());
      p.scale(scale, scale);
      p.drawText(QRectF(-label.width()/2/scale, -label.height()/2/scale,
                        label.width()/scale, label.height()/scale),
                 Qt::AlignCenter, title_);
    }
    p.restore();
  }

 private:
  QFont font_;
  QColor color_, foreground_, border_;
  int stroke_;
  double opacity_;
  int shadow_, shadow_alpha_, radius_;
  bool dot_;
  QString title_;
  QPointF shift_;
  QRectF chip_;
  QRect bounds_;
};

}  // namespace mozc::renderer
#endif  // MOZC_RENDERER_QT_QT_CONVERSION_BADGE_H_

// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_RENDERER_QT_QT_READING_LAYOUT_H_
#define MOZC_RENDERER_QT_QT_READING_LAYOUT_H_

#include <QFont>
#include <QGlyphRun>
#include <QList>
#include <QPainter>
#include <QSize>
#include <QString>
#include <vector>

namespace mozc::renderer {

// One transient layout per visible reading. Keep no text or cross-field cache.
// A failed fit discards all columns, never a suffix of the composition.
class QtReadingLayout {
 public:
  bool LayoutHorizontal(const QString& text, const QFont& face, QSize limit);
  bool LayoutVertical(const QString& text, const QFont& face, QSize limit);
  QSize size() const { return size_; }
  void Paint(QPainter* painter, QPoint origin) const;

 private:
  struct Cell {
    QList<QGlyphRun> runs;
    QRectF bounds;
    bool rotated;
    bool break_before;
    int width;
    int height;
    int column = 0;
    int top = 0;
  };
  struct Column {
    int width = 0;
    int height = 0;
    int left = 0;
  };
  struct Tail {
    char32_t penultimate = 0;
    char32_t last = 0;
    bool single = false;
  };
  bool ShapeRows(const QString& text, const QFont& face, QSize limit,
                 bool prefer_words);
  bool Build(const QString& text, const QFont& face, QSize limit);
  bool Append(const QString& text, const QFont& face, bool rotate, QSize limit,
              Tail& tail);
  bool Pack(QSize limit, bool prefer_breaks);
  std::vector<Cell> cells_;
  std::vector<Column> columns_;
  QSize size_{0, 0};
};

}  // namespace mozc::renderer
#endif  // MOZC_RENDERER_QT_QT_READING_LAYOUT_H_

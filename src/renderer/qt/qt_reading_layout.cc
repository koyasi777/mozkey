// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "renderer/qt/qt_reading_layout.h"

#include <QTextBoundaryFinder>
#include <QTextLayout>
#include <QTextOption>
#include <QtGlobal>
#include <algorithm>
#include <iterator>
#include <utility>

#include "unix/common/japanese_break.h"

namespace mozc::renderer {
namespace {

// UAX #50. Apply the orientation to the whole extended grapheme cluster.
// A sideways run is shaped as a unit to preserve kerning and joining.
enum class Orientation { kU, kR, kTu, kTr };
struct Range {
  char32_t first;
  char32_t last;
  Orientation property;
};
constexpr Range kRanges[] = {
#include "renderer/qt/vertical_orientation.inc"
};

Orientation Classify(char32_t c) {
  auto it = std::lower_bound(std::begin(kRanges), std::end(kRanges), c,
                             [](const Range& r, char32_t v) { return r.last < v; });
  return it != std::end(kRanges) && it->first <= c ? it->property
                                                   : Orientation::kR;
}

// A font may support 'vert' only for some punctuation. Compare the actual
// substitution rather than detecting only the presence of a feature table.
bool HasAlternate(const QString& cluster, const QFont& normal,
                  const QFont& vertical) {
  const auto shape = [&](const QFont& font) {
    QTextLayout layout(cluster, font);
    layout.beginLayout();
    layout.createLine();
    layout.endLayout();
    return layout.glyphRuns();
  };
  const auto a = shape(normal);
  const auto b = shape(vertical);
  if (a.size() != b.size()) return false;
  for (int i = 0; i < a.size(); ++i) {
    if (a[i].glyphIndexes() != b[i].glyphIndexes()) return true;
  }
  return false;
}

bool Measure(const QTextLine& line, const QList<QGlyphRun>& glyphs,
             QRectF* bounds) {
  // Include both the advance (spaces, ideographic punctuation) and ink
  // (negative bearings, marks, fonts substituted for a missing glyph).
  QRectF box(0, 0, line.horizontalAdvance(), line.height());
  for (const auto& run : glyphs) {
    const auto ids = run.glyphIndexes();
    const auto points = run.positions();
    const auto raw = run.rawFont();
    if (!raw.isValid() || ids.size() != points.size()) return false;
    for (int i = 0; i < ids.size(); ++i) {
      box |= raw.boundingRect(ids[i]).translated(points[i]);
    }
  }
  *bounds = box;
  return true;
}

}  // namespace

bool QtReadingLayout::LayoutHorizontal(const QString& text, const QFont& face,
                                       QSize limit) {
  *this = {};
  if (text.isEmpty() || text.size() > 4096 || limit.isEmpty()) return false;
  // Shape at the available width once. Shrinking the actual window must
  // never re-wrap the measured reading or drop a partial last line.
  if (ShapeRows(text, face, limit, true)) return true;
  *this = {};
  if (ShapeRows(text, face, limit, false)) return true;
  *this = {};
  return false;
}

bool QtReadingLayout::ShapeRows(const QString& text, const QFont& face,
                                QSize limit, bool prefer_words) {
  QTextOption options;
  options.setAlignment(Qt::AlignLeft | Qt::AlignAbsolute);
  options.setWrapMode(prefer_words ? QTextOption::WrapAtWordBoundaryOrAnywhere
                                   : QTextOption::WrapAnywhere);
  options.setFlags(QTextOption::IncludeTrailingSpaces);
  QTextLayout layout(text, face);
  layout.setTextOption(options);
  layout.beginLayout();
  int consumed = 0;
  while (consumed < text.size()) {
    QTextLine line = layout.createLine();
    if (!line.isValid()) return false;
    line.setLineWidth(limit.width());
    if (line.textStart() != consumed || line.textLength() <= 0) return false;
    consumed += line.textLength();
    auto glyphs = line.glyphRuns();
    QRectF box;
    if (!Measure(line, glyphs, &box)) return false;
    const int width = qCeil(box.width());
    const int height = qCeil(box.height());
    if (width <= 0 || height <= 0 || width > limit.width() ||
        size_.height() > limit.height() - height) return false;
    cells_.push_back({std::move(glyphs), box, false, false, width, height,
                      0, size_.height()});
    size_.rwidth() = std::max(width, size_.width());
    size_.rheight() += height;
  }
  layout.endLayout();
  // Horizontal lines are left aligned. Only vertical cells need columns.
  return consumed == text.size();
}

bool QtReadingLayout::LayoutVertical(const QString& text, const QFont& face,
                               QSize limit) {
  *this = {};
  if (text.isEmpty() || text.size() > 4096 || limit.isEmpty() ||
      !Build(text, face, limit)) {
    *this = {};
    return false;
  }
  return true;
}

bool QtReadingLayout::Build(const QString& text, const QFont& face,
                              QSize limit) {
  QFont vertical = face;
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
  vertical.setFeature("vert", 1);
#endif
  QTextBoundaryFinder breaks(QTextBoundaryFinder::Grapheme, text);
  int run = 0;
  Tail tail;
  for (int begin = 0; begin < text.size();) {
    const int end = breaks.toNextBoundary();
    if (end <= begin) return false;
    const char32_t first = text[begin].isHighSurrogate() && end > begin + 1
        ? QChar::surrogateToUcs4(text[begin], text[begin + 1])
        : text[begin].unicode();
    const auto orientation = Classify(first);
    if (orientation != Orientation::kR) {
      if (run < begin && !Append(text.mid(run, begin - run), face, true, limit, tail)) {
        return false;
      }
      const QString cluster = text.mid(begin, end - begin);
      const bool rotate = orientation == Orientation::kTr &&
                          (face == vertical || !HasAlternate(cluster, face, vertical));
      const bool substitute = !rotate && orientation != Orientation::kU;
      if (!Append(cluster, substitute ? vertical : face, rotate, limit, tail)) {
        return false;
      }
      run = end;
    }
    begin = end;
  }
  if (run < text.size() && !Append(text.mid(run), face, true, limit, tail)) return false;
  // Prefer a natural boundary. If moving a whole group to the next
  // column would hide the reading, retry the original tight packing.
  return Pack(limit, true) || Pack(limit, false);
}

bool QtReadingLayout::Pack(QSize limit, bool prefer_breaks) {
  columns_.clear();
  size_ = {0, 0};
  for (size_t begin = 0; begin < cells_.size();) {
    size_t end = begin;
    size_t last_break = begin;
    int height = 0;
    while (end < cells_.size() && height <= limit.height() - cells_[end].height) {
      if (cells_[end].break_before) last_break = end;
      height += cells_[end++].height;
    }
    if (end == begin) return false;
    if (prefer_breaks && end < cells_.size() && !cells_[end].break_before &&
        last_break > begin) {
      end = last_break;
    }
    Column& column = columns_.emplace_back();
    while (begin < end) {
      Cell& cell = cells_[begin++];
      cell.column = static_cast<int>(columns_.size()) - 1;
      cell.top = column.height;
      column.height += cell.height;
      column.width = std::max(column.width, cell.width);
    }
    if (size_.width() > limit.width() - column.width) return false;
    size_.rwidth() += column.width;
    size_.setHeight(std::max(size_.height(), column.height));
  }
  int x = size_.width();
  for (auto& column : columns_) {
    x -= column.width;
    column.left = x;
  }
  return !cells_.empty();
}

bool QtReadingLayout::Append(const QString& text, const QFont& face,
                               bool rotate, QSize limit, Tail& tail) {
  QTextOption options;
  options.setAlignment(Qt::AlignLeft | Qt::AlignAbsolute);
  options.setWrapMode(rotate ? QTextOption::WrapAnywhere : QTextOption::NoWrap);
  options.setFlags(QTextOption::IncludeTrailingSpaces);
  QTextLayout layout(text, face);
  layout.setTextOption(options);
  layout.beginLayout();
  for (;;) {
    QTextLine line = layout.createLine();
    if (!line.isValid()) break;
    line.setLineWidth(rotate ? limit.height() : limit.width());
    auto glyphs = line.glyphRuns();
    QRectF box;
    if (!Measure(line, glyphs, &box)) return false;
    const int w = qCeil(rotate ? box.height() : box.width());
    const int h = qCeil(rotate ? box.width() : box.height());
    if (w <= 0 || h <= 0 || w > limit.width() || h > limit.height()) return false;
    // Non-rotated units are whole graphemes. Sideways runs remain
    // shaped together, including any punctuation at either edge.
    const int start = line.textStart();
    if (line.textLength() <= 0) return false;
    const char32_t first = text[start].unicode();
    // Delay the decision on both sides of a separator until its right
    // neighbour is known. A multi-character run is already one cell.
    const bool number = unix_frontend::japanese_break::NumericTriple(
        tail.penultimate, tail.last, first);
    if (number && tail.single) cells_.back().break_before = false;
    // The separator and the next digit can also start the *same*
    // sideways run, e.g. the ASCII suffix of a fullwidth amount ３.14.
    const bool leading_separator =
        rotate && line.textLength() > 1 &&
        unix_frontend::japanese_break::NumericTriple(
            tail.last, first, text[start + 1].unicode());
    const bool boundary = !number && !leading_separator &&
        unix_frontend::japanese_break::Allowed(tail.last, first);
    const int last = start + line.textLength() - 1;
    tail.single = !rotate || last == start;
    tail.penultimate = tail.single ? tail.last : text[last - 1].unicode();
    tail.last = tail.single ? first : text[last].unicode();
    cells_.push_back({std::move(glyphs), box, rotate, boundary, w, h});
  }
  layout.endLayout();
  return true;
}

void QtReadingLayout::Paint(QPainter* painter, QPoint origin) const {
  for (const Cell& cell : cells_) {
    painter->save();
    const qreal width = cell.rotated ? cell.bounds.height() : cell.bounds.width();
    qreal left = origin.x();
    if (!columns_.empty()) {
      const Column& column = columns_[cell.column];
      left += column.left + (column.width - width) / 2;
    }
    painter->translate(left, origin.y() + cell.top);
    if (cell.rotated) {
      painter->translate(width, 0);
      painter->rotate(90);
    }
    for (const auto& run : cell.runs) {
      painter->drawGlyphRun(-cell.bounds.topLeft(), run);
    }
    painter->restore();
  }
}

}  // namespace mozc::renderer

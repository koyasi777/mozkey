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

#include "renderer/table_layout.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>

#include "base/coordinates.h"
#include "renderer/candidate_appearance_metrics.h"
#include "renderer/candidate_selection_layout.h"
#include "renderer/candidate_window_chrome_layout.h"
#include "testing/gunit.h"

namespace mozc {
namespace renderer {

#define EXPECT_SIZE_EQ(expect_width, expect_height, actual_size) \
  do {                                                           \
    EXPECT_EQ((actual_size).width, (expect_width));              \
    EXPECT_EQ((actual_size).height, (expect_height));            \
  } while (false)

#define EXPECT_RECT_EQ(expect_left, expect_top, expect_width, expect_height, \
                       actual_rect)                                          \
  do {                                                                       \
    EXPECT_EQ((actual_rect).origin.x, (expect_left));                        \
    EXPECT_EQ((actual_rect).origin.y, (expect_top));                         \
    EXPECT_EQ((actual_rect).Width(), (expect_width));                        \
    EXPECT_EQ((actual_rect).Height(), (expect_height));                      \
  } while (false)

// Represents the column structure of the macOS candidate table view.
// Note: This is defined locally here and not shared with CandidateView.h
// because CandidateView.h depends on Cocoa framework, which is not available in
// cross-platform test environments like Linux.
enum ColumnType {
  kColumnShortcut = 0,  // Show candidate shortcut key.
  kColumnGap1,          // Padding region between shortcut and candidate string.
  kColumnCandidate,     // Show candidate string value.
  kColumnDescription,   // Show description annotation message.
  kNumberOfColumns,     // Number of columns. (This item should be last).
};

TEST(TableLayoutTest, AllElement) {
  constexpr int kWindowBorder = 1;
  constexpr int kNumberOfRow = 10;
  constexpr int kHeaderHeight = 9;
  constexpr int kFooterHeight = 13;
  constexpr int kVSCrollBarWidth = 11;
  constexpr int kRowRectPadding = 2;

  TableLayout layout;
  layout.Initialize(kNumberOfRow, kNumberOfColumns);
  layout.SetVScrollBar(kVSCrollBarWidth);
  layout.SetRowRectPadding(kRowRectPadding);
  layout.SetWindowBorder(kWindowBorder);

  const Size kGap1(5, 0);

  layout.EnsureHeaderSize(Size(0, kHeaderHeight));
  layout.EnsureFooterSize(Size(0, kFooterHeight));

  layout.EnsureCellSize(kColumnGap1, kGap1);
  for (size_t row = 0; row < kNumberOfRow; ++row) {
    const Size candidate(row + 1, 10);
    const Size description(15, 5);
    layout.EnsureCellSize(kColumnCandidate, candidate);
    layout.EnsureCellSize(kColumnDescription, description);
  }

  layout.FreezeLayout();

  EXPECT_SIZE_EQ(47, 164, layout.GetTotalSize());
  EXPECT_RECT_EQ(1, 1, 45, 9, layout.GetHeaderRect());
  EXPECT_RECT_EQ(1, 150, 45, 13, layout.GetFooterRect());
  EXPECT_RECT_EQ(35, 10, 11, 140, layout.GetVScrollBarRect());
  EXPECT_RECT_EQ(1, 24, 34, 14, layout.GetRowRect(1));
  EXPECT_RECT_EQ(8, 10, 10, 140, layout.GetColumnRect(kColumnCandidate));
  EXPECT_RECT_EQ(3, 26, 0, 10, layout.GetCellRect(1, kColumnShortcut));
  // Although the specified cell with of column 1 is 2, the actual layout
  // width of this cell is 10 because of the width of column 9.
  EXPECT_RECT_EQ(8, 26, 10, 10, layout.GetCellRect(1, kColumnCandidate));
  EXPECT_RECT_EQ(18, 26, 15, 10, layout.GetCellRect(1, kColumnDescription));
}

TEST(TableLayoutTest, AllElementWithMinimumFooterWidth) {
  constexpr int kWindowBorder = 1;
  constexpr int kNumberOfRow = 10;
  constexpr int kHeaderHeight = 9;
  constexpr int kFooterHeight = 13;
  constexpr int kFooterWidth = 100;
  constexpr int kVSCrollBarWidth = 11;
  constexpr int kRowRectPadding = 2;

  TableLayout layout;
  layout.Initialize(kNumberOfRow, kNumberOfColumns);
  layout.SetVScrollBar(kVSCrollBarWidth);
  layout.SetRowRectPadding(kRowRectPadding);
  layout.SetWindowBorder(kWindowBorder);

  const Size kGap1(5, 0);

  layout.EnsureHeaderSize(Size(0, kHeaderHeight));
  layout.EnsureFooterSize(Size(kFooterWidth, kFooterHeight));

  layout.EnsureCellSize(kColumnGap1, kGap1);
  for (size_t row = 0; row < kNumberOfRow; ++row) {
    const Size candidate(row + 1, 10);
    const Size description(15, 5);
    layout.EnsureCellSize(kColumnCandidate, candidate);
    layout.EnsureCellSize(kColumnDescription, description);
  }

  layout.FreezeLayout();

  // Although the maximum width of cells are 10 + 15 = 25,
  // the expected window width is 102 because of footer width.
  EXPECT_SIZE_EQ(102, 164, layout.GetTotalSize());
  EXPECT_RECT_EQ(1, 1, 100, 9, layout.GetHeaderRect());
  EXPECT_RECT_EQ(1, 150, 100, 13, layout.GetFooterRect());
  EXPECT_RECT_EQ(90, 10, 11, 140, layout.GetVScrollBarRect());
  EXPECT_RECT_EQ(1, 24, 89, 14, layout.GetRowRect(1));
  EXPECT_RECT_EQ(8, 10, 10, 140, layout.GetColumnRect(kColumnCandidate));
  EXPECT_RECT_EQ(3, 26, 0, 10, layout.GetCellRect(1, kColumnShortcut));
  // Although the specified cell with of column 1 is 2, the actual layout
  // width of this cell is 10 because of the width of column 9.
  EXPECT_RECT_EQ(8, 26, 10, 10, layout.GetCellRect(1, kColumnCandidate));
  EXPECT_RECT_EQ(18, 26, 15, 10, layout.GetCellRect(1, kColumnDescription));
}

TEST(TableLayoutTest, EnsureCellsWidth) {
  TableLayout layout;
  layout.Initialize(1, 4);
  for (size_t i = 0; i < 4; ++i) {
    layout.EnsureCellSize(i, Size(10, 10));
  }
  layout.EnsureColumnsWidth(1, 2, 100);
  layout.FreezeLayout();

  EXPECT_SIZE_EQ(120, 10, layout.GetTotalSize());
  EXPECT_RECT_EQ(0, 0, 10, 10, layout.GetColumnRect(0));
  EXPECT_RECT_EQ(10, 0, 10, 10, layout.GetColumnRect(1));
  EXPECT_RECT_EQ(20, 0, 90, 10, layout.GetColumnRect(2));
  EXPECT_RECT_EQ(110, 0, 10, 10, layout.GetColumnRect(3));
}

TEST(TableLayoutTest, EnsureCellsWidthCallTwice) {
  TableLayout layout;
  layout.Initialize(1, 4);
  for (size_t i = 0; i < 4; ++i) {
    layout.EnsureCellSize(i, Size(10, 10));
  }
  layout.EnsureColumnsWidth(1, 2, 100);
  layout.EnsureColumnsWidth(0, 1, 100);
  layout.FreezeLayout();

  EXPECT_SIZE_EQ(120, 10, layout.GetTotalSize());
  EXPECT_RECT_EQ(0, 0, 10, 10, layout.GetColumnRect(0));
  EXPECT_RECT_EQ(10, 0, 90, 10, layout.GetColumnRect(1));
  EXPECT_RECT_EQ(100, 0, 10, 10, layout.GetColumnRect(2));
  EXPECT_RECT_EQ(110, 0, 10, 10, layout.GetColumnRect(3));
}

TEST(TableLayoutTest, VScrollIndicatorPositions) {
  TableLayout layout;
  // Set the size to 100.
  layout.Initialize(1, 1);
  layout.EnsureCellSize(0, Size(1, 100));
  layout.SetVScrollBar(10);
  layout.FreezeLayout();

  constexpr int kCandidatesTotal = 15;
  const Rect vscrollBarRect = layout.GetVScrollBarRect();
  EXPECT_RECT_EQ(1, 0, 10, 100, layout.GetVScrollBarRect());

  Rect indicatorRect = layout.GetVScrollIndicatorRect(0, 5, kCandidatesTotal);
  EXPECT_EQ(indicatorRect.Left(), vscrollBarRect.Left());
  EXPECT_EQ(indicatorRect.Right(), vscrollBarRect.Right());
  EXPECT_EQ(indicatorRect.Top(), 0);
  EXPECT_EQ(indicatorRect.Bottom(), static_cast<int>(100.0 * 6 / 15 + 0.5));

  indicatorRect = layout.GetVScrollIndicatorRect(5, 10, kCandidatesTotal);
  EXPECT_EQ(indicatorRect.Left(), vscrollBarRect.Left());
  EXPECT_EQ(indicatorRect.Right(), vscrollBarRect.Right());
  EXPECT_EQ(indicatorRect.Top(), static_cast<int>(100.0 * 5 / 15 + 0.5));
  EXPECT_EQ(indicatorRect.Bottom(), static_cast<int>(100.0 * 11 / 15 + 0.5));

  indicatorRect = layout.GetVScrollIndicatorRect(10, 14, kCandidatesTotal);
  EXPECT_EQ(indicatorRect.Left(), vscrollBarRect.Left());
  EXPECT_EQ(indicatorRect.Right(), vscrollBarRect.Right());
  EXPECT_EQ(indicatorRect.Top(), static_cast<int>(100.0 * 10 / 15 + 0.5));
  EXPECT_EQ(indicatorRect.Bottom(), 100);
}

// A sliding viewport can begin at any candidate, not only a page boundary.
TEST(TableLayoutTest, VScrollContinuousViewport) {
  constexpr int kVisible = 9;
  constexpr int kTotal = 12;
  constexpr int kRowHeight = 12;
  TableLayout layout;
  layout.Initialize(kVisible, 1);
  layout.EnsureCellSize(0, Size(30, kRowHeight));
  layout.SetVScrollBar(10);
  layout.FreezeLayout();

  EXPECT_RECT_EQ(30, 0, 10, 108, layout.GetVScrollBarRect());
  for (int begin = 0; begin <= kTotal - kVisible; ++begin) {
    SCOPED_TRACE(begin);
    const Rect indicator = layout.GetVScrollIndicatorRect(
        begin, begin + kVisible - 1, kTotal);
    EXPECT_RECT_EQ(30, begin * 9, 10, 81, indicator);
    // Scrolling changes the logical candidate index, not row geometry.
    EXPECT_RECT_EQ(0, 0, 30, kRowHeight, layout.GetRowRect(0));
    EXPECT_RECT_EQ(0, 96, 30, kRowHeight, layout.GetRowRect(kVisible - 1));
  }
}

TEST(TableLayoutTest, VScrollVerySmallIndicator) {
  TableLayout layout;
  layout.Initialize(1, 1);
  layout.EnsureCellSize(0, Size(1, 100));
  layout.SetVScrollBar(10);
  layout.FreezeLayout();

  constexpr int kCandidatesTotal = 200;
  EXPECT_RECT_EQ(1, 0, 10, 100, layout.GetVScrollBarRect());
  EXPECT_RECT_EQ(1, 0, 10, 1,
                 layout.GetVScrollIndicatorRect(0, 1, kCandidatesTotal));
  EXPECT_RECT_EQ(1, 99, 10, 1,
                 layout.GetVScrollIndicatorRect(199, 199, kCandidatesTotal));
}

TEST(TableLayoutTest, CandidatePaddingPreservesTextAndScrollGeometry) {
  TableLayout layout;
  // Reuse the layout, including switching back to compact presentation.
  for (const int padding : {0, 4, 6, 8, 0}) {
    layout.Initialize(9, 1);
    layout.SetWindowBorder(1);
    layout.SetVScrollBar(4);
    layout.SetRowRectPadding(padding);
    layout.EnsureCellSize(0, Size(100, 28));
    layout.EnsureFooterSize(Size(0, 16));
    layout.FreezeLayout();

    const int row_height = 28 + 2 * padding;
    const int body_height = 9 * row_height;
    EXPECT_SIZE_EQ(106 + 2 * padding, body_height + 18,
                   layout.GetTotalSize());
    for (int row = 0; row < 9; ++row) {
      EXPECT_RECT_EQ(1, 1 + row * row_height, 100 + 2 * padding,
                     row_height, layout.GetRowRect(row));
      EXPECT_RECT_EQ(1 + padding, 1 + row * row_height + padding, 100,
                     28, layout.GetCellRect(row, 0));
    }
    const Rect track = layout.GetVScrollBarRect();
    EXPECT_RECT_EQ(101 + 2 * padding, 1, 4, body_height, track);
    EXPECT_RECT_EQ(1, 1 + body_height, 104 + 2 * padding, 16,
                   layout.GetFooterRect());
    const Rect first = layout.GetVScrollIndicatorRect(0, 8, 12);
    const Rect last = layout.GetVScrollIndicatorRect(3, 11, 12);
    EXPECT_EQ(first.Top(), track.Top());
    EXPECT_EQ(last.Bottom(), track.Bottom());
    EXPECT_EQ(first.Height(), last.Height());
  }
}

TEST(TableLayoutTest, LayoutFreeze) {
  TableLayout layout;
  layout.Initialize(1, 1);

  EXPECT_FALSE(layout.IsLayoutFrozen());

  layout.FreezeLayout();

  EXPECT_TRUE(layout.IsLayoutFrozen());

  layout.Initialize(1, 1);

  EXPECT_FALSE(layout.IsLayoutFrozen());
}

TEST(TableLayoutTest, AccentGutterDoesNotChangeTextHeightOrRowPitch) {
  TableLayout layout;
  layout.Initialize(2, 3);
  layout.SetWindowBorder(1);
  layout.SetRowRectPadding(4);
  layout.SetVScrollBar(4);
  layout.EnsureCellSize(0, Size(8, 0));
  layout.EnsureCellSize(1, Size(12, 20));
  layout.EnsureCellSize(2, Size(40, 28));
  layout.FreezeLayout();
  EXPECT_EQ(layout.GetRowRect(0).Height(), 36);
  EXPECT_EQ(layout.GetRowRect(1).Top() - layout.GetRowRect(0).Top(), 36);
  EXPECT_EQ(layout.GetCellRect(0, 0).Width(), 8);
  EXPECT_EQ(layout.GetCellRect(0, 0).Right(), layout.GetCellRect(0, 1).Left());
  EXPECT_EQ(layout.GetCellRect(0, 2).Height(), 28);
  EXPECT_EQ(layout.GetRowRect(0).Right(), layout.GetVScrollBarRect().Left());
}

TEST(TableLayoutTest, FooterBalancesBottomSpaceWithinPadding) {
  using candidate_appearance::CandidateFooterContentRect;
  for (int padding : {0, 2, 3, 4, 6}) {
    const Rect background(6, 100, 180, 20 + 2 * padding);
    for (int space : {-1, 0, 1, 2, 5, 8, 32}) {
      const Rect content =
          CandidateFooterContentRect(background, 4, padding, space);
      const int shift = std::clamp(space / 2, 0, padding);
      EXPECT_RECT_EQ(10, 100 + padding + shift, 172, 20, content);
      EXPECT_TRUE(content.Bottom() <= background.Bottom());
    }
  }
  EXPECT_RECT_EQ(10, 103, 172, 20,
                 CandidateFooterContentRect(Rect(6, 100, 180, 24), 4, 2, 3));
  EXPECT_RECT_EQ(10, 104, 172, 20,
                 CandidateFooterContentRect(Rect(6, 100, 180, 24), 4, 2, 5));
  EXPECT_RECT_EQ(0, 0, 1, 1,
                 CandidateFooterContentRect(Rect(0, 0, 1, 1), 4, 2, 9));
  EXPECT_TRUE(CandidateFooterContentRect(Rect(), 4, 2, 9).IsRectEmpty());
}

TEST(TableLayoutTest, HorizontalShortcutAndSelectionPreserveCandidateAnchor) {
  using candidate_appearance::HorizontalShortcutSpacing;
  for (double scale : {1.0, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0}) {
    const auto px = [scale](int value) {
      return static_cast<int>(std::lround(value * scale));
    };
    const int padding = px(4);
    const auto spacing =
        HorizontalShortcutSpacing(true, true, padding, 5, scale);
    TableLayout layout;
    layout.Initialize(2, 4);
    layout.SetWindowBorder(1);
    layout.SetRowRectPadding(padding, 2);
    layout.SetVScrollBar(4);
    layout.EnsureCellSize(0, Size(spacing.gutter, 0));
    layout.EnsureCellSize(1, Size(16, 14));
    layout.EnsureCellSize(2, Size(spacing.gap, 14));
    layout.EnsureCellSize(3, Size(60, 24));
    layout.FreezeLayout();

    const int old_left = 1 + padding + px(8);
    const int candidate_left = old_left + 16 + 5;
    EXPECT_EQ(layout.GetColumnRect(1).Left(), old_left - px(3));
    EXPECT_EQ(layout.GetCellRect(1, 1).Left(), old_left - px(3));
    EXPECT_EQ(layout.GetCellRect(0, 3).Left(), candidate_left);
    EXPECT_EQ(layout.GetColumnRect(3).Left(), candidate_left);
    EXPECT_SIZE_EQ(candidate_left + 60 + padding + 4 + 1, 58,
                   layout.GetTotalSize());
    const Rect row = layout.GetRowRect(0);
    auto selection = candidate_appearance::MakeCandidateSelectionGeometry(
        row, false, layout.GetColumnRect(1).Left(), px(2), px(1), px(2),
        px(3), px(1), px(6));
    const int thickness = selection.accent.Width();
    candidate_appearance::ExtendHorizontalSelection(selection, scale);
    EXPECT_EQ(selection.accent.Width(), thickness);
    EXPECT_EQ(selection.background.Left(), row.Left() + px(2) - px(1));
    EXPECT_EQ(selection.background.Right(), row.Right() - px(2));
    EXPECT_EQ(selection.accent.Left(), row.Left() + 2 * px(2) - px(1));
    EXPECT_EQ(selection.accent.Width(), px(3));
    EXPECT_TRUE(selection.accent.Right() + px(1) <=
                layout.GetColumnRect(1).Left());
  }
}

TEST(TableLayoutTest, HorizontalShortcutUsesOnlySpareGutter) {
  using candidate_appearance::HorizontalShortcutSpacing;
  // 120 DPI, no row padding: only three pixels fit before extension.
  auto compact_selection = candidate_appearance::MakeCandidateSelectionGeometry(
      Rect(0, 0, 100, 30), false, 10, 3, 1, 3, 4, 1, 8);
  candidate_appearance::ExtendHorizontalSelection(compact_selection, 1.25);
  EXPECT_EQ(compact_selection.accent.Width(), 3);
  EXPECT_EQ(compact_selection.accent.Left(), 5);
  const auto compact = HorizontalShortcutSpacing(true, true, 0, 5, 1.0);
  EXPECT_EQ(compact.gutter, 8);
  EXPECT_EQ(compact.gap, 5);
  const auto limited = HorizontalShortcutSpacing(true, true, 1, 5, 1.0);
  EXPECT_EQ(limited.gutter, 7);
  EXPECT_EQ(limited.gap, 6);
  const auto empty = HorizontalShortcutSpacing(true, false, 4, 5, 1.0);
  EXPECT_EQ(empty.gutter, 8);
  EXPECT_EQ(empty.gap, 5);
  const auto plain = HorizontalShortcutSpacing(false, true, 4, 5, 1.0);
  EXPECT_EQ(plain.gutter, 0);
  EXPECT_EQ(plain.gap, 5);
}

TEST(TableLayoutTest, CandidateBodyMarginsPreserveRowAndScrollbarPitch) {
  TableLayout layout;
  for (const int footer_height : {0, 16}) {
    for (const int edge : {0, 3, 5, 6, 0}) {
      layout.Initialize(9, 1);
      layout.SetWindowBorder(1);
      layout.SetRowRectPadding(4);
      layout.SetVScrollBar(4);
      layout.EnsureCellSize(0, Size(100, 28));
      layout.EnsureHeaderSize(Size(0, edge));
      layout.EnsureFooterSize(Size(0, footer_height + edge));
      layout.FreezeLayout();
      EXPECT_SIZE_EQ(114, 326 + 2 * edge + footer_height,
                     layout.GetTotalSize());
      for (int i = 0; i < 9; ++i) {
        EXPECT_RECT_EQ(1, 1 + edge + 36 * i, 108, 36,
                       layout.GetRowRect(i));
        EXPECT_RECT_EQ(5, 5 + edge + 36 * i, 100, 28,
                       layout.GetCellRect(i, 0));
      }
      const Rect track = layout.GetVScrollBarRect();
      EXPECT_RECT_EQ(109, 1 + edge, 4, 324, track);
      EXPECT_EQ(layout.GetRowRect(8).Bottom(), track.Bottom());
      EXPECT_EQ(track.Top(), layout.GetVScrollIndicatorRect(0, 8, 12).Top());
      EXPECT_EQ(track.Bottom(),
                layout.GetVScrollIndicatorRect(3, 11, 12).Bottom());
      Rect footer = layout.GetFooterRect();
      footer.DeflateRect(0, edge, 0, 0);
      EXPECT_RECT_EQ(1, track.Bottom() + edge, 112, footer_height, footer);
    }
  }
}

TEST(TableLayoutTest, CandidateInformationLaneAndCompactLayoutReuse) {
  TableLayout layout;
  for (int padding : {0, 1, 4, 12}) {
    for (int footer_width : {0, 250}) {
      layout.Initialize(2, 3);
      layout.SetWindowBorder(4);
      layout.SetRowRectPadding(padding);
      layout.SetVScrollBar(6);
      layout.EnsureColumnsWidth(0, 1, 180);
      layout.EnsureCellSize(0, Size(60, 20));
      layout.EnsureCellSize(1, Size(50, 20));
      layout.EnsureCellSize(2, Size(std::max(0, 9 - padding), 0));
      layout.EnsureFooterSize(Size(footer_width, 20));
      layout.FreezeLayout();
      const Rect row = layout.GetRowRect(0);
      const Rect text = layout.GetCellRect(0, 1);
      EXPECT_TRUE(row.Right() - text.Right() >= 9);
      EXPECT_EQ(row.Right(), layout.GetVScrollBarRect().Left());
      EXPECT_EQ(row.Height(), 20 + 2 * padding);

      layout.Initialize(2, 3);
      layout.SetWindowBorder(4);
      layout.SetRowRectPadding(padding);
      layout.EnsureColumnsWidth(0, 1, 0);
      layout.EnsureCellSize(0, Size(60, 20));
      layout.EnsureCellSize(1, Size(50, 20));
      layout.FreezeLayout();
      EXPECT_EQ(layout.GetRowRect(0).Width(), 110 + 2 * padding);
      EXPECT_EQ(layout.GetRowRect(0).Height(), 20 + 2 * padding);
    }
  }
}

TEST(TableLayoutTest, IndependentCrossAxisPaddingKeepsWidthAndTextSize) {
  TableLayout layout;
  for (int vertical : {0, 1, 4, 12, 0}) {
    layout.Initialize(3, 2);
    layout.SetWindowBorder(2);
    layout.SetVScrollBar(6);
    layout.SetRowRectPadding(4, vertical);
    layout.EnsureCellSize(0, Size(80, 24));
    layout.EnsureCellSize(1, Size(20, 18));
    layout.EnsureFooterSize(Size(0, 12));
    layout.FreezeLayout();
    EXPECT_EQ(layout.GetTotalSize().width, 118);
    EXPECT_EQ(layout.GetTotalSize().height, 88 + 6 * vertical);
    EXPECT_EQ(layout.GetCellRect(0, 0).Left(), 6);
    EXPECT_EQ(layout.GetCellRect(0, 0).Top(), 2 + vertical);
    EXPECT_EQ(layout.GetCellRect(0, 0).Height(), 24);
    EXPECT_EQ(layout.GetRowRect(0).Height(), 24 + 2 * vertical);
    EXPECT_EQ(layout.GetVScrollBarRect().Height(), 72 + 6 * vertical);
    EXPECT_EQ(layout.GetRowRect(2).Bottom(), layout.GetFooterRect().Top());
  }
  // The old symmetric API must still restore both dimensions.
  layout.Initialize(1, 1);
  layout.SetRowRectPadding(3);
  layout.EnsureCellSize(0, Size(20, 30));
  layout.FreezeLayout();
  EXPECT_SIZE_EQ(26, 36, layout.GetTotalSize());
}

}  // namespace renderer
}  // namespace mozc

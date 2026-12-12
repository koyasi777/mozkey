#include "renderer/win32/candidate_window_chrome_layout.h"

#include <cmath>
#include <initializer_list>
#include <limits>

#include "base/coordinates.h"
#include "testing/gunit.h"

namespace mozc::renderer::win32 {
namespace {

void ExpectRect(const Rect& rect, int x, int y, int w, int h) {
  EXPECT_EQ(rect.Left(), x);
  EXPECT_EQ(rect.Top(), y);
  EXPECT_EQ(rect.Width(), w);
  EXPECT_EQ(rect.Height(), h);
}

TEST(CandidateWindowChromeLayoutTest, FooterPaddingPreservesContentSize) {
  for (int scale : {1, 2, 3}) {
    const Size measured(180, 20);
    const Size padded = PadCandidateFooter(measured, 4 * scale, 2 * scale, 1);
    EXPECT_EQ(padded.width, 180 + 8 * scale);
    EXPECT_EQ(padded.height, 21 + 4 * scale);
    const Rect content = InsetCandidateFooter(
        Rect(13, 72, padded.width, padded.height - 1), 4 * scale, 2 * scale);
    ExpectRect(content, 13 + 4 * scale, 72 + 2 * scale, 180, 20);
  }
  EXPECT_EQ(PadCandidateFooter(Size(), 4, 2, 1).height, 0);
  EXPECT_EQ(PadCandidateFooter(Size(180, 20), 0, 0, 1).height, 21);
}

TEST(CandidateWindowChromeLayoutTest, FooterUsesLocalWidthsAndAbsoluteOrigins) {
  const Rect content(10, 30, 180, 20);
  const auto g = MakeCandidateFooterGeometry(content, Size(16, 10), 30);
  ExpectRect(g.logo, 10, 35, 16, 10);
  ExpectRect(g.label, 26, 30, 134, 20);
  ExpectRect(g.index, 160, 30, 30, 20);
  const auto no_logo = MakeCandidateFooterGeometry(content, Size(), 30);
  EXPECT_TRUE(no_logo.logo.IsRectEmpty());
  ExpectRect(no_logo.label, 10, 30, 150, 20);
  const auto no_index = MakeCandidateFooterGeometry(content, Size(), 0);
  EXPECT_TRUE(no_index.index.IsRectEmpty());
  ExpectRect(no_index.label, 10, 30, 180, 20);
}

TEST(CandidateWindowChromeLayoutTest, NarrowFooterNeverOverlaps) {
  const auto g = MakeCandidateFooterGeometry(Rect(3, 4, 5, 8), Size(4, 4), 10);
  EXPECT_TRUE(g.logo.IsRectEmpty());
  EXPECT_TRUE(g.label.IsRectEmpty());
  ExpectRect(g.index, 3, 4, 5, 8);
  EXPECT_TRUE(MakeCandidateFooterGeometry(Rect(), Size(1, 1), 1)
                  .index.IsRectEmpty());
  ExpectRect(InsetCandidateFooter(Rect(3, 4, 1, 2), 100, 100), 3, 4, 1, 2);
}

TEST(CandidateWindowChromeLayoutTest, VerticalWritingScrollsRightToLeft) {
  const Rect reserved(3, 40, 110, 4);
  const auto first = MakeCandidateScrollbarGeometry(reserved, true, 5, 1, 0, 8, 12);
  const auto last = MakeCandidateScrollbarGeometry(reserved, true, 5, 1, 3, 11, 12);
  ExpectRect(first.track, 9, 40, 98, 3);
  EXPECT_EQ(first.thumb.Right(), first.track.Right());
  EXPECT_EQ(last.thumb.Left(), last.track.Left());
  EXPECT_EQ(first.thumb.Width(), last.thumb.Width());
  EXPECT_EQ(CandidateScrollbarRadius(first.thumb), 1);
}

TEST(CandidateWindowChromeLayoutTest, HorizontalWritingScrollsDownward) {
  const Rect reserved(200, 4, 6, 100);
  const auto first = MakeCandidateScrollbarGeometry(reserved, false, 0, 1, 0, 8, 12);
  const auto last = MakeCandidateScrollbarGeometry(reserved, false, 0, 1, 3, 11, 12);
  ExpectRect(first.track, 200, 5, 5, 98);
  EXPECT_EQ(first.thumb.Top(), first.track.Top());
  EXPECT_EQ(last.thumb.Bottom(), last.track.Bottom());
  EXPECT_EQ(first.thumb.Height(), last.thumb.Height());
  EXPECT_EQ(CandidateScrollbarRadius(first.thumb), 2);
}

TEST(CandidateWindowChromeLayoutTest, FullRangeAndInvalidRange) {
  for (bool vertical : {false, true}) {
    const Rect reserved(10, 20, 4, 4);
    const auto full = MakeCandidateScrollbarGeometry(reserved, vertical, 3, 9, 0, 0, 1);
    ExpectRect(full.thumb, full.track.Left(), full.track.Top(),
               full.track.Width(), full.track.Height());
    EXPECT_TRUE(MakeCandidateScrollbarGeometry(reserved, vertical, 0, 1, 0, 0, 0).track.IsRectEmpty());
    EXPECT_TRUE(MakeCandidateScrollbarGeometry(reserved, vertical, 0, 1, -1, 0, 1).track.IsRectEmpty());
    EXPECT_TRUE(MakeCandidateScrollbarGeometry(reserved, vertical, 0, 1, 0, 1, 1).track.IsRectEmpty());
    const int max = std::numeric_limits<int>::max();
    const auto tiny = MakeCandidateScrollbarGeometry(Rect(2, 3, 1, 1), vertical, 3, 9, max - 1, max - 1, max);
    ExpectRect(tiny.thumb, 2, 3, 1, 1);
    EXPECT_EQ(CandidateScrollbarRadius(tiny.thumb), 0);
  }
}

TEST(CandidateWindowChromeLayoutTest, AllViewportPositionsStayInsideTrack) {
  for (bool vertical : {false, true}) {
    for (int length : {1, 2, 3, 12, 37, 256, 501}) {
      for (int thickness : {1, 2, 4, 8}) {
        const Rect reserved = vertical ? Rect(11, 17, length, thickness)
                                       : Rect(11, 17, thickness, length);
        for (int total : {1, 9, 12, 99, 1000}) {
          const int visible = std::min(9, total);
          int previous_offset = -1;
          for (int start = 0; start <= total - visible; ++start) {
            const auto g = MakeCandidateScrollbarGeometry(
                reserved, vertical, vertical ? 5 : 0, 1, start,
                start + visible - 1, total);
            EXPECT_FALSE(g.track.IsRectEmpty());
            EXPECT_FALSE(g.thumb.IsRectEmpty());
            EXPECT_TRUE(g.track.Left() >= reserved.Left());
            EXPECT_TRUE(g.track.Right() <= reserved.Right());
            EXPECT_TRUE(g.track.Top() >= reserved.Top());
            EXPECT_TRUE(g.track.Bottom() <= reserved.Bottom());
            EXPECT_TRUE(g.thumb.Left() >= g.track.Left());
            EXPECT_TRUE(g.thumb.Right() <= g.track.Right());
            EXPECT_TRUE(g.thumb.Top() >= g.track.Top());
            EXPECT_TRUE(g.thumb.Bottom() <= g.track.Bottom());
            const int offset = vertical ? g.track.Right() - g.thumb.Right()
                                        : g.thumb.Top() - g.track.Top();
            EXPECT_TRUE(offset >= previous_offset);
            if (start == 0) {
              EXPECT_EQ(offset, 0);
            }
            if (start == total - visible) {
              EXPECT_EQ(vertical ? g.thumb.Left() : g.thumb.Bottom(),
                        vertical ? g.track.Left() : g.track.Bottom());
            }
            previous_offset = offset;
          }
        }
      }
    }
  }
}

TEST(CandidateWindowChromeLayoutTest, RoundedCornerContentStaysInsideMask) {
  for (int radius = 0; radius <= 256; ++radius) {
    for (int stroke = 1; stroke <= 4; ++stroke) {
      const int inset = CandidateChromeSafeInset(radius, stroke);
      EXPECT_TRUE(inset >= stroke);
      const int inner_radius = std::max(0, radius - stroke);
      if (inner_radius > 0) {
        const double distance = std::max(0, radius - inset);
        EXPECT_TRUE(std::sqrt(2.0 * distance * distance) <= inner_radius);
      }
    }
  }
  EXPECT_EQ(CandidateChromeSafeInset(0, 1), 1);
  EXPECT_EQ(CandidateChromeSafeInset(1, 1), 1);
  EXPECT_EQ(CandidateChromeSafeInset(6, 1), 4);
  EXPECT_EQ(CandidateChromeSafeInset(20, 2), 9);
}

TEST(CandidateWindowChromeLayoutTest, FooterContentRemainsInsideCornerSafeArea) {
  for (int radius : {0, 6, 12, 24, 48}) {
    const int inset = CandidateChromeSafeInset(radius, 2);
    const Size padded = PadCandidateFooter(Size(150, 18), 4, 2, 1);
    const Rect footer(inset, 90 + inset, padded.width, padded.height);
    const auto g = MakeCandidateFooterGeometry(
        InsetCandidateFooter(Rect(footer.Left(), footer.Top() + 1,
                                  footer.Width(), footer.Height() - 1), 4, 2),
        Size(16, 12), 30);
    EXPECT_EQ(g.label.Width(), 104);
    EXPECT_EQ(g.index.Width(), 30);
    EXPECT_EQ(g.index.Height(), 18);
    EXPECT_TRUE(g.index.Bottom() <= footer.Bottom());
    EXPECT_TRUE(g.index.Right() <= footer.Right());
  }
}

TEST(CandidateWindowChromeLayoutTest, WiderScrollbarDoesNotCreateFullRangeBar) {
  EXPECT_EQ(CandidateScrollbarReservation(0, 2, 4, 1), 0);
  EXPECT_EQ(CandidateScrollbarReservation(4, 2, 4, 1), 6);
  EXPECT_EQ(CandidateScrollbarReservation(1, 2, 4, 1), 5);
  for (bool vertical : {false, true}) {
    for (int scale : {1, 2, 3}) {
      const int width = CandidateScrollbarReservation(4 * scale, 2 * scale,
                                                      4 * scale, scale);
      const Rect reserved = vertical ? Rect(10, 20, 200, width)
                                     : Rect(10, 20, width, 200);
      const auto g = MakeCandidateScrollbarGeometry(
          reserved, vertical, 0, scale, 0, 8, 12);
      EXPECT_EQ(vertical ? g.track.Height() : g.track.Width(), 5 * scale);
      EXPECT_EQ(vertical ? g.thumb.Right() : g.thumb.Top(),
                vertical ? g.track.Right() : g.track.Top());
    }
  }
}

TEST(CandidateWindowChromeLayoutTest, InfolistRadiusDoesNotStealWrapWidth) {
  for (int dpi_scale : {1, 2, 3}) {
    for (int radius = 0; radius <= 24 * dpi_scale; ++radius) {
      const int border = CandidateChromeSafeInset(radius, dpi_scale);
      const int old_border = 1;
      const int old_width = 300 * dpi_scale;
      const int old_padding = 2 * dpi_scale;
      const int padding = 4 * dpi_scale;
      const int gutter = 8 * dpi_scale;
      const int width = ExpandInfolistExtent(old_width, old_border, border,
          gutter + 2 * (padding - old_padding));
      const Rect row(border, border + 40, width - 2 * border, 100);
      const Rect title = InfolistTextRect(row, padding, gutter, 3, 2,
                                         padding, 20);
      const Rect description = InfolistTextRect(row, padding, gutter, 8, 2,
                                               padding + 20, 40);
      EXPECT_EQ(title.Width(), old_width - 2 * old_border - 2 * old_padding - 5);
      EXPECT_EQ(description.Width(), title.Width() - 5);
      EXPECT_EQ(title.Bottom(), description.Top());
      EXPECT_TRUE(title.Left() >= row.Left() + gutter);
      EXPECT_TRUE(description.Right() <= row.Right());
    }
  }
}

TEST(CandidateWindowChromeLayoutTest, InfolistTextWidthDoesNotEscapeNarrowRow) {
  const Rect row(7, 20, 3, 40);
  const Rect text = InfolistTextRect(row, 4, 8, 3, 2, 4, 20);
  EXPECT_TRUE(text.IsRectEmpty());
  EXPECT_EQ(text.Right(), row.Right());
}

TEST(CandidateWindowChromeLayoutTest, InformationMarkerReservesTextAndTrackGap) {
  for (int dpi : {96, 120, 144, 192, 288}) {
    const auto scale = [dpi](int dip) { return (dip * dpi + 48) / 96; };
    const int thickness = scale(3);
    const int gap = scale(4);
    const int text_gap = scale(2);
    for (int padding : {0, 1, 4, 12, 30}) {
      const int extra = CandidateInformationMarkerReservation(
          thickness, gap, text_gap, padding);
      for (int surplus : {0, 100}) {
        const int text_right = 100;
        const Rect row(10, 20, text_right - 10 + padding + extra + surplus,
                       scale(24));
        const Rect marker = MakeCandidateInformationMarkerRect(
            row, false, thickness, gap, scale(2));
        EXPECT_EQ(marker.Width(), thickness);
        EXPECT_EQ(row.Right() - marker.Right(), gap);
        EXPECT_TRUE(marker.Left() - text_right >= text_gap);
        const auto scrollbar = MakeCandidateScrollbarGeometry(
            Rect(row.Right(), row.Top(), scale(6), row.Height()), false, 0,
            scale(1), 0, 8, 12);
        EXPECT_EQ(scrollbar.track.Left() - marker.Right(), gap);
      }
    }
  }
}

TEST(CandidateWindowChromeLayoutTest, VerticalInformationMarkerReservesTail) {
  for (int scale : {1, 2, 3}) {
    const int tail = CandidateInformationMarkerReservation(
        3 * scale, 4 * scale, 2 * scale, 0);
    const Rect card(10, 20, 30 * scale, 100 * scale + tail);
    const Rect marker = MakeCandidateInformationMarkerRect(
        card, true, 3 * scale, 4 * scale, 2 * scale);
    EXPECT_EQ(marker.Height(), 3 * scale);
    EXPECT_EQ(marker.Top() - (card.Top() + 100 * scale), 2 * scale);
    EXPECT_EQ(card.Bottom() - marker.Bottom(), 4 * scale);
    const auto scrollbar = MakeCandidateScrollbarGeometry(
        Rect(card.Left(), card.Bottom(), card.Width(), 6 * scale), true, 0,
        scale, 0, 8, 12);
    EXPECT_EQ(scrollbar.track.Top() - marker.Bottom(), 4 * scale);
  }
}

TEST(CandidateWindowChromeLayoutTest, InformationMarkerRejectsInsufficientSpace) {
  for (bool vertical : {false, true}) {
    EXPECT_TRUE(MakeCandidateInformationMarkerRect(
        Rect(2, 3, 6, 6), vertical, 3, 4, 2).IsRectEmpty());
    EXPECT_TRUE(MakeCandidateInformationMarkerRect(
        Rect(), vertical, 3, 4, 2).IsRectEmpty());
    EXPECT_TRUE(MakeCandidateInformationMarkerRect(
        Rect(2, 3, 20, 20), vertical, 0, 4, 2).IsRectEmpty());
    const Rect tiny = vertical ? Rect(2, 3, 1, 7) : Rect(2, 3, 7, 1);
    const Rect marker = MakeCandidateInformationMarkerRect(
        tiny, vertical, 3, 4, 100);
    EXPECT_FALSE(marker.IsRectEmpty());
    EXPECT_EQ(vertical ? marker.Width() : marker.Height(), 1);
  }
}

}  // namespace
}  // namespace mozc::renderer::win32

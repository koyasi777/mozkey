// Copyright 2026 Mozkey contributors.
#include "renderer/qt/qt_candidate_placement.h"

#include <cstdint>

#include "testing/gunit.h"

namespace mozc::renderer {
namespace {

TEST(QtPageFitTest, DistinguishesRowAndColumnAndClampsOffscreenCarets) {
  const Rect work(-960, 40, 960, 600);
  const Rect text(-500, 280, 40, 30);
  auto horizontal = QtCandidateCapacity(text, work, false);
  EXPECT_EQ(horizontal.width, 960);
  EXPECT_EQ(horizontal.height, 330);
  auto vertical = QtCandidateCapacity(text, work, true);
  EXPECT_EQ(vertical.width, 460);
  EXPECT_EQ(vertical.height, 600);
  EXPECT_EQ(QtCandidateCapacity(Rect(500, 5, 1, 0), work, true).width, 960);
  EXPECT_EQ(QtCandidateCapacity(work, work, false).height, 600);
  EXPECT_EQ(QtCandidateCapacity(text, Rect(), false).width, 0);
}

TEST(QtPageFitTest, PreserveValuesShortHintsAndIndexWhileFittingLongPages) {
  const QtCandidateColumns wide{40, 8000, 9000, 48};
  auto columns = wide.Fit(400);
  EXPECT_EQ(columns.shortcut, 40);
  EXPECT_EQ(columns.value, 240);
  EXPECT_EQ(columns.description, 120);
  EXPECT_GE(wide.Fit(130).description, 48);
  const QtCandidateColumns brief{40, 20, 9000, 20};
  EXPECT_EQ(brief.Fit(400).description, 340);
  const QtCandidateColumns short_hint{40, 8000, 30, 0};
  EXPECT_EQ(short_hint.Fit(400).value, 330);
  const QtCandidateColumns fits{100, 70, 30, 0};
  EXPECT_EQ(fits.Fit(200).shortcut, 100);
  for (int width = 3; width < 1200; ++width) {
    auto fit = wide.Fit(width);
    EXPECT_GE(fit.value, 1);
    EXPECT_GE(fit.description, 1);
    EXPECT_LE(fit.shortcut + fit.value + fit.description, width);
  }
}

class QtCandidatePlacementTest : public testing::Test {
 protected:
  void SetVertical() {
    command.mutable_application_info()
        ->mutable_composition_target()
        ->set_vertical_writing(true);
  }
  void ExpectPosition(Rect caret, int x, int y) {
    const Point pos =
        QtCandidatePosition(command, caret, size, screen, 20);
    EXPECT_EQ(pos.x, x);
    EXPECT_EQ(pos.y, y);
  }

  commands::RendererCommand command;
  Rect screen{0, 0, 1000, 800};
  Size size{240, 180};
};

TEST_F(QtCandidatePlacementTest, VerticalRubyUsesFreeSideOfThePair) {
  const Size ruby(22, 74);
  const Rect list(26, 0, 144, 27);
  Rect result;
  ASSERT_TRUE(QtVerticalRubyPosition({26, 0, 1, 19}, ruby, 2, 8, screen,
                                     &list, &result));
  EXPECT_EQ(result.Left(), 178);
  EXPECT_EQ(result.Top(), 0);
  const Rect mirrored(830, 40, 144, 27);
  ASSERT_TRUE(QtVerticalRubyPosition({973, 40, 1, 19}, ruby, 2, 8, screen,
                                     &mirrored, &result));
  EXPECT_EQ(result.Right(), 822);
  EXPECT_EQ(result.Top(), 38);
  // A free side against the text is always closer than the outer edge.
  ASSERT_TRUE(QtVerticalRubyPosition({30, 0, 1, 19}, ruby, 2, 8, screen,
                                     &list, &result));
  EXPECT_EQ(result.Left(), 0);
  EXPECT_FALSE(QtVerticalRubyPosition({26, 0, 1, 19}, ruby, 2, 8,
                                      {0, 0, 199, 100}, &list, &result));
  EXPECT_FALSE(QtVerticalRubyPosition({26, 0, 0, 0}, ruby, 2, 8, screen,
                                      &list, &result));
}

TEST_F(QtCandidatePlacementTest, HorizontalBelowOrAbove) {
  ExpectPosition({300, 20, 1, 24}, 280, 44);
  ExpectPosition({300, 740, 1, 24}, 280, 560);
}

TEST_F(QtCandidatePlacementTest, VerticalAlignedLeftOrRight) {
  SetVertical();
  ExpectPosition({300, 20, 24, 80}, 60, 20);
  ExpectPosition({40, 20, 24, 80}, 64, 20);
  ExpectPosition({240, 20, 24, 80}, 0, 20);
}

TEST_F(QtCandidatePlacementTest, VerticalEdgeAndNegativeScreenOrigin) {
  SetVertical();
  screen = Rect(-1000, -80, 1000, 800);
  ExpectPosition({-500, 650, 16, 60}, -740, 540);
  ExpectPosition({-960, -80, 16, 60}, -944, -80);
}

TEST_F(QtCandidatePlacementTest, SmallWorkAreaAndUnknownMonitor) {
  SetVertical();
  screen = Rect(50, 40, 150, 100);
  ExpectPosition({90, 65, 40, 12}, 50, 40);
  screen = Rect(0, 0, 0, 0);
  ExpectPosition({90, 65, 40, 12}, -150, 65);
}

TEST_F(QtCandidatePlacementTest, UsageOutsideVerticalColumnOnEitherSide) {
  SetVertical();
  const Rect left = QtInfolistPosition(command, {600, 50, 20, 90},
                                       {360, 50, 240, 180}, size, screen);
  EXPECT_EQ(left.Right(), 360);
  EXPECT_EQ(left.Top(), 50);
  const Rect right = QtInfolistPosition(command, {20, 50, 20, 90},
                                        {40, 50, 240, 180}, size, screen);
  EXPECT_EQ(right.Left(), 280);
  const Rect opposite = QtInfolistPosition(command, {300, 50, 20, 90},
                                           {60, 50, 240, 180}, size, screen);
  EXPECT_EQ(opposite.Left(), 320);
}

TEST_F(QtCandidatePlacementTest, UsageKeepsCaretMonitorAtSeam) {
  screen = Rect(-400, -50, 400, 700);
  const Rect caret(-260, 20, 20, 90);
  const Rect candidate(-240, 20, 240, 180);
  SetVertical();
  const Rect below = QtInfolistPosition(command, caret, candidate, size, screen);
  EXPECT_EQ(below.Top(), candidate.Bottom());
  EXPECT_LE(below.Right(), 0);
  command.Clear();
  const Rect bounded = QtInfolistPosition(command, caret, candidate, size, screen);
  // A mere clamp to the left edge used to obscure the first 80 pixels
  // of the list. Keep the complete preview on the same monitor below it.
  EXPECT_GE(bounded.Left(), screen.Left());
  EXPECT_LE(bounded.Right(), screen.Right());
  EXPECT_EQ(bounded.Top(), candidate.Bottom());
  EXPECT_LE(bounded.Bottom(), screen.Bottom());
  const Rect unknown = QtInfolistPosition(command, caret, candidate, size, {});
  EXPECT_EQ(unknown.Left(), 0);
}

TEST_F(QtCandidatePlacementTest, ReflowLargeUsageOrScrollWithoutOverlap) {
  SetVertical();
  const Rect area(0, 0, 800, 600);
  const Rect caret(500, 100, 18, 20);
  const Rect rows(380, 100, 120, 120);
  const Size large(520, 576);
  const Size side = QtInfolistCapacity(caret, rows, area, large, 220);
  EXPECT_EQ(side.width, 380);
  EXPECT_EQ(side.height, 576);
  const Rect usage = QtInfolistPosition(command, caret, rows, side, area);
  EXPECT_EQ(usage.Left(), 0);
  EXPECT_EQ(usage.Right(), rows.Left());
  EXPECT_LE(usage.Bottom(), area.Bottom());
  EXPECT_EQ(QtInfolistPosition(command, caret, rows, large, area).Left(), 0);

  const Rect narrow(200, 0, 400, 600);
  const Size bottom =
      QtInfolistCapacity(caret, rows, narrow, Size(376, 576), 220);
  EXPECT_EQ(bottom.width, 376);
  EXPECT_EQ(bottom.height, 380);
  EXPECT_EQ(QtInfolistPosition(command, caret, rows, bottom, narrow).Top(),
            rows.Bottom());
  const Size none =
      QtInfolistCapacity(caret, rows, rows, Size(96, 96), 220);
  EXPECT_EQ(none.height, 0);
}

TEST_F(QtCandidatePlacementTest, HorizontalUsageReflowsBeforeItCoversTheList) {
  const Rect area(0, 0, 800, 600);
  const Rect caret(380, 78, 18, 22);
  const Rect rows(360, 100, 180, 120);
  const Size capacity =
      QtInfolistCapacity(caret, rows, area, Size(520, 576), 220);
  ASSERT_EQ(capacity.width, 360);
  EXPECT_EQ(capacity.height, 576);
  const Rect usage = QtInfolistPosition(command, caret, rows, capacity, area);
  EXPECT_EQ(usage.Right(), rows.Left());
  EXPECT_EQ(usage.Top(), 24);
}

TEST_F(QtCandidatePlacementTest, HorizontalUsageKeepsClearOfWidePreedit) {
  const Rect area(-400, -30, 400, 600);
  const Rect caret(-390, 100, 365, 20);
  const Rect rows(-250, 120, 120, 130);
  const Size capacity =
      QtInfolistCapacity(caret, rows, area, Size(376, 576), 220);
  ASSERT_EQ(capacity.height, 320);
  const Rect usage = QtInfolistPosition(command, caret, rows, capacity, area);
  EXPECT_EQ(usage.Top(), rows.Bottom());
  EXPECT_LE(usage.Right(), area.Right());
  EXPECT_GE(usage.Left(), area.Left());
  const Size none =
      QtInfolistCapacity(caret, rows, rows, Size(96, 96), 220);
  EXPECT_EQ(none.height, 0);
}

TEST_F(QtCandidatePlacementTest, HorizontalUsagePrefersRightWhenBothFit) {
  const Rect caret(518, 80, 24, 20);
  const Rect rows(360, 100, 180, 120);
  const Rect usage = QtInfolistPosition(command, caret, rows, size, screen);
  EXPECT_EQ(usage.Left(), caret.Right());
  EXPECT_EQ(usage.Top(), rows.Top());
}

TEST_F(QtCandidatePlacementTest, MeasuredUsageStaysOutsideBothSurfaces) {
  const auto separate = [](Rect a, Rect b) {
    return a.Right() <= b.Left() || a.Left() >= b.Right() ||
           a.Bottom() <= b.Top() || a.Top() >= b.Bottom();
  };
  for (bool vertical : {false, true}) {
    if (vertical) SetVertical();
    for (int width : {320, 640, 1024}) {
      const Rect area(-width, -30, width, 480);
      for (int x : {-width, -width / 2, -150}) {
        for (int y : {0, 170, 330}) {
          const Rect rows(x, y, 150, 120);
          for (int offset : {-30, 0, 120}) {
            const Rect caret(x + offset, y - 22, 60, 22);
            const Size cap = QtInfolistCapacity(
                caret, rows, area, Size(width - 24, 456), 220);
            ASSERT_GT(cap.height, 0);
            for (int h : {40, cap.height}) {
              const Rect panel = QtInfolistPosition(
                  command, caret, rows, Size(cap.width, h), area);
              EXPECT_GE(panel.Left(), area.Left());
              EXPECT_GE(panel.Top(), area.Top());
              EXPECT_LE(panel.Right(), area.Right());
              EXPECT_LE(panel.Bottom(), area.Bottom());
              EXPECT_TRUE(separate(panel, rows));
              EXPECT_TRUE(separate(panel, caret));
            }
          }
        }
      }
    }
  }
}

TEST_F(QtCandidatePlacementTest, InvalidNativeRectangleIsBounded) {
  auto* r = command.mutable_preedit_rectangle();
  r->set_left(INT32_MIN);
  r->set_right(INT32_MAX);
  r->set_top(50);
  r->set_bottom(-50);
  const Rect native = QtNativePreeditRect(command);
  EXPECT_LT(native.Left(), 0);
  EXPECT_GT(native.Right(), 0);
  EXPECT_EQ(native.Height(), 0);
  EXPECT_LT(native.Width(), 1 << 25);
}

}  // namespace
}  // namespace mozc::renderer

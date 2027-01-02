// Copyright 2026, Mozkey authors.
// Licensed under the same terms as Mozc.

#include "mac/renderer_layout.h"

#include <limits>
#include <optional>

#include "testing/gunit.h"

namespace mozc::mac {
namespace {
using Action = RendererLayout::Action;

RendererAnchors At(int x, int y) {
  return {*MakeAnchor(x, y, 1, 18), std::nullopt, false};
}

TEST(RendererLayoutTest, BackwardsStepOnSameRowOnly) {
  const LayoutRect head{1070, 578, 1071, 598};
  EXPECT_EQ(WrapClearance(head, {330, 578, 331, 598}), 40);
  EXPECT_EQ(WrapClearance(head, {1110, 578, 1111, 598}), 0);
  EXPECT_EQ(WrapClearance(head, {1070, 578, 1071, 598}), 0);
  EXPECT_EQ(WrapClearance(head, {1050, 578, 1051, 598}), 0);
  EXPECT_EQ(WrapClearance(head, {330, 610, 331, 630}), 0);
  EXPECT_EQ(WrapClearance(head, {330, 570, 331, 598}), 0);
  EXPECT_EQ(WrapClearance(head, {330, 578, 350, 598}), 0);
  EXPECT_EQ(WrapClearance({-300, -44, -300, -28}, {-705, -44, -705, -28}), 32);
}

TEST(RendererLayoutTest, MeasuredLowerEdgeUsesNoUpperMargin) {
  const LayoutRect head{1070, 546, 1071, 566};
  EXPECT_EQ(InlineDescent(head, {330, 578, 331, 598}, 3), 32);
  EXPECT_EQ(InlineDescent(head, {330, 546, 331, 566}, 3), 0);
  EXPECT_EQ(InlineDescent(head, {330, 542, 331, 562}, 3), 0);
  EXPECT_EQ(InlineDescent(head, {330, 578, 331, 598}, 1), 0);
  EXPECT_EQ(InlineDescent(head, {330, 578, 331, 605}, 3), 0);
  EXPECT_EQ(InlineDescent(head, {330, 578, 350, 598}, 3), 0);
  EXPECT_EQ(InlineDescent(head, {330, 646, 331, 666}, 3), 0);
  EXPECT_EQ(InlineDescent(head, {330, 610, 331, 630}, 3), 64);
  RendererLayout state;
  RendererAnchors a{head, head, false};
  a.guard = WrapGuard{38, 0, 32};
  EXPECT_EQ(state.Observe(a), Action::kHold);
  EXPECT_EQ(state.Observe(a), Action::kPublish);
  EXPECT_EQ(a.Placement(head), (LayoutRect{1070, 546, 1071, 598}));
  auto taller = a;
  taller.guard->below = 64;
  EXPECT_EQ(state.Observe(taller), Action::kHold);
  EXPECT_EQ(state.Observe(a), Action::kHold);
  EXPECT_EQ(state.Observe(taller), Action::kHold);
  EXPECT_EQ(state.Observe(taller), Action::kPublish);
  EXPECT_FALSE(state.marked_start());
}

TEST(RendererLayoutTest, GuardHasIndependentConfirmationAndNoDocumentLock) {
  RendererLayout state;
  auto a = At(1070, 598);
  auto b = a;
  b.guard = WrapGuard{38, 36, 36};
  EXPECT_EQ(state.Observe(a), Action::kHold);
  EXPECT_EQ(state.Observe(a), Action::kPublish);
  EXPECT_EQ(state.Observe(b), Action::kHold);
  EXPECT_FALSE(state.ReuseWrapCheck(a.candidate, 38));
  EXPECT_EQ(state.Observe(a), Action::kHold);
  EXPECT_EQ(state.Observe(b), Action::kHold);
  EXPECT_EQ(state.Observe(b), Action::kPublish);
  EXPECT_TRUE(state.ReuseWrapCheck(a.candidate, 38));
  EXPECT_FALSE(state.ReuseWrapCheck(a.candidate, 37));
  EXPECT_FALSE(state.ReuseWrapCheck(At(700, 598).candidate, 38));
  EXPECT_FALSE(state.marked_start());
  EXPECT_EQ(state.current()->candidate, a.candidate);
  EXPECT_EQ(b.Placement(a.candidate), (LayoutRect{1070, 544, 1071, 634}));
  state.NewOutput(true);
  EXPECT_TRUE(state.ReuseWrapCheck(a.candidate, 38));
  EXPECT_FALSE(state.ReuseWrapCheck(a.candidate, 39));
  EXPECT_EQ(state.Observe(b), Action::kPublish);
  state.NewOutput();
  state.NewOutput(true);  // A skipped different output breaks the chain.
  EXPECT_FALSE(state.ReuseWrapCheck(a.candidate, 38));
  EXPECT_EQ(state.Observe(a), Action::kHold);
  EXPECT_EQ(state.Observe(a), Action::kPublish);
  EXPECT_FALSE(state.current()->guard);
  b.guard->below = 1;
  EXPECT_EQ(b.Placement(a.candidate), (LayoutRect{1070, 544, 1071, 599}));
  b.vertical = true;
  EXPECT_EQ(b.Placement(a.candidate), a.candidate);
  b.vertical = false;
  b.marked_start = 38;
  EXPECT_EQ(b.Placement(a.candidate), a.candidate);
}

TEST(RendererLayoutTest, ScreenPointsAndCaret) {
  EXPECT_EQ(MakeAnchor(-125.5, -300.5, 1, 16), (LayoutRect{-125, -316, -124, -300}));
  EXPECT_EQ(MakeAnchor(0, 0, 0, 18), (LayoutRect{0, -18, 0, 0}));
  EXPECT_TRUE(MakeAnchor(20, 30, 18, 0));
  EXPECT_FALSE(MakeAnchor(0, 0, 0, 0));
  EXPECT_FALSE(MakeAnchor(1, 2, -1, 18));
  EXPECT_FALSE(MakeAnchor(1, 2, 1, -1));
  EXPECT_FALSE(MakeAnchor(std::numeric_limits<double>::quiet_NaN(), 2, 1, 18));
  EXPECT_FALSE(MakeAnchor(1, std::numeric_limits<double>::infinity(), 1, 18));
  EXPECT_FALSE(MakeAnchor(1, 2, 1e20, 18));
  EXPECT_FALSE(MakeAnchor(1, -1e30, 1, 18));
}

TEST(RendererLayoutTest, AbsoluteRangeAnchorsInScreenPoints) {
  EXPECT_EQ(RangeAnchor(50, 600, 10, 16, 900, false), (LayoutRect{50, 284, 51, 300}));
  EXPECT_EQ(RangeAnchor(140, 624, 10, 16, 900, false), (LayoutRect{140, 260, 141, 276}));
  EXPECT_EQ(RangeAnchor(50, 600, -10, 16, 900, false), (LayoutRect{50, 284, 51, 300}));
  EXPECT_EQ(RangeAnchor(-8, 920, 0, 16, 900, false), (LayoutRect{-8, -36, -8, -20}));
  EXPECT_EQ(RangeAnchor(200, 310, -20, 12, 900, true), (LayoutRect{180, 578, 200, 578}));
  EXPECT_EQ(RangeAnchor(200, 322, 20, -12, 900, true), (LayoutRect{200, 578, 220, 578}));
  EXPECT_FALSE(RangeAnchor(200, 300, 0, 10, 900, true));
  EXPECT_FALSE(RangeAnchor(200, 300, 10, 0, 900, false));
  EXPECT_FALSE(RangeAnchor(0, 0, 0, 0, 900, false));
  EXPECT_FALSE(RangeAnchor(1, 2, 1, 16, std::numeric_limits<double>::infinity(), false));
  EXPECT_FALSE(RangeAnchor(1, 2, std::numeric_limits<double>::quiet_NaN(), 16, 900, false));
}

TEST(RendererLayoutTest, MatchOnlyAnUnambiguousLineAtTheSameCharacter) {
  const LayoutRect raw{100, 278, 101, 300};
  EXPECT_EQ(MatchRangeEdge(raw, {100, 300, 101, 322}), RangeEdge::kUpper);
  EXPECT_EQ(MatchRangeEdge(raw, {101, 301, 102, 323}), RangeEdge::kUpper);
  EXPECT_EQ(MatchRangeEdge(raw, raw), RangeEdge::kLower);
  EXPECT_EQ(MatchRangeEdge(raw, {98, 300, 99, 322}), RangeEdge::kUnknown);
  EXPECT_EQ(MatchRangeEdge(raw, {100, 300, 101, 327}), RangeEdge::kUnknown);
  EXPECT_EQ(MatchRangeEdge(raw, {100, 309, 101, 331}), RangeEdge::kUnknown);
  EXPECT_EQ(MatchRangeEdge({10, 11, 11, 13}, {10, 12, 11, 14}), RangeEdge::kUnknown);
}

TEST(RendererLayoutTest, NormalizeLineEdgesWithDifferentHeightsAndDisplays) {
  for (int h : {12, 16, 22, 31, 48}) {
    for (int y : {-520, 0, 400, 1212}) {
      const auto correct = RangeAnchor(-150, y, 12, h, 900, false);
      const auto upper = RangeAnchor(-150, y+h, 12, h, 900, false, RangeEdge::kUpper);
      EXPECT_EQ(upper, correct);
      EXPECT_EQ(RangeAnchor(-150, y, 12, h, 900, false, RangeEdge::kLower), correct);
      EXPECT_EQ(RangeAnchor(-150, y, 0, h, 900, false, RangeEdge::kUpper)->bottom,
                900-y+h);
      // In vertical writing the calibrated upper edge now applies as well.
      EXPECT_EQ(RangeAnchor(-150, y+h, 12, h, 900, true, RangeEdge::kUpper),
                RangeAnchor(-150, y, 12, h, 900, true));
      EXPECT_EQ(RangeAnchor(-150, y, 12, h, 900, true, RangeEdge::kLower),
                RangeAnchor(-150, y, 12, h, 900, true));
    }
  }
}

TEST(RendererLayoutTest, DifferentEdgeMustNotConfirmAnApparentMotion) {
  RendererLayout state;
  auto a = At(0, 20);
  a.edge = RangeEdge::kLower;
  state.Observe(a);
  state.Observe(a);
  auto b = At(10, 20);
  b.edge = RangeEdge::kUpper;
  auto c = At(20, 20);
  c.edge = RangeEdge::kLower;
  EXPECT_EQ(state.Observe(b), Action::kHold);
  EXPECT_EQ(state.Observe(c), Action::kHold);
  EXPECT_EQ(state.Observe(c), Action::kPublish);
}

TEST(RendererLayoutTest, WrapOnlyConfirmationDiscardsInvalidAndObsoleteSamples) {
  RendererLayout state;
  const LayoutRect a{30, 100, 210, 144};
  const LayoutRect b{30, 100, 210, 166};
  EXPECT_FALSE(state.ConfirmBounds(a));
  EXPECT_TRUE(state.checking_bounds());
  EXPECT_FALSE(state.ConfirmBounds(std::nullopt));
  EXPECT_FALSE(state.checking_bounds());
  EXPECT_FALSE(state.ConfirmBounds(b));
  state.NewOutput();
  EXPECT_FALSE(state.checking_bounds());
  EXPECT_FALSE(state.ConfirmBounds(b));
  EXPECT_FALSE(state.ConfirmBounds(a));
  EXPECT_FALSE(state.checking_bounds());
  EXPECT_FALSE(state.ConfirmBounds(a));
  EXPECT_TRUE(state.ConfirmBounds(a));
  EXPECT_FALSE(state.checking_bounds());
  EXPECT_FALSE(state.ConfirmBounds(b));
  state.Observe(std::nullopt);
  EXPECT_FALSE(state.checking_bounds());
}

TEST(RendererLayoutTest, VerticalRangesShareTheLeadingEdge) {
  for (int h : {10, 16, 22, 37}) {
    for (int x : {-620, 440}) {
      for (int y : {-200, 700, 970}) {
        const auto upper = MatchVerticalFragment(x, y, 22, h, x, y, 22, 5*h);
        const auto lower = MatchVerticalFragment(x, y-h, 22, h, x, y-5*h, 22, 5*h);
        EXPECT_EQ(upper, RangeEdge::kUpper);
        EXPECT_EQ(lower, RangeEdge::kLower);
        const LayoutRect expected{x, 900-y, x+22, 900-y};
        EXPECT_EQ(RangeAnchor(x, y, 22, h, 900, true, upper), expected);
        EXPECT_EQ(RangeAnchor(x, y-h, 22, h, 900, true, lower), expected);
        EXPECT_EQ(RangeAnchor(x+22, y, -22, h, 900, true, upper), expected);
        EXPECT_EQ(RangeLowerY(y, 5*h, upper), y-5*h);
        EXPECT_EQ(RangeLowerY(y-5*h, 5*h, lower), y-5*h);
      }
    }
  }
}

TEST(RendererLayoutTest, RejectAmbiguousVerticalCalibration) {
  EXPECT_EQ(MatchVerticalFragment(10, 80, 22, 16, 10, 80, 22, 16), RangeEdge::kUnknown);
  EXPECT_EQ(MatchVerticalFragment(10, 80, 22, 16, 32, 80, 22, 80), RangeEdge::kUnknown);
  EXPECT_EQ(MatchVerticalFragment(10, 80, 22, 16, 10, 60, 22, 80), RangeEdge::kUnknown);
  EXPECT_EQ(MatchVerticalFragment(10, 80, 22, 16, 10, 80, 0, 80), RangeEdge::kUnknown);
  EXPECT_EQ(MatchVerticalFragment(10, 80, 22, 0, 10, 80, 22, 80), RangeEdge::kUpper);
  EXPECT_EQ(MatchVerticalFragment(10, 80, 22, 16, 10,
                                 std::numeric_limits<double>::infinity(), 22, 80),
            RangeEdge::kUnknown);
  const LayoutRect raw{30, 200, 52, 200};
  EXPECT_EQ(MatchVerticalCaret(raw, 16, {52, 215, 74, 216}), RangeEdge::kUpper);
  EXPECT_EQ(MatchVerticalCaret(raw, 16, {30, 199, 52, 200}), RangeEdge::kLower);
  EXPECT_EQ(MatchVerticalCaret(raw, 16, {30, 200, 52, 216}), RangeEdge::kUnknown);
  EXPECT_EQ(MatchVerticalCaret(raw, 16, {90, 215, 112, 216}), RangeEdge::kUnknown);
  EXPECT_EQ(MatchVerticalCaret(raw, 16, {30, 210, 52, 211}), RangeEdge::kUnknown);
}

TEST(RendererLayoutTest, LockedRangeCannotJumpBackToCachedBaseline) {
  RendererLayout state;
  auto first = At(50, 70);
  first.marked_start = 0;
  auto moved = At(140, 46);
  moved.marked_start = 0;
  auto other = moved;
  other.marked_start = 7;
  EXPECT_EQ(state.Observe(first), Action::kHold);
  EXPECT_EQ(state.Observe(first), Action::kPublish);
  EXPECT_EQ(state.Observe(moved), Action::kHold);
  EXPECT_EQ(state.Observe(moved), Action::kPublish);
  EXPECT_EQ(state.Observe(At(50, 70)), Action::kHold);
  EXPECT_EQ(state.Observe(other), Action::kHold);
  EXPECT_EQ(state.current(), moved);
  EXPECT_EQ(state.Observe(std::nullopt), Action::kHide);
  EXPECT_EQ(state.Observe(other), Action::kHold);
  EXPECT_EQ(state.Observe(other), Action::kHold);
  EXPECT_FALSE(state.current());
  EXPECT_EQ(state.Observe(moved), Action::kHold);
  EXPECT_EQ(state.Observe(moved), Action::kPublish);
  state.NewOutput();
  EXPECT_EQ(state.Observe(other), Action::kHold);
  EXPECT_EQ(state.Observe(other), Action::kPublish);
}

TEST(RendererLayoutTest, DifferentRangesCannotConfirmMotion) {
  RendererLayout state;
  state.Observe(At(50, 70));
  state.Observe(At(50, 70));
  state.NewOutput();
  auto a = At(55, 70);
  auto b = At(60, 70);
  a.marked_start = 1;
  b.marked_start = 2;
  EXPECT_EQ(state.Observe(a), Action::kHold);
  EXPECT_EQ(state.Observe(b), Action::kHold);
  EXPECT_EQ(state.Observe(b), Action::kPublish);
}

TEST(RendererLayoutTest, DisplaysUsePointsNotBackingPixels) {
  const auto rect = *MakeAnchor(-1600, -10, 0, 18);
  EXPECT_FALSE(TouchesDisplay(rect, 900, 0, 0, 1440, 900));
  EXPECT_TRUE(TouchesDisplay(rect, 900, -1600, 0, 1600, 1000));
  EXPECT_TRUE(TouchesDisplay(*MakeAnchor(0, 900, 0, 18), 900, 0, 0, 1440, 900));
  EXPECT_FALSE(TouchesDisplay(*MakeAnchor(999999, 10, 1, 18), 900, 0, 0, 1440, 900));
}

TEST(RendererLayoutTest, ColdStartAndStableContent) {
  RendererLayout state;
  EXPECT_EQ(state.Observe(At(0, 20)), Action::kHold);
  EXPECT_EQ(state.Observe(At(140, 45)), Action::kHold);
  EXPECT_EQ(state.Observe(At(140, 45)), Action::kPublish);
  for (int i = 0; i < 100; ++i) {
    EXPECT_EQ(state.Observe(At(140, 45)), Action::kHold);
  }
  EXPECT_TRUE(state.stationary());
  EXPECT_EQ(state.NextDelay(0), 0.25);
  state.NewOutput();
  EXPECT_EQ(state.Observe(At(140, 45)), Action::kPublish);
}

TEST(RendererLayoutTest, MoveWithoutOutputAndRejectOneStaleReturn) {
  RendererLayout state;
  state.Observe(At(50, 718));
  state.Observe(At(50, 718));
  EXPECT_EQ(state.Observe(At(70, 718)), Action::kHold);
  EXPECT_EQ(state.Observe(At(70, 718)), Action::kPublish);
  EXPECT_EQ(state.Observe(At(50, 718)), Action::kHold);
  EXPECT_EQ(state.Observe(At(70, 718)), Action::kHold);
  EXPECT_EQ(state.current(), At(70, 718));
  EXPECT_EQ(state.Observe(At(-900, -10)), Action::kHold);
  EXPECT_EQ(state.Observe(At(-900, -10)), Action::kPublish);
  EXPECT_EQ(state.current(), At(-900, -10));
}

TEST(RendererLayoutTest, ContinuousDragAndReversal) {
  RendererLayout state;
  state.Observe(At(10, 10));
  state.Observe(At(10, 10));
  EXPECT_EQ(state.Observe(At(15, 20)), Action::kHold);
  EXPECT_EQ(state.Observe(At(20, 30)), Action::kPublish);
  EXPECT_EQ(state.Observe(At(0, 0)), Action::kHold);
  EXPECT_EQ(state.Observe(At(25, 40)), Action::kHold);
  EXPECT_EQ(state.Observe(At(25, 40)), Action::kPublish);
}

TEST(RendererLayoutTest, RubyAndOrientationParticipateIndependently) {
  RendererLayout state;
  auto a = At(300, 500);
  a.ruby = At(90, 450).candidate;
  state.Observe(a);
  state.Observe(a);
  a.ruby = At(-30, 430).candidate;
  EXPECT_EQ(state.Observe(a), Action::kHold);
  EXPECT_EQ(state.Observe(a), Action::kPublish);
  a.vertical = true;
  EXPECT_EQ(state.Observe(a), Action::kHold);
  EXPECT_EQ(state.Observe(a), Action::kPublish);
  EXPECT_EQ(state.current(), a);
}

TEST(RendererLayoutTest, HideOnceAndRecoverAfterInvalidData) {
  RendererLayout state;
  state.Observe(At(10, 20));
  state.Observe(At(10, 20));
  EXPECT_EQ(state.Observe(std::nullopt), Action::kHold);
  EXPECT_EQ(state.Observe(At(10, 20)), Action::kHold);
  EXPECT_EQ(state.Observe(std::nullopt), Action::kHold);
  EXPECT_EQ(state.Observe(std::nullopt), Action::kHold);
  EXPECT_EQ(state.Observe(std::nullopt), Action::kHide);
  EXPECT_FALSE(state.current());
  for (int i = 0; i < 20; ++i) {
    EXPECT_EQ(state.Observe(std::nullopt), Action::kHold);
  }
  EXPECT_EQ(state.NextDelay(0), 1.0);
  EXPECT_EQ(state.Observe(At(10, 20)), Action::kHold);
  EXPECT_EQ(state.Observe(At(10, 20)), Action::kPublish);
}

TEST(RendererLayoutTest, AlternatingBadCoordinatesCannotSpin) {
  RendererLayout state;
  state.NewOutput();
  state.Observe(At(100, 100));
  EXPECT_EQ(state.NextDelay(0), 0);
  for (int i = 0; i < 100; ++i) {
    EXPECT_EQ(state.Observe(At(i % 2, 10)), Action::kHold);
    EXPECT_GE(state.NextDelay(0), 0.04);
  }
  EXPECT_GE(state.NextDelay(0.1), 0.9);
  EXPECT_EQ(state.NextDelay(1), 2.0);
}

TEST(RendererLayoutTest, UnstableNewOutputRetiresTheOldCandidates) {
  RendererLayout state;
  state.Observe(At(100, 100));
  state.Observe(At(100, 100));
  state.NewOutput();
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(state.Observe(At(i % 2 ? 99 : 101, 100)), Action::kHold);
  }
  EXPECT_EQ(state.Observe(At(99, 100)), Action::kHide);
  EXPECT_EQ(state.NextDelay(0), 0.25);
  EXPECT_EQ(state.Observe(At(99, 100)), Action::kPublish);
}

TEST(RendererLayoutTest, NewOutputDropsPendingSampleAndResetDropsAll) {
  RendererLayout state;
  state.Observe(At(80, 100));
  state.NewOutput();
  EXPECT_EQ(state.Observe(At(80, 100)), Action::kHold);
  EXPECT_EQ(state.Observe(At(80, 100)), Action::kPublish);
  state = {};
  EXPECT_FALSE(state.current());
  EXPECT_EQ(state.Observe(At(80, 100)), Action::kHold);
}
}  // namespace
}  // namespace mozc::mac

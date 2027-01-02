// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/common/candidate_click.h"

#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <string>

#include "testing/gunit.h"

namespace mozc::unix_frontend {
namespace {
TEST(CandidateClickTest, LocalPageContract) {
  const auto a = NewPageTicket();
  const auto b = NewPageTicket();
  ASSERT_EQ(a.size(), 16);
  EXPECT_NE(a, b);
  EXPECT_FALSE(SendClick(getpid(), "", 1));
  EXPECT_FALSE(SendClick(0, a, 0));
  EXPECT_FALSE(SendClick(getpid(), a.substr(1), 1));
}
TEST(CandidateClickTest, WheelHasNoImplicitSelectionOrDirectionCarry) {
  int delta = 0;
  EXPECT_FALSE(AccumulateWheel(100, delta));
  EXPECT_FALSE(AccumulateWheel(-60, delta));
  EXPECT_FALSE(AccumulateWheel(0, delta));
  EXPECT_EQ(AccumulateWheel(-60, delta), PageStep::kNext);
  EXPECT_EQ(delta, 0);
  EXPECT_EQ(AccumulateWheel(120, delta), PageStep::kPrevious);
  EXPECT_EQ(AccumulateWheel(INT32_MIN, delta), PageStep::kNext);
  EXPECT_EQ(AccumulateWheel(INT32_MAX, delta), PageStep::kPrevious);
  EXPECT_EQ(delta, 0);
}
TEST(CandidateClickTest, PixelMotionUsesOneRowAndDiscardsSurplus) {
  int pending = 0;
  EXPECT_FALSE(AccumulateWheel(-12, pending, 24));
  EXPECT_FALSE(AccumulateWheel(13, pending, 24));
  EXPECT_EQ(AccumulateWheel(11, pending, 24), PageStep::kPrevious);
  EXPECT_FALSE(AccumulateWheel(INT32_MAX - 1, pending, INT32_MAX));
  EXPECT_EQ(AccumulateWheel(INT32_MAX, pending, INT32_MAX), PageStep::kPrevious);
  EXPECT_EQ(pending, 0);
  EXPECT_EQ(AccumulateWheel(INT32_MIN, pending, 1), PageStep::kNext);
  EXPECT_FALSE(AccumulateWheel(-23, pending, 24));
  EXPECT_FALSE(AccumulateWheel(-23, pending, 0));
  EXPECT_EQ(pending, 0);
}
TEST(CandidateClickTest, RejectsOldPageAndDifferentExecutable) {
  const int fd = OpenClickReceiver();
  if (fd < 0 && (errno == EPERM || errno == EACCES))
    GTEST_SKIP() << "Requires AF_UNIX bind";
  ASSERT_GE(fd, 0);
  const auto old = NewPageTicket();
  const auto fresh = NewPageTicket();
  EXPECT_TRUE(SendClick(getpid(), old, 7));
  EXPECT_FALSE(ReceiveGesture(fd, fresh, "/proc/self/exe"));
  EXPECT_TRUE(SendClick(getpid(), fresh, 8));
  EXPECT_FALSE(ReceiveGesture(fd, fresh, "/bin/sh"));
  EXPECT_TRUE(SendClick(getpid(), fresh, 0x01020304));
  auto click = ReceiveGesture(fd, fresh, "/proc/self/exe");
  ASSERT_TRUE(click);
  EXPECT_FALSE(click->step);
  EXPECT_EQ(click->row, 0x01020304);
  for (auto step : {PageStep::kNext, PageStep::kPrevious,
                    PageStep::kNextRow, PageStep::kPreviousRow}) {
    ASSERT_TRUE(SendPageStep(getpid(), old, step));
    EXPECT_FALSE(ReceiveGesture(fd, fresh, "/proc/self/exe"));
    ASSERT_TRUE(SendPageStep(getpid(), fresh, step));
    auto event = ReceiveGesture(fd, fresh, "/proc/self/exe");
    ASSERT_TRUE(event);
    EXPECT_EQ(event->step, step);
  }
  for (int value : {0, 5, 255}) {
    EXPECT_FALSE(SendPageStep(getpid(), fresh, static_cast<PageStep>(value)));
  }
  EXPECT_FALSE(ReceiveGesture(fd, fresh, "/proc/self/exe"));
  close(fd);
}
}  // namespace
}  // namespace mozc::unix_frontend

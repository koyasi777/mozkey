#include "renderer/win32/candidate_text_alignment.h"

#include <limits>

#include "base/coordinates.h"
#include "testing/gunit.h"

namespace mozc::renderer::win32 {
namespace {

TEST(CandidateTextAlignmentTest, SignedOverhangCentersReferenceInk) {
  EXPECT_EQ(CandidateOpticalOffset(-21, -17, 60, 20), -2.0f);
  EXPECT_EQ(CandidateOpticalOffset(-17, -21, 60, 20), 2.0f);
  EXPECT_EQ(CandidateOpticalOffset(-19, -19, 60, 20), 0.0f);
}

TEST(CandidateTextAlignmentTest, LimitsCorrectionAndRejectsInvalidMetrics) {
  EXPECT_EQ(CandidateOpticalOffset(-30, -8, 60, 20), -2.5f);
  EXPECT_EQ(CandidateOpticalOffset(-8, -30, 60, 20), 2.5f);
  EXPECT_EQ(CandidateOpticalOffset(-40, -30, 60, 20), 0.0f);
  EXPECT_EQ(CandidateOpticalOffset(10, 10, 60, 20), 0.0f);
  EXPECT_EQ(CandidateOpticalOffset(0, 0, 0, 20), 0.0f);
  EXPECT_EQ(CandidateOpticalOffset(0, 0, 60, 0), 0.0f);
  EXPECT_EQ(CandidateOpticalOffset(std::numeric_limits<float>::quiet_NaN(),
                                   0, 60, 20), 0.0f);
}

TEST(CandidateTextAlignmentTest, ShiftsAllRowsWithoutChangingDimensions) {
  for (int row_index = 0; row_index < 9; ++row_index) {
    const Rect row(1, 4 + 40 * row_index, 200, 40);
    const Rect text(24, row.Top() + 6, 60, 28);
    const Rect shifted = OffsetCandidateTextRect(text, row, 2, -1.5f);
    EXPECT_EQ(shifted.Top(), text.Top() - 2);
    EXPECT_EQ(shifted.Left(), text.Left());
    EXPECT_EQ(shifted.Width(), text.Width());
    EXPECT_EQ(shifted.Height(), text.Height());
  }
}

TEST(CandidateTextAlignmentTest, NeverMovesBeyondReservedRowSpace) {
  const Rect row(0, 0, 100, 40);
  const Rect text(10, 6, 50, 28);
  EXPECT_EQ(OffsetCandidateTextRect(text, row, 2, -100).Top(), 2);
  EXPECT_EQ(OffsetCandidateTextRect(text, row, 2, 100).Bottom(), 38);
  EXPECT_EQ(OffsetCandidateTextRect(text, row, 6, -2).Top(), 6);
  EXPECT_EQ(OffsetCandidateTextRect(text, row, 6, 2).Top(), 6);
  EXPECT_EQ(OffsetCandidateTextRect(text, row, 10, -2).Top(), 6);
  EXPECT_EQ(OffsetCandidateTextRect(text, row, 2,
             std::numeric_limits<float>::infinity()).Top(), 6);
}

TEST(CandidateTextAlignmentTest, InvalidRectanglesPreserveOriginalPosition) {
  const Rect text(10, 6, 50, 28);
  EXPECT_EQ(OffsetCandidateTextRect(text, Rect(), 0, -2).Top(), 6);
  EXPECT_EQ(OffsetCandidateTextRect(Rect(1, 2, 0, 0),
                                    Rect(0, 0, 100, 40), 0, -2).Top(), 2);
  const int max = std::numeric_limits<int>::max();
  EXPECT_EQ(OffsetCandidateTextRect(Rect(10, max - 20, 50, 10),
                                    Rect(0, max - 24, 100, 40), 0, 2).Top(),
            max - 20);
}

}  // namespace
}  // namespace mozc::renderer::win32

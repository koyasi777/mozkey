// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "base/strings/grapheme_boundary.h"

#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "testing/gunit.h"

namespace mozc::strings {
namespace {

TEST(GraphemeBoundaryTest, EveryByteBudgetStaysInsideOriginalWindow) {
  const std::vector<std::string_view> units = {
      "前", "か\u3099", "は\u309a", "ﾊﾟ", "ｶﾞ", "葛\U000E0100", "神\uFE00",
      "e\u0301", "1\uFE0F\u20E3", "👩🏽‍💻", "🇯🇵", "🇰🇷", "🇫", "後", "\r\n",
      "\u1100\u1161\u11A8", "가\u11AB", "나", "한", "글",
      "\U0001F3F4\U000E0067\U000E0062\U000E007F", "!"};
  std::string text;
  std::vector<size_t> ends{0};
  for (const auto unit : units) {
    text += unit;
    ends.push_back(text.size());
  }
  for (size_t i = 0; i <= text.size(); ++i) {
    SCOPED_TRACE(i);
    size_t start = 0;
    while (ends[start] < i) ++start;
    const bool valid = ends[start] == i;
    EXPECT_EQ(IsGraphemeBoundary(text, i), valid);
    EXPECT_EQ(CompleteSuffix(text, text.size() - i), text.substr(ends[start]));
    EXPECT_EQ(CompletePrefix(text, i), text.substr(0, ends[valid ? start : start - 1]));
  }
  EXPECT_FALSE(IsGraphemeBoundary(text, text.size() + 1));
}

TEST(GraphemeBoundaryTest, ContextSensitiveClustersAndControlPrecedence) {
  for (const std::string_view unit : {
           "א\u05B7", "ع\u064E", "ก\u0E49", "क\u093E", "\u0600A", "x\u200C",
           "क\u094Dष", "क\u094D\u200Dष", "👩\u0308\u200D💻"}) {
    for (size_t i = 1; i < unit.size(); ++i) {
      EXPECT_FALSE(IsGraphemeBoundary(unit, i));
      EXPECT_TRUE(CompletePrefix(unit, i).empty());
      EXPECT_TRUE(CompleteSuffix(unit, i).empty());
    }
  }
  EXPECT_TRUE(IsGraphemeBoundaryBetween("前\u200D", "後"));
  EXPECT_TRUE(IsGraphemeBoundaryBetween("前\u200D", "💻"));
  EXPECT_TRUE(IsGraphemeBoundaryBetween("क\u093C", "ष"));
  EXPECT_TRUE(IsGraphemeBoundaryBetween("\n", "\u0308"));
  EXPECT_TRUE(IsGraphemeBoundaryBetween("\u0600", "\r"));
  EXPECT_FALSE(IsGraphemeBoundaryBetween("🇯", "🇵"));
  EXPECT_TRUE(IsGraphemeBoundaryBetween("🇯🇵", "🇰"));
}

TEST(GraphemeBoundaryTest, JoinAgreesWithSingleBufferAcrossLongRuns) {
  std::string extend;
  for (int i = 0; i < 256; ++i) extend += "\u0308";
  const std::string left = "👩" + extend + "\u200D";
  EXPECT_FALSE(IsGraphemeBoundaryBetween(left, "💻"));
  EXPECT_FALSE(IsGraphemeBoundary(left + "💻", left.size()));
  EXPECT_TRUE(IsGraphemeBoundaryBetween(left, "あ"));
  EXPECT_TRUE(IsGraphemeBoundaryBetween("", "💻"));
  EXPECT_TRUE(IsGraphemeBoundaryBetween(left, ""));
}

TEST(GraphemeBoundaryTest, NoExpansionWithZeroOrOversizeBudget) {
  EXPECT_TRUE(CompleteSuffix("", 0).empty());
  EXPECT_TRUE(CompletePrefix("", 1).empty());
  EXPECT_TRUE(IsGraphemeBoundary("", 0));
  const std::string text = "一\U000E0100";
  const size_t large = std::numeric_limits<size_t>::max();
  EXPECT_EQ(CompletePrefix(text, large), text);
  EXPECT_EQ(CompleteSuffix(text, large), text);
  EXPECT_TRUE(CompletePrefix(text, text.size() - 1).empty());
  EXPECT_TRUE(CompleteSuffix(text, text.size() - 1).empty());
}

TEST(GraphemeBoundaryTest, NoFixedLookbehindOnCombiningRun) {
  std::string cluster = "か";
  for (int i = 0; i < 512; ++i) cluster += "\u3099";
  const std::string text = "前" + cluster + "後";
  EXPECT_EQ(CompletePrefix(text, 512), "前");
  EXPECT_EQ(CompleteSuffix(text, 512), "後");
}

}  // namespace
}  // namespace mozc::strings

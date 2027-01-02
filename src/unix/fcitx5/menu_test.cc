// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/fcitx5/menu.h"

#include <iterator>
#include <set>
#include <string_view>

#include "protocol/commands.pb.h"
#include "testing/gunit.h"

namespace mozc::fcitx5 {
namespace {

TEST(MenuTest, FollowsFcitxLocaleWithoutChangingTheHost) {
  for (const auto* locale : {"ja", "ja_JP", "ja_JP.UTF-8", "ja_JP.utf8"}) {
    EXPECT_TRUE(IsJapaneseMenu(locale)) << locale;
    EXPECT_STREQ(kPin.Get(IsJapaneseMenu(locale)), "候補を固定");
  }
  for (const auto* locale : {"C", "en_US.UTF-8", "de_DE", "jaw"}) {
    EXPECT_FALSE(IsJapaneseMenu(locale)) << locale;
    EXPECT_STREQ(kPin.Get(IsJapaneseMenu(locale)), "Pin candidate");
  }
}

TEST(MenuTest, EveryModeHasOneActionAndAnUnambiguousName) {
  std::set<std::string_view> names, english, japanese;
  EXPECT_EQ(std::size(kModeItems), commands::NUM_OF_COMPOSITIONS);
  for (const auto& item : kModeItems) {
    EXPECT_EQ(FindMode(item.mode), &item);
    EXPECT_TRUE(names.insert(item.name).second);
    EXPECT_TRUE(english.insert(item.text.Get(false)).second);
    EXPECT_TRUE(japanese.insert(item.text.Get(true)).second);
    EXPECT_STRNE(item.label, "");
    EXPECT_STRNE(item.text.Get(false), item.text.Get(true));
  }
  EXPECT_EQ(FindMode(commands::NUM_OF_COMPOSITIONS), nullptr);
  // Direct input and half-width Latin share a glyph, but not a radio action.
  const auto* direct = FindMode(commands::DIRECT);
  const auto* latin = FindMode(commands::HALF_ASCII);
  ASSERT_NE(direct, nullptr);
  ASSERT_NE(latin, nullptr);
  EXPECT_STREQ(direct->label, "A");
  EXPECT_STREQ(latin->label, "A");
  EXPECT_STREQ(direct->text.Get(false), "Direct input");
  EXPECT_STREQ(latin->text.Get(true), "半角英数");
}

TEST(MenuTest, ToolTargetsAndHistoryOperationsRemainDistinct) {
  std::set<std::string_view> names;
  for (const auto& item : kModeItems) names.insert(item.name);
  std::set<std::string_view> tools;
  for (const auto& item : kToolItems) {
    EXPECT_TRUE(names.insert(item.name).second);
    EXPECT_TRUE(tools.insert(item.mode).second);
    EXPECT_STRNE(item.text.Get(false), "");
    EXPECT_STRNE(item.text.Get(true), "");
    EXPECT_STRNE(item.text.Get(false), item.text.Get(true));
  }
  EXPECT_EQ(tools.size(), 5);
  EXPECT_TRUE(tools.contains("dictionary_cost_inspector"));
  EXPECT_TRUE(tools.contains("english_spelling_dictionary"));
  EXPECT_TRUE(tools.contains("config_dialog"));
  EXPECT_TRUE(tools.contains("dictionary_tool"));
  EXPECT_TRUE(tools.contains("word_register_dialog"));
  for (const bool japanese : {false, true}) {
    std::set<std::string_view> labels;
    for (auto item : {kSubmitSuggestion, kPin, kUnpin, kDeleteFromHistory,
                      kHideCandidate,
                      kReading, kOpenReading, kCloseReading,
                      kNextReading, kPrevReading, kFirstReading, kLastReading,
                      kOpenUsage, kNextUsage, kPrevUsage, kFirstUsage,
                      kLastUsage, kCloseUsage, kOpenSenseIndex, kSense,
                      kPrevSenses, kNextSenses, kFirstSenses, kLastSenses,
                      kCloseSenseIndex}) {
      EXPECT_STRNE(item.Get(japanese), "");
      EXPECT_TRUE(labels.insert(item.Get(japanese)).second);
    }
  }
}

}  // namespace
}  // namespace mozc::fcitx5

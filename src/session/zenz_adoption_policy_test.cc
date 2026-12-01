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

#include "session/zenz_adoption_policy.h"

#include <string>
#include <utility>
#include <vector>

#include "testing/gunit.h"

namespace mozc::session {
namespace {

ProtectedConversionSpan BuildSpan(
    std::string key, std::string value, ProtectedConversionSpan::Tier tier,
    bool repairable) {
  ProtectedConversionSpan span;
  span.key = std::move(key);
  span.value = std::move(value);
  span.tier = tier;
  span.repairable = repairable;
  return span;
}

TEST(ZenzAdoptionPolicyTest, ClassifiesNumericLiteralSurfaces) {
  EXPECT_EQ(ClassifyProtectedAsciiSurface("1"),
            ProtectedConversionSpan::Tier::kNumericLiteral);
  EXPECT_EQ(ClassifyProtectedAsciiSurface("100"),
            ProtectedConversionSpan::Tier::kNumericLiteral);
  EXPECT_EQ(ClassifyProtectedAsciiSurface("-3"),
            ProtectedConversionSpan::Tier::kNumericLiteral);
  EXPECT_EQ(ClassifyProtectedAsciiSurface("+2"),
            ProtectedConversionSpan::Tier::kNumericLiteral);
  EXPECT_EQ(ClassifyProtectedAsciiSurface("3.14"),
            ProtectedConversionSpan::Tier::kNumericLiteral);

  EXPECT_EQ(ClassifyProtectedAsciiSurface("Windows11"),
            ProtectedConversionSpan::Tier::kIdentityCritical);
  EXPECT_EQ(ClassifyProtectedAsciiSurface("GPT-5"),
            ProtectedConversionSpan::Tier::kIdentityCritical);
  EXPECT_EQ(ClassifyProtectedAsciiSurface("UTF-8"),
            ProtectedConversionSpan::Tier::kIdentityCritical);
  EXPECT_EQ(ClassifyProtectedAsciiSurface("C++17"),
            ProtectedConversionSpan::Tier::kIdentityCritical);
  EXPECT_EQ(ClassifyProtectedAsciiSurface("1.2.3"),
            ProtectedConversionSpan::Tier::kIdentityCritical);
}

TEST(ZenzAdoptionPolicyTest, DoesNotPlaceholderNumericLiteral) {
  ZenzAdoptionPolicy policy;
  ZenzProtectedPromptInput input;
  input.key = "1にちめのかれはてんてきです";
  input.protected_spans = {
      BuildSpan("1", "1", ProtectedConversionSpan::Tier::kNumericLiteral,
                false),
  };

  const ZenzProtectedPromptResult prompt = policy.ProtectPromptKey(input);
  EXPECT_EQ(prompt.placeholder_count, 0);
  EXPECT_EQ(prompt.key, "1にちめのかれはてんてきです");
  ASSERT_EQ(prompt.protected_spans.size(), 1);
  EXPECT_TRUE(prompt.protected_spans[0].placeholder.empty());
}

TEST(ZenzAdoptionPolicyTest, AcceptsNumericLiteralWithJapaneseContext) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "1にちめのかれはてんてきです";
  input.mozc_value = "1日目の彼は点滴です";
  input.zenz_value = "1日目の彼は天敵です";
  input.protected_spans = {
      BuildSpan("1", "1", ProtectedConversionSpan::Tier::kNumericLiteral,
                false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "1日目の彼は天敵です");
}

TEST(ZenzAdoptionPolicyTest, RejectsNumericJapaneseNeighborToSymbol) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "100えん";
  input.mozc_value = "100円";
  input.zenz_value = "100¥";
  input.protected_spans = {
      BuildSpan("100", "100", ProtectedConversionSpan::Tier::kNumericLiteral,
                false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.value, "100円");
  EXPECT_EQ(result.reason, "protected_numeric_literal_context_changed");
}

TEST(ZenzAdoptionPolicyTest, AcceptsNumericJapaneseNeighborRewrite) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "すまーとふぉん1だい";
  input.mozc_value = "スマートフォン1代";
  input.zenz_value = "スマートフォン1台";
  input.protected_spans = {
      BuildSpan("1", "1", ProtectedConversionSpan::Tier::kNumericLiteral,
                false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "スマートフォン1台");
}

TEST(ZenzAdoptionPolicyTest, AcceptsNumericBetweenJapaneseCharacters) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "だい1かいのしけん";
  input.mozc_value = "第1回の試験";
  input.zenz_value = "第1回のテスト";
  input.protected_spans = {
      BuildSpan("1", "1", ProtectedConversionSpan::Tier::kNumericLiteral,
                false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "第1回のテスト");
}

TEST(ZenzAdoptionPolicyTest, RejectsNumericSymbolNeighborChange) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "100%せいこう";
  input.mozc_value = "100%成功";
  input.zenz_value = "100$成功";
  input.protected_spans = {
      BuildSpan("100", "100", ProtectedConversionSpan::Tier::kNumericLiteral,
                false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_numeric_literal_context_changed");
}

TEST(ZenzAdoptionPolicyTest, AcceptsDecimalWithJapaneseContext) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "3.14ばいではたりない";
  input.mozc_value = "3.14倍では足りない";
  input.zenz_value = "3.14倍では不足です";
  input.protected_spans = {
      BuildSpan("3.14", "3.14",
                ProtectedConversionSpan::Tier::kNumericLiteral, false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "3.14倍では不足です");
}

TEST(ZenzAdoptionPolicyTest, RejectsNumericDelimiterChange) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "2026/09/23にじっし";
  input.mozc_value = "2026/09/23に実施";
  input.zenz_value = "2026-09-23に実施";
  input.protected_spans = {
      BuildSpan("2026", "2026",
                ProtectedConversionSpan::Tier::kNumericLiteral, false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_numeric_literal_context_changed");
}

TEST(ZenzAdoptionPolicyTest, PreservesRepeatedNumericContextsIndependently) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "2にちとHTTP/2";
  input.mozc_value = "2日とHTTP/2";
  input.zenz_value = "2台とHTTP/2";
  ProtectedConversionSpan span =
      BuildSpan("2", "2", ProtectedConversionSpan::Tier::kNumericLiteral,
                false);
  span.required_occurrences = 2;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "2台とHTTP/2");
}

TEST(ZenzAdoptionPolicyTest, RejectsRepeatedNumericTechnicalDelimiterChange) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "2にちとHTTP/2";
  input.mozc_value = "2日とHTTP/2";
  input.zenz_value = "2台とHTTP 2";
  ProtectedConversionSpan span =
      BuildSpan("2", "2", ProtectedConversionSpan::Tier::kNumericLiteral,
                false);
  span.required_occurrences = 2;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_numeric_literal_context_changed");
}

TEST(ZenzAdoptionPolicyTest, AllowsMixedNumericKanaBeforeLiteralEdge) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "いつか5にち";
  input.mozc_value = "5日5日";
  input.zenz_value = "いつか5日";
  input.baseline_segments = {{"いつか", "5日"}, {"5にち", "5日"}};
  ProtectedConversionSpan span = BuildSpan(
      "", "5", ProtectedConversionSpan::Tier::kNumericLiteral, false);
  span.required_occurrences = 2;
  span.numeric_preedit_only = true;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "いつか5日");
}

TEST(ZenzAdoptionPolicyTest, AllowsMixedNumericKanaAfterLiteralEdge) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "5にちいつか";
  input.mozc_value = "5日5日";
  input.zenz_value = "5日いつか";
  input.baseline_segments = {{"5にち", "5日"}, {"いつか", "5日"}};
  ProtectedConversionSpan span = BuildSpan(
      "", "5", ProtectedConversionSpan::Tier::kNumericLiteral, false);
  span.required_occurrences = 2;
  span.numeric_preedit_only = true;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "5日いつか");
}

TEST(ZenzAdoptionPolicyTest, RejectsMixedNumericSwappedLiteralEdge) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "いつか5にち";
  input.mozc_value = "5日5日";
  input.zenz_value = "5日いつか";
  input.baseline_segments = {{"いつか", "5日"}, {"5にち", "5日"}};
  ProtectedConversionSpan span = BuildSpan(
      "", "5", ProtectedConversionSpan::Tier::kNumericLiteral, false);
  span.required_occurrences = 2;
  span.numeric_preedit_only = true;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_numeric_literal_edge_anchor_lost");
}

TEST(ZenzAdoptionPolicyTest, RejectsMixedNumericDeletedLiteralEdge) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "いつか5にち";
  input.mozc_value = "5日5日";
  input.zenz_value = "いつか";
  input.baseline_segments = {{"いつか", "5日"}, {"5にち", "5日"}};
  ProtectedConversionSpan span = BuildSpan(
      "", "5", ProtectedConversionSpan::Tier::kNumericLiteral, false);
  span.required_occurrences = 2;
  span.numeric_preedit_only = true;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_numeric_literal_edge_anchor_lost");
}

TEST(ZenzAdoptionPolicyTest, RejectsMixedNumericAmbiguousSingleSegment) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "いつか5にち";
  input.mozc_value = "5日5日";
  input.zenz_value = "いつか5日";
  input.baseline_segments = {{"いつか5にち", "5日5日"}};
  ProtectedConversionSpan span = BuildSpan(
      "", "5", ProtectedConversionSpan::Tier::kNumericLiteral, false);
  span.required_occurrences = 2;
  span.numeric_preedit_only = true;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_numeric_literal_not_preserved");
}

// Verify that relaxing counts for distinct kana-derived digits does not
// change numeric punctuation at the boundary of a protected edge segment.
TEST(ZenzAdoptionPolicyTest, RejectsMixedNumericPrefixTechnicalNeighbor) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "5にちいつか";
  input.mozc_value = "5日5日";
  input.zenz_value = "5%いつか";
  input.baseline_segments = {{"5", "5"}, {"にちいつか", "日5日"}};
  ProtectedConversionSpan span = BuildSpan(
      "", "5", ProtectedConversionSpan::Tier::kNumericLiteral, false);
  span.required_occurrences = 2;
  span.numeric_preedit_only = true;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_numeric_literal_edge_anchor_lost");
}

TEST(ZenzAdoptionPolicyTest, RejectsMixedNumericSuffixTechnicalNeighbor) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "いつか5";
  input.mozc_value = "5日5";
  input.zenz_value = "いつか%5";
  input.baseline_segments = {{"いつか", "5日"}, {"5", "5"}};
  ProtectedConversionSpan span = BuildSpan(
      "", "5", ProtectedConversionSpan::Tier::kNumericLiteral, false);
  span.required_occurrences = 2;
  span.numeric_preedit_only = true;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_numeric_literal_edge_anchor_lost");
}

TEST(ZenzAdoptionPolicyTest, AllowsMixedNumericPrefixJapaneseNeighbor) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "5にちいつか";
  input.mozc_value = "5日5日";
  input.zenz_value = "5台いつか";
  input.baseline_segments = {{"5", "5"}, {"にちいつか", "日5日"}};
  ProtectedConversionSpan span = BuildSpan(
      "", "5", ProtectedConversionSpan::Tier::kNumericLiteral, false);
  span.required_occurrences = 2;
  span.numeric_preedit_only = true;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "5台いつか");
}

TEST(ZenzAdoptionPolicyTest, AllowsMixedNumericSuffixJapaneseNeighbor) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "いつか5";
  input.mozc_value = "5日5";
  input.zenz_value = "いつか5";
  input.baseline_segments = {{"いつか", "5日"}, {"5", "5"}};
  ProtectedConversionSpan span = BuildSpan(
      "", "5", ProtectedConversionSpan::Tier::kNumericLiteral, false);
  span.required_occurrences = 2;
  span.numeric_preedit_only = true;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "いつか5");
}

TEST(ZenzAdoptionPolicyTest, UserDictionaryNumericProtectionIsNotRelaxed) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "いつか5にち";
  input.mozc_value = "5日5日";
  input.zenz_value = "いつか5日";
  input.baseline_segments = {{"いつか", "5日"}, {"5にち", "5日"}};
  ProtectedConversionSpan span = BuildSpan(
      "", "5", ProtectedConversionSpan::Tier::kNumericLiteral, false);
  span.required_occurrences = 2;
  // This is a selected user-dictionary numeric surface, not preedit-only.
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_numeric_literal_not_preserved");
}

TEST(ZenzAdoptionPolicyTest, RejectsChangedNumericLiteral) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "100えん";
  input.mozc_value = "100円";
  input.zenz_value = "百円";
  input.protected_spans = {
      BuildSpan("100", "100", ProtectedConversionSpan::Tier::kNumericLiteral,
                false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_numeric_literal_not_preserved");
}

TEST(ZenzAdoptionPolicyTest, ProtectPromptKeyAndRestorePlaceholder) {
  ZenzAdoptionPolicy policy;
  ZenzProtectedPromptInput input;
  input.key = "てんてきのかれはもずきーをつかっています";
  input.protected_spans = {
      BuildSpan("もずきー", "Mozkey",
                ProtectedConversionSpan::Tier::kIdentityCritical, true),
  };

  const ZenzProtectedPromptResult prompt = policy.ProtectPromptKey(input);
  ASSERT_EQ(prompt.protected_spans.size(), 1);
  EXPECT_EQ(prompt.placeholder_count, 1);
  EXPECT_EQ(prompt.key,
            "てんてきのかれは__MOZC_ZENZ_PROTECTED_0__をつかっています");

  const std::string restored = policy.RestorePlaceholders(
      "点滴の彼は__MOZC_ZENZ_PROTECTED_0__を使用しています",
      prompt.protected_spans);
  EXPECT_EQ(restored, "点滴の彼はMozkeyを使用しています");
}

TEST(ZenzAdoptionPolicyTest, DoesNotPlaceholderUserPreferredJapaneseSurface) {
  ZenzAdoptionPolicy policy;
  ZenzProtectedPromptInput prompt_input;
  prompt_input.key = "かれはじしょごのてんてきです";
  prompt_input.protected_spans = {
      BuildSpan("じしょご", "辞書語",
                ProtectedConversionSpan::Tier::kUserPreferred, false),
  };

  const ZenzProtectedPromptResult prompt = policy.ProtectPromptKey(prompt_input);
  ASSERT_EQ(prompt.protected_spans.size(), 1);
  EXPECT_EQ(prompt.placeholder_count, 0);
  EXPECT_EQ(prompt.key, "かれはじしょごのてんてきです");
  EXPECT_TRUE(prompt.protected_spans[0].placeholder.empty());

  ZenzAdoptionInput adoption_input;
  adoption_input.key = prompt.key;
  adoption_input.mozc_value = "彼は辞書語の点滴です";
  adoption_input.zenz_value = "彼は辞書語けの天敵です";
  adoption_input.protected_spans = prompt.protected_spans;

  const ZenzAdoptionResult result = policy.Decide(adoption_input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptWithRepair);
  EXPECT_EQ(result.value, "彼は辞書語の天敵です");
}

TEST(ZenzAdoptionPolicyTest, UserPreferredJapaneseSurfaceIsGuardedOnOutputSide) {
  ZenzAdoptionPolicy policy;

  ProtectedConversionSpan span;
  span.key = "じしょご";
  span.value = "辞書語";
  span.tier = ProtectedConversionSpan::Tier::kUserPreferred;
  span.repairable = false;
  span.required_occurrences = 1;

  ZenzProtectedPromptInput prompt_input;
  prompt_input.key = "かれはじしょごのてんてきです";
  prompt_input.protected_spans = {span};

  const ZenzProtectedPromptResult prompt =
      policy.ProtectPromptKey(prompt_input);
  EXPECT_EQ(prompt.placeholder_count, 0);
  EXPECT_EQ(prompt.key, "かれはじしょごのてんてきです");

  ZenzAdoptionInput adoption_input;
  adoption_input.key = "かれはじしょごのてんてきです";
  adoption_input.mozc_value = "彼は辞書語の点滴です";
  adoption_input.zenz_value = "彼は辞書語けの天敵です";
  adoption_input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(adoption_input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptWithRepair);
  EXPECT_EQ(result.value, "彼は辞書語の天敵です");
}

TEST(ZenzAdoptionPolicyTest, ProtectPromptKeyHandlesRepeatedSurface) {
  ZenzAdoptionPolicy policy;
  ZenzProtectedPromptInput input;
  input.key = "もずきーともずきーをくらべます";
  ProtectedConversionSpan span = BuildSpan(
      "もずきー", "Mozkey",
      ProtectedConversionSpan::Tier::kIdentityCritical, true);
  span.required_occurrences = 2;
  input.protected_spans = {span};

  const ZenzProtectedPromptResult prompt = policy.ProtectPromptKey(input);
  ASSERT_EQ(prompt.protected_spans.size(), 1);
  EXPECT_EQ(prompt.placeholder_count, 2);
  EXPECT_EQ(prompt.key,
            "__MOZC_ZENZ_PROTECTED_0__と"
            "__MOZC_ZENZ_PROTECTED_0__をくらべます");

  const std::string restored = policy.RestorePlaceholders(
      "__MOZC_ZENZ_PROTECTED_0__と"
      "__MOZC_ZENZ_PROTECTED_0__を比較します",
      prompt.protected_spans);
  EXPECT_EQ(restored, "MozkeyとMozkeyを比較します");
}

TEST(ZenzAdoptionPolicyTest, AcceptsWhenProtectedSurfaceIsPreserved) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "もずきーをつかっています";
  input.mozc_value = "Mozkeyを使っています";
  input.zenz_value = "Mozkeyを使用しています";
  input.protected_spans = {
      BuildSpan("もずきー", "Mozkey", ProtectedConversionSpan::Tier::kIdentityCritical, true),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "Mozkeyを使用しています");
}

TEST(ZenzAdoptionPolicyTest, RepairsIdentityCriticalKanaSurface) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "もずきーをつかっています";
  input.mozc_value = "Mozkeyを使っています";
  input.zenz_value = "モズキーを使用しています";
  input.protected_spans = {
      BuildSpan("もずきー", "Mozkey", ProtectedConversionSpan::Tier::kIdentityCritical, true),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptWithRepair);
  EXPECT_EQ(result.value, "Mozkeyを使用しています");
}

TEST(ZenzAdoptionPolicyTest, YoiInflectionUnchangedAttachmentAllowsCorrection) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "かぜひかないように";
  input.mozc_value = "風惹かないように";
  input.zenz_value = "風邪ひかないように";

  // Control: the fixed Zenz response is acceptable without the span.
  const ZenzAdoptionResult control = policy.Decide(input);
  EXPECT_EQ(control.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(control.value, input.zenz_value);

  // Both strings contain the same unique "いように" neighborhood.
  // The protected surface is not altered by the correction.
  input.protected_spans = {
      BuildSpan("よう", "よう", ProtectedConversionSpan::Tier::kUserPreferred,
                false),
  };
  const ZenzAdoptionResult preserved = policy.Decide(input);
  EXPECT_EQ(preserved.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(preserved.value, input.zenz_value);
  EXPECT_EQ(preserved.reason, "accepted");

  input.protected_spans.clear();
  const ZenzAdoptionResult restored = policy.Decide(input);
  EXPECT_EQ(restored.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(restored.value, input.zenz_value);
}

TEST(ZenzAdoptionPolicyTest, JapaneseUserPreferredAttachmentAnchorLimits) {
  ZenzAdoptionPolicy policy;
  using Tier = ProtectedConversionSpan::Tier;
  using Action = ZenzAdoptionResult::Action;
  struct Case {
    const char* before;
    const char* after;
    const char* surface;
    Tier tier;
    size_t occurrences;
    bool accept;
  };
  const Case cases[] = {
      // The unchanged prefix anchors the protected spelling.
      {"ないように点滴です", "ないように天敵です", "よう",
       Tier::kUserPreferred, 1, true},
      // New left/right attachment, not merely a correction elsewhere.
      {"風惹かないように", "風邪ひかなくように", "よう",
       Tier::kUserPreferred, 1, false},
      {"風惹かないように", "風邪ひかないような", "よう",
       Tier::kUserPreferred, 1, false},
      // Both outer anchors changed, so matching neighbors alone is not enough.
      {"旧いように旧", "新いように新", "よう",
       Tier::kUserPreferred, 1, false},
      // Repeated occurrences remain subject to the original policy.
      {"風惹かないようにないように", "風邪ひかないようにないように",
       "よう", Tier::kUserPreferred, 2, false},
      // ASCII and identity-critical spans cannot use the new exception.
      {"旧いabcに", "新いabcに", "abc", Tier::kUserPreferred, 1, false},
      {"旧いように", "新いように", "よう",
       Tier::kIdentityCritical, 1, false},
  };
  for (const Case& test_case : cases) {
    SCOPED_TRACE(test_case.after);
    ZenzAdoptionInput input;
    input.key = "てすと";
    input.mozc_value = test_case.before;
    input.zenz_value = test_case.after;
    auto span = BuildSpan(test_case.surface, test_case.surface,
                          test_case.tier, false);
    span.required_occurrences = test_case.occurrences;
    input.protected_spans = {span};
    const ZenzAdoptionResult result = policy.Decide(input);
    EXPECT_EQ(result.action, test_case.accept ? Action::kAcceptAsIs
                                              : Action::kReject);
    EXPECT_EQ(result.value, test_case.accept ? test_case.after
                                             : test_case.before);
  }
}

TEST(ZenzAdoptionPolicyTest, PositionedUserDictionaryOccurrenceAlignment) {
  using Tier = ProtectedConversionSpan::Tier;
  using Action = ZenzAdoptionResult::Action;
  struct Case {
    const char* name;
    const char* before;
    const char* after;
    const char* surface;
    std::vector<size_t> offsets;
    bool accept;
  };
  const size_t word_bytes = std::string("辞書語と").size();
  const Case cases[] = {
      {"unprotected_second_changes", "辞書語と辞書語", "辞書語と辞書後",
       "辞書語", {0}, true},
      {"protected_first_changes", "辞書語と辞書語", "辞書後と辞書語",
       "辞書語", {0}, false},
      {"protected_second_changes", "辞書語と辞書語", "辞書語と辞書後",
       "辞書語", {word_bytes}, false},
      {"unprotected_first_changes", "辞書語と辞書語", "辞書後と辞書語",
       "辞書語", {word_bytes}, true},
      {"both_preserved", "辞書語と辞書語の点滴です",
       "辞書語と辞書語の天敵です", "辞書語", {0, word_bytes}, true},
      {"both_not_preserved", "辞書語と辞書語", "辞書語と辞書後",
       "辞書語", {0, word_bytes}, false},
      {"same_count_different_position", "辞書語と辞書後", "辞書後と辞書語",
       "辞書語", {0}, false},
      {"shifted_by_length_change", "風惹かないように", "風邪ひかないように",
       "よう", {std::string("風惹かない").size()}, true},
      {"both_sides_changed", "旧いように旧", "新いように新", "よう",
       {std::string("旧い").size()}, true},
      {"new_attachment", "旧いように旧", "新くように新", "よう",
       {std::string("旧い").size()}, false},
      {"stale_offset", "辞書語と辞書語", "辞書語と辞書後", "辞書語",
       {1}, false},
      {"ambiguous_repeated_occurrence", "辞書語と辞書語", "辞書語",
       "辞書語", {0}, false},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.name);
    ZenzAdoptionInput input;
    input.key = "てすと";
    input.mozc_value = c.before;
    input.zenz_value = c.after;
    for (size_t offset : c.offsets) {
      auto span = BuildSpan(c.surface, c.surface, Tier::kUserPreferred, false);
      span.source_value_offset = offset;
      input.protected_spans.push_back(std::move(span));
    }
    const auto decision = ZenzAdoptionPolicy().Decide(input);
    EXPECT_EQ(decision.action, c.accept ? Action::kAcceptAsIs : Action::kReject);
    EXPECT_EQ(decision.value, c.accept ? c.after : c.before);
  }
}

TEST(ZenzAdoptionPolicyTest, AcceptsJapaneseUserDictionarySurfaceWithParticle) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "かれはじしょごのてんてきです";
  input.mozc_value = "彼は辞書語の点滴です";
  input.zenz_value = "彼は辞書語の天敵です";
  input.protected_spans = {
      BuildSpan("じしょご", "辞書語",
                ProtectedConversionSpan::Tier::kUserPreferred, false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "彼は辞書語の天敵です");
}

TEST(ZenzAdoptionPolicyTest, RepairsAttachedKanaAfterProtectedSurface) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "かれはじしょごのてんてきです";
  input.mozc_value = "彼は辞書語の点滴です";
  input.zenz_value = "彼は辞書語けの天敵です";
  input.protected_spans = {
      BuildSpan("じしょご", "辞書語",
                ProtectedConversionSpan::Tier::kUserPreferred, false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptWithRepair);
  EXPECT_EQ(result.value, "彼は辞書語の天敵です");
}

TEST(ZenzAdoptionPolicyTest, RejectsAttachedKanaWithoutSafeBoundaryRepair) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "かれはじしょご";
  input.mozc_value = "彼は辞書語";
  input.zenz_value = "彼は辞書語け";
  input.protected_spans = {
      BuildSpan("じしょご", "辞書語",
                ProtectedConversionSpan::Tier::kUserPreferred, false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.value, "彼は辞書語");
}

TEST(ZenzAdoptionPolicyTest, RejectsAsciiIdentitySurfaceAttachment) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "もずきーをつかっています";
  input.mozc_value = "Mozkeyを使っています";
  input.zenz_value = "MozkeyXを使用しています";
  input.protected_spans = {
      BuildSpan("もずきー", "Mozkey",
                ProtectedConversionSpan::Tier::kIdentityCritical, true),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.value, "Mozkeyを使っています");
}

TEST(ZenzAdoptionPolicyTest, RejectsAmbiguousRepair) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "もずきー";
  input.mozc_value = "MozkeyとMozkey";
  input.zenz_value = "モズキーとモズキー";
  input.protected_spans = {
      BuildSpan("もずきー", "Mozkey", ProtectedConversionSpan::Tier::kIdentityCritical, true),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_user_dictionary_surface_not_preserved");
}

TEST(ZenzAdoptionPolicyTest, RepairsOneMissingRepeatedSurface) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "もずきーともずきー";
  input.mozc_value = "MozkeyとMozkey";
  input.zenz_value = "Mozkeyとモズキー";

  ProtectedConversionSpan span = BuildSpan(
      "もずきー", "Mozkey",
      ProtectedConversionSpan::Tier::kIdentityCritical, true);
  span.required_occurrences = 2;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptWithRepair);
  EXPECT_EQ(result.value, "MozkeyとMozkey");
}

TEST(ZenzAdoptionPolicyTest, RejectsWhenRequiredOccurrenceIsMissing) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "もずきーともずきー";
  input.mozc_value = "MozkeyとMozkey";
  input.zenz_value = "Mozkeyだけ";

  ProtectedConversionSpan span = BuildSpan(
      "もずきー", "Mozkey",
      ProtectedConversionSpan::Tier::kIdentityCritical, true);
  span.required_occurrences = 2;
  input.protected_spans = {span};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
}

TEST(ZenzAdoptionPolicyTest, DoesNotRepairUserPreferredSurface) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "わたなべ";
  input.mozc_value = "渡邊さんに送る";
  input.zenz_value = "渡辺さんへ送ります";
  input.protected_spans = {
      BuildSpan("わたなべ", "渡邊", ProtectedConversionSpan::Tier::kUserPreferred, false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
}

TEST(ZenzAdoptionPolicyTest, DoesNotRepairShortAsciiSurface) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "えーあい";
  input.mozc_value = "AIを使う";
  input.zenz_value = "エーアイを使います";
  input.protected_spans = {
      BuildSpan("えーあい", "AI", ProtectedConversionSpan::Tier::kIdentityCritical, true),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
}

TEST(ZenzAdoptionPolicyTest, RejectsUnsafeTransitionWithoutBaselineSegments) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "とうきょう";
  input.mozc_value = "東京";
  input.zenz_value = "Tokyo";

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.value, "東京");
  EXPECT_EQ(result.reason,
            "orthographic_transition_missing_baseline_segments");
}

TEST(ZenzAdoptionPolicyTest, RejectsUnsafeTransitionWithStaleBaselineSegments) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "とうきょう";
  input.mozc_value = "東京";
  input.zenz_value = "Tokyo";
  input.baseline_segments = {{"とうきょう", "大阪"}};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.value, "東京");
  EXPECT_EQ(result.reason,
            "orthographic_transition_stale_baseline_segments");
}

TEST(ZenzAdoptionPolicyTest, AllowsJapaneseRewriteWithoutBaselineSegments) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "てんてき";
  input.mozc_value = "点滴";
  input.zenz_value = "天敵";

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "天敵");
}

TEST(ZenzAdoptionPolicyTest, RepairsNewAlphabeticSurfacePerSegment) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "とうきょうにてんてき";
  input.mozc_value = "東京に点滴";
  input.zenz_value = "Tokyoに天敵";
  input.baseline_segments = {
      {"とうきょう", "東京"}, {"に", "に"}, {"てんてき", "点滴"}};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptWithRepair);
  EXPECT_EQ(result.value, "東京に天敵");
  EXPECT_EQ(result.reason, "orthographic_transition_repaired");
}

TEST(ZenzAdoptionPolicyTest, PreservesExistingLatinSurface) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "ぎっとはぶをつかう";
  input.mozc_value = "GitHubを使う";
  input.zenz_value = "GitHubを使用する";
  input.baseline_segments = {{"ぎっとはぶをつかう", "GitHubを使う"}};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "GitHubを使用する");
}

TEST(ZenzAdoptionPolicyTest, PreservesMozcSelectedLatinBaseline) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "とうきょうにいく";
  input.mozc_value = "Tokyoにいく";
  input.zenz_value = "Tokyoに行く";
  input.baseline_segments = {{"とうきょうにいく", "Tokyoにいく"}};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "Tokyoに行く");
}

TEST(ZenzAdoptionPolicyTest, RejectsUnprojectableNewAlphabeticSurface) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "とうきょうおおさか";
  input.mozc_value = "東京大阪";
  input.zenz_value = "TokyoOsaka";
  input.baseline_segments = {{"とうきょう", "東京"}, {"おおさか", "大阪"}};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.value, "東京大阪");
  EXPECT_EQ(result.reason, "orthographic_transition_projection_failed");
}

TEST(ZenzAdoptionPolicyTest, AllowsUnprojectableJapaneseOnlyRewrite) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "とうきょうおおさか";
  input.mozc_value = "東京大阪";
  input.zenz_value = "首都関西";
  input.baseline_segments = {{"とうきょう", "東京"}, {"おおさか", "大阪"}};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "首都関西");
}

TEST(ZenzAdoptionPolicyTest, RejectsMissingPhrasePrefixWithoutReverseCost) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "いっしょにいって";
  input.mozc_value = "一緒に行って";
  input.zenz_value = "行って";
  input.baseline_segments = {{"いっしょに", "一緒に"}, {"いって", "行って"}};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.value, "一緒に行って");
  EXPECT_EQ(result.reason, "obvious_surface_truncation");
}

TEST(ZenzAdoptionPolicyTest, RejectsOtherObservedOmission) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "なんとかなる";
  input.mozc_value = "何とかなる";
  input.zenz_value = "なる";
  input.baseline_segments = {{"なんとか", "何とか"}, {"なる", "なる"}};

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "obvious_surface_truncation");
}

// These readings are dictionary-confirmed homograph competitors, not
// measured runtime conversion errors. The selected proper noun must be a
// complete all-exception expression to opt out of the new guard.
TEST(ZenzAdoptionPolicyTest, V6ReviewedCollisionsExcludeSingleWordNames) {
  const std::vector<std::string> readings = {
      "いこう", "かいとう", "かける", "かこう", "かんじ", "かんせい", "きかん",
      "きせい", "こうえい", "こうかん", "こうし", "こうしょう", "こうせい", "しこう",
      "しんこう", "せいか", "せいかく", "せんだい", "とうこう", "なみ",
  };
  for (const std::string& reading : readings) {
    EXPECT_FALSE(ShouldProtectSystemProperNounReadings({reading})) << reading;
  }
}

TEST(ZenzAdoptionPolicyTest, V6ReviewedCollisionsRetainCompoundProtection) {
  const std::vector<std::string> readings = {
      "いこう", "かいとう", "かける", "かこう", "かんじ", "かんせい", "きかん",
      "きせい", "こうえい", "こうかん", "こうし", "こうしょう", "こうせい", "しこう",
      "しんこう", "せいか", "せいかく", "せんだい", "とうこう", "なみ",
  };
  for (const std::string& reading : readings) {
    // These functional and organizational endings are deliberately not
    // in the exception list. A listed name reading must not suppress an
    // entire compound when a non-exception ending follows it.
    EXPECT_TRUE(ShouldProtectSystemProperNounReadings({reading, "けん"}))
        << reading;
    EXPECT_TRUE(ShouldProtectSystemProperNounReadings({reading, "し"}))
        << reading;
    EXPECT_TRUE(ShouldProtectSystemProperNounReadings({reading, "しょうじ"}))
        << reading;
  }
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"なら", "けん"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"さとう", "しょうじ"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"せんだい", "し"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"たかはし"}));
  // The exception logic applies to the whole selected proper expression.
  EXPECT_FALSE(ShouldProtectSystemProperNounReadings({"せいか", "いこう"}));
}

TEST(ZenzAdoptionPolicyTest, CuratedAmbiguousReadingsAreUnprotected) {
  // Each entry competes with an ordinary Japanese expression. This is a
  // policy regression test, not a claim that every occurrence is ambiguous.
  for (const std::string& reading : std::vector<std::string>{
      "あい",
      "あおい",
      "あかね",
      "あかり",
      "あき",
      "あきた",
      "あさひ",
      "あや",
      "あゆみ",
      "あゆむ",
      "あらい",
      "あんな",
      "いずみ",
      "えり",
      "おか",
      "かい",
      "かおり",
      "かおる",
      "かすみ",
      "かとう",
      "かな",
      "かんだ",
      "きし",
      "きた",
      "きょう",
      "ぎふ",
      "くるみ",
      "けんじ",
      "こう",
      "こうじ",
      "こうち",
      "さくら",
      "さつき",
      "さとう",
      "さとる",
      "しおり",
      "しげる",
      "しずか",
      "しのぶ",
      "しみず",
      "しょう",
      "しょうこ",
      "しんじ",
      "じゅん",
      "すすむ",
      "すずき",
      "すみれ",
      "せいじ",
      "そら",
      "たくみ",
      "たける",
      "とおる",
      "なお",
      "なつ",
      "なら",
      "のぞみ",
      "のぼる",
      "はじめ",
      "はな",
      "はら",
      "はる",
      "はるか",
      "ひかり",
      "ひかる",
      "ひとみ",
      "ひなた",
      "ふじ",
      "まい",
      "まこと",
      "まさる",
      "まもる",
      "みえ",
      "みき",
      "みさき",
      "みどり",
      "みなと",
      "みなみ",
      "みらい",
      "めい",
      "めぐみ",
      "もり",
      "ゆうき",
      "ゆかり",
      "ゆき",
      "ゆめ",
      "ゆり",
      "りく",
      "りょう",
      "れい",
      "れん",
      "わたる",
  }) {
    EXPECT_FALSE(ShouldProtectSystemProperNounReadings({reading})) << reading;
  }
}

TEST(ZenzAdoptionPolicyTest, CuratedExceptionsDoNotUnprotectNamedEndings) {
  // The broad exception set must not accidentally disable composite names.
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"なら", "けん"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"さとう", "しょうじ"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"あきた", "けん"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"みえ", "けん"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"ぎふ", "けん"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"こうち", "し"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"かんだ", "しょうじ"}));
  EXPECT_FALSE(ShouldProtectSystemProperNounReadings({"あきた"}));
  EXPECT_FALSE(ShouldProtectSystemProperNounReadings({"かんだ"}));
}

TEST(ZenzAdoptionPolicyTest, SystemProperNounExceptionUsesWholeExpression) {
  EXPECT_FALSE(ShouldProtectSystemProperNounReadings({}));
  EXPECT_FALSE(ShouldProtectSystemProperNounReadings({"さとう"}));
  EXPECT_FALSE(ShouldProtectSystemProperNounReadings({"なら"}));
  EXPECT_FALSE(ShouldProtectSystemProperNounReadings({"さとう", "なら"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"たかはし"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"さとう", "しょうじ"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"ならけん"}));
}

TEST(ZenzAdoptionPolicyTest, UnoVerbEndingIsNotLockedAsSystemSurname) {
  // "しまうの" can be misread as "しま" + "宇野". The single surname is
  // ambiguous and must not block context-aware Zenz correction.
  EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
      "うの", "宇野", {"うの"}, false));
  // Node boundaries may differ even for the same complete reading/surface.
  EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
      "うの", "宇野", {"う", "の"}, false));
  // The reading-only policy must not be globally weakened for other surnames.
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"うの"}));

  // A verified full name and distinct names/compounds remain protected.
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "うの", "宇野", {"うの"}, true));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "うのたろう", "宇野太郎", {"うの", "たろう"}, false));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "うのしょうじ", "宇野商事", {"うの", "しょうじ"}, false));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "うの", "右野", {"うの"}, false));
}

TEST(ZenzAdoptionPolicyTest, ReviewedGeographicHomophonesAreSoftByFullPair) {
  // Even if the dictionary chooses a place, a common word or inflected verb
  // can be the intended reading. A single node and a merged path must agree.
  constexpr std::pair<absl::string_view, absl::string_view> kCases[] = {
      {"あきたし", "秋田市"},
      {"いいだし", "飯田市"},
      {"おたかく", "小高区"},
      {"おまち", "雄町"},
      {"かいたし", "海田市"},
      {"かいし", "甲斐市"},
      {"かさまし", "笠間市"},
      {"きんちょう", "金武町"},
      {"こうせいちょう", "甲西町"},
      {"こうちょう", "国府町"},
      {"さがし", "佐賀市"},
      {"しんてんちょう", "新天町"},
      {"じゅけん", "寿県"},
      {"しばく", "芝区"},
      {"すいたし", "吹田市"},
      {"せいちょう", "瀬居町"},
      {"たくし", "多久市"},
      {"ちずちょう", "智頭町"},
      {"つるし", "都留市"},
      {"ならし", "奈良市"},
      {"のうじょうちょう", "農場町"},
      {"みたし", "三田市"},
      {"みはらし", "三原市"},
      {"やいたし", "矢板市"},
      // Additional P1 collisions reviewed against the PR410 dictionary audit.
      {"あし", "ア市"},
      {"えなし", "恵那市"},
      {"おおいまち", "大井町"},
      {"おく", "小区"},
      {"かいけん", "開県"},
      {"かいほうし", "開封市"},
      {"かけたけん", "カケタ県"},
      {"かこうえき", "河口駅"},
      {"きせいちょう", "紀勢町"},
      {"こうしゅうえき", "杭州駅"},
      {"こがし", "古河市"},
      {"こがし", "古賀市"},
      {"こんごうえき", "金剛駅"},
      {"ごけん", "呉県"},
      {"ごせんし", "五泉市"},
      {"さいかいし", "西海市"},
      {"さくし", "佐久市"},
      {"しきし", "志木市"},
      {"しそうし", "宍粟市"},
      {"しんせいちょう", "真正町"},
      {"しんでんちょう", "新田町"},
      {"じょうとうく", "城東区"},
      {"せいかいけん", "静海県"},
      {"たけん", "タ県"},
      {"たのまち", "田野町"},
      {"だんちょう", "段町"},
      {"ちくさく", "千種区"},
      {"ちゅうけん", "忠県"},
      {"とうけん", "藤県"},
      {"とばし", "鳥羽市"},
      {"なかし", "那珂市"},
      {"にんぎょうし", "人形市"},
      {"はんのうえき", "飯能駅"},
      {"ひたし", "日田市"},
      {"ふうふ", "風府"},
      {"べいし", "米市"},
  };
  for (const auto& [reading, surface] : kCases) {
    EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
        reading, surface, {std::string(reading)}, false))
        << std::string(reading) << " / " << std::string(surface);
  }
  EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
      "あきたし", "秋田市", {"あきた", "し"}, false));
  EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
      "ならし", "奈良市", {"なら", "し"}, false));
}

TEST(ZenzAdoptionPolicyTest, P1GeographicHomophonesShareOneAndMultiNodePolicy) {
  // The exact full pair, rather than the particular node split, is the key.
  EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
      "さくし", "佐久市", {"さくし"}, false));
  EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
      "さくし", "佐久市", {"さく", "し"}, false));
  EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
      "こがし", "古河市", {"こが", "し"}, false));
  EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
      "こがし", "古賀市", {"こがし"}, false));
  EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
      "かけたけん", "カケタ県", {"かけた", "けん"}, false));
  EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
      "はんのうえき", "飯能駅", {"はんのう", "えき"}, false));

  // Same reading with another surface, another reading with same surface,
  // and independently verified personal names must not be softened.
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "さくし", "佐久町", {"さくし"}, false));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "こがし", "小菓子", {"こがし"}, false));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "こがち", "古河市", {"こがち"}, false));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "こがし", "古賀市", {"こがし"}, true));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "やまぐちけん", "山口県", {"やまぐち", "けん"}, false));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "さとうしょうじ", "佐藤商事", {"さとう", "しょうじ"}, false));
}

TEST(ZenzAdoptionPolicyTest, GeographicExceptionPreservesUnrelatedGuards) {
  // A different surface or reading must not be exempt by substring.
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "あきたし", "別の市", {"あきたし"}, false));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "あきたけん", "秋田県", {"あきた", "けん"}, false));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "ならけん", "奈良県", {"なら", "けん"}, false));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "さとうしょうじ", "佐藤商事", {"さとう", "しょうじ"}, false));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "あきたし", "秋田市", {"あきたし"}, true));
  EXPECT_TRUE(ShouldProtectSelectedSystemProperNoun(
      "あきたし", "秋田市", {"あきた", "し"}, true));
  EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
      "あきた", "秋田", {"あきた"}, false));
  EXPECT_FALSE(ShouldProtectSelectedSystemProperNoun(
      "", "", {}, false));
}

TEST(ZenzAdoptionPolicyTest, UserDictionaryProtectionIsIndependentOfPlaces) {
  // The geographic soft policy must not weaken a user-preferred exact surface.
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "あきたし";
  input.mozc_value = "秋田市";
  input.zenz_value = "飽きたし";
  input.protected_spans = {
      BuildSpan("あきたし", "秋田市",
                ProtectedConversionSpan::Tier::kUserPreferred, false),
  };
  const auto result = policy.Decide(input);
  EXPECT_NE(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "秋田市");
}

TEST(ZenzAdoptionPolicyTest, ProtectsSelectedSystemNameInLongSentence) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "きのうたかはしさんとあいました";
  input.mozc_value = "昨日髙橋さんとあいました";
  input.zenz_value = "昨日高橋さんと会いました";
  input.protected_spans = {
      BuildSpan("たかはし", "髙橋",
                ProtectedConversionSpan::Tier::kSystemProperNoun, false),
  };
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.value, "昨日髙橋さんとあいました");
}

TEST(ZenzAdoptionPolicyTest, AllowsCorrectionBesideSelectedSystemName) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "きのうたかはしさんとあいました";
  input.mozc_value = "昨日髙橋さんとあいました";
  input.zenz_value = "昨日髙橋さんと会いました";
  input.protected_spans = {
      BuildSpan("たかはし", "髙橋",
                ProtectedConversionSpan::Tier::kSystemProperNoun, false),
  };
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, "昨日髙橋さんと会いました");
}

TEST(ZenzAdoptionPolicyTest, RejectsDuplicateSystemNameInZenzOutput) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "きのうたかはしさんとあいました";
  input.mozc_value = "昨日髙橋さんとあいました";
  input.zenz_value = "昨日髙橋さんと髙橋さんに会いました";
  input.protected_spans = {
      BuildSpan("たかはし", "髙橋",
                ProtectedConversionSpan::Tier::kSystemProperNoun, false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.value, input.mozc_value);
  EXPECT_EQ(result.reason, "protected_system_proper_noun_not_preserved");
}

TEST(ZenzAdoptionPolicyTest, ProtectsCompoundNameWhenNonExceptionEndingExists) {
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"なら", "けん"}));
  EXPECT_TRUE(ShouldProtectSystemProperNounReadings({"さとう", "しょうじ"}));
  EXPECT_FALSE(ShouldProtectSystemProperNounReadings({"さとう", "なら"}));
}

TEST(ZenzAdoptionPolicyTest, RejectsNewPlaceSuffixAfterSelectedName) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "とうきょうにいきます";
  input.mozc_value = "東京に行きます";
  input.zenz_value = "東京都に行きます";
  ProtectedConversionSpan span = BuildSpan(
      "とうきょう", "東京", ProtectedConversionSpan::Tier::kSystemProperNoun,
      false);
  span.source_value_offset = 0;
  input.protected_spans = {span};
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_system_proper_noun_boundary_expanded");
}

TEST(ZenzAdoptionPolicyTest, AllowsParticleChangeAfterSelectedName) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "とうきょうにいきます";
  input.mozc_value = "東京に行きます";
  input.zenz_value = "東京へ行きます";
  ProtectedConversionSpan span = BuildSpan(
      "とうきょう", "東京", ProtectedConversionSpan::Tier::kSystemProperNoun,
      false);
  span.source_value_offset = 0;
  input.protected_spans = {span};
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptAsIs);
  EXPECT_EQ(result.value, input.zenz_value);
}

TEST(ZenzAdoptionPolicyTest, RejectsSystemNameOrderSwap) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "とうきょうときょうとへいく";
  input.mozc_value = "東京と京都へ行く";
  input.zenz_value = "京都と東京へ行く";
  ProtectedConversionSpan tokyo = BuildSpan(
      "とうきょう", "東京", ProtectedConversionSpan::Tier::kSystemProperNoun,
      false);
  tokyo.source_value_offset = 0;
  ProtectedConversionSpan kyoto = BuildSpan(
      "きょうと", "京都", ProtectedConversionSpan::Tier::kSystemProperNoun,
      false);
  kyoto.source_value_offset = std::string("東京と").size();
  input.protected_spans = {tokyo, kyoto};
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_system_proper_noun_order_changed");
}

TEST(ZenzAdoptionPolicyTest, RejectsStaleSourceOffset) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "とうきょうにいく";
  input.mozc_value = "東京に行く";
  input.zenz_value = "東京に行く";
  ProtectedConversionSpan tokyo = BuildSpan(
      "とうきょう", "東京", ProtectedConversionSpan::Tier::kSystemProperNoun,
      false);
  tokyo.source_value_offset = std::string("東京").size();
  input.protected_spans = {tokyo};
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_system_proper_noun_stale_offset");
}

TEST(ZenzAdoptionPolicyTest, SystemNameRequiresUniqueMozcBaseline) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "たかはしさんとたかはしさん";
  input.mozc_value = "髙橋さんと髙橋さん";
  input.zenz_value = "髙橋さんと髙橋さん";
  input.protected_spans = {
      BuildSpan("たかはし", "髙橋",
                ProtectedConversionSpan::Tier::kSystemProperNoun, false),
  };

  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.reason, "protected_system_proper_noun_not_preserved");
}

// v8.4: Local repairs must preserve Zenz's independent correction while
// restoring only the exact selected Mozc name. Never guess ambiguous offsets.
TEST(ZenzAdoptionPolicyTest, RepairsChangedFullNameAndRetainsNeighborCorrection) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "きのうみかみあいとあった";
  input.mozc_value = "昨日見上愛とあった";
  input.zenz_value = "昨日三上愛と会った";
  auto name = BuildSpan("みかみあい", "見上愛",
                        ProtectedConversionSpan::Tier::kSystemProperNoun,
                        false);
  name.source_value_offset = std::string("昨日").size();
  input.protected_spans = {name};
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptWithRepair);
  EXPECT_EQ(result.value, "昨日見上愛と会った");
  EXPECT_EQ(result.reason, "protected_system_proper_noun_repaired");
}

TEST(ZenzAdoptionPolicyTest, RepairsNameAtBeginningAndRetainsSuffixCorrection) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "みかみあいからでた";
  input.mozc_value = "見上愛から出た";
  input.zenz_value = "三上愛から帰った";
  auto name = BuildSpan("みかみあい", "見上愛",
                        ProtectedConversionSpan::Tier::kSystemProperNoun,
                        false);
  name.source_value_offset = 0;
  input.protected_spans = {name};
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kAcceptWithRepair);
  EXPECT_EQ(result.value, "見上愛から帰った");
}

TEST(ZenzAdoptionPolicyTest, RejectsRepairWhenOnlyNameWouldChange) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "みかみあいが";
  input.mozc_value = "見上愛が";
  input.zenz_value = "三上愛が";
  auto name = BuildSpan("みかみあい", "見上愛",
                        ProtectedConversionSpan::Tier::kSystemProperNoun,
                        false);
  name.source_value_offset = 0;
  input.protected_spans = {name};
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
  EXPECT_EQ(result.value, input.mozc_value);
}

TEST(ZenzAdoptionPolicyTest, RefusesReconstructingUnrelatedName) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "きのうみかみあいとあった";
  input.mozc_value = "昨日見上愛とあった";
  input.zenz_value = "昨日松田遥と会った";
  auto name = BuildSpan("みかみあい", "見上愛",
                        ProtectedConversionSpan::Tier::kSystemProperNoun,
                        false);
  name.source_value_offset = std::string("昨日").size();
  input.protected_spans = {name};
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
}

TEST(ZenzAdoptionPolicyTest, RefusesAmbiguousBoundaryAfterNameInsertion) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "みかみあいとあう";
  input.mozc_value = "見上愛と会う";
  input.zenz_value = "三上あいと会う";
  auto name = BuildSpan("みかみあい", "見上愛",
                        ProtectedConversionSpan::Tier::kSystemProperNoun,
                        false);
  name.source_value_offset = 0;
  input.protected_spans = {name};
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
}

TEST(ZenzAdoptionPolicyTest, RefusesUnknownNamePosition) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "きのうみかみあいとあった";
  input.mozc_value = "昨日見上愛とあった";
  input.zenz_value = "昨日三上愛と会った";
  input.protected_spans = {
      BuildSpan("みかみあい", "見上愛",
                ProtectedConversionSpan::Tier::kSystemProperNoun, false)};
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
}

TEST(ZenzAdoptionPolicyTest, RefusesRepairAcrossMultipleSystemNames) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "みかみあいとさとうあいがあった";
  input.mozc_value = "見上愛と佐藤愛があった";
  input.zenz_value = "三上愛と佐藤愛が会った";
  auto first = BuildSpan("みかみあい", "見上愛",
                         ProtectedConversionSpan::Tier::kSystemProperNoun,
                         false);
  first.source_value_offset = 0;
  auto second = BuildSpan("さとうあい", "佐藤愛",
                          ProtectedConversionSpan::Tier::kSystemProperNoun,
                          false);
  second.source_value_offset = std::string("見上愛と").size();
  input.protected_spans = {first, second};
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
}

TEST(ZenzAdoptionPolicyTest, RefusesNewOrganizationSuffixAfterNameRepair) {
  ZenzAdoptionPolicy policy;
  ZenzAdoptionInput input;
  input.key = "とうきょうであった";
  input.mozc_value = "東京であった";
  input.zenz_value = "東都県で会った";
  auto name = BuildSpan("とうきょう", "東京",
                        ProtectedConversionSpan::Tier::kSystemProperNoun,
                        false);
  name.source_value_offset = 0;
  input.protected_spans = {name};
  const ZenzAdoptionResult result = policy.Decide(input);
  EXPECT_EQ(result.action, ZenzAdoptionResult::Action::kReject);
}

}  // namespace
}  // namespace mozc::session

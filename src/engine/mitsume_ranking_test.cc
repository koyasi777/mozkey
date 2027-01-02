// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "engine/mitsume_ranking.h"

#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "converter/attribute.h"
#include "converter/converter_interface.h"
#include "converter/converter_mock.h"
#include "converter/inner_segment.h"
#include "converter/segments.h"
#include "mitsume/evidence.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "testing/gunit.h"

namespace mozc::engine {
namespace {
using converter::Attribute;
using converter::RankingConstraint;

void Fill(Segment& segment, const std::string& key,
          std::initializer_list<std::string> values) {
  segment.set_segment_type(Segment::FREE);
  segment.set_key(key);
  for (const auto& value : values) {
    auto* c = segment.add_candidate();
    c->key = c->content_key = key;
    c->value = c->content_value = value;
    c->cost = static_cast<int>(segment.candidates_size());
  }
}

struct Graph final : ConversionAlternatives {
  explicit Graph(int& calls) : restores(calls) {}
  Segment paths;
  int& restores;
  bool fail = false, unavailable = false, eager = false;
  void Add(std::initializer_list<std::pair<std::string, std::string>> pieces) {
    auto* c = paths.add_candidate();
    converter::InnerSegmentBoundaryBuilder encoding;
    for (const auto& [key, text] : pieces) {
      encoding.Add(key.size(), text.size(), key.size(), text.size());
      c->key += key;
      c->value += text;
    }
    c->inner_segment_boundary = encoding.Build(c->key, c->value);
  }
  void Enumerate(Segment& out) const override { out = paths; }
  bool MayResize(const ConversionRequest&, const Segments&) const override {
    return eager;
  }
  bool Restore(const ConversionRequest&, Segments& out) override {
    ++restores;
    if (fail || out.conversion_segments_size() != 2) return false;
    Fill(*out.mutable_conversion_segment(0), "ここでは", {"ここでは"});
    Fill(*out.mutable_conversion_segment(1), "ねる", {"練る"});
    if (!unavailable)
      Fill(*out.mutable_conversion_segment(1), "ねる", {"寝る"});
    return true;
  }
};

class RankingTest : public ::testing::Test {
 protected:
  int calls = 0;
  std::shared_ptr<MockConverter> owner = std::make_shared<MockConverter>();
  std::unique_ptr<Graph> graph = std::make_unique<Graph>(calls);
  std::unique_ptr<Segments> native = std::make_unique<Segments>();
  Segments current;
  std::string key = "はし";
  ConversionRequest Request() const {
    return ConversionRequestBuilder().SetKey(key).Build();
  }
  Segment& Hashi() {
    auto* s = native->add_segment();
    Fill(*s, "はし", {"橋", "端", "箸"});
    graph->Add({{"はし", "箸"}});
    return *s;
  }
  void Boundary() {
    key = "ここではねる";
    Fill(*native->add_segment(), "ここで", {"ここで"});
    Fill(*native->add_segment(), "はねる", {"跳ねる", "撥ねる"});
    graph->Add({{"ここでは", "ここでは"}, {"ねる", "寝る"}});
    graph->Add({{"ここでは", "ここでは"}, {"ねる", "練る"}});
    graph->Add({{"ここで", "ここで"}, {"はねる", "撥ねる"}});
  }
  std::shared_ptr<MitsumeRanking> Prepare() {
    return MitsumeRanking::Prepare(owner, Request(), current, std::move(native),
                                   std::move(graph));
  }
  bool Select(const std::shared_ptr<MitsumeRanking>& m,
              std::vector<double> points) {
    return m->Finish(*owner, Request(), {key, m->surfaces(), std::move(points)},
                     current);
  }
};

TEST_F(RankingTest, MixedScoresBothSidesAndKeepsRepeatedLiterals) {
  key = "はしGPTあいGPT";
  const auto req = Request().WithShiftAsciiSpans(
      {{2, "GPT", "GPT"}, {7, "GPT", "ＧＰＴ"}});
  Fill(*native->add_segment(), "はし", {"橋", "箸"});
  Fill(*native->add_segment(), "GPT", {"GPT", "ＧＰＴ"});
  Fill(*native->add_segment(), "あい", {"愛", "藍"});
  Fill(*native->add_segment(), "GPT", {"ＧＰＴ", "GPT"});
  for (int i : {1, 3})
    native->mutable_conversion_segment(i)->mutable_candidate(0)->attributes |=
        Attribute::NO_LEARNING;
  graph->Add({{"はし", "箸"}, {"GPT", "GPT"}, {"あい", "藍"}, {"GPT", "ＧＰＴ"}});
  graph->Add({{"はし", "箸"}, {"GPT", "ＧＰＴ"}, {"あい", "愛"}, {"GPT", "GPT"}});
  graph->Add({{"はし", "橋"}, {"GPT", "gpt"}, {"あい", "藍"}, {"GPT", "ＧＰＴ"}});
  graph->Add({{"はしGPT", "橋GPT"}, {"あい", "藍"}, {"GPT", "ＧＰＴ"}});
  auto menu = MitsumeRanking::Prepare(owner, req, current, std::move(native),
                                      std::move(graph));
  ASSERT_TRUE(menu);
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(menu->surfaces(),
            (std::vector<std::string>{"橋GPT愛ＧＰＴ", "箸GPT藍ＧＰＴ"}));
  const mitsume::Evidence scores{key, menu->surfaces(), {0, 1}};
  ASSERT_TRUE(menu->Finish(*owner, req, scores, current));
  ASSERT_EQ(current.conversion_segments_size(), 4);
  EXPECT_EQ(current.conversion_segment(0).candidate(0).value, "箸");
  EXPECT_EQ(current.conversion_segment(1).candidate(0).value, "GPT");
  EXPECT_EQ(current.conversion_segment(2).candidate(0).value, "藍");
  EXPECT_EQ(current.conversion_segment(3).candidate(0).value, "ＧＰＴ");
  for (int i : {1, 3})
    EXPECT_TRUE(current.conversion_segment(i).candidate(0).attributes &
                Attribute::NO_LEARNING);
  EXPECT_FALSE(menu->Finish(*owner, req, scores, current));
}

TEST_F(RankingTest, SameReadingDifferentShiftWidthRejectsLateScores) {
  key = "はしAI";
  Fill(*native->add_segment(), "はし", {"橋", "箸"});
  Fill(*native->add_segment(), "AI", {"AI"});
  graph->Add({{"はし", "箸"}, {"AI", "AI"}});
  const auto req = Request().WithShiftAsciiSpans({{2, "AI", "AI"}});
  auto menu = MitsumeRanking::Prepare(owner, req, current, std::move(native),
                                      std::move(graph));
  ASSERT_TRUE(menu);
  const auto stale = Request().WithShiftAsciiSpans({{2, "AI", "ＡＩ"}});
  EXPECT_FALSE(menu->Finish(*owner, stale, {key, menu->surfaces(), {0, 1}},
                            current));
  EXPECT_EQ(current.conversion_segments_size(), 0);
}

TEST_F(RankingTest, MixedRejectsMovedSplitAndReservedCandidates) {
  key = "はしGPT";
  Fill(*native->add_segment(), "はし", {"橋", "箸", "端"});
  auto* jp = native->mutable_conversion_segment(0);
  jp->mutable_candidate(1)->attributes |= Attribute::USER_DICTIONARY;
  jp->mutable_candidate(2)->ranking_constraints = RankingConstraint::NO_TOP;
  Fill(*native->add_segment(), "GPT", {"GPT", "ＧＰＴ"});
  graph->Add({{"はし", "箸"}, {"GPT", "GPT"}});
  graph->Add({{"はし", "端"}, {"GPT", "GPT"}});
  graph->Add({{"はし", "箸"}, {"G", "G"}, {"PT", "PT"}});
  graph->Add({{"はし", "GPT箸"}, {"GPT", "GPT"}});
  graph->Add({{"はし", "橋"}, {"GPT", "ＧＰＴ"}});
  auto req = Request().WithShiftAsciiSpans({{2, "GPT", "GPT"}});
  EXPECT_FALSE(MitsumeRanking::Prepare(owner, req, current, std::move(native),
                                       std::move(graph)));
  EXPECT_EQ(calls, 0);
}

// The alternate graph uses grammatical boundaries, while the displayed
// conversion always has a separate segment for the literal.
class MixedMenuTest : public RankingTest {
 protected:
  void Article() {
    key = "きじをGPTでかく";
    Fill(*native->add_segment(), "きじを", {"記事を", "生地を", "雉を"});
    Fill(*native->add_segment(), "GPT", {"GPT", "ＧＰＴ"});
    Fill(*native->add_segment(), "で", {"で"});
    Fill(*native->add_segment(), "かく", {"書く", "描く"});
    native->mutable_conversion_segment(1)->mutable_candidate(0)->attributes |=
        Attribute::NO_LEARNING;
  }

  ConversionRequest MixedRequest() const {
    return Request().WithShiftAsciiSpans({{3, "GPT", "GPT"}});
  }

  std::shared_ptr<MitsumeRanking> Menu() {
    return MitsumeRanking::Prepare(owner, MixedRequest(), current,
                                   std::move(native), std::move(graph));
  }

  void Joined(const std::string& first, const std::string& last) {
    graph->Add({{"きじを", first}, {"GPTで", "GPTで"}, {"かく", last}});
  }
};

TEST_F(MixedMenuTest, ParticleCanShareRawPieceButNotDisplayedSegment) {
  Article();
  Joined("生地を", "書く");
  Joined("記事を", "描く");
  Joined("生地を", "書く");
  auto menu = Menu();
  ASSERT_TRUE(menu);
  EXPECT_EQ(menu->surfaces(), (std::vector<std::string>{
      "記事をGPTで書く", "生地をGPTで書く", "記事をGPTで描く"}));
  ASSERT_TRUE(menu->Finish(*owner, MixedRequest(),
                           {key, menu->surfaces(), {0, 2, 1}}, current));
  ASSERT_EQ(current.conversion_segments_size(), 4);
  EXPECT_EQ(current.conversion_segment(0).candidate(0).value, "生地を");
  const auto& literal = current.conversion_segment(1);
  EXPECT_EQ(literal.key(), "GPT");
  EXPECT_EQ(literal.candidate(0).value, "GPT");
  EXPECT_EQ(literal.candidate(1).value, "ＧＰＴ");
  EXPECT_TRUE(literal.candidate(0).attributes & Attribute::NO_LEARNING);
  EXPECT_EQ(current.conversion_segment(2).candidate(0).value, "で");
  EXPECT_EQ(current.conversion_segment(3).candidate(0).value, "書く");
  EXPECT_EQ(calls, 0);
}

TEST_F(MixedMenuTest, DoesNotSupplementAnExistingStrictMenu) {
  Article();
  Joined("生地を", "書く");
  graph->Add({{"きじを", "記事を"}, {"GPT", "GPT"}, {"で", "で"},
              {"かく", "描く"}});
  auto menu = Menu();
  ASSERT_TRUE(menu);
  EXPECT_EQ(menu->surfaces(), (std::vector<std::string>{
      "記事をGPTで書く", "記事をGPTで描く"}));
  EXPECT_EQ(calls, 0);
}

TEST_F(MixedMenuTest, DoesNotInventUnlistedSurfacesOrRestoreBoundaries) {
  Article();
  Joined("生地を", "欠く");
  Joined("未知を", "描く");
  EXPECT_FALSE(Menu());
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(current.conversion_segments_size(), 0);
}

TEST_F(MixedMenuTest, RejectsMovedSplitRewrittenAndDuplicatedLiteral) {
  Article();
  // Same full text as a legal path, but the wrong reading owns the G.
  graph->Add({{"きじを", "生地をG"}, {"GPTで", "PTで"}, {"かく", "書く"}});
  graph->Add({{"きじを", "生地を"}, {"G", "G"}, {"PTで", "PTで"},
              {"かく", "書く"}});
  graph->Add({{"きじを", "生地を"}, {"GPT", "GPTで"}, {"でかく", "書く"}});
  for (const auto* bad : {"ＧＰＴで", "Gptで", "GPT4で", "GPTGPTで"})
    graph->Add({{"きじを", "生地を"}, {"GPTで", bad}, {"かく", "書く"}});
  EXPECT_FALSE(Menu());
  EXPECT_EQ(calls, 0);
}

TEST_F(MixedMenuTest, RespectsBothGraphAndNativeRestrictions) {
  Article();
  auto* first = native->mutable_conversion_segment(0);
  first->mutable_candidate(1)->ranking_constraints = RankingConstraint::NO_TOP;
  Fill(*first, "きじを", {"雉を"});
  first->mutable_candidate(3)->attributes |= Attribute::USER_DICTIONARY;
  Joined("生地を", "書く");
  Joined("雉を", "書く");
  Joined("記事を", "描く");
  graph->paths.mutable_candidate(2)->attributes |= Attribute::USER_DICTIONARY;
  Joined("記事を", "描く");
  graph->paths.mutable_candidate(3)->attributes |= Attribute::PARTIALLY_KEY_CONSUMED;
  Joined("記事を", "描く");
  graph->paths.mutable_candidate(4)->ranking_constraints = RankingConstraint::NO_TOP;
  EXPECT_FALSE(Menu());
  EXPECT_EQ(calls, 0);
}

TEST_F(MixedMenuTest, MultipleAnchorsKeepWidthAndRejectStaleScores) {
  key = "はしAIとAIで";
  auto req = Request().WithShiftAsciiSpans({{2, "AI", "ＡＩ"}, {5, "AI", "AI"}});
  Fill(*native->add_segment(), "はし", {"橋", "箸"});
  Fill(*native->add_segment(), "AI", {"ＡＩ"});
  Fill(*native->add_segment(), "と", {"と"});
  Fill(*native->add_segment(), "AI", {"AI"});
  Fill(*native->add_segment(), "で", {"で"});
  graph->Add({{"はし", "箸"}, {"AIと", "ＡＩと"}, {"AIで", "AIで"}});
  auto menu = MitsumeRanking::Prepare(owner, req, current, std::move(native),
                                      std::move(graph));
  ASSERT_TRUE(menu);
  EXPECT_EQ(menu->surfaces(),
            (std::vector<std::string>{"橋ＡＩとAIで", "箸ＡＩとAIで"}));
  auto changed = Request().WithShiftAsciiSpans(
      {{2, "AI", "AI"}, {5, "AI", "ＡＩ"}});
  EXPECT_FALSE(menu->Finish(*owner, changed, {key, menu->surfaces(), {0, 1}},
                            current));
  EXPECT_EQ(current.conversion_segments_size(), 0);
  EXPECT_EQ(calls, 0);
}

TEST_F(MixedMenuTest, ExactFullPathCanUseExistingJapaneseBreaks) {
  Article();
  graph->Add({{"きじ", "生地"}, {"を", "を"}, {"GPT", "GPT"},
              {"でかく", "で書く"}});
  auto menu = Menu();
  ASSERT_TRUE(menu);
  EXPECT_EQ(menu->surfaces(),
            (std::vector<std::string>{"記事をGPTで書く", "生地をGPTで書く"}));
  ASSERT_TRUE(menu->Finish(*owner, MixedRequest(),
                           {key, menu->surfaces(), {1, 1}}, current));
  ASSERT_EQ(current.conversion_segments_size(), 4);
  EXPECT_EQ(current.conversion_segment(0).candidate(0).value, "記事を");
  EXPECT_EQ(current.conversion_segment(1).key(), "GPT");
  EXPECT_EQ(calls, 0);
}

TEST_F(MixedMenuTest, RecoveredOffersRespectTheSixteenSurfaceCap) {
  Article();
  auto* first = native->mutable_conversion_segment(0);
  for (const auto* value : {"木地を", "機事を", "木次を", "奇事を", "記事を",
                            "生地を", "雉を", "キジを", "きじを", "紀事を"}) {
    Fill(*first, "きじを", {value});
    Joined(value, "書く");
    Joined(value, "描く");
  }
  auto menu = Menu();
  ASSERT_TRUE(menu);
  EXPECT_EQ(menu->surfaces().size(), mitsume::kMaxPaths);
  EXPECT_EQ(menu->surfaces().front(), "記事をGPTで書く");
  EXPECT_EQ(calls, 0);
}

TEST_F(RankingTest, KeepsReservedSlotsAndDoesNotLearnAnAutomaticPromotion) {
  auto& s = Hashi();
  s.mutable_candidate(1)->attributes |= Attribute::USER_DICTIONARY;
  auto* head = s.mutable_candidate(0);
  head->ranking_constraints = RankingConstraint::GENERAL_HISTORY;
  head->attributes |= Attribute::USER_SEGMENT_HISTORY_REWRITER;
  auto menu = Prepare();
  ASSERT_TRUE(menu);
  EXPECT_EQ(menu->surfaces(), (std::vector<std::string>{"橋", "箸"}));
  ASSERT_TRUE(Select(menu, {0, 1}));
  auto& segment = current.conversion_segment(0);
  EXPECT_EQ(segment.candidate(0).value, "箸");
  EXPECT_EQ(segment.candidate(0).cost, 3);
  EXPECT_EQ(segment.candidate(1).value, "端");
  EXPECT_EQ(segment.candidate(2).value, "橋");
  EXPECT_FALSE(segment.candidate(0).attributes & Attribute::RERANKED);
  EXPECT_FALSE(Select(menu, {2, 1}));
}
TEST_F(RankingTest, PreservesSpecificHistory) {
  Hashi().mutable_candidate(0)->ranking_constraints =
      RankingConstraint::HISTORY_PLACEMENT;
  EXPECT_FALSE(Prepare());
}
TEST_F(RankingTest, CannotBypassProtectedAlias) {
  auto& s = Hashi();
  Fill(s, "はし", {"箸"});
  s.mutable_candidate(3)->attributes |= Attribute::USER_DICTIONARY;
  EXPECT_FALSE(Prepare());
}
TEST_F(RankingTest, DoesNotDisclosePrivateHead) {
  Hashi().mutable_candidate(0)->attributes |= Attribute::USER_DICTIONARY;
  EXPECT_FALSE(Prepare());
}
TEST_F(RankingTest, RejectsResizedInput) {
  Hashi();
  native->set_resized(true);
  EXPECT_FALSE(Prepare());
}
TEST_F(RankingTest, TiesPreserveNativeAndSkipRestores) {
  Boundary();
  auto m = Prepare();
  ASSERT_TRUE(m);
  ASSERT_TRUE(Select(m, {0, 3, 3, 1}));
  EXPECT_EQ(current.conversion_segment(1).candidate(0).value, "跳ねる");
  EXPECT_EQ(calls, 0);
}
TEST_F(RankingTest, SameSegmentationNeedsNoRestore) {
  Boundary();
  auto m = Prepare();
  ASSERT_TRUE(m);
  ASSERT_TRUE(Select(m, {0, 1, 2, 3}));
  EXPECT_EQ(current.conversion_segment(1).candidate(0).value, "撥ねる");
  EXPECT_EQ(calls, 0);
}
TEST_F(RankingTest, RestoresWinningShapeOnce) {
  Boundary();
  auto m = Prepare();
  ASSERT_TRUE(m);
  EXPECT_EQ(calls, 0);
  ASSERT_TRUE(Select(m, {0, 3, 2, 1}));
  EXPECT_EQ(current.conversion_segment(1).candidate(0).value, "寝る");
  EXPECT_EQ(calls, 1);
}
TEST_F(RankingTest, MissingCandidateTriesNextOnSameLayout) {
  Boundary();
  graph->unavailable = true;
  auto m = Prepare();
  ASSERT_TRUE(m);
  EXPECT_EQ(calls, 0);
  ASSERT_TRUE(Select(m, {0, 3, 2, 1}));
  EXPECT_EQ(current.conversion_segment(1).candidate(0).value, "練る");
  EXPECT_EQ(calls, 1);
}
TEST_F(RankingTest, PossibleResizeRestoresBeforeScoring) {
  Boundary();
  graph->eager = true;
  auto m = Prepare();
  ASSERT_TRUE(m);
  EXPECT_EQ(calls, 1);
  ASSERT_TRUE(Select(m, {0, 3, 2, 1}));
  EXPECT_EQ(calls, 1);
}
TEST_F(RankingTest, FailedEagerRestoreKeepsOtherLayouts) {
  Boundary();
  graph->eager = true;
  graph->fail = true;
  auto menu = Prepare();
  ASSERT_TRUE(menu);
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(menu->surfaces(),
            (std::vector<std::string>{"ここで跳ねる", "ここで撥ねる"}));
  ASSERT_TRUE(Select(menu, {0, 1}));
  EXPECT_EQ(current.conversion_segment(1).candidate(0).value, "撥ねる");
  EXPECT_EQ(calls, 1);
}

TEST_F(RankingTest, FailedRestoreNeverCommits) {
  Boundary();
  graph->fail = true;
  auto m = Prepare();
  ASSERT_TRUE(m);
  Fill(*current.add_segment(), "まえ", {"前"});
  EXPECT_FALSE(Select(m, {0, 3, 2, 1}));
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(current.conversion_segment(0).candidate(0).value, "前");
}
TEST_F(RankingTest, ComparesInputHistoryBeforeConversionRewritesIt) {
  Fill(*current.add_segment(), "よるは", {"夜は"});
  current.mutable_segment(0)->set_segment_type(Segment::HISTORY);
  *native->add_segment() = current.history_segment(0);
  native->mutable_segment(0)->mutable_candidate(0)->cost += 1;
  Hashi();
  auto m = Prepare();
  ASSERT_TRUE(m);
  ASSERT_TRUE(Select(m, {0, 1}));
  EXPECT_EQ(current.conversion_segment(0).candidate(0).value, "箸");
}
TEST_F(RankingTest, ChangedInputHistoryStillInvalidatesPreparedResult) {
  Fill(*current.add_segment(), "よるは", {"夜は"});
  current.mutable_segment(0)->set_segment_type(Segment::HISTORY);
  *native->add_segment() = current.history_segment(0);
  Hashi();
  auto m = Prepare();
  ASSERT_TRUE(m);
  ++current.mutable_segment(0)->mutable_candidate(0)->cost;
  EXPECT_FALSE(Select(m, {0, 1}));
  EXPECT_EQ(current.conversion_segments_size(), 0);
}
TEST_F(RankingTest, RejectsStaleHistoryBeforeRestore) {
  Boundary();
  auto m = Prepare();
  ASSERT_TRUE(m);
  Fill(*current.add_segment(), "まえ", {"前"});
  current.mutable_segment(0)->set_segment_type(Segment::HISTORY);
  EXPECT_FALSE(Select(m, {0, 3, 2, 1}));
  EXPECT_EQ(calls, 0);
}
TEST_F(RankingTest, RejectsNonfiniteScore) {
  Hashi();
  auto m = Prepare();
  ASSERT_TRUE(m);
  EXPECT_FALSE(Select(m, {0, std::numeric_limits<double>::infinity()}));
  EXPECT_EQ(current.conversion_segments_size(), 0);
}
TEST_F(RankingTest, LexiconDeferredWinnerConsumesGraphOnlyOnce) {
  Boundary();
  graph->unavailable = true;
  auto menu = Prepare();
  ASSERT_TRUE(menu);
  EXPECT_EQ(calls, 0);
  ASSERT_TRUE(Select(menu, {0, 3, 2, 1}));
  ASSERT_EQ(current.conversion_segments_size(), 2);
  EXPECT_EQ(current.conversion_segment(1).candidate(0).value, "練る");
  EXPECT_FALSE(Select(menu, {0, 1, 2, 3}));
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(current.conversion_segment(1).candidate(0).value, "練る");
}

TEST_F(RankingTest, LexiconCannotSubstituteNewScopeAtFinish) {
  Hashi();
  const auto m = Prepare();
  ASSERT_TRUE(m);
  config::Config config;
  config.set_use_mitsume_unified_ranking(true);
  auto scope = std::make_shared<LocalLexiconScope>();
  scope->type = RequestType::CONVERSION;
  const auto request = ConversionRequestBuilder()
                           .SetConfig(config)
                           .SetKey(key)
                           .Build().WithLocalScope(scope);
  EXPECT_FALSE(m->Finish(*owner, request, {key, m->surfaces(), {0, 1}}, current));
  EXPECT_EQ(current.conversion_segments_size(), 0);
  EXPECT_FALSE(Select(m, {0, 1}));
}

TEST_F(RankingTest, LexiconScopeDoesNotKeepUserIndexAlive) {
  auto source = std::make_shared<int>(4);
  auto one = std::make_shared<LocalLexiconScope>();
  one->user_index = source;
  auto second = std::make_shared<LocalLexiconScope>();
  second->user_index = source;
  EXPECT_TRUE(LocalLexiconScope::Same(one, second));
  source.reset();
  EXPECT_TRUE(one->user_index.expired());
  second->user_index.reset();
  EXPECT_FALSE(LocalLexiconScope::Same(one, second));
  second->user_index = one->user_index;
  ++second->generation;
  EXPECT_FALSE(LocalLexiconScope::Same(one, second));
}

TEST_F(RankingTest, RejectsReorderedReply) {
  Hashi();
  auto m = Prepare();
  ASSERT_TRUE(m);
  EXPECT_FALSE(
      m->Finish(*owner, Request(), {"はし", {"箸", "橋"}, {1, 0}}, current));
  EXPECT_EQ(current.conversion_segments_size(), 0);
}
// The cap includes the native surface and is applied before projection.
// A protected alternative consumes a proposal slot but cannot reach scoring.
class LexiconMenuTest : public RankingTest {
 protected:
  void MakeMenu(int blocked) {
    key = "こう";
    auto& segment = *native->add_segment();
    Fill(segment, key, {"候"});
    const char* alternatives[] = {"工", "口", "公", "港", "項", "高", "甲", "幸",
                                  "後", "交", "行", "更", "光", "講", "航"};
    for (int i = 0; i < blocked; ++i) {
      Fill(segment, key, {alternatives[i]});
      segment.mutable_candidate(i + 1)->ranking_constraints =
          RankingConstraint::NO_TOP;
      graph->Add({{key, alternatives[i]}});
    }
    Fill(segment, key, {"校"});
    graph->Add({{key, "校"}});
  }
};

TEST_F(LexiconMenuTest, LexiconEligibleSixteenthSurfaceReachesScoring) {
  MakeMenu(14);
  auto menu = Prepare();
  ASSERT_TRUE(menu);
  EXPECT_EQ(menu->surfaces(), (std::vector<std::string>{"候", "校"}));
}

TEST_F(LexiconMenuTest, LexiconSeventeenthSurfaceDoesNotBackfill) {
  MakeMenu(15);
  EXPECT_FALSE(Prepare());
  EXPECT_EQ(calls, 0);
}

TEST_F(RankingTest, CoalescesEquivalentSurfacesAndCapsAtSixteen) {
  auto& s = Hashi();
  for (const auto* text :
       {"箸", "端", "端", "波止", "羽子", "波子", "土師", "梯", "嘴", "階",
        "把持", "土師氏", "覇氏", "刃詞", "歯科", "はし", "ハシ"}) {
    Fill(s, "はし", {text});
    graph->Add({{"はし", text}});
  }
  auto m = Prepare();
  ASSERT_TRUE(m);
  EXPECT_EQ(m->surfaces().size(), 16);
  EXPECT_EQ(m->surfaces()[0], "橋");
  EXPECT_EQ(m->surfaces()[2], "端");
}
}  // namespace
}  // namespace mozc::engine

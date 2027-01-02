// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <utility>

#include "composer/composer.h"
#include "composer/table.h"
#include "converter/attribute.h"
#include "converter/converter_interface.h"
#include "converter/segments.h"
#include "data_manager/data_manager.h"
#include "engine/engine.h"
#include "engine/engine_converter_interface.h"
#include "engine/mitsume_ranking.h"
#include "mitsume/evidence.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc::engine {
namespace {

class MitsumeConversionTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    auto data = DataManager::CreateFromFile(
        testing::GetSourcePath({"data_manager", "oss", "mozc.data"}),
        "\xEFMOZC\x0D\x0A");
    ASSERT_TRUE(data.ok()) << data.status();
    auto engine = Engine::CreateEngine(std::move(*data));
    ASSERT_TRUE(engine.ok()) << engine.status();
    engine_ = std::move(*engine);
    converter_ = engine_->GetConverter();
    ASSERT_TRUE(converter_);
  }

  std::unique_ptr<Engine> engine_;
  std::shared_ptr<const ConverterInterface> converter_;

  // Exercise the real conversion entry point and the owned graph. Only the
  // model response is synthetic. A missing alternative cannot be injected.
  void Prefer(const ConversionRequest& request, const std::string& text,
              Segments& result, bool required = true) {
    auto native = std::make_unique<Segments>();
    auto graph =
        converter_->StartConversionWithAlternatives(request, native.get());
    ASSERT_TRUE(graph);
    auto menu = MitsumeRanking::Prepare(converter_, request, result,
                                        std::move(native), std::move(graph));
    if (!menu) {
      ASSERT_FALSE(required) << text;
      return;
    }
    auto scores =
        mitsume::Evidence{std::string(request.key()), menu->surfaces(), {}};
    bool found = false;
    for (const auto& surface : scores.surfaces) {
      found |= surface == text;
      scores.scores.push_back(surface == text ? 1 : 0);
    }
    if (required) {
      ASSERT_TRUE(found) << text << " "
                         << ::testing::PrintToString(scores.surfaces);
    }
    ASSERT_TRUE(menu->Finish(*converter_, request, scores, result));
  }
};

// Diagnostics for synthetic test input only. Enumerate a second, independent
// graph outside the measured call. Do not log actual input or candidate text.
int ArticleForm(const std::string& s) {
  if (s == "記事をGPTで書く") return 1;
  if (s == "生地をGPTで書く") return 2;
  return 0;
}

void InspectMixedPaths(const ConverterInterface& converter,
                       const composer::Composer& input,
                       const commands::Request& request,
                       const commands::Context& context,
                       const config::Config& config, int id) {
  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;
  auto base = ConversionRequestBuilder()
                  .SetComposer(input)
                  .SetRequestView(request)
                  .SetContextView(context)
                  .SetConfigView(config)
                  .SetOptions(options)
                  .Build();
  auto scope = converter.CaptureLocalScope(base);
  auto req = std::move(base).WithShiftAsciiSpans(input.GetShiftAsciiSpans())
                             .WithLocalScope(scope);
  Segments native;
  auto graph = converter.StartConversionWithAlternatives(req, &native);
  Segment paths;
  if (graph) graph->Enumerate(paths);
  int aligned = 0, joined = 0, forms = 0;
  const auto& literal = req.shift_ascii_spans().front();
  for (const auto* c : paths.candidates()) {
    size_t i = 0;
    bool same = true, grouped = false;
    for (const auto& p : c->inner_segments()) {
      if (i >= native.conversion_segments_size() ||
          p.GetKey() != native.conversion_segment(i).key())
        same = false;
      if (p.GetKey().starts_with(literal.key) &&
          p.GetKey().size() > literal.key.size() &&
          p.GetValue().starts_with(literal.value))
        grouped = true;
      ++i;
    }
    if (same && i == native.conversion_segments_size()) ++aligned;
    if (grouped) ++joined;
    forms |= ArticleForm(c->value);
  }
  std::cout << "SHIFT_RAW id=" << id << " graph=" << (graph ? 1 : 0)
            << " segments=" << native.conversion_segments_size()
            << " raw=" << paths.candidates_size() << " aligned=" << aligned
            << " joined=" << joined << " forms=" << forms << std::endl;
}

TEST_F(MitsumeConversionTest, RealMixedMenuChangesVisibleAndCommittedJapanese) {
  auto cfg = std::make_shared<config::Config>();
  cfg->set_preedit_method(config::Config::ROMAN);
  cfg->set_shift_key_mode_switch(config::Config::ASCII_INPUT_MODE);
  cfg->set_commit_live_conversion_on_shift_ascii_input(false);
  cfg->set_use_live_conversion(true);
  cfg->set_use_auto_conversion(false);
  cfg->set_use_mitsume_unified_ranking(true);
  const commands::Request request;
  const commands::Context context;
  auto table = std::make_shared<composer::Table>();
  table->InitializeWithRequestAndConfig(request, *cfg);
  // Use actual N-best paths. Do not count a protected fallback as success.
  int eligible = 0;
  int id = 0;
  for (const std::string keys :
       {"hashiGPT", "aiGPT", "kyouGPT", "kikanGPT", "kikaiGPT",
        "shashinwotoruGPT", "kamiGPT", "kyouGPThana", "hashiGPTai",
        "kikaiwoPCdeseigyosuru", "genkounoAI", "kijiwoGPTdekaku"}) {
    auto active = engine_->CreateEngineConverter();
    active->SetConfig(cfg);
    composer::Composer input(table, request, *cfg);
    for (char ch : keys) {
      commands::KeyEvent event;
      event.set_key_code(ch);
      ASSERT_TRUE(input.InsertCharacterKeyEvent(event));
    }
    ASSERT_TRUE(input.HasShiftAscii());
    const auto start = std::chrono::steady_clock::now();
    auto menu = active->PrepareMitsume(input, context);
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start);
    ++id;
    const auto literals = input.GetShiftAsciiSpans();
    ASSERT_EQ(literals.size(), 1);
    const auto& literal = literals.front();
    if (id == 12) EXPECT_EQ(input.GetQueryForConversion(), "きじをGPTでかく");
    auto live = active->conversion_preferences();
    live.protect_shift_ascii = true;
    int left = 0, right = 0, forms = 0;
    if (menu) {
      ++eligible;
      auto scores = std::make_shared<mitsume::Evidence>();
      scores->reading = input.GetQueryForConversion();
      scores->surfaces = menu->surfaces();
      ASSERT_GE(scores->surfaces.size(), 2);
      ASSERT_LE(scores->surfaces.size(), mitsume::kMaxPaths);
      const auto& head = scores->surfaces.front();
      const auto pos = head.find(literal.value);
      ASSERT_NE(pos, std::string::npos);
      for (const auto& s : scores->surfaces) {
        const auto at = s.find(literal.value);
        ASSERT_NE(at, std::string::npos);
        EXPECT_EQ(s.find(literal.value, at + literal.value.size()),
                  std::string::npos);
        if (s.substr(0, at) != head.substr(0, pos)) ++left;
        if (s.substr(at + literal.value.size()) !=
            head.substr(pos + literal.value.size()))
          ++right;
        forms |= ArticleForm(s);
      }
      EXPECT_GT(left + right, 0);
      scores->scores.resize(scores->surfaces.size());
      scores->scores[1] = 1;
      live.mitsume_ranking = menu;
      live.mitsume_evidence = scores;
    }
    std::cout << "SHIFT_MENU id=" << id
              << " paths=" << (menu ? menu->surfaces().size() : 0)
              << " prepare_us=" << us.count()
              << " left=" << left << " right=" << right
              << " forms=" << forms << std::endl;
    if (id == 10 || id == 12 || !menu)
      InspectMixedPaths(*converter_, input, request, context, *cfg, id);
    // Even when no comparison is possible, the normal live conversion
    // must preserve the literal as a separate segment.
    ASSERT_TRUE(active->Convert(input, context, live));
    commands::Output out;
    active->PopOutput(input, &out);
    EXPECT_FALSE(out.has_result());
    std::string shown, reading;
    int found = 0;
    for (const auto& part : out.preedit().segment()) {
      if (part.key() == literal.key) {
        ++found;
        EXPECT_EQ(part.value(), literal.value);
      }
      shown += part.value();
      reading += part.key();
    }
    EXPECT_EQ(found, 1);
    EXPECT_EQ(reading, input.GetQueryForConversion());
    if (menu) {
      ASSERT_EQ(shown, menu->surfaces()[1]);
    }
    active->Commit(input, context);
    out.Clear();
    active->PopOutput(input, &out);
    ASSERT_TRUE(out.has_result());
    EXPECT_EQ(out.result().value(), shown);
    EXPECT_EQ(out.result().key(), reading);
  }
  EXPECT_GT(eligible, 0) << "No eligible mixed menu from the OSS dictionary";
}

TEST_F(MitsumeConversionTest, ReusesNativeLatticeToChangeBoundaries) {
  const auto request = ConversionRequestBuilder()
                           .SetRequestType(ConversionRequest::CONVERSION)
                           .SetKey("ここではねる")
                           .Build();
  for (bool sleep : {true, false}) {
    Segments s;
    ASSERT_NO_FATAL_FAILURE(
        Prefer(request, sleep ? "ここでは寝る" : "ここで跳ねる", s));
    ASSERT_EQ(s.conversion_segments_size(), 2);
    EXPECT_EQ(s.conversion_segment(0).key(), sleep ? "ここでは" : "ここで");
    EXPECT_EQ(s.conversion_segment(1).key(), sleep ? "ねる" : "はねる");
    EXPECT_EQ(s.conversion_segment(1).candidate(0).value,
              sleep ? "寝る" : "跳ねる");
    EXPECT_FALSE(s.resized());
    EXPECT_EQ(s.conversion_segment(0).segment_type(), Segment::FREE);
  }
}

TEST_F(MitsumeConversionTest, CounterKeepsNativeNumberAndCandidateIdentity) {
  for (const std::string noun : {"くるま", "すまーとふぉん"}) {
    for (const std::string quantity : {"いち", "1"}) {
      const std::string reading = noun + quantity + "だい";
      SCOPED_TRACE(reading);
      Segments segments;
      const auto request = ConversionRequestBuilder()
                               .SetRequestType(ConversionRequest::CONVERSION)
                               .SetKey(reading)
                               .Build();
      ASSERT_TRUE(converter_->StartConversion(request, &segments));
      ASSERT_EQ(segments.conversion_segments_size(), 3);
      const auto& head = segments.conversion_segment(0);
      const auto& number = segments.conversion_segment(1);
      const auto& tail = segments.conversion_segment(2);
      ASSERT_EQ(head.key(), noun);
      ASSERT_EQ(number.key(), quantity);
      ASSERT_EQ(tail.key(), "だい");
      const Segment before_head(head), before_number(number), before_tail(tail);
      ASSERT_GE(before_tail.candidates_size(), 2);
      ASSERT_EQ(before_tail.candidate(0).value, "代");
      ASSERT_EQ(before_tail.candidate(1).value, "台");
      const std::string target =
          head.candidate(0).value + number.candidate(0).value + "台";
      ASSERT_NO_FATAL_FAILURE(Prefer(request, target, segments));
      ASSERT_EQ(segments.conversion_segments_size(), 3);
      for (size_t i = 0; i < 2; ++i) {
        const auto& before = i ? before_number : before_head;
        const auto& after = segments.conversion_segment(i);
        ASSERT_EQ(before.candidates_size(), after.candidates_size());
        for (size_t j = 0; j < before.candidates_size(); ++j)
          EXPECT_TRUE(before.candidate(j) == after.candidate(j));
      }
      const auto& after = segments.conversion_segment(2);
      EXPECT_TRUE(after.candidate(0) == before_tail.candidate(1));
      EXPECT_TRUE(after.candidate(1) == before_tail.candidate(0));
    }
  }
}

TEST_F(MitsumeConversionTest, CounterCorrectionIsLocalToTheCountedNoun) {
  for (const std::string number : {"いち", "1"}) {
    SCOPED_TRACE(number);
    const auto convert = [&](const std::string& noun, bool select,
                             const std::string& expected) {
      SCOPED_TRACE(noun);
      const std::string reading = noun + number + "だい";
      const auto request = ConversionRequestBuilder()
                               .SetRequestType(ConversionRequest::CONVERSION)
                               .SetKey(reading)
                               .Build();
      Segments segments;
      ASSERT_TRUE(converter_->StartConversion(request, &segments));
      ASSERT_EQ(segments.conversion_segments_size(), 3);
      const auto& head = segments.conversion_segment(0);
      const auto& quantity = segments.conversion_segment(1);
      const auto& counter = segments.conversion_segment(2);
      ASSERT_EQ(head.key(), noun);
      ASSERT_EQ(quantity.key(), number);
      ASSERT_EQ(counter.key(), "だい");
      const std::string target =
          head.candidate(0).value + quantity.candidate(0).value + "台";
      ASSERT_NO_FATAL_FAILURE(
          Prefer(request, target, segments, expected == "台"));
      const auto& after = segments.conversion_segment(2);
      EXPECT_EQ(after.candidate(0).value, expected);
      if (!select) return;
      ASSERT_GE(after.candidates_size(), 2);
      ASSERT_EQ(after.candidate(1).value, "代");
      ASSERT_TRUE(converter_->CommitSegmentValue(&segments, 0, 0));
      ASSERT_TRUE(converter_->CommitSegmentValue(&segments, 1, 0));
      ASSERT_TRUE(converter_->CommitSegmentValue(&segments, 2, 1));
      converter_->FinishConversion(request, &segments);
    };
    ASSERT_NO_FATAL_FAILURE(convert("くるま", true, "台"));
    ASSERT_NO_FATAL_FAILURE(convert("くるま", false, "代"));
    ASSERT_NO_FATAL_FAILURE(convert("すまーとふぉん", false, "台"));
  }
}

TEST_F(MitsumeConversionTest, PhotoRespectsLocalCorrectionButNotUnrelatedWord) {
  const auto request = ConversionRequestBuilder()
                           .SetRequestType(ConversionRequest::CONVERSION)
                           .SetKey("しゃしんをとる")
                           .Build();
  // Choose a non-default candidate for the isolated reading. The same
  // preference should affect the native order in a different phrase.
  const auto word = ConversionRequestBuilder()
                        .SetRequestType(ConversionRequest::CONVERSION)
                        .SetKey("とる")
                        .Build();
  Segments single;
  ASSERT_TRUE(converter_->StartConversion(word, &single));
  ASSERT_EQ(single.conversion_segments_size(), 1);
  auto* verb = single.mutable_conversion_segment(0);
  size_t take = 0;
  while (take < verb->candidates_size() &&
         verb->candidate(take).value != "取る")
    ++take;
  ASSERT_LT(take, verb->candidates_size());
  if (take == 0) {
    // Model a displayed list with a different first candidate.
    ASSERT_GT(verb->candidates_size(), 1);
    verb->move_candidate(0, 1);
    take = 1;
  }
  ASSERT_TRUE(converter_->CommitSegmentValue(&single, 0, take));
  converter_->FinishConversion(word, &single);

  Segments photo;
  ASSERT_TRUE(converter_->StartConversion(request, &photo));
  ASSERT_EQ(photo.conversion_segments_size(), 2);
  const auto& tail = photo.conversion_segment(1);
  ASSERT_EQ(tail.candidate(0).value, "取る");
  EXPECT_EQ(tail.candidate(0).ranking_constraints,
            converter::RankingConstraint::GENERAL_HISTORY);
  ASSERT_NO_FATAL_FAILURE(Prefer(request, "写真を撮る", photo));
  const auto& ranked = photo.conversion_segment(1);
  ASSERT_EQ(ranked.candidate(0).value, "撮る");
  EXPECT_FALSE(ranked.candidate(0).attributes & converter::Attribute::RERANKED);

  // A deliberate correction of the whole phrase must win next time.
  take = 0;
  while (take < ranked.candidates_size() &&
         ranked.candidate(take).value != "取る")
    ++take;
  ASSERT_LT(take, ranked.candidates_size());
  ASSERT_TRUE(converter_->CommitSegmentValue(&photo, 0, 0));
  ASSERT_TRUE(converter_->CommitSegmentValue(&photo, 1, take));
  converter_->FinishConversion(request, &photo);

  Segments corrected;
  ASSERT_TRUE(converter_->StartConversion(request, &corrected));
  ASSERT_EQ(corrected.conversion_segments_size(), 2);
  const auto& top = corrected.conversion_segment(1).candidate(0);
  ASSERT_EQ(top.value, "取る");
  EXPECT_EQ(top.ranking_constraints,
            converter::RankingConstraint::HISTORY_PLACEMENT);
  ASSERT_NO_FATAL_FAILURE(Prefer(request, "写真を撮る", corrected, false));
  EXPECT_EQ(corrected.conversion_segment(1).candidate(0).value, "取る");
}

TEST_F(MitsumeConversionTest,
       ExplicitChoiceSurvivesConflictingScoresUntilUndo) {
  const auto request = ConversionRequestBuilder()
                           .SetRequestType(ConversionRequest::CONVERSION)
                           .SetKey("はし")
                           .Build();
  Segments segments;
  ASSERT_TRUE(converter_->StartConversion(request, &segments));
  ASSERT_EQ(segments.conversion_segments_size(), 1);
  const auto& seg = segments.conversion_segment(0);
  ASSERT_GE(seg.candidates_size(), 3);
  // Let the actual dictionary choose the spellings, then supply only a
  // relative preference. The model alone must never set RERANKED.
  const std::string first = seg.candidate(0).value;
  const std::string second = seg.candidate(1).value;
  size_t chosen_index = 2;
  while (chosen_index < seg.candidates_size() &&
         seg.candidate(chosen_index).value != "端")
    ++chosen_index;
  ASSERT_LT(chosen_index, seg.candidates_size());
  const std::string choice = seg.candidate(chosen_index).value;
  ASSERT_NO_FATAL_FAILURE(Prefer(request, second, segments));
  const auto& ranked = segments.conversion_segment(0);
  ASSERT_EQ(ranked.candidate(0).value, second) << ranked.DebugString();
  EXPECT_FALSE(ranked.candidate(0).attributes & converter::Attribute::RERANKED);
  ASSERT_TRUE(converter_->CommitSegmentValue(&segments, 0, chosen_index));
  EXPECT_EQ(ranked.candidate(0).value, choice);
  EXPECT_TRUE(ranked.candidate(0).attributes & converter::Attribute::RERANKED);
  converter_->FinishConversion(request, &segments);

  Segments learned;
  ASSERT_TRUE(converter_->StartConversion(request, &learned));
  ASSERT_EQ(learned.conversion_segments_size(), 1);
  const auto& next = learned.conversion_segment(0);
  ASSERT_EQ(next.candidate(0).value, choice);
  EXPECT_TRUE(next.candidate(0).ranking_constraints &
              converter::RankingConstraint::HISTORY_PLACEMENT);
  ASSERT_NO_FATAL_FAILURE(Prefer(request, second, learned, false));
  EXPECT_EQ(learned.conversion_segment(0).candidate(0).value, choice);
  converter_->RevertConversion(&segments);
  Segments undone;
  ASSERT_TRUE(converter_->StartConversion(request, &undone));
  ASSERT_EQ(undone.conversion_segments_size(), 1);
  EXPECT_EQ(undone.conversion_segment(0).candidate(0).value, first);
}

}  // namespace
}  // namespace mozc::engine

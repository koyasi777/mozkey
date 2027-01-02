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

#include "rewriter/user_segment_history_rewriter.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/random/random.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "base/clock.h"
#include "base/clock_mock.h"
#include "base/container/tuple.h"
#include "base/file_util.h"
#include "base/number_util.h"
#include "base/system_util.h"
#include "config/character_form_manager.h"
#include "config/config_handler.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/inner_segment.h"
#include "converter/segments.h"
#include "data_manager/testing/mock_data_manager.h"
#include "dictionary/pos_group.h"
#include "dictionary/pos_matcher.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "request/request_test_util.h"
#include "rewriter/number_rewriter.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/test_peer.h"
#include "transliteration/transliteration.h"

namespace mozc {

class UserSegmentHistoryRewriterTestPeer
    : public testing::TestPeer<UserSegmentHistoryRewriter> {
 public:
  explicit UserSegmentHistoryRewriterTestPeer(
      UserSegmentHistoryRewriter& rewriter)
      : testing::TestPeer<UserSegmentHistoryRewriter>(rewriter) {}

  PEER_STATIC_METHOD(MakeLearningSegmentsFromInnerSegments);
  PEER_VARIABLE(storage_);
  PEER_VARIABLE(revert_cache_);
};

namespace {

using config::CharacterFormManager;
using config::Config;
using config::ConfigHandler;
using dictionary::PosGroup;
using dictionary::PosMatcher;
using ::testing::WithParamInterface;

constexpr size_t kCandidatesSize = 20;

void InitSegments(Segments* segments, size_t size, size_t candidate_size) {
  segments->Clear();
  for (size_t i = 0; i < size; ++i) {
    Segment* segment = segments->add_segment();
    CHECK(segment);
    segment->set_key(std::string("segment") +
                     std::to_string(static_cast<uint32_t>(i)));
    for (size_t j = 0; j < candidate_size; ++j) {
      converter::Candidate* c = segment->add_candidate();
      c->content_key = segment->key();
      c->content_value =
          std::string("candidate") + std::to_string(static_cast<uint32_t>(j));
      c->value = c->content_value;
      if (j == 0) {
        c->attributes |= converter::Attribute::BEST_CANDIDATE;
      }
    }
    CHECK_EQ(segment->candidates_size(), candidate_size);
  }
  CHECK_EQ(segments->segments_size(), size);
}

void InitSegments(Segments* segments, size_t size) {
  InitSegments(segments, size, kCandidatesSize);
}

void AppendCandidateSuffix(Segment* segment, size_t index,
                           const absl::string_view suffix, uint16_t lid,
                           uint16_t rid) {
  segment->set_key(absl::StrCat(segment->key(), suffix));
  absl::StrAppend(&segment->mutable_candidate(index)->value, suffix);
  segment->mutable_candidate(index)->lid = lid;
  segment->mutable_candidate(index)->rid = rid;
}

void AppendCandidateSuffixWithLid(Segment* segment, size_t index,
                                  const absl::string_view suffix,
                                  uint16_t lid) {
  // if lid == 0 and rid == 0, we assume that candidate is t13n.
  // we set 1 as rid to avoid this.
  AppendCandidateSuffix(segment, index, suffix, lid, 1);
}

class UserSegmentHistoryRewriterTest : public testing::TestWithTempUserProfile {
 protected:
  UserSegmentHistoryRewriterTest()
      : pos_matcher_(mock_data_manager_.GetPosMatcherData()),
        pos_group_(mock_data_manager_.GetPosGroupData()) {}

  void SetUp() override {
    request_ = std::make_unique<commands::Request>();
    config_ = std::make_unique<config::Config>();
    ConfigHandler::GetDefaultConfig(config_.get());
    for (int i = 0; i < config_->character_form_rules_size(); ++i) {
      Config::CharacterFormRule* rule =
          config_->mutable_character_form_rules(i);
      if (rule->group() == "0" || rule->group() == "A" ||
          rule->group() == "(){}[]") {
        rule->set_preedit_character_form(Config::HALF_WIDTH);
        rule->set_conversion_character_form(Config::HALF_WIDTH);
      }
    }
    CharacterFormManager::GetCharacterFormManager()->ReloadConfig(*config_);
    CharacterFormManager::GetCharacterFormManager()->ClearHistory();

    Clock::SetClockForUnitTest(nullptr);
  }

  void TearDown() override {
    CharacterFormManager::GetCharacterFormManager()->SetDefaultRule();
    CharacterFormManager::GetCharacterFormManager()->ClearHistory();
    std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
        CreateUserSegmentHistoryRewriter());
    rewriter->Clear();
  }

  const PosMatcher& pos_matcher() const { return pos_matcher_; }
  const PosGroup& pos_group() const { return pos_group_; }

  std::unique_ptr<NumberRewriter> CreateNumberRewriter() const {
    return make_unique_from_tuples<NumberRewriter>(
        mock_data_manager_.GetCounterSuffixSortedArray(), pos_matcher_);
  }

  std::unique_ptr<UserSegmentHistoryRewriter> CreateUserSegmentHistoryRewriter()
      const {
    return std::make_unique<UserSegmentHistoryRewriter>(pos_matcher_,
                                                        pos_group_);
  }

  void SetNumberForm(Config::CharacterForm form) {
    for (size_t i = 0; i < config_->character_form_rules_size(); ++i) {
      Config::CharacterFormRule* rule =
          config_->mutable_character_form_rules(i);
      if (rule->group() == "0") {
        rule->set_conversion_character_form(form);
      }
    }
    CharacterFormManager::GetCharacterFormManager()->ReloadConfig(*config_);
    EXPECT_EQ(CharacterFormManager::GetCharacterFormManager()
                  ->GetConversionCharacterForm("0"),
              form);
  }

  ConversionRequest CreateConversionRequest() const {
    return ConversionRequestBuilder()
        .SetConfig(*config_)
        .SetRequest(*request_)
        .Build();
  }

  ConversionRequest CreateReversibleExternalConversionRequest() const {
    ConversionRequest::Options options;
    options.request_type = ConversionRequest::CONVERSION;
    options.enable_user_history_for_conversion = true;
    options.reversible_external_learning = true;
    return ConversionRequestBuilder()
        .SetConfig(*config_)
        .SetRequest(*request_)
        .SetOptions(options)
        .Build();
  }

  std::unique_ptr<config::Config> config_;
  std::unique_ptr<commands::Request> request_;

 private:
  const testing::MockDataManager mock_data_manager_;
  const PosMatcher pos_matcher_;
  const PosGroup pos_group_;
};

TEST_F(UserSegmentHistoryRewriterTest, CreateFile) {
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  const std::string history_file =
      FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(), "/segment.db");
  EXPECT_OK(FileUtil::FileExists(history_file));
}

TEST_F(UserSegmentHistoryRewriterTest, InvalidInputsTest) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  segments.Clear();

  const ConversionRequest convreq = CreateConversionRequest();
  EXPECT_FALSE(rewriter->Rewrite(convreq, &segments));
  rewriter->Finish(convreq, segments);
}

TEST_F(UserSegmentHistoryRewriterTest, IncognitoModeTest) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  {
    config_->set_incognito_mode(false);
    const ConversionRequest convreq1 = CreateConversionRequest();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq1, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq1, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");

    config_->set_incognito_mode(true);
    InitSegments(&segments, 1);
    const ConversionRequest convreq2 = CreateConversionRequest();
    rewriter->Rewrite(convreq2, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  }

  {
    rewriter->Clear();  // clear history
    config_->set_incognito_mode(true);
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, ConfigTest) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  {
    config_->set_history_learning_level(Config::DEFAULT_HISTORY);
    const ConversionRequest convreq1 = CreateConversionRequest();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq1, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq1, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");

    config_->set_history_learning_level(Config::NO_HISTORY);
    const ConversionRequest convreq2 = CreateConversionRequest();
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq2, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");

    config_->set_history_learning_level(Config::READ_ONLY);
    const ConversionRequest convreq3 = CreateConversionRequest();
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq3, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
  }

  {
    config_->set_history_learning_level(Config::NO_HISTORY);
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, DisableTest) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  const ConversionRequest convreq_hist_true =
      ConversionRequestBuilder()
          .SetConfig(*config_)
          .SetRequest(*request_)
          .SetOptions({.enable_user_history_for_conversion = true})
          .Build();
  const ConversionRequest convreq_hist_false =
      ConversionRequestBuilder()
          .SetConfig(*config_)
          .SetRequest(*request_)
          .SetOptions({.enable_user_history_for_conversion = false})
          .Build();

  {
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq_hist_true, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq_hist_true, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");

    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq_hist_false, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");

    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq_hist_true, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
  }

  {
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq_hist_false, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq_hist_false, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  }
}

TEST_F(UserSegmentHistoryRewriterTest,
       ClearHistoryEntryUsesSelectedCandidateIndex) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  rewriter->Clear();
  const ConversionRequest convreq = CreateConversionRequest();

  auto set_candidate_keys = [](Segments* segments) {
    for (Segment& segment : segments->conversion_segments()) {
      for (size_t i = 0; i < segment.candidates_size(); ++i) {
        segment.mutable_candidate(i)->key = segment.key();
      }
    }
  };

  InitSegments(&segments, 1);
  set_candidate_keys(&segments);
  segments.mutable_segment(0)->move_candidate(2, 0);
  segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  rewriter->Finish(convreq, segments);

  InitSegments(&segments, 1);
  set_candidate_keys(&segments);
  ASSERT_TRUE(rewriter->Rewrite(convreq, &segments));
  ASSERT_EQ(segments.segment(0).candidate(0).value, "candidate2");
  ASSERT_EQ(segments.segment(0).candidate(1).value, "candidate0");

  // candidate1 has no learned entry. The old implementation incorrectly used
  // candidate(0) here and would delete candidate2's history.
  EXPECT_FALSE(rewriter->ClearHistoryEntry(segments, 0, 1));

  InitSegments(&segments, 1);
  set_candidate_keys(&segments);
  rewriter->Rewrite(convreq, &segments);
  EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");

  EXPECT_TRUE(rewriter->ClearHistoryEntry(segments, 0, 0));
  InitSegments(&segments, 1);
  set_candidate_keys(&segments);
  rewriter->Rewrite(convreq, &segments);
  EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
}

// The separately validated suggestion view must teach legacy segment history
// the complete native conversion key, not the user's incomplete typed prefix.
// This test uses the real UserSegmentHistoryRewriter storage and Rewrite path.
TEST_F(UserSegmentHistoryRewriterTest,
       VerifiedSuggestionLearningViewUsesCompleteReading) {
  auto rewriter = CreateUserSegmentHistoryRewriter();
  rewriter->Clear();
  const ConversionRequest request = CreateConversionRequest();

  Segments committed;
  InitSegments(&committed, 1);
  committed.mutable_segment(0)->set_key("segment");  // Typed prefix.
  committed.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  committed.set_revert_id(701);

  Segments learning;
  InitSegments(&learning, 1);  // Full key is "segment0".
  learning.mutable_segment(0)->move_candidate(2, 0);
  learning.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  learning.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  learning.set_revert_id(committed.revert_id());

  rewriter->FinishWithSuggestionLearningSegments(request, committed, &learning);

  Segments full_key_probe;
  InitSegments(&full_key_probe, 1);
  EXPECT_TRUE(rewriter->Rewrite(request, &full_key_probe));
  EXPECT_EQ(full_key_probe.segment(0).candidate(0).value, "candidate2");

  Segments typed_prefix_probe;
  InitSegments(&typed_prefix_probe, 1);
  typed_prefix_probe.mutable_segment(0)->set_key("segment");
  for (converter::Candidate* candidate :
       typed_prefix_probe.mutable_segment(0)->candidates()) {
    candidate->content_key = "segment";
  }
  EXPECT_FALSE(rewriter->Rewrite(request, &typed_prefix_probe));
  EXPECT_EQ(typed_prefix_probe.segment(0).candidate(0).value, "candidate0");
}

// Ordinary Mozc undo retains its existing deferred-revert semantics. The
// verified suggestion view must share the original commit's revert ID so that
// its new full-reading feature keys are removed by that existing pathway.
TEST_F(UserSegmentHistoryRewriterTest,
       VerifiedSuggestionLearningViewUsesOriginalUndoIdentity) {
  auto rewriter = CreateUserSegmentHistoryRewriter();
  rewriter->Clear();
  const ConversionRequest request = CreateConversionRequest();

  Segments committed;
  InitSegments(&committed, 1);
  committed.mutable_segment(0)->set_key("segment");
  committed.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  committed.set_revert_id(702);

  Segments learning;
  InitSegments(&learning, 1);
  learning.mutable_segment(0)->move_candidate(2, 0);
  learning.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  learning.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  learning.set_revert_id(committed.revert_id());
  rewriter->FinishWithSuggestionLearningSegments(request, committed, &learning);

  Segments before_undo;
  InitSegments(&before_undo, 1);
  EXPECT_TRUE(rewriter->Rewrite(request, &before_undo));
  EXPECT_EQ(before_undo.segment(0).candidate(0).value, "candidate2");

  // This schedules the normal deferred revert, and the following Rewrite
  // applies it with empty preceding_text (the committed text was removed).
  rewriter->Revert(committed);
  Segments after_undo;
  InitSegments(&after_undo, 1);
  rewriter->Rewrite(request, &after_undo);
  EXPECT_EQ(after_undo.segment(0).candidate(0).value, "candidate0");
}

// A suggestion with reverse-resolved native boundaries must learn the local
// selections as one transaction. An undo of that one commit removes both
// locally learned preferences using the original revert ID.
TEST_F(UserSegmentHistoryRewriterTest,
       VerifiedSuggestionMultiSegmentLearningAndUndoAreOneTransaction) {
  auto rewriter = CreateUserSegmentHistoryRewriter();
  rewriter->Clear();
  const ConversionRequest request = CreateConversionRequest();

  Segments committed;
  InitSegments(&committed, 1);
  committed.mutable_segment(0)->set_key("segment");  // Typed prefix.
  committed.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  committed.set_revert_id(703);

  Segments learning;
  InitSegments(&learning, 2);  // Full native keys: segment0, segment1.
  learning.set_revert_id(committed.revert_id());
  for (size_t i = 0; i < 2; ++i) {
    Segment* segment = learning.mutable_segment(i);
    segment->move_candidate(static_cast<int>(i + 2), 0);
    segment->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segment->set_segment_type(Segment::FIXED_VALUE);
  }

  rewriter->FinishWithSuggestionLearningSegments(request, committed, &learning);
  Segments probe;
  InitSegments(&probe, 2);
  rewriter->Rewrite(request, &probe);
  EXPECT_EQ(probe.segment(0).candidate(0).value, "candidate2");
  EXPECT_EQ(probe.segment(1).candidate(0).value, "candidate3");

  rewriter->Revert(committed);
  InitSegments(&probe, 2);
  rewriter->Rewrite(request, &probe);
  EXPECT_EQ(probe.segment(0).candidate(0).value, "candidate0");
  EXPECT_EQ(probe.segment(1).candidate(0).value, "candidate0");
}

// No Rewrite between undo and recommit: the old deferred delete must run
// BEFORE recording the new preference, rather than removing it afterward.
TEST_F(UserSegmentHistoryRewriterTest,
       VerifiedSuggestionUndoThenImmediateRecommitKeepsNewPreference) {
  auto rewriter = CreateUserSegmentHistoryRewriter();
  rewriter->Clear();
  const ConversionRequest request = CreateConversionRequest();

  auto make_commit = [](int candidate_index, uint64_t revert_id) {
    Segments result;
    InitSegments(&result, 1);
    result.mutable_segment(0)->move_candidate(candidate_index, 0);
    result.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    result.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    result.set_revert_id(revert_id);
    return result;
  };

  Segments old_commit = make_commit(2, 91001);
  rewriter->Finish(request, old_commit);
  rewriter->Revert(old_commit);  // Deferred; no intervening Rewrite.

  Segments new_commit = make_commit(3, 91002);
  rewriter->Finish(request, new_commit);

  Segments result;
  InitSegments(&result, 1);
  rewriter->Rewrite(request, &result);
  EXPECT_EQ(result.segment(0).candidate(0).value, "candidate3");

  rewriter->Revert(new_commit);
  InitSegments(&result, 1);
  rewriter->Rewrite(request, &result);
  EXPECT_EQ(result.segment(0).candidate(0).value, "candidate0");
}

// The verification probe must see history AFTER a pending undo. Otherwise an
// undone preference can incorrectly appear to be the already displayed top.
TEST_F(UserSegmentHistoryRewriterTest,
       VerifiedSuggestionProbeFlushesPendingUndoBeforeRanking) {
  auto rewriter = CreateUserSegmentHistoryRewriter();
  rewriter->Clear();
  const ConversionRequest request = CreateConversionRequest();

  Segments old_commit;
  InitSegments(&old_commit, 1);
  old_commit.mutable_segment(0)->move_candidate(2, 0);
  old_commit.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  old_commit.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  old_commit.set_revert_id(91003);
  rewriter->Finish(request, old_commit);
  rewriter->Revert(old_commit);
  rewriter->PrepareForSuggestionLearning(request);

  // This Rewrite should no longer see the old preference even though no
  // ordinary Rewrite happened between Undo and the preparation call.
  Segments after_undo;
  InitSegments(&after_undo, 1);
  rewriter->Rewrite(request, &after_undo);
  EXPECT_EQ(after_undo.segment(0).candidate(0).value, "candidate0");
}

TEST_F(UserSegmentHistoryRewriterTest, BasicTest) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();

  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 2);

    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 2);
    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    EXPECT_TRUE(segments.segment(0).candidate(0).attributes &
                converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
    EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate0");
    EXPECT_FALSE(segments.segment(1).candidate(0).attributes &
                 converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);

    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    EXPECT_TRUE(segments.segment(0).candidate(0).attributes &
                converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
    segments.mutable_segment(0)->move_candidate(1, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);

    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
    EXPECT_FALSE(segments.segment(0).candidate(0).attributes &
                 converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);

    InitSegments(&segments, 2);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    EXPECT_TRUE(segments.segment(0).candidate(0).attributes &
                converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
    EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate0");
    EXPECT_FALSE(segments.segment(1).candidate(0).attributes &
                 converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
    segments.mutable_segment(1)->move_candidate(3, 0);
    segments.mutable_segment(1)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(1)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);

    InitSegments(&segments, 2);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    EXPECT_TRUE(segments.segment(0).candidate(0).attributes &
                converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
    EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate3");
    EXPECT_TRUE(segments.segment(1).candidate(0).attributes &
                converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
  }

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 2);

    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 2);
    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    EXPECT_TRUE(segments.segment(0).candidate(0).attributes &
                converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
    EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate0");
    EXPECT_FALSE(segments.segment(1).candidate(0).attributes &
                 converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);

    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    EXPECT_TRUE(segments.segment(0).candidate(0).attributes &
                converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);

    // back to the original
    segments.mutable_segment(0)->move_candidate(1, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);

    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
    EXPECT_FALSE(segments.segment(0).candidate(0).attributes &
                 converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
  }
}

// Test for Issue 2155278
TEST_F(UserSegmentHistoryRewriterTest, SequenceTest) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();

  ClockMock clock(absl::UnixEpoch());
  Clock::SetClockForUnitTest(&clock);

  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);

    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    rewriter->Finish(convreq, segments);  // learn "candidate2"

    // Next timestamp of learning should be newer than previous learning.
    clock.Advance(absl::Seconds(1));

    InitSegments(&segments, 2);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->set_segment_type(Segment::HISTORY);
    segments.mutable_segment(1)->set_key(segments.segment(0).key());
    EXPECT_EQ(segments.history_segments_size(), 1);
    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate2");
    // 2 0 1 3 4 ..

    segments.mutable_segment(1)->move_candidate(3, 0);
    segments.mutable_segment(1)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(1)->set_segment_type(Segment::FIXED_VALUE);
    EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate3");
    rewriter->Finish(convreq, segments);  // learn "candidate3"

    clock.Advance(absl::Seconds(1));

    InitSegments(&segments, 3);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->set_segment_type(Segment::HISTORY);
    segments.mutable_segment(1)->move_candidate(3, 0);
    segments.mutable_segment(1)->set_segment_type(Segment::HISTORY);
    segments.mutable_segment(1)->set_key(segments.segment(0).key());
    segments.mutable_segment(2)->set_key(segments.segment(0).key());
    EXPECT_EQ(segments.history_segments_size(), 2);
    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate3");
    EXPECT_EQ(segments.segment(2).candidate(0).value, "candidate3");
    // 3 2 0 1 4 ..

    segments.mutable_segment(2)->move_candidate(1, 0);
    segments.mutable_segment(2)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(2)->set_segment_type(Segment::FIXED_VALUE);
    EXPECT_EQ(segments.segment(2).candidate(0).value, "candidate2");
    rewriter->Finish(convreq, segments);  // learn "candidate2"

    clock.Advance(absl::Seconds(1));

    InitSegments(&segments, 4);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->set_segment_type(Segment::HISTORY);
    segments.mutable_segment(1)->move_candidate(3, 0);
    segments.mutable_segment(1)->set_segment_type(Segment::HISTORY);
    segments.mutable_segment(1)->set_key(segments.segment(0).key());
    segments.mutable_segment(2)->move_candidate(2, 0);
    segments.mutable_segment(2)->set_segment_type(Segment::HISTORY);
    segments.mutable_segment(2)->set_key(segments.segment(0).key());
    segments.mutable_segment(3)->set_key(segments.segment(0).key());
    EXPECT_EQ(segments.history_segments_size(), 3);
    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate3");
    EXPECT_EQ(segments.segment(2).candidate(0).value, "candidate2");
    EXPECT_EQ(segments.segment(3).candidate(0).value, "candidate2");
    // 2 3 0 1 4 ..
  }

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(UserSegmentHistoryRewriterTest, HistoryScopeFollowsMatchingNeighbors) {
  using converter::RankingConstraint;
  auto rewriter = CreateUserSegmentHistoryRewriter();
  const ConversionRequest request = CreateConversionRequest();
  for (size_t target : {0, 1}) {
    SCOPED_TRACE(target);
    rewriter->Clear();
    Segments segments;
    InitSegments(&segments, 2);
    auto* chosen = segments.mutable_segment(target);
    chosen->move_candidate(2, 0);
    chosen->mutable_candidate(0)->attributes |= converter::Attribute::RERANKED;
    chosen->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(request, segments);

    for (bool same_neighbor : {true, false}) {
      SCOPED_TRACE(same_neighbor);
      InitSegments(&segments, 2);
      if (!same_neighbor) {
        segments.mutable_segment(1 - target)->mutable_candidate(0)->value =
            "different";
      }
      ASSERT_TRUE(rewriter->Rewrite(request, &segments));
      const auto& winner = segments.segment(target).candidate(0);
      EXPECT_EQ(winner.value, "candidate2");
      EXPECT_TRUE(winner.attributes &
                  converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
      EXPECT_EQ(winner.ranking_constraints,
                same_neighbor ? RankingConstraint::HISTORY_PLACEMENT
                              : RankingConstraint::GENERAL_HISTORY);
    }
  }
}

TEST_F(UserSegmentHistoryRewriterTest, NumericNeighborNeedsTheOuterWord) {
  using converter::RankingConstraint;
  auto rewriter = CreateUserSegmentHistoryRewriter();
  const ConversionRequest request = CreateConversionRequest();
  for (const size_t target : {0, 2}) {
    SCOPED_TRACE(target);
    rewriter->Clear();
    Segments segments;
    const auto init = [&](const char* noun, const char* number) {
      InitSegments(&segments, 3);
      segments.mutable_segment(2 - target)->mutable_candidate(0)->value = noun;
      segments.mutable_segment(1)->mutable_candidate(0)->value = number;
    };
    init("車", "1");
    auto* chosen = segments.mutable_segment(target);
    chosen->move_candidate(2, 0);
    chosen->mutable_candidate(0)->attributes |= converter::Attribute::RERANKED;
    chosen->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(request, segments);

    const auto check = [&](const char* noun, const char* number, bool protect) {
      SCOPED_TRACE(noun);
      SCOPED_TRACE(number);
      init(noun, number);
      ASSERT_TRUE(rewriter->Rewrite(request, &segments));
      const auto& winner = segments.segment(target).candidate(0);
      // Even a generic match retains its original Mozc rank.
      EXPECT_EQ(winner.value, "candidate2");
      EXPECT_EQ(winner.ranking_constraints,
                protect ? RankingConstraint::HISTORY_PLACEMENT
                        : RankingConstraint::GENERAL_HISTORY);
    };
    check("車", "1", true);
    check("車", "１", true);
    check("スマートフォン", "1", false);
    check("スマートフォン", "2", false);
    check("車", "2", false);
  }
}

TEST_F(UserSegmentHistoryRewriterTest, ContentHistoryRetainsContextScope) {
  using converter::RankingConstraint;
  auto rewriter = CreateUserSegmentHistoryRewriter();
  rewriter->Clear();
  const ConversionRequest request = CreateConversionRequest();
  Segments segments;
  InitSegments(&segments, 2);
  Segment* chosen = segments.mutable_segment(1);
  AppendCandidateSuffix(chosen, 2, "を", 1, 1);
  chosen->mutable_candidate(0)->value += "を";
  chosen->mutable_candidate(0)->lid = 1;
  chosen->move_candidate(2, 0);
  chosen->mutable_candidate(0)->attributes |= converter::Attribute::RERANKED;
  chosen->set_segment_type(Segment::FIXED_VALUE);
  rewriter->Finish(request, segments);

  for (bool same_neighbor : {true, false}) {
    InitSegments(&segments, 2);
    Segment* target = segments.mutable_segment(1);
    AppendCandidateSuffix(target, 2, "が", 1, 1);
    target->mutable_candidate(0)->value += "が";
    target->mutable_candidate(0)->lid = 1;
    if (!same_neighbor) {
      segments.mutable_segment(0)->mutable_candidate(0)->value = "different";
    }
    ASSERT_TRUE(rewriter->Rewrite(request, &segments));
    EXPECT_EQ(target->candidate(0).value, "candidate2が");
    EXPECT_EQ(target->candidate(0).ranking_constraints,
              same_neighbor ? RankingConstraint::HISTORY_PLACEMENT
                            : RankingConstraint::GENERAL_HISTORY);
  }
}

TEST_F(UserSegmentHistoryRewriterTest, DupTest) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();

  ClockMock clock(absl::UnixEpoch());
  Clock::SetClockForUnitTest(&clock);

  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->move_candidate(4, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);

    // restored
    // 4,0,1,2,3,5,...
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate4");
    segments.mutable_segment(0)->move_candidate(4, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    clock.Advance(absl::Seconds(1));
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);

    // 3,4,0,1,2,5
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate3");
    EXPECT_EQ(segments.segment(0).candidate(1).value, "candidate4");
    // Both choices came from actual history operations. The original
    // USER_SEGMENT_HISTORY_REWRITER attribute only identifies the winner.
    EXPECT_TRUE(segments.segment(0).candidate(0).ranking_constraints &
                converter::RankingConstraint::HISTORY_PLACEMENT);
    EXPECT_TRUE(segments.segment(0).candidate(1).ranking_constraints &
                converter::RankingConstraint::HISTORY_PLACEMENT);
    EXPECT_FALSE(segments.segment(0).candidate(2).ranking_constraints &
                 converter::RankingConstraint::HISTORY_PLACEMENT);
    segments.mutable_segment(0)->move_candidate(4, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    clock.Advance(absl::Seconds(1));
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    EXPECT_EQ(segments.segment(0).candidate(1).value, "candidate3");
    EXPECT_EQ(segments.segment(0).candidate(2).value, "candidate4");
  }

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(UserSegmentHistoryRewriterTest, LearningType) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  {
    const ConversionRequest convreq = CreateConversionRequest();
    rewriter->Clear();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::NO_LEARNING;
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  }

  {
    const ConversionRequest convreq = CreateConversionRequest();
    rewriter->Clear();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::NO_HISTORY_LEARNING;
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  }

  {
    const ConversionRequest convreq = CreateConversionRequest();
    rewriter->Clear();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::NO_SUGGEST_LEARNING;
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, ContextSensitive) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 2);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::CONTEXT_SENSITIVE;
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 2);
    rewriter->Rewrite(convreq, &segments);

    // fire if two segments
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    // not fire if single segment
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  }

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::CONTEXT_SENSITIVE;
    rewriter->Finish(convreq, segments);

    // fire if even in single segment
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");

    // not fire if two segments
    InitSegments(&segments, 2);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, ContentValueLearning) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 0);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);

    rewriter->Finish(convreq, segments);

    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 0);

    rewriter->Rewrite(convreq, &segments);

    // exact match
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2:all");

    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);

    // content value only:
    // in both learning/applying phase, lid and suffix are the same
    // as those of top candidates.
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");

    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":other", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":other", 0);

    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2:other");
  }

  // In learning phase, lid is different
  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  }

  // In learning phase, suffix (functional value) is different
  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, "", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":other", 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  }

  // In apply phase, lid is different
  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 0);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":other", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":other", 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0:other");
  }

  // In apply phase, suffix (functional value) is different
  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 0);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, "", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":other", 0);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, ReplaceableTest) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 2);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 0);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);

    rewriter->Finish(convreq, segments);

    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 0);

    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2:all");

    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
  }

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 0);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);

    rewriter->Finish(convreq, segments);

    InitSegments(&segments, 2);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 0);

    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2:all");

    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
  }

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 2);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 0);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0:all");
  }

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 2);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 0);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0:all");
  }

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 2);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 0);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0:all");
  }

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 0);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 2);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 0, ":all", 0);
    AppendCandidateSuffixWithLid(segments.mutable_segment(0), 2, ":all", 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0:all");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, NotReplaceableForDifferentId) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 2);
    AppendCandidateSuffix(segments.mutable_segment(0), 0, ":all", 1, 1);
    AppendCandidateSuffix(segments.mutable_segment(0), 2, ":all", 200, 300);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);

    rewriter->Finish(convreq, segments);

    InitSegments(&segments, 2);
    AppendCandidateSuffix(segments.mutable_segment(0), 0, ":all", 1, 1);
    AppendCandidateSuffix(segments.mutable_segment(0), 2, ":all", 200, 300);
    segments.mutable_segment(1)->mutable_candidate(0)->value =
        "not_same_as_before";

    rewriter->Rewrite(convreq, &segments);

    EXPECT_NE(segments.segment(0).candidate(0).value, "candidate2:all");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, ReplaceableForSameId) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 2);
    AppendCandidateSuffix(segments.mutable_segment(0), 0, ":all", 1, 1);
    AppendCandidateSuffix(segments.mutable_segment(0), 2, ":all", 1, 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);

    rewriter->Finish(convreq, segments);

    InitSegments(&segments, 2);
    AppendCandidateSuffix(segments.mutable_segment(0), 0, ":all", 1, 1);
    AppendCandidateSuffix(segments.mutable_segment(0), 2, ":all", 1, 1);
    segments.mutable_segment(1)->mutable_candidate(0)->value =
        "not_same_as_before";

    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2:all");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, ReplaceableT13NTest) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();
  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 2);
    AppendCandidateSuffix(segments.mutable_segment(0), 0, ":all", 1, 1);
    // Prepare candidate2 as T13N candidate.
    AppendCandidateSuffix(segments.mutable_segment(0), 2, ":all", 0, 0);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);

    rewriter->Finish(convreq, segments);

    InitSegments(&segments, 2);
    AppendCandidateSuffix(segments.mutable_segment(0), 0, ":all", 1, 1);
    AppendCandidateSuffix(segments.mutable_segment(0), 2, ":all", 0, 0);
    segments.mutable_segment(1)->mutable_candidate(0)->value =
        "not_same_as_before";

    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2:all");
  }

  rewriter->Clear();
  {
    auto set_up_segments = [&]() {
      InitSegments(&segments, 2);
      AppendCandidateSuffix(segments.mutable_segment(0), 0, "", 1, 1);
      // Prepare candidate2 as T13N candidate (lid, rid != 0)
      {
        converter::Candidate* c =
            segments.mutable_segment(0)->mutable_candidate(2);
        c->value = "ひらがな";
        c->content_value = "ひらがな";
        c->lid = 10;
        c->rid = 10;
      }
    };
    const ConversionRequest convreq = CreateConversionRequest();

    set_up_segments();
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);

    rewriter->Finish(convreq, segments);

    set_up_segments();
    segments.mutable_segment(1)->mutable_candidate(0)->value =
        "not_same_as_before";

    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "ひらがな");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, LeftRightNumber) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();

  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 2);

    segments.mutable_segment(0)->mutable_candidate(0)->value = "1234";
    segments.mutable_segment(1)->move_candidate(2, 0);
    segments.mutable_segment(1)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(1)->mutable_candidate(0)->attributes |=
        converter::Attribute::CONTEXT_SENSITIVE;
    segments.mutable_segment(1)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "1234");
    EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate2");

    InitSegments(&segments, 2);
    // different num.
    segments.mutable_segment(0)->mutable_candidate(0)->value = "5678";
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "5678");
    EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate2");
  }

  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 2);

    segments.mutable_segment(1)->mutable_candidate(0)->value = "1234";
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::CONTEXT_SENSITIVE;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    EXPECT_EQ(segments.segment(1).candidate(0).value, "1234");

    InitSegments(&segments, 2);
    // different num.
    segments.mutable_segment(1)->mutable_candidate(0)->value = "5678";
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
    EXPECT_EQ(segments.segment(1).candidate(0).value, "5678");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, BacketMatching) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();

  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    converter::Candidate* candidate =
        segments.mutable_segment(0)->insert_candidate(2);
    candidate->value = "(";
    candidate->content_value = "(";
    candidate->content_key = "(";
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
  }

  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    converter::Candidate* candidate =
        segments.mutable_segment(0)->insert_candidate(2);
    candidate->value = ")";
    candidate->content_value = ")";
    candidate->content_key = ")";

    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, ")");
  }
}

// issue 2262691
TEST_F(UserSegmentHistoryRewriterTest, MultipleLearning) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();

  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->set_key("key1");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->insert_candidate(2);
    candidate->value = "value1";
    candidate->content_value = "value1";
    candidate->content_key = "key1";
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
  }

  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->set_key("key2");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->insert_candidate(2);
    candidate->value = "value2";
    candidate->content_value = "value2";
    candidate->content_key = "key2";
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
  }

  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->set_key("key1");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->insert_candidate(2);
    candidate->value = "value2";
    candidate->content_value = "value2";
    candidate->content_key = "key2";
    candidate = segments.mutable_segment(0)->insert_candidate(3);
    candidate->value = "value1";
    candidate->content_value = "value1";
    candidate->content_key = "key1";

    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "value1");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, NumberSpecial) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  std::unique_ptr<NumberRewriter> number_rewriter(CreateNumberRewriter());

  rewriter->Clear();

  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    segments.add_segment();
    segments.mutable_segment(0)->set_key("12");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->insert_candidate(0);
    candidate->value = "⑫";
    candidate->content_value = "⑫";
    candidate->content_key = "12";
    candidate->lid = pos_matcher().GetNumberId();
    candidate->rid = pos_matcher().GetNumberId();
    candidate->style = NumberUtil::NumberString::NUMBER_CIRCLED;
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    number_rewriter->Finish(convreq, segments);
    rewriter->Finish(convreq, segments);
  }

  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    segments.add_segment();
    segments.mutable_segment(0)->set_key("14");
    {
      converter::Candidate* candidate =
          segments.mutable_segment(0)->insert_candidate(0);
      candidate->value = "14";
      candidate->content_value = "14";
      candidate->content_key = "14";
      candidate->lid = pos_matcher().GetNumberId();
      candidate->rid = pos_matcher().GetNumberId();
    }
    EXPECT_TRUE(number_rewriter->Rewrite(convreq, &segments));
    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "⑭");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, NumberHalfWidth) {
  SetNumberForm(Config::HALF_WIDTH);
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  std::unique_ptr<NumberRewriter> number_rewriter(CreateNumberRewriter());

  rewriter->Clear();

  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    segments.add_segment();
    segments.mutable_segment(0)->set_key("1234");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->insert_candidate(0);
    candidate->value = "１，２３４";
    candidate->content_value = "１，２３４";
    candidate->content_key = "1234";
    candidate->lid = pos_matcher().GetNumberId();
    candidate->rid = pos_matcher().GetNumberId();
    candidate->style =
        NumberUtil::NumberString::NUMBER_SEPARATED_ARABIC_FULLWIDTH;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    number_rewriter->Finish(convreq, segments);
    rewriter->Finish(convreq, segments);  // full-width for separated number
  }

  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    segments.add_segment();
    segments.mutable_segment(0)->set_key("1234");
    {
      converter::Candidate* candidate =
          segments.mutable_segment(0)->insert_candidate(0);
      candidate->value = "1234";
      candidate->content_value = "1234";
      candidate->content_key = "1234";
      candidate->lid = pos_matcher().GetNumberId();
      candidate->rid = pos_matcher().GetNumberId();
    }

    EXPECT_TRUE(number_rewriter->Rewrite(convreq, &segments));
    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ("1,234", segments.segment(0).candidate(0).value);
  }
}

TEST_F(UserSegmentHistoryRewriterTest, NumberFullWidth) {
  SetNumberForm(Config::FULL_WIDTH);
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  std::unique_ptr<NumberRewriter> number_rewriter(CreateNumberRewriter());

  rewriter->Clear();

  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    segments.add_segment();
    segments.mutable_segment(0)->set_key("1234");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->insert_candidate(0);
    candidate->value = "1,234";
    candidate->content_value = "1,2344";
    candidate->content_key = "1234";
    candidate->lid = pos_matcher().GetNumberId();
    candidate->rid = pos_matcher().GetNumberId();
    candidate->style =
        NumberUtil::NumberString::NUMBER_SEPARATED_ARABIC_HALFWIDTH;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    number_rewriter->Finish(convreq, segments);
    rewriter->Finish(convreq, segments);  // half-width for separated number
  }

  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    segments.add_segment();
    {
      segments.mutable_segment(0)->set_key("1234");
      converter::Candidate* candidate =
          segments.mutable_segment(0)->insert_candidate(0);
      candidate->value = "1234";
      candidate->content_value = "1234";
      candidate->content_key = "1234";
      candidate->lid = pos_matcher().GetNumberId();
      candidate->rid = pos_matcher().GetNumberId();
    }
    EXPECT_TRUE(number_rewriter->Rewrite(convreq, &segments));
    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "１，２３４");
  }
}

class UserSegmentHistoryNumberTest
    : public UserSegmentHistoryRewriterTest,
      public WithParamInterface<commands::Request> {};

INSTANTIATE_TEST_SUITE_P(
    NumberStyleLearningTestForRequest, UserSegmentHistoryNumberTest,
    ::testing::Values(
        commands::Request(),
        []() {
          commands::Request request;
          request_test_util::FillMobileRequest(&request);
          return request;
        }(),
        []() {
          commands::Request request;
          request_test_util::FillMobileRequestWithHardwareKeyboard(&request);
          return request;
        }()));

TEST_P(UserSegmentHistoryNumberTest, UserSegmentHistoryRewriterTest) {
  const commands::Request request = GetParam();
  const ConversionRequest convreq = ConversionRequestBuilder()
                                        .SetConfig(*config_)
                                        .SetRequest(request)
                                        .Build();

  SetNumberForm(Config::FULL_WIDTH);
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  std::unique_ptr<NumberRewriter> number_rewriter(CreateNumberRewriter());

  rewriter->Clear();

  {
    segments.Clear();
    segments.add_segment();
    segments.mutable_segment(0)->set_key("1234");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->insert_candidate(0);
    candidate->value = "1,234";
    candidate->content_value = "1,2344";
    candidate->content_key = "1234";
    candidate->lid = pos_matcher().GetNumberId();
    candidate->rid = pos_matcher().GetNumberId();
    candidate->style =
        NumberUtil::NumberString::NUMBER_SEPARATED_ARABIC_HALFWIDTH;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);  // half-width for separated number
  }

  {
    // This rewriter does not handle number candidate
    segments.Clear();
    segments.add_segment();
    {
      segments.mutable_segment(0)->set_key("1234");
      converter::Candidate* candidate =
          segments.mutable_segment(0)->insert_candidate(0);
      candidate->value = "1234";
      candidate->content_value = "1234";
      candidate->content_key = "1234";
      candidate->lid = pos_matcher().GetNumberId();
      candidate->rid = pos_matcher().GetNumberId();
    }
    EXPECT_TRUE(number_rewriter->Rewrite(convreq, &segments));
    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(segments.segment(0).candidate(0).value, "1234");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, NumberNoSeparated) {
  SetNumberForm(Config::HALF_WIDTH);
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  std::unique_ptr<NumberRewriter> number_rewriter(CreateNumberRewriter());

  rewriter->Clear();

  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    segments.add_segment();
    segments.mutable_segment(0)->set_key("10");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->insert_candidate(0);
    candidate->value = "十";
    candidate->content_value = "十";
    candidate->content_key = "10";
    candidate->lid = pos_matcher().GetNumberId();
    candidate->rid = pos_matcher().GetNumberId();
    candidate->style = NumberUtil::NumberString::NUMBER_KANJI;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    number_rewriter->Finish(convreq, segments);
    rewriter->Finish(convreq, segments);  // learn kanji
  }
  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    segments.add_segment();
    segments.mutable_segment(0)->set_key("1234");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->insert_candidate(0);
    candidate->value = "1,234";
    candidate->content_value = "1,234";
    candidate->content_key = "1234";
    candidate->lid = pos_matcher().GetNumberId();
    candidate->rid = pos_matcher().GetNumberId();
    candidate->style =
        NumberUtil::NumberString::NUMBER_SEPARATED_ARABIC_HALFWIDTH;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    number_rewriter->Finish(convreq, segments);
    rewriter->Finish(convreq, segments);  // learn kanji
  }

  {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->set_key("9");
    {
      converter::Candidate* candidate =
          segments.mutable_segment(0)->insert_candidate(0);
      candidate->value = "9";
      candidate->content_value = "9";
      candidate->content_key = "9";
      candidate->lid = pos_matcher().GetNumberId();
      candidate->rid = pos_matcher().GetNumberId();
    }
    EXPECT_TRUE(number_rewriter->Rewrite(convreq, &segments));
    rewriter->Rewrite(convreq, &segments);

    // 9, not "九"
    EXPECT_EQ(segments.segment(0).candidate(0).value, "9");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, Regression2459519) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();

  ClockMock clock(absl::UnixEpoch());
  Clock::SetClockForUnitTest(&clock);

  const ConversionRequest convreq = CreateConversionRequest();
  InitSegments(&segments, 1);
  segments.mutable_segment(0)->move_candidate(2, 0);
  segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  rewriter->Finish(convreq, segments);

  InitSegments(&segments, 1);
  rewriter->Rewrite(convreq, &segments);
  EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
  EXPECT_EQ(segments.segment(0).candidate(1).value, "candidate0");

  segments.mutable_segment(0)->move_candidate(1, 0);
  segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  clock.Advance(absl::Seconds(1));
  rewriter->Finish(convreq, segments);

  InitSegments(&segments, 1);
  rewriter->Rewrite(convreq, &segments);
  EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  EXPECT_EQ(segments.segment(0).candidate(1).value, "candidate2");

  segments.mutable_segment(0)->move_candidate(1, 0);
  segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  clock.Advance(absl::Seconds(1));
  rewriter->Finish(convreq, segments);

  InitSegments(&segments, 1);
  rewriter->Rewrite(convreq, &segments);
  EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
  EXPECT_EQ(segments.segment(0).candidate(1).value, "candidate0");

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(UserSegmentHistoryRewriterTest, Regression2459520) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  rewriter->Clear();

  const ConversionRequest convreq = CreateConversionRequest();
  InitSegments(&segments, 2);
  segments.mutable_segment(0)->move_candidate(2, 0);
  segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);

  segments.mutable_segment(1)->move_candidate(3, 0);
  segments.mutable_segment(1)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  segments.mutable_segment(1)->set_segment_type(Segment::FIXED_VALUE);
  rewriter->Finish(convreq, segments);

  InitSegments(&segments, 2);
  rewriter->Rewrite(convreq, &segments);
  EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
  EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate3");
}

TEST_F(UserSegmentHistoryRewriterTest, PuntuationsTest) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  const uint16_t id = pos_matcher().GetJapanesePunctuationsId();

  rewriter->Clear();

  const ConversionRequest convreq = CreateConversionRequest();
  InitSegments(&segments, 2);
  segments.mutable_segment(1)->set_key(".");
  for (int i = 1; i < kCandidatesSize; ++i) {
    segments.mutable_segment(1)->mutable_candidate(i)->lid = id;
    segments.mutable_segment(1)->mutable_candidate(i)->rid = id;
    segments.mutable_segment(1)->mutable_candidate(i)->value = ".";
  }
  segments.mutable_segment(1)->move_candidate(2, 0);
  segments.mutable_segment(1)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  segments.mutable_segment(1)->set_segment_type(Segment::FIXED_VALUE);
  rewriter->Finish(convreq, segments);

  InitSegments(&segments, 2);
  segments.mutable_segment(1)->set_key(".");
  for (int i = 1; i < kCandidatesSize; ++i) {
    segments.mutable_segment(1)->mutable_candidate(i)->lid = id;
    segments.mutable_segment(1)->mutable_candidate(i)->rid = id;
    segments.mutable_segment(1)->mutable_candidate(i)->value = ".";
  }

  // Punctuation is not remembered
  rewriter->Rewrite(convreq, &segments);
  EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate0");
}

TEST_F(UserSegmentHistoryRewriterTest, Regression3264619) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  // Too big candidates
  const ConversionRequest convreq = CreateConversionRequest();
  InitSegments(&segments, 2, 1024);
  segments.mutable_segment(0)->move_candidate(512, 0);
  segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  rewriter->Finish(convreq, segments);
  InitSegments(&segments, 2, 1024);
  rewriter->Rewrite(convreq, &segments);

  EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate512");
  EXPECT_EQ(segments.segment(1).candidate(0).value, "candidate0");
}

TEST_F(UserSegmentHistoryRewriterTest, RandomTest) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  ClockMock clock(absl::UnixEpoch());
  Clock::SetClockForUnitTest(&clock);

  rewriter->Clear();
  absl::BitGen gen;
  for (int i = 0; i < 5; ++i) {
    const ConversionRequest convreq = CreateConversionRequest();
    InitSegments(&segments, 1);
    const int n = absl::Uniform(gen, 0, 10);
    const std::string expected = segments.segment(0).candidate(n).value;
    segments.mutable_segment(0)->move_candidate(n, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    EXPECT_EQ(segments.segment(0).candidate(0).value, expected);
    rewriter->Finish(convreq, segments);
    InitSegments(&segments, 1);
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).value, expected);
    clock.Advance(absl::Seconds(1));  // update LRU timer
  }

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(UserSegmentHistoryRewriterTest, PromotionWithWidthInvariantKey) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  // Step 1: Learn half-width "abc".
  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    InitSegments(&segments, 1, 2);
    segments.mutable_segment(0)->set_key("abc");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->mutable_candidate(1);
    candidate->value = "abc";
    candidate->content_value = "abc";
    candidate->content_key = "abc";
    candidate->description = "[半] アルファベット";
    segments.mutable_segment(0)->move_candidate(1, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
  }

  // Step 2: Rewrite with full-width "ａｂｃ".
  // USHR promotes the full-width candidate based on half-width learning,
  // without altering candidate form or description (deferred to
  // VariantsRewriter).
  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    InitSegments(&segments, 1, 2);
    segments.mutable_segment(0)->set_key("abc");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->mutable_candidate(1);
    candidate->value = "ａｂｃ";
    candidate->content_value = "ａｂｃ";
    candidate->content_key = "abc";
    candidate->description = "[全] アルファベット";
    rewriter->Rewrite(convreq, &segments);
    EXPECT_EQ(segments.segment(0).candidate(0).content_value, "ａｂｃ");
    EXPECT_EQ(segments.segment(0).candidate(0).description,
              "[全] アルファベット");
    rewriter->Finish(convreq, segments);
  }
}

TEST_F(UserSegmentHistoryRewriterTest,
       MetaCandidatesTransliterationDeduplication) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  // Step 1: Learn half-width "aiu" for "あいう".
  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    InitSegments(&segments, 1, 2);
    segments.mutable_segment(0)->set_key("あいう");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->mutable_candidate(1);
    candidate->value = "aiu";
    candidate->content_value = "aiu";
    candidate->content_key = "あいう";
    segments.mutable_segment(0)->move_candidate(1, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
  }

  // Step 2: Rewrite "あいう" with meta candidates containing both half-width
  // and full-width transliterations.
  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    InitSegments(&segments, 1, 2);
    Segment* seg = segments.mutable_segment(0);
    seg->set_key("あいう");
    seg->mutable_candidate(0)->value = "あいう";
    seg->mutable_candidate(0)->content_value = "あいう";
    seg->mutable_candidate(1)->value = "アイウ";
    seg->mutable_candidate(1)->content_value = "アイウ";

    for (size_t i = 0; i < transliteration::NUM_T13N_TYPES; ++i) {
      converter::Candidate* mc = seg->add_meta_candidate();
      mc->key = "あいう";
      mc->content_key = "あいう";
    }
    seg->mutable_meta_candidate(transliteration::HALF_ASCII)->value = "aiu";
    seg->mutable_meta_candidate(transliteration::HALF_ASCII)->content_value =
        "aiu";
    seg->mutable_meta_candidate(transliteration::FULL_ASCII)->value = "ａｉｕ";
    seg->mutable_meta_candidate(transliteration::FULL_ASCII)->content_value =
        "ａｉｕ";

    rewriter->Rewrite(convreq, &segments);

    // Only one ASCII transliteration candidate ("aiu") should be promoted to
    // index 0, and not duplicated with "ａｉｕ".
    EXPECT_EQ(seg->candidates_size(), 3);
    EXPECT_EQ(seg->candidate(0).value, "aiu");
    EXPECT_NE(seg->candidate(1).value, "ａｉｕ");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, PreserveNoVariantsExpansionOnPromotion) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  // Step 1: Learn "Google" with NO_VARIANTS_EXPANSION (e.g. from
  // EnglishVariantsRewriter).
  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    InitSegments(&segments, 1, 2);
    segments.mutable_segment(0)->set_key("ぐーぐる");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->mutable_candidate(1);
    candidate->value = "Google";
    candidate->content_value = "Google";
    candidate->content_key = "ぐーぐる";
    candidate->attributes |= converter::Attribute::NO_VARIANTS_EXPANSION;
    segments.mutable_segment(0)->move_candidate(1, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
  }

  // Step 2: Rewrite "ぐーぐる".
  {
    const ConversionRequest convreq = CreateConversionRequest();
    segments.Clear();
    InitSegments(&segments, 1, 2);
    Segment* seg = segments.mutable_segment(0);
    seg->set_key("ぐーぐる");
    seg->mutable_candidate(0)->value = "グーグル";
    seg->mutable_candidate(0)->content_value = "グーグル";
    seg->mutable_candidate(1)->value = "Google";
    seg->mutable_candidate(1)->content_value = "Google";
    seg->mutable_candidate(1)->attributes |=
        converter::Attribute::NO_VARIANTS_EXPANSION;

    rewriter->Rewrite(convreq, &segments);

    EXPECT_EQ(seg->candidate(0).value, "Google");
    EXPECT_TRUE(seg->candidate(0).attributes &
                converter::Attribute::NO_VARIANTS_EXPANSION);
  }
}

TEST_F(UserSegmentHistoryRewriterTest, SupportInnerSegmentsOnLearning) {
  request_test_util::FillMobileRequest(request_.get());
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  {
    segments.Clear();
    InitSegments(&segments, 1, 2);
    constexpr absl::string_view kKey = "わたしのなまえはなかのです";
    constexpr absl::string_view kValue = "私の名前は中野です";
    segments.mutable_segment(0)->set_key(kKey);
    converter::Candidate* candidate =
        segments.mutable_segment(0)->mutable_candidate(1);

    candidate->value = kValue;
    candidate->content_value = kValue;
    candidate->key = kKey;
    candidate->content_key = kKey;
    candidate->inner_segment_boundary = converter::BuildInnerSegmentBoundary(
        {{12, 6, 9, 3},    // "わたしの, 私の", "わたし, 私"
         {12, 9, 9, 6},    // "なまえは, 名前は", "なまえ, 名前"
         {15, 12, 9, 6}},  // "なかのです, 中野です", "なかの, 中野"
        candidate->key, candidate->value);
    candidate->lid = 10;
    candidate->rid = 20;

    segments.mutable_segment(0)->move_candidate(1, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);

    const ConversionRequest default_mobile_convreq = CreateConversionRequest();
    {
      const Segments learning_segments = UserSegmentHistoryRewriterTestPeer::
          MakeLearningSegmentsFromInnerSegments(default_mobile_convreq,
                                                segments);
      EXPECT_EQ(learning_segments.segments_size(), 3);
      EXPECT_EQ(learning_segments.segment(0).key(), "わたしの");
      EXPECT_EQ(learning_segments.segment(0).candidate(0).key, "わたしの");
      EXPECT_EQ(learning_segments.segment(0).candidate(0).value, "私の");
      EXPECT_EQ(learning_segments.segment(0).candidate(0).content_key,
                "わたし");
      EXPECT_EQ(learning_segments.segment(0).candidate(0).content_value, "私");
      EXPECT_EQ(learning_segments.segment(0).candidate(0).lid, 10);
      EXPECT_EQ(learning_segments.segment(0).candidate(0).rid, 10);
      EXPECT_EQ(learning_segments.segment(0).segment_type(),
                Segment::FIXED_VALUE);

      EXPECT_EQ(learning_segments.segment(1).key(), "なまえは");
      EXPECT_EQ(learning_segments.segment(1).candidate(0).key, "なまえは");
      EXPECT_EQ(learning_segments.segment(1).candidate(0).value, "名前は");
      EXPECT_EQ(learning_segments.segment(1).candidate(0).content_key,
                "なまえ");
      EXPECT_EQ(learning_segments.segment(1).candidate(0).content_value,
                "名前");
      EXPECT_EQ(learning_segments.segment(1).candidate(0).lid, 0);
      EXPECT_EQ(learning_segments.segment(1).candidate(0).rid, 0);
      EXPECT_EQ(learning_segments.segment(1).segment_type(),
                Segment::FIXED_VALUE);

      EXPECT_EQ(learning_segments.segment(2).key(), "なかのです");
      EXPECT_EQ(learning_segments.segment(2).candidate(0).key, "なかのです");
      EXPECT_EQ(learning_segments.segment(2).candidate(0).value, "中野です");
      EXPECT_EQ(learning_segments.segment(2).candidate(0).content_key,
                "なかの");
      EXPECT_EQ(learning_segments.segment(2).candidate(0).content_value,
                "中野");
      EXPECT_EQ(learning_segments.segment(2).candidate(0).lid, 20);
      EXPECT_EQ(learning_segments.segment(2).candidate(0).rid, 20);
      EXPECT_EQ(learning_segments.segment(2).segment_type(),
                Segment::FIXED_VALUE);
    }

    rewriter->Finish(default_mobile_convreq, segments);
  }

  {
    // Inner segment boundary with size 1 may have better information.
    segments.Clear();
    InitSegments(&segments, 1, 2);
    constexpr absl::string_view kKey = "わたしの";
    constexpr absl::string_view kValue = "私の";
    segments.mutable_segment(0)->set_key(kKey);
    converter::Candidate* candidate =
        segments.mutable_segment(0)->mutable_candidate(1);

    candidate->value = kValue;
    candidate->content_value = kValue;
    candidate->key = kKey;
    candidate->content_key = kKey;
    // "わたしの, 私の", "わたし, 私"
    candidate->inner_segment_boundary = converter::BuildInnerSegmentBoundary(
        {{12, 6, 9, 3}}, candidate->key, candidate->value);
    candidate->lid = 10;
    candidate->rid = 10;

    segments.mutable_segment(0)->move_candidate(1, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);

    const ConversionRequest default_mobile_convreq = CreateConversionRequest();
    {
      const Segments learning_segments = UserSegmentHistoryRewriterTestPeer::
          MakeLearningSegmentsFromInnerSegments(default_mobile_convreq,
                                                segments);
      EXPECT_EQ(learning_segments.segments_size(), 1);
      EXPECT_EQ(learning_segments.segment(0).key(), "わたしの");
      EXPECT_EQ(learning_segments.segment(0).candidate(0).key, "わたしの");
      EXPECT_EQ(learning_segments.segment(0).candidate(0).value, "私の");
      EXPECT_EQ(learning_segments.segment(0).candidate(0).content_key,
                "わたし");
      EXPECT_EQ(learning_segments.segment(0).candidate(0).content_value, "私");
      EXPECT_EQ(learning_segments.segment(0).candidate(0).lid, 10);
      EXPECT_EQ(learning_segments.segment(0).candidate(0).rid, 10);
      EXPECT_EQ(learning_segments.segment(0).segment_type(),
                Segment::FIXED_VALUE);
    }

    rewriter->Finish(default_mobile_convreq, segments);
  }

  {
    segments.Clear();
    InitSegments(&segments, 1, 2);
    segments.mutable_segment(0)->set_key("なかの");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->mutable_candidate(0);
    candidate->value = "中埜";
    candidate->content_value = "中埜";
    candidate->content_key = "なかの";
    candidate->content_key = "なかの";

    candidate = segments.mutable_segment(0)->mutable_candidate(1);
    candidate->value = "中野";
    candidate->content_value = "中野";
    candidate->content_key = "なかの";
    candidate->content_key = "なかの";

    const ConversionRequest default_mobile_convreq = CreateConversionRequest();
    EXPECT_TRUE(rewriter->Rewrite(default_mobile_convreq, &segments));
    EXPECT_EQ(segments.segment(0).candidate(0).value, "中野");
  }
}

Segments LearnedChoice(uint64_t id, int index = 2, bool rerank = true) {
  Segments segs;
  InitSegments(&segs, 1);
  Segment* s = segs.mutable_segment(0);
  s->move_candidate(index, 0);
  if (rerank) {
    s->mutable_candidate(0)->attributes |= converter::Attribute::RERANKED;
  }
  s->set_segment_type(Segment::FIXED_VALUE);
  segs.set_revert_id(id);
  return segs;
}

std::string FirstChoice(UserSegmentHistoryRewriter& rewriter,
                        const ConversionRequest& request) {
  Segments segs;
  InitSegments(&segs, 1);
  rewriter.Rewrite(request, &segs);
  return segs.segment(0).candidate(0).value;
}

TEST_F(UserSegmentHistoryRewriterTest, RevertingRepeatPreservesOldPreference) {
  auto r = CreateUserSegmentHistoryRewriter();
  const ConversionRequest request = CreateConversionRequest();
  r->Finish(request, LearnedChoice(1));
  ASSERT_EQ(FirstChoice(*r, request), "candidate2");
  for (bool rerank : {false, true}) {
    const Segments later = LearnedChoice(rerank ? 3 : 2, 2, rerank);
    r->Finish(request, later);
    r->Revert(later);
    EXPECT_EQ(FirstChoice(*r, request), "candidate2");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, ClearInvalidatesExternalRollback) {
  auto r = CreateUserSegmentHistoryRewriter();
  const ConversionRequest request = CreateConversionRequest();
  for (bool clear_all : {true, false}) {
    r->Finish(request, LearnedChoice(1));
    const Segments external = LearnedChoice(2);
    r->Finish(CreateReversibleExternalConversionRequest(), external);
    if (clear_all) {
      r->Clear();
    } else {
      ASSERT_TRUE(r->ClearHistoryEntry(external, 0, 0));
    }
    ASSERT_EQ(FirstChoice(*r, request), "candidate0");
    r->Revert(external);
    EXPECT_EQ(FirstChoice(*r, request), "candidate0");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, NoReplayAfterClearOrCompletedRevert) {
  auto r = CreateUserSegmentHistoryRewriter();
  const ConversionRequest request = CreateConversionRequest();
  for (bool clear_all : {false, true}) {
    r->Clear();
    const Segments old = LearnedChoice(10);
    r->Finish(request, old);
    if (clear_all) {
      r->Clear();
    } else {
      r->Revert(old);
    }
    ASSERT_EQ(FirstChoice(*r, request), "candidate0");
    r->Finish(request, LearnedChoice(11));
    r->Revert(old);
    EXPECT_EQ(FirstChoice(*r, request), "candidate2");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, OlderUndoCannotDeleteLaterChoice) {
  auto r = CreateUserSegmentHistoryRewriter();
  const ConversionRequest request = CreateConversionRequest();
  for (bool discard : {false, true}) {
    r->Clear();
    const Segments old = LearnedChoice(101);
    const Segments latest = LearnedChoice(102);
    r->Finish(request, old);
    r->Finish(request, latest);
    if (discard) r->DiscardRevert(latest);
    r->Revert(old);
    EXPECT_EQ(FirstChoice(*r, request), "candidate2");
  }
}

TEST_F(UserSegmentHistoryRewriterTest, ReadOnlyDoesNotApplyPartialRevert) {
  auto r = CreateUserSegmentHistoryRewriter();
  const ConversionRequest request = CreateConversionRequest();
  const Segments commit = LearnedChoice(82);
  r->Finish(request, commit);
  r->Revert(commit);
  config::Config config = request.config();
  config.set_history_learning_level(Config::READ_ONLY);
  const ConversionRequest read = ConversionRequestBuilder()
                                     .SetConfig(config)
                                     .Build();
  EXPECT_EQ(FirstChoice(*r, read), "candidate2");
  EXPECT_EQ(FirstChoice(*r, request), "candidate0");
}

TEST_F(UserSegmentHistoryRewriterTest, WholeCommitIsFinalBeforeAnotherInput) {
  auto r = CreateUserSegmentHistoryRewriter();
  const ConversionRequest request = CreateConversionRequest();
  UserSegmentHistoryRewriterTestPeer peer(*r);
  const Segments commit = LearnedChoice(1);
  r->Finish(request, commit);
  ASSERT_EQ(FirstChoice(*r, request), "candidate2");
  r->RevertCommit(commit);
  // No other session, Rewrite or finalizer must be needed before shutdown.
  EXPECT_EQ(peer.storage_()->used_size(), 0);
  EXPECT_EQ(peer.revert_cache_().LookupWithoutInsert(1), nullptr);
  r.reset();
  r = CreateUserSegmentHistoryRewriter();
  commands::Context context;
  context.set_preceding_text("candidate2");
  const auto same_prefix = ConversionRequestBuilder()
                               .SetConfig(request.config())
                               .SetContext(context)
                               .Build();
  EXPECT_EQ(FirstChoice(*r, same_prefix), "candidate0");
}

TEST_F(UserSegmentHistoryRewriterTest, NestedRollbacksUnwindInReverseOrder) {
  auto r = CreateUserSegmentHistoryRewriter();
  const ConversionRequest request = CreateConversionRequest();
  const auto external = CreateReversibleExternalConversionRequest();
  const Segments a = LearnedChoice(112), b = LearnedChoice(113);
  r->Finish(external, a);
  r->Finish(external, b);
  r->Revert(b);
  ASSERT_EQ(FirstChoice(*r, request), "candidate2");
  r->Revert(a);
  EXPECT_EQ(FirstChoice(*r, request), "candidate0");
}

TEST_F(UserSegmentHistoryRewriterTest, ClearedPendingEditCannotDeleteNewData) {
  auto r = CreateUserSegmentHistoryRewriter();
  const ConversionRequest request = CreateConversionRequest();
  const Segments old = LearnedChoice(7);
  r->Finish(request, old);
  r->Revert(old);
  r->Clear();
  r->Finish(request, LearnedChoice(8));
  r->RevertCommit(old);
  EXPECT_EQ(FirstChoice(*r, request), "candidate2");
}

TEST_F(UserSegmentHistoryRewriterTest, PartialEditSurvivesReconstruction) {
  const ConversionRequest request = CreateConversionRequest();
  auto r = CreateUserSegmentHistoryRewriter();
  const Segments old = LearnedChoice(81);
  r->Finish(request, old);
  r->Revert(old);
  r.reset();
  r = CreateUserSegmentHistoryRewriter();
  EXPECT_EQ(FirstChoice(*r, request), "candidate0");
}

TEST_F(UserSegmentHistoryRewriterTest, PasswordCannotResolveOrLearnEdit) {
  const ConversionRequest request = CreateConversionRequest();
  auto r = CreateUserSegmentHistoryRewriter();
  const Segments old = LearnedChoice(91);
  r->Finish(request, old);
  r->Revert(old);
  commands::Context context;
  context.set_input_field_type(commands::Context::PASSWORD);
  context.set_preceding_text("candidate2");
  const auto password = ConversionRequestBuilder()
                            .SetConfig(request.config())
                            .SetContext(context)
                            .Build();
  r->Finish(password, LearnedChoice(92, 3));
  EXPECT_EQ(FirstChoice(*r, password), "candidate0");
  EXPECT_EQ(FirstChoice(*r, request), "candidate0");
}

TEST_F(UserSegmentHistoryRewriterTest, Revert) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());

  {
    InitSegments(&segments, 1, 2);
    segments.mutable_segment(0)->set_key("abc");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->mutable_candidate(1);
    candidate->value = "ａｂｃ";
    candidate->content_value = "ａｂｃ";
    candidate->content_key = "abc";
    segments.mutable_segment(0)->move_candidate(1, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    const ConversionRequest convreq = CreateConversionRequest();
    segments.set_revert_id(10);
    rewriter->Finish(convreq, segments);
  }

  rewriter->Revert(segments);

  {
    segments.Clear();
    InitSegments(&segments, 1, 2);
    segments.mutable_segment(0)->set_key("abc");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->mutable_candidate(1);
    candidate->value = "ａｂｃ";
    candidate->content_value = "ａｂｃ";
    candidate->content_key = "abc";
    candidate->content_key = "abc";
    const ConversionRequest convreq = CreateConversionRequest();
    EXPECT_FALSE(rewriter->Rewrite(convreq, &segments));
  }
}

TEST_F(UserSegmentHistoryRewriterTest,
       RevertExternalLearningRestoresRawStorageExactly) {
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  const ConversionRequest normal_request = CreateConversionRequest();
  const ConversionRequest external_request =
      CreateReversibleExternalConversionRequest();

  UserSegmentHistoryRewriterTestPeer peer(*rewriter);
  auto snapshot_storage = [&]() {
    storage::LruStorage* storage = peer.storage_().get();
    CHECK(storage != nullptr);

    // Compare logical segment.db state only. Timestamps and LRU ordering are
    // intentionally ignored because restoring a previous value may touch it.
    std::vector<std::pair<uint64_t, std::string>> snapshot;
    snapshot.reserve(storage->used_size());
    for (size_t i = 0; i < storage->used_size(); ++i) {
      uint64_t fingerprint = 0;
      std::string value;
      uint32_t last_access_time = 0;
      storage->Read(i, &fingerprint, &value, &last_access_time);
      snapshot.emplace_back(fingerprint, std::move(value));
    }
    std::sort(snapshot.begin(), snapshot.end());
    return snapshot;
  };

  Segments segments;
  InitSegments(&segments, 1, 3);
  segments.mutable_segment(0)->set_key("abc");
  segments.mutable_segment(0)->move_candidate(1, 0);
  segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  segments.set_revert_id(20);
  rewriter->Finish(normal_request, segments);

  const auto before_external = snapshot_storage();
  ASSERT_FALSE(before_external.empty());

  InitSegments(&segments, 1, 3);
  segments.mutable_segment(0)->set_key("abc");
  segments.mutable_segment(0)->move_candidate(2, 0);
  segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  segments.set_revert_id(21);
  rewriter->Finish(external_request, segments);
  const Segments external_commit = segments;

  const auto after_external = snapshot_storage();
  EXPECT_NE(after_external, before_external);

  rewriter->Revert(external_commit);

  const auto after_revert = snapshot_storage();
  EXPECT_EQ(after_revert, before_external);
}

TEST_F(UserSegmentHistoryRewriterTest,
       DiscardExternalRevertKeepsLearnedRawStorage) {
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  const ConversionRequest external_request =
      CreateReversibleExternalConversionRequest();

  UserSegmentHistoryRewriterTestPeer peer(*rewriter);
  auto snapshot_storage = [&]() {
    storage::LruStorage* storage = peer.storage_().get();
    CHECK(storage != nullptr);
    std::vector<std::pair<uint64_t, std::string>> snapshot;
    snapshot.reserve(storage->used_size());
    for (size_t i = 0; i < storage->used_size(); ++i) {
      uint64_t fingerprint = 0;
      std::string value;
      uint32_t last_access_time = 0;
      storage->Read(i, &fingerprint, &value, &last_access_time);
      snapshot.emplace_back(fingerprint, std::move(value));
    }
    std::sort(snapshot.begin(), snapshot.end());
    return snapshot;
  };

  Segments segments;
  InitSegments(&segments, 1, 3);
  segments.mutable_segment(0)->set_key("abc");
  segments.mutable_segment(0)->move_candidate(2, 0);
  segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  segments.set_revert_id(31);
  rewriter->Finish(external_request, segments);

  const auto learned = snapshot_storage();
  ASSERT_FALSE(learned.empty());

  rewriter->DiscardRevert(segments);
  rewriter->Revert(segments);

  EXPECT_EQ(snapshot_storage(), learned);
}

TEST_F(UserSegmentHistoryRewriterTest,
       ClearHistoryEntryContentFeatureAndUnlearnedIndex) {
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  rewriter->Clear();
  const ConversionRequest convreq = CreateConversionRequest();

  // Learn candidate2 on segment0.
  {
    Segments segments;
    InitSegments(&segments, 1);
    segments.mutable_segment(0)->move_candidate(2, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
  }

  // Verify candidate2 is reranked to top.
  {
    Segments segments;
    InitSegments(&segments, 1);
    EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
  }

  // Clearing an unlearned non-zero candidate_index (1) must not delete
  // candidate2's history.
  {
    Segments segments;
    InitSegments(&segments, 1);
    EXPECT_FALSE(rewriter->ClearHistoryEntry(segments, 0, 1));
  }
  {
    Segments segments;
    InitSegments(&segments, 1);
    EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate2");
  }

  // Clearing candidate_index 2 on un-reranked segments deletes candidate2's
  // history entry.
  {
    Segments segments;
    InitSegments(&segments, 1);
    EXPECT_TRUE(rewriter->ClearHistoryEntry(segments, 0, 2));
  }
  {
    Segments segments;
    InitSegments(&segments, 1);
    EXPECT_FALSE(rewriter->Rewrite(convreq, &segments));
    EXPECT_EQ(segments.segment(0).candidate(0).value, "candidate0");
  }

  // When candidate.key == candidate.content_key != segment.key() and
  // candidate.value != candidate.content_value, ClearHistoryEntry must also
  // delete the (content_key, content_value) feature entry.
  {
    Segments segments;
    Segment* seg = segments.add_segment();
    seg->set_key("はしる");
    seg->set_segment_type(Segment::FIXED_VALUE);
    converter::Candidate* c0 = seg->add_candidate();
    c0->key = "はし";
    c0->content_key = "はし";
    c0->value = "走る";
    c0->content_value = "走";
    c0->attributes |=
        converter::Attribute::RERANKED | converter::Attribute::BEST_CANDIDATE;
    rewriter->Finish(convreq, segments);

    // Trigger key for "はし" so Rewrite() inspects stem candidates.
    Segments stem_learn;
    Segment* stem_seg = stem_learn.add_segment();
    stem_seg->set_key("はし");
    stem_seg->set_segment_type(Segment::FIXED_VALUE);
    converter::Candidate* s0 = stem_seg->add_candidate();
    s0->key = "はし";
    s0->content_key = "はし";
    s0->value = "端";
    s0->content_value = "端";
    s0->attributes |=
        converter::Attribute::RERANKED | converter::Attribute::BEST_CANDIDATE;
    rewriter->Finish(convreq, stem_learn);

    EXPECT_TRUE(rewriter->ClearHistoryEntry(segments, 0, 0));

    Segments query;
    Segment* qseg = query.add_segment();
    qseg->set_key("はし");
    converter::Candidate* qc0 = qseg->add_candidate();
    qc0->key = "はし";
    qc0->content_key = "はし";
    qc0->value = "橋";
    qc0->content_value = "橋";
    qc0->attributes |= converter::Attribute::BEST_CANDIDATE;
    converter::Candidate* qc1 = qseg->add_candidate();
    qc1->key = "はし";
    qc1->content_key = "はし";
    qc1->value = "走";
    qc1->content_value = "走";
    EXPECT_FALSE(rewriter->Rewrite(convreq, &query));
    EXPECT_EQ(query.segment(0).candidate(0).value, "橋");
  }
}

TEST_F(UserSegmentHistoryRewriterTest,
       ClearHistoryEntryMetaOnlyAndOutOfBounds) {
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  rewriter->Clear();

  Segments segments;
  EXPECT_FALSE(rewriter->ClearHistoryEntry(segments, 0, 0));

  // Two segments that each have meta candidates only (0 regular candidates).
  for (int s = 0; s < 2; ++s) {
    Segment* seg = segments.add_segment();
    seg->set_key("あいう");
    for (int m = 0; m < transliteration::NUM_T13N_TYPES; ++m) {
      converter::Candidate* mc = seg->add_meta_candidate();
      mc->key = "あいう";
      mc->content_key = "あいう";
      mc->value = absl::StrCat("meta", m);
      mc->content_value = mc->value;
    }
    ASSERT_EQ(seg->candidates_size(), 0);
  }

  // Negative meta-candidate index on a segment with 0 regular candidates must
  // not read candidates_[0] or neighbor candidates_[0] out of bounds.
  EXPECT_FALSE(rewriter->ClearHistoryEntry(segments, 0, -1));
  EXPECT_FALSE(rewriter->ClearHistoryEntry(segments, 1, -1));

  // Out-of-range segment and candidate indices return false safely.
  EXPECT_FALSE(rewriter->ClearHistoryEntry(segments, 0, 0));
  EXPECT_FALSE(rewriter->ClearHistoryEntry(
      segments, 0, -static_cast<int>(transliteration::NUM_T13N_TYPES) - 1));
  EXPECT_FALSE(rewriter->ClearHistoryEntry(segments, 2, -1));
  EXPECT_FALSE(rewriter->ClearHistoryEntry(
      segments, 0, std::numeric_limits<int>::min()));
}

TEST_F(UserSegmentHistoryRewriterTest,
       ClearHistoryEntryIgnoresEmptyFeatureKeys) {
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  rewriter->Clear();
  const ConversionRequest convreq = CreateConversionRequest();

  // Learn a candidate with an empty content_key so InsertTriggerKey stores an
  // entry under "".
  {
    Segments learned;
    Segment* seg = learned.add_segment();
    seg->set_key("あ");
    seg->set_segment_type(Segment::FIXED_VALUE);
    converter::Candidate* c0 = seg->add_candidate();
    c0->key = "あ";
    c0->content_key = "";
    c0->value = "亜";
    c0->content_value = "";
    c0->attributes |=
        converter::Attribute::RERANKED | converter::Attribute::BEST_CANDIDATE;
    rewriter->Finish(convreq, learned);
  }

  // Clearing an unrelated unlearned candidate produces empty sentinel keys from
  // neighbor FeatureKey methods; DeleteEntry must ignore empty keys rather than
  // deleting the unrelated "" entry and returning true.
  Segments unlearned;
  InitSegments(&unlearned, 1);
  EXPECT_FALSE(rewriter->ClearHistoryEntry(unlearned, 0, 0));
}

TEST_F(UserSegmentHistoryRewriterTest, UnopenedStorageReloadAndOperations) {
  const ConversionRequest convreq = CreateConversionRequest();

  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  rewriter->Clear();

  // Populate revert_cache_ while storage is valid.
  Segments learned_segments;
  InitSegments(&learned_segments, 1);
  learned_segments.set_revert_id(1);
  learned_segments.mutable_segment(0)->move_candidate(2, 0);
  learned_segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
      converter::Attribute::RERANKED;
  learned_segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
  rewriter->Finish(convreq, learned_segments);

  Segments query_segments;
  InitSegments(&query_segments, 1);

  {
    // Release the mapping before replacing the file on Windows. The
    // fixture owns a temporary profile for this test.
    UserSegmentHistoryRewriterTestPeer peer(*rewriter);
    ASSERT_NE(peer.storage_(), nullptr);
    ASSERT_NE(peer.revert_cache_().LookupWithoutInsert(1), nullptr);
    peer.storage_()->Close();
    const std::string path =
        FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(), "segment.db");
    ASSERT_OK(FileUtil::UnlinkIfExists(path));
    ASSERT_OK(FileUtil::CreateDirectory(path));

    // Repeated Reload() calls and operations with null storage_ must not crash.
    EXPECT_FALSE(rewriter->Reload());
    EXPECT_EQ(peer.revert_cache_().LookupWithoutInsert(1), nullptr);
    EXPECT_FALSE(rewriter->Reload());
    rewriter->Revert(learned_segments);
    EXPECT_FALSE(rewriter->ClearHistoryEntry(learned_segments, 0, 0));
    rewriter->Finish(convreq, learned_segments);
    EXPECT_FALSE(rewriter->Rewrite(convreq, &query_segments));
    rewriter->Clear();

    // Constructing a new rewriter while segment.db cannot be opened must also
    // survive subsequent Reload() and history operations.
    std::unique_ptr<UserSegmentHistoryRewriter> unopened_rewriter(
        CreateUserSegmentHistoryRewriter());
    EXPECT_FALSE(unopened_rewriter->Reload());
    EXPECT_FALSE(unopened_rewriter->ClearHistoryEntry(query_segments, 0, 0));
    unopened_rewriter->Revert(learned_segments);
    unopened_rewriter->Clear();
    ASSERT_OK(FileUtil::RemoveDirectory(path));
  }

  // Verify Reload() recovers
  // storage_ cleanly and accepts new history writes.
  EXPECT_TRUE(rewriter->Reload());
  rewriter->Clear();
  rewriter->Finish(convreq, learned_segments);
  EXPECT_TRUE(rewriter->Rewrite(convreq, &query_segments));
  EXPECT_EQ(query_segments.segment(0).candidate(0).value, "candidate2");
}

}  // namespace
TEST_F(UserSegmentHistoryRewriterTest,
       WidthInvariantHistoryMatchingPreservesInnerSegmentBoundary) {
  Segments segments;
  std::unique_ptr<UserSegmentHistoryRewriter> rewriter(
      CreateUserSegmentHistoryRewriter());
  rewriter->Clear();

  const ConversionRequest convreq = CreateConversionRequest();

  // Learn "２日" (full-width) for "ふつか".
  {
    InitSegments(&segments, 1, 2);
    segments.mutable_segment(0)->set_key("ふつか");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->mutable_candidate(1);
    candidate->key = "ふつか";
    candidate->content_key = "ふつか";
    candidate->value = "２日";
    candidate->content_value = "２日";
    segments.mutable_segment(0)->move_candidate(1, 0);
    segments.mutable_segment(0)->mutable_candidate(0)->attributes |=
        converter::Attribute::RERANKED;
    segments.mutable_segment(0)->set_segment_type(Segment::FIXED_VALUE);
    rewriter->Finish(convreq, segments);
  }

  // Rewrite a segment where "2日" (half-width) has an inner_segment_boundary.
  // USHR matches width-invariantly and promotes "2日" to top, without modifying
  // its value or boundary (normalization is deferred to VariantsRewriter).
  {
    segments.Clear();
    InitSegments(&segments, 1, 2);
    segments.mutable_segment(0)->set_key("ふつか");
    converter::Candidate* candidate =
        segments.mutable_segment(0)->mutable_candidate(1);
    candidate->key = "ふつか";
    candidate->content_key = "ふつか";
    candidate->value = "2日";
    candidate->content_value = "2日";
    candidate->inner_segment_boundary = converter::BuildInnerSegmentBoundary(
        {{strlen("ふつか"), strlen("2日"), strlen("ふつか"), strlen("2日")}},
        candidate->key, candidate->value);

    EXPECT_TRUE(rewriter->Rewrite(convreq, &segments));
    const converter::Candidate& top = segments.segment(0).candidate(0);
    EXPECT_EQ(top.value, "2日");
    EXPECT_EQ(top.content_value, "2日");
    EXPECT_EQ(top.inner_segment_boundary,
              converter::BuildInnerSegmentBoundary(
                  {{strlen("ふつか"), strlen("2日"), strlen("ふつか"),
                    strlen("2日")}},
                  "ふつか", "2日"));
  }
}

}  // namespace mozc

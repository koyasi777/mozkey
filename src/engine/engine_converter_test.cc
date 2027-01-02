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

// Tests for session converter.
//
// Note that we have a lot of tests which assume that the converter fills
// T13Ns. If you want to add test case related to T13Ns, please make sure
// you set T13Ns to the result for a mock converter.

#include "engine/engine_converter.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/log/check.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/util.h"
#include "composer/composer.h"
#include "composer/table.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/converter_mock.h"
#include "converter/inner_segment.h"
#include "converter/segments.h"
#include "converter/segments_matchers.h"
#include "data_manager/testing/mock_data_manager.h"
#include "engine/candidate_list.h"
#include "engine/engine_converter_interface.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "request/request_test_util.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/testing_util.h"
#include "transliteration/transliteration.h"

namespace mozc {
namespace engine {
namespace {

using ::mozc::commands::Context;
using ::mozc::commands::Request;
using ::mozc::config::Config;
using ::testing::_;
using ::testing::DoAll;
using ::testing::Eq;
using ::testing::Mock;
using ::testing::Pointee;
using ::testing::Property;
using ::testing::Return;
using ::testing::SaveArgPointee;
using ::testing::SetArgPointee;

constexpr char kChars_Aiueo[] = "あいうえお";
constexpr char kChars_Mo[] = "も";
constexpr char kChars_Mozuku[] = "もずく";
constexpr char kChars_Mozukusu[] = "もずくす";
constexpr char kChars_Momonga[] = "ももんが";
}  // namespace

void AddSegmentWithSingleCandidate(Segments* segments, absl::string_view key,
                                   absl::string_view value) {
  Segment* seg = segments->add_segment();
  seg->set_key(key);
  converter::Candidate* cand = seg->add_candidate();
  cand->key.assign(key.data(), key.size());
  cand->content_key = cand->key;
  cand->value.assign(value.data(), value.size());
  cand->content_value = cand->value;
}

class EngineConverterTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    config_ = std::make_shared<Config>();
    config_->set_use_cascading_window(true);
    request_ = std::make_shared<Request>();

    table_ = std::make_shared<composer::Table>();
    table_->InitializeWithRequestAndConfig(*request_, *config_);
    composer_ =
        std::make_unique<composer::Composer>(table_, *request_, *config_);
  }

  void TearDown() override {
    table_.reset();
    composer_.reset();
  }

  static void GetSegments(const EngineConverter& converter, Segments* dest) {
    CHECK(dest);
    *dest = converter.segments_;
  }

  static const Segments& GetSegments(const EngineConverter& converter) {
    return converter.segments_;
  }

  static void SetSegments(const Segments& src, EngineConverter* converter) {
    CHECK(converter);
    converter->segments_ = src;
  }

  static const commands::Result& GetResult(const EngineConverter& converter) {
    return converter.result_;
  }

  static const CandidateList& GetCandidateList(
      const EngineConverter& converter) {
    return converter.candidate_list_;
  }

  static EngineConverterInterface::State GetState(
      const EngineConverter& converter) {
    return converter.state_;
  }

  static void SetState(EngineConverterInterface::State state,
                       EngineConverter* converter) {
    converter->state_ = state;
  }

  static size_t GetSegmentIndex(const EngineConverter& converter) {
    return converter.segment_index_;
  }

  static size_t GetExternalLearningRevertHandleCount(
      const EngineConverter& converter) {
    return converter.external_learning_revert_segments_.size();
  }

  static bool IsCandidateListVisible(const EngineConverter& converter) {
    return converter.candidate_list_visible_;
  }

  static const commands::Request& GetRequest(const EngineConverter& converter) {
    return *converter.request_;
  }

  static void GetPreedit(const EngineConverter& converter, size_t index,
                         size_t size, std::string* conversion) {
    converter.GetPreedit(index, size, conversion);
  }

  static void GetConversion(const EngineConverter& converter, size_t index,
                            size_t size, std::string* conversion) {
    converter.GetConversion(index, size, conversion);
  }

  static size_t GetSegmentSpan(const EngineConverter& converter,
                               size_t segment_index) {
    return converter.GetSegmentSpan(segment_index);
  }

  static bool IsFullSentenceCandidateSelected(
      const EngineConverter& converter) {
    return converter.IsFullSentenceCandidateSelected();
  }


  static void AppendCandidateList(ConversionRequest::RequestType request_type,
                                  EngineConverter* converter) {
    ConversionRequest::Options unused_options;
    converter->SetRequestType(request_type, unused_options);
    converter->AppendCandidateList();
  }

  // set result for "あいうえお"
  static void SetAiueo(Segments* segments) {
    segments->Clear();
    Segment* segment;
    converter::Candidate* candidate;

    segment = segments->add_segment();
    segment->set_key("あいうえお");
    candidate = segment->add_candidate();
    candidate->key = "あいうえお";
    candidate->content_key = candidate->key;
    candidate->value = candidate->key;
    candidate->content_value = candidate->value;
    candidate = segment->add_candidate();
    candidate->key = "あいうえお";
    candidate->content_key = candidate->key;
    candidate->value = "アイウエオ";
    candidate->content_value = candidate->value;
  }

  // set result for "かまぼこのいんぼう"
  static void SetKamaboko(Segments* segments) {
    Segment* segment;
    converter::Candidate* candidate;

    segments->Clear();
    segment = segments->add_segment();

    segment->set_key("かまぼこの");
    candidate = segment->add_candidate();
    candidate->key = "かまぼこの";
    candidate->content_key = candidate->key;
    candidate->value = "かまぼこの";
    candidate->content_value = candidate->value;
    candidate = segment->add_candidate();
    candidate->key = "かまぼこの";
    candidate->content_key = candidate->key;
    candidate->value = "カマボコの";
    candidate->content_value = candidate->value;
    segment = segments->add_segment();
    segment->set_key("いんぼう");
    candidate = segment->add_candidate();
    candidate->key = "いんぼう";
    candidate->content_key = candidate->key;
    candidate->value = "陰謀";
    candidate->content_value = candidate->value;
    candidate = segment->add_candidate();
    candidate->key = "いんぼう";
    candidate->content_key = candidate->key;
    candidate->value = "印房";
    candidate->content_value = candidate->value;

    // Set dummy T13Ns
    std::vector<converter::Candidate>* meta_candidates =
        segment->mutable_meta_candidates();
    meta_candidates->resize(transliteration::NUM_T13N_TYPES);
    for (size_t i = 0; i < transliteration::NUM_T13N_TYPES; ++i) {
      meta_candidates->at(i).value = segment->key();
      meta_candidates->at(i).content_value = segment->key();
      meta_candidates->at(i).content_key = segment->key();
    }
  }

  // set T13N candidates to segments using composer
  static void FillT13Ns(Segments* segments,
                        const composer::Composer* composer) {
    size_t composition_pos = 0;
    for (Segment& segment : segments->conversion_segments()) {
      const size_t composition_len = Util::CharsLen(segment.key());
      std::vector<std::string> t13ns;
      composer->GetSubTransliterations(composition_pos, composition_len,
                                       &t13ns);
      std::vector<converter::Candidate>* meta_candidates =
          segment.mutable_meta_candidates();
      meta_candidates->resize(transliteration::NUM_T13N_TYPES);
      for (size_t j = 0; j < transliteration::NUM_T13N_TYPES; ++j) {
        meta_candidates->at(j).value = t13ns[j];
        meta_candidates->at(j).content_value = t13ns[j];
        meta_candidates->at(j).key = segment.key();
        meta_candidates->at(j).content_key = segment.key();
      }
      composition_pos += composition_len;
    }
  }

  // Sets the result for "like"
  void SetLike(Segments* segments) {
    composer_->InsertCharacterKeyAndPreedit("li", "ぃ");
    composer_->InsertCharacterKeyAndPreedit("ke", "け");

    Segment* segment;
    converter::Candidate* candidate;

    segments->Clear();
    segment = segments->add_segment();

    segment->set_key("ぃ");
    candidate = segment->add_candidate();
    candidate->value = "ぃ";

    candidate = segment->add_candidate();
    candidate->value = "ィ";

    segment = segments->add_segment();
    segment->set_key("け");
    candidate = segment->add_candidate();
    candidate->value = "家";
    candidate = segment->add_candidate();
    candidate->value = "け";

    FillT13Ns(segments, composer_.get());
  }

  static Segments GetSegmentsTest() {
    Segments segments;
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("てすと");
    candidate = segment->add_candidate();
    candidate->value = "テスト";
    candidate->key = "てすと";
    candidate->content_key = "てすと";
    return segments;
  }

  static void InsertASCIISequence(absl::string_view text,
                                  composer::Composer* composer) {
    for (size_t i = 0; i < text.size(); ++i) {
      commands::KeyEvent key;
      key.set_key_code(text[i]);
      composer->InsertCharacterKeyEvent(key);
    }
  }

  static void ExpectSameEngineConverter(const EngineConverter& lhs,
                                        const EngineConverter& rhs) {
    EXPECT_EQ(lhs.IsActive(), rhs.IsActive());
    EXPECT_EQ(IsCandidateListVisible(lhs), IsCandidateListVisible(rhs));
    EXPECT_EQ(GetSegmentIndex(lhs), GetSegmentIndex(rhs));

    EXPECT_EQ(lhs.conversion_preferences().use_history,
              rhs.conversion_preferences().use_history);
    EXPECT_EQ(IsCandidateListVisible(lhs), IsCandidateListVisible(rhs));

    Segments segments_lhs, segments_rhs;
    GetSegments(lhs, &segments_lhs);
    GetSegments(rhs, &segments_rhs);
    EXPECT_EQ(segments_lhs.segments_size(), segments_rhs.segments_size());
    for (size_t i = 0; i < segments_lhs.segments_size(); ++i) {
      const Segment& segment_lhs = segments_lhs.segment(i);
      const Segment& segment_rhs = segments_rhs.segment(i);
      EXPECT_EQ(segment_lhs.key(), segment_rhs.key()) << " i=" << i;
      EXPECT_EQ(segment_lhs.segment_type(), segment_rhs.segment_type())
          << " i=" << i;
      EXPECT_EQ(segment_lhs.candidates_size(), segment_rhs.candidates_size());
    }

    const CandidateList& candidate_list_lhs = GetCandidateList(lhs);
    const CandidateList& candidate_list_rhs = GetCandidateList(rhs);
    EXPECT_EQ(candidate_list_lhs.name(), candidate_list_rhs.name());
    EXPECT_EQ(candidate_list_lhs.page_size(), candidate_list_rhs.page_size());
    EXPECT_EQ(candidate_list_lhs.size(), candidate_list_rhs.size());
    EXPECT_EQ(candidate_list_lhs.last_index(), candidate_list_rhs.last_index());
    EXPECT_EQ(candidate_list_lhs.focused_id(), candidate_list_rhs.focused_id());
    EXPECT_EQ(candidate_list_lhs.focused_index(),
              candidate_list_rhs.focused_index());
    EXPECT_EQ(candidate_list_lhs.focused(), candidate_list_rhs.focused());

    for (int i = 0; i < candidate_list_lhs.size(); ++i) {
      const Candidate& candidate_lhs = candidate_list_lhs.candidate(i);
      const Candidate& candidate_rhs = candidate_list_rhs.candidate(i);
      EXPECT_EQ(candidate_lhs.id(), candidate_rhs.id());
      EXPECT_EQ(candidate_lhs.attributes(), candidate_rhs.attributes());
      EXPECT_EQ(candidate_lhs.HasSubcandidateList(),
                candidate_rhs.HasSubcandidateList());
      if (candidate_lhs.HasSubcandidateList()) {
        EXPECT_EQ(candidate_lhs.subcandidate_list().size(),
                  candidate_rhs.subcandidate_list().size());
      }
    }

    EXPECT_PROTO_EQ(GetResult(lhs), GetResult(rhs));
    EXPECT_PROTO_EQ(GetRequest(lhs), GetRequest(rhs));
  }

  static ::testing::AssertionResult ExpectSelectedCandidateIndices(
      const char*, const char*, const EngineConverter& converter,
      absl::Span<const int> expected) {
    absl::Span<const int> actual = converter.selected_candidate_indices_;

    if (expected.size() != actual.size()) {
      return ::testing::AssertionFailure()
             << "Indices size mismatch.\n"
             << "Expected: " << expected.size() << "\n"
             << "Actual:   " << actual.size();
    }

    for (size_t i = 0; i < expected.size(); ++i) {
      if (expected[i] != actual[i]) {
        return ::testing::AssertionFailure()
               << "Index mismatch.\n"
               << "Expected: " << expected[i] << "\n"
               << "Actual:   " << actual[i];
      }
    }

    return ::testing::AssertionSuccess();
  }

  static void SetCommandCandidate(Segments* segments, int segment_index,
                                  int candidate_index,
                                  converter::Candidate::Command command) {
    segments->mutable_conversion_segment(segment_index)
        ->mutable_candidate(candidate_index)
        ->attributes |= converter::Attribute::COMMAND_CANDIDATE;
    segments->mutable_conversion_segment(segment_index)
        ->mutable_candidate(candidate_index)
        ->command = command;
  }

  std::unique_ptr<composer::Composer> composer_;
  std::shared_ptr<composer::Table> table_;
  std::shared_ptr<Request> request_;
  std::shared_ptr<Config> config_;

 private:
  const testing::MockDataManager mock_data_manager_;
};

#define EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, indices) \
  EXPECT_PRED_FORMAT2(ExpectSelectedCandidateIndices, converter, indices);

TEST_F(EngineConverterTest,
       ConfirmExternalLearningDiscardsRollbackStateAndCloneDoesNotOwnHandle) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  EXPECT_CALL(*mock_converter,
              LearnExternalConversionResultReversibly(_, "あめ", "雨", _))
      .WillOnce([](const ConversionRequest&, absl::string_view,
                   absl::string_view, Segments* revert_segments) {
        revert_segments->set_revert_id(12345);
        return true;
      });

  const uint64_t revert_id =
      converter.LearnExternalConversionResultReversibly(
          "あめ", "雨", Context::default_instance());
  ASSERT_EQ(revert_id, 12345);
  EXPECT_EQ(GetExternalLearningRevertHandleCount(converter), 1);

  std::unique_ptr<EngineConverter> cloned(converter.Clone());
  EXPECT_EQ(GetExternalLearningRevertHandleCount(*cloned), 0);
  EXPECT_FALSE(cloned->ConfirmExternalConversionLearning(revert_id));

  EXPECT_CALL(*mock_converter, DiscardConversionRevertState(_))
      .WillOnce([](Segments* segments) {
        ASSERT_NE(segments, nullptr);
        EXPECT_EQ(segments->revert_id(), 12345);
        segments->set_revert_id(0);
      });

  EXPECT_TRUE(converter.ConfirmExternalConversionLearning(revert_id));
  EXPECT_EQ(GetExternalLearningRevertHandleCount(converter), 0);
  EXPECT_FALSE(converter.ConfirmExternalConversionLearning(revert_id));
}

TEST_F(EngineConverterTest, DeleteOrSuppressCandidateKeepsMeaningsSeparate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* segment = segments.add_segment();
  segment->set_key("こうしょう");

  converter::Candidate* history_candidate = segment->add_candidate();
  history_candidate->key = "こうしょう";
  history_candidate->content_key = "こうしょう";
  history_candidate->value = "交渉";
  history_candidate->content_value = "交渉";
  history_candidate->attributes |=
      converter::Attribute::USER_SEGMENT_HISTORY_REWRITER;

  converter::Candidate* system_candidate = segment->add_candidate();
  system_candidate->key = "こうしょう";
  system_candidate->content_key = "こうしょう";
  system_candidate->value = "公称";
  system_candidate->content_value = "公称";

  converter::Candidate* user_dictionary_candidate = segment->add_candidate();
  user_dictionary_candidate->key = "こうしょう";
  user_dictionary_candidate->content_key = "こうしょう";
  user_dictionary_candidate->value = "ユーザー辞書";
  user_dictionary_candidate->content_value = "ユーザー辞書";
  user_dictionary_candidate->attributes |= converter::Attribute::USER_DICTIONARY;

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  composer_->InsertCharacterPreedit("こうしょう");
  ASSERT_TRUE(converter.Convert(*composer_));

  using Removal = EngineConverterInterface::CandidateRemoval;
  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, _, _)).Times(0);
  EXPECT_CALL(*mock_converter, AddSuppressionEntry(_, _)).Times(0);
  EXPECT_FALSE(converter.DeleteOrSuppressCandidate(0, Removal::kSuppressOnly));
  EXPECT_FALSE(converter.DeleteOrSuppressCandidate(std::nullopt,
                                                   Removal::kSuppressOnly));
  Mock::VerifyAndClearExpectations(mock_converter.get());

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, 0))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, AddSuppressionEntry(_, _)).Times(0);
  EXPECT_TRUE(converter.DeleteOrSuppressCandidate(0));
  Mock::VerifyAndClearExpectations(&mock_converter);

  // A stale history annotation must not turn a failed history deletion into
  // suppression. The displayed action remains history deletion.
  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, 0))
      .WillOnce(Return(false));
  EXPECT_CALL(*mock_converter, AddSuppressionEntry(_, _)).Times(0);
  EXPECT_FALSE(converter.DeleteOrSuppressCandidate(0));
  Mock::VerifyAndClearExpectations(&mock_converter);

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, 1)).Times(0);
  EXPECT_CALL(*mock_converter, AddSuppressionEntry("こうしょう", "公称"))
      .WillOnce(Return(true));
  EXPECT_TRUE(converter.DeleteOrSuppressCandidate(1));
  Mock::VerifyAndClearExpectations(&mock_converter);

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, 2)).Times(0);
  EXPECT_CALL(*mock_converter,
              AddSuppressionEntry("こうしょう", "ユーザー辞書"))
      .WillOnce(Return(true));
  EXPECT_TRUE(converter.DeleteOrSuppressCandidate(2));
}

TEST_F(EngineConverterTest, CandidateDeleteReproSuppressibleAction) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  Segment* segment = segments.add_segment();
  segment->set_key("こうしょう");
  for (const char* value : {"交渉", "公称"}) {
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = "こうしょう";
    candidate->content_key = candidate->key;
    candidate->value = value;
    candidate->content_value = candidate->value;
  }
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  composer_->InsertCharacterPreedit("こうしょう");
  ASSERT_TRUE(converter.Convert(*composer_));

  // The candidate has no history provenance. A suppression action must not
  // consult or mutate history, even if the lower layer could report success.
  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, 0))
      .Times(0);
  bool suppressed = false;
  EXPECT_CALL(*mock_converter, AddSuppressionEntry("こうしょう", "交渉"))
      .WillOnce([&](absl::string_view, absl::string_view) {
        suppressed = true;
        return true;
      });
  ASSERT_TRUE(converter.DeleteOrSuppressCandidate(0));
  EXPECT_TRUE(suppressed) << "REPRO_SUPPRESSION_ACTION_MISMATCH";
}

TEST_F(EngineConverterTest, CanonicalEnglishCandidateCanBeHidden) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* segment = segments.add_segment();
  segment->set_key("github");
  for (const char* value : {"GitHub", "github"}) {
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = "github";
    candidate->content_key = "github";
    candidate->value = value;
    candidate->content_value = value;
    candidate->attributes |= converter::Attribute::NO_VARIANTS_EXPANSION;
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  composer_->InsertCharacterPreedit("github");
  ASSERT_TRUE(converter.Convert(*composer_));

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, 0)).Times(0);
  EXPECT_CALL(*mock_converter, AddSuppressionEntry("github", "GitHub"))
      .WillOnce(Return(true));
  EXPECT_TRUE(converter.DeleteOrSuppressCandidate(0));
  Mock::VerifyAndClearExpectations(&mock_converter);

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, 1)).Times(0);
  EXPECT_CALL(*mock_converter, AddSuppressionEntry("github", "github"))
      .WillOnce(Return(true));
  EXPECT_TRUE(converter.DeleteOrSuppressCandidate(1));
}

TEST_F(EngineConverterTest,
       DeleteOrSuppressCandidateRefusesLastRegularCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* segment = segments.add_segment();
  segment->set_key("ただひとつ");
  converter::Candidate* candidate = segment->add_candidate();
  candidate->key = "ただひとつ";
  candidate->content_key = "ただひとつ";
  candidate->value = "唯一";
  candidate->content_value = "唯一";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  composer_->InsertCharacterPreedit("ただひとつ");
  ASSERT_TRUE(converter.Convert(*composer_));

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, 0, 0)).Times(0);
  EXPECT_CALL(*mock_converter, AddSuppressionEntry(_, _)).Times(0);
  EXPECT_FALSE(converter.DeleteOrSuppressCandidate(0));
}

TEST_F(EngineConverterTest, CandidateDeleteLastSuggestionReturnsToComposition) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "あい", "愛");
  composer_->InsertCharacterPreedit("あい");
  const std::string composition = composer_->GetStringForPreedit();
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)))
      .WillOnce(Return(false));
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_TRUE(output.has_candidate_window());
  ASSERT_EQ(output.candidate_window().candidate_size(), 1);
  EXPECT_TRUE(
      output.candidate_window().candidate(0).annotation().suppressible());
  ASSERT_EQ(output.all_candidate_words().candidates_size(), 1);
  EXPECT_TRUE(
      output.all_candidate_words().candidates(0).annotation().suppressible());
  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, _, _)).Times(0);
  EXPECT_CALL(*mock_converter, AddSuppressionEntry("あい", "愛"))
      .WillOnce(Return(true));
  ASSERT_TRUE(converter.DeleteOrSuppressCandidate(0));

  // Exercise the same cancel-and-refresh path as Session::ConvertCancel.
  EXPECT_CALL(*mock_converter, CancelConversion(_)).Times(2);
  converter.Cancel();
  EXPECT_FALSE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_TRUE(converter.CheckState(EngineConverterInterface::COMPOSITION));
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(composer_->GetStringForPreedit(), composition);
  output.Clear();
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_candidate_window());
  EXPECT_FALSE(output.has_all_candidate_words());
  ASSERT_TRUE(output.has_preedit());
  ASSERT_EQ(output.preedit().segment_size(), 1);
  EXPECT_EQ(output.preedit().segment(0).value(), composition);
  EXPECT_FALSE(output.has_result());
}

TEST_F(EngineConverterTest,
       CandidateDeleteLastFocusedSuggestionReturnsToComposition) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "あい", "愛");
  composer_->InsertCharacterPreedit("あい");
  const std::string composition = composer_->GetStringForPreedit();
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)))
      .WillOnce(Return(false));
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  ASSERT_TRUE(converter.FocusSuggestionCandidateWithoutPrediction(0));
  ASSERT_TRUE(converter.CheckState(EngineConverterInterface::PREDICTION));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_TRUE(output.has_candidate_window());
  EXPECT_EQ(output.candidate_window().category(), commands::PREDICTION);
  ASSERT_EQ(output.candidate_window().candidate_size(), 1);
  EXPECT_TRUE(
      output.candidate_window().candidate(0).annotation().suppressible());
  ASSERT_EQ(output.all_candidate_words().candidates_size(), 1);
  EXPECT_TRUE(
      output.all_candidate_words().candidates(0).annotation().suppressible());
  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, _, _)).Times(0);
  EXPECT_CALL(*mock_converter, AddSuppressionEntry("あい", "愛"))
      .WillOnce(Return(true));
  ASSERT_TRUE(converter.DeleteOrSuppressCandidate(std::nullopt));
  EXPECT_CALL(*mock_converter, CancelConversion(_)).Times(2);
  converter.Cancel();
  EXPECT_FALSE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_TRUE(converter.CheckState(EngineConverterInterface::COMPOSITION));
  output.Clear();
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_candidate_window());
  EXPECT_FALSE(output.has_all_candidate_words());
  ASSERT_TRUE(output.has_preedit());
  ASSERT_EQ(output.preedit().segment_size(), 1);
  EXPECT_EQ(output.preedit().segment(0).value(), composition);
  EXPECT_FALSE(output.has_result());
}

TEST_F(EngineConverterTest, CandidateDeleteLastZeroQuerySuggestion) {
  request_->set_zero_query_suggestion(true);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "あい", "愛");
  segments.mutable_conversion_segment(0)->set_key("");
  ASSERT_TRUE(composer_->Empty());
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)))
      .WillOnce(Return(false));
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_TRUE(output.has_candidate_window());
  ASSERT_EQ(output.candidate_window().candidate_size(), 1);
  EXPECT_TRUE(
      output.candidate_window().candidate(0).annotation().suppressible());
  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, _, _)).Times(0);
  EXPECT_CALL(*mock_converter, AddSuppressionEntry("あい", "愛"))
      .WillOnce(Return(true));
  ASSERT_TRUE(converter.DeleteOrSuppressCandidate(0));
  EXPECT_CALL(*mock_converter, CancelConversion(_)).Times(2);
  converter.Cancel();
  EXPECT_FALSE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_TRUE(converter.CheckState(EngineConverterInterface::COMPOSITION));
  output.Clear();
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_candidate_window());
  EXPECT_FALSE(output.has_all_candidate_words());
  EXPECT_FALSE(output.has_preedit());
  EXPECT_FALSE(output.has_result());
}

TEST_F(EngineConverterTest,
       CandidateDeleteConversionWithoutCandidatesKeepsComposition) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterPreedit("あい");
  const std::string composition = composer_->GetStringForPreedit();
  EXPECT_CALL(*mock_converter, StartConversion(_, _)).WillOnce(Return(false));
  EXPECT_FALSE(converter.Convert(*composer_));
  EXPECT_TRUE(converter.CheckState(EngineConverterInterface::COMPOSITION));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_candidate_window());
  ASSERT_TRUE(output.has_preedit());
  ASSERT_EQ(output.preedit().segment_size(), 1);
  EXPECT_EQ(output.preedit().segment(0).value(), composition);
  EXPECT_FALSE(output.has_result());
}

TEST_F(EngineConverterTest, NagamochiSelectedHistoryUsesVisibleSegments) {
  using RC = converter::RankingConstraint;
  auto mock = std::make_shared<MockConverter>();
  EngineConverter engine(mock, request_, config_);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "きのう", "昨日");
  AddSegmentWithSingleCandidate(&segments, "かなえ", "佳苗");
  auto* first = segments.mutable_conversion_segment(0)->mutable_candidate(0);
  first->ranking_constraints = RC::GENERAL_HISTORY;
  auto* second = segments.mutable_conversion_segment(1)->mutable_candidate(0);
  second->ranking_constraints = RC::HISTORY_PLACEMENT;
  SetSegments(segments, &engine);
  EXPECT_FALSE(engine.HasSelectedContextualHistory());
  SetState(EngineConverterInterface::CONVERSION, &engine);
  EXPECT_TRUE(engine.HasSelectedContextualHistory());
  first->converted_segment_count = 2;
  SetSegments(segments, &engine);
  EXPECT_FALSE(engine.HasSelectedContextualHistory());
  EXPECT_TRUE(engine.GetSelectedHistoryReadings("きのうかなえ").conjugating.empty());
}

TEST_F(EngineConverterTest, NagamochiConjugationNeedsAlignedSelection) {
  auto mock = std::make_shared<MockConverter>();
  const testing::MockDataManager data;
  const dictionary::PosMatcher pos(data.GetPosMatcherData());
  EngineConverter engine(mock, pos);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "ゆめを", "夢を");
  AddSegmentWithSingleCandidate(&segments, "かなえたい", "叶えたい");
  auto* c = segments.mutable_conversion_segment(1)->mutable_candidate(0);
  c->content_key = "かなえ";
  c->lid = pos.GetContentWordWithConjugationId();
  SetSegments(segments, &engine);
  SetState(EngineConverterInterface::CONVERSION, &engine);
  EXPECT_THAT(engine.GetSelectedHistoryReadings("ゆめをかなえたい").conjugating,
              ::testing::ElementsAre("かなえ"));
  EXPECT_TRUE(engine.GetSelectedHistoryReadings("ゆめをかなえ").conjugating.empty());
  EXPECT_TRUE(engine.GetSelectedHistoryReadings("ゆめをかなえたいな").conjugating.empty());
  EXPECT_TRUE(engine.GetSelectedHistoryReadings("ゆめがかなえたい").conjugating.empty());
  c->content_key = "かなえる";
  SetSegments(segments, &engine);
  EXPECT_TRUE(engine.GetSelectedHistoryReadings("ゆめをかなえたい").conjugating.empty());
}

TEST_F(EngineConverterTest, NagamochiCommittedNameUsesOnlyAlignedTokens) {
  auto mock = std::make_shared<MockConverter>();
  const testing::MockDataManager data;
  const dictionary::PosMatcher pos(data.GetPosMatcherData());
  EngineConverter engine(mock, pos);
  commands::Result result;
  result.set_type(commands::Result::STRING);
  const auto append = [&](const char* key, const char* value, int lid, int rid) {
    auto* token = result.add_tokens();
    token->set_key(key);
    token->set_value(value);
    token->set_lid(lid);
    token->set_rid(rid);
    result.mutable_key()->append(key);
    result.mutable_value()->append(value);
  };
  const int first = pos.GetFirstNameId();
  const int last = pos.GetLastNameId();
  const int noun = pos.GetGeneralNounId();
  append("かなえ", "佳苗", first, first);
  EXPECT_EQ(engine.CommittedPersonalName(result), "佳苗");
  EXPECT_TRUE(EngineConverter(mock, request_, config_)
                  .CommittedPersonalName(result).empty());
  result.mutable_tokens(0)->set_lid(noun);
  result.mutable_tokens(0)->set_rid(noun);
  EXPECT_TRUE(engine.CommittedPersonalName(result).empty());
  result.Clear();
  result.set_type(commands::Result::STRING);
  append("きのう", "昨日", noun, noun);
  append("やまだ", "山田", last, last);
  append("かなえ", "佳苗", first, -1);
  EXPECT_TRUE(engine.CommittedPersonalName(result).empty());
  append("さんと", "さんと", -1, pos.GetFunctionalId());
  EXPECT_EQ(engine.CommittedPersonalName(result), "山田佳苗");
  append("はなこ", "花子", first, first);
  EXPECT_TRUE(engine.CommittedPersonalName(result).empty());
  result.Clear();
  result.set_type(commands::Result::STRING);
  append("すずきさん", "鈴木さん", last, -1);
  append("と", "と", -1, pos.GetFunctionalId());
  EXPECT_TRUE(engine.CommittedPersonalName(result).empty());
  result.Clear();
  result.set_type(commands::Result::STRING);
  append("さくら", "咲良", first, first);
  result.set_value("桜");
  EXPECT_TRUE(engine.CommittedPersonalName(result).empty());
  result.set_value("咲良");
  result.set_key("さくらさん");
  EXPECT_TRUE(engine.CommittedPersonalName(result).empty());
  result.set_key("さくら");
  append("さくら", "咲良", noun, noun);
  EXPECT_TRUE(engine.CommittedPersonalName(result).empty());
}


TEST_F(EngineConverterTest, NagamochiNameEvidenceNeedsAWordBoundary) {
  auto mock = std::make_shared<MockConverter>();
  const testing::MockDataManager data;
  const dictionary::PosMatcher pos(data.GetPosMatcherData());
  EngineConverter engine(mock, pos);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "けいさん", "計算");
  auto* c = segments.mutable_conversion_segment(0)->mutable_candidate(0);
  c->lid = pos.GetGeneralNounId();
  c->content_key = "けいさん";
  SetState(EngineConverterInterface::CONVERSION, &engine);
  SetSegments(segments, &engine);
  EXPECT_THAT(engine.GetSelectedHistoryReadings("けいさん").nouns,
              ::testing::ElementsAre("けいさん"));
  c->content_key = "けい";
  c->value = "圭さん";
  c->content_value = "圭";
  SetSegments(segments, &engine);
  EXPECT_THAT(engine.GetSelectedHistoryReadings("けいさん").nouns,
              ::testing::ElementsAre("けい"));
  EXPECT_TRUE(engine.GetSelectedHistoryReadings("けいさんが").nouns.empty());
  c->content_value = "圭さ";
  SetSegments(segments, &engine);
  EXPECT_TRUE(engine.GetSelectedHistoryReadings("けいさん").nouns.empty());
  c->content_value = "圭";
  c->lid = pos.GetFirstNameId();
  c->key = "けい";
  segments.mutable_conversion_segment(0)->set_key("けい");
  c->value = "圭";
  SetSegments(segments, &engine);
  EXPECT_THAT(engine.GetSelectedHistoryReadings("けい").nouns,
              ::testing::ElementsAre("けい"));
}

TEST_F(EngineConverterTest, SelectedUserDictionarySpansUseAbsoluteOffsets) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "きのう", "昨日");
  AddSegmentWithSingleCandidate(&segments, "じしょごとじしょご",
                                 "辞書語と辞書語");
  converter::Candidate* candidate =
      segments.mutable_conversion_segment(1)->mutable_candidate(0);
  candidate->attributes |= converter::Attribute::USER_DICTIONARY;
  candidate->user_dictionary_spans.push_back(
      {0, 0, "じしょご", "辞書語", 10, 11});
  candidate->user_dictionary_spans.push_back(
      {std::string("じしょごと").size(), std::string("辞書語と").size(),
       "じしょご", "辞書語", 10, 11});
  SetSegments(segments, &converter);
  SetState(EngineConverterInterface::CONVERSION, &converter);
  std::vector<converter::UserDictionarySpan> spans;
  ASSERT_TRUE(converter.GetSelectedUserDictionarySpans(&spans));
  ASSERT_EQ(spans.size(), 2u);
  EXPECT_EQ(spans[0].key, "じしょご");
  EXPECT_EQ(spans[0].value, "辞書語");
  EXPECT_EQ(spans[0].key_offset, std::string("きのう").size());
  EXPECT_EQ(spans[0].value_offset, std::string("昨日").size());
  EXPECT_EQ(spans[0].lid, 10);
  EXPECT_EQ(spans[0].rid, 11);
  EXPECT_EQ(spans[1].key_offset, std::string("きのうじしょごと").size());
  EXPECT_EQ(spans[1].value_offset, std::string("昨日辞書語と").size());
}

TEST_F(EngineConverterTest, SelectedUserDictionarySpansRejectStaleOffsets) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "じしょごとじしょご",
                                 "辞書語と辞書語");
  converter::Candidate* candidate =
      segments.mutable_conversion_segment(0)->mutable_candidate(0);
  candidate->attributes |= converter::Attribute::USER_DICTIONARY;
  candidate->user_dictionary_spans.push_back(
      {0, 0, "じしょご", "辞書語", 10, 11});
  // A different occurrence remains, but the original span was rewritten.
  candidate->value = "辞書後と辞書語";
  candidate->content_value = candidate->value;
  SetSegments(segments, &converter);
  SetState(EngineConverterInterface::CONVERSION, &converter);
  std::vector<converter::UserDictionarySpan> spans;
  EXPECT_FALSE(converter.GetSelectedUserDictionarySpans(&spans));
  EXPECT_TRUE(spans.empty());
  candidate->value = "辞書語と辞書語";
  candidate->content_value = candidate->value;
  candidate->user_dictionary_spans[0].key_offset = 1;
  SetSegments(segments, &converter);
  EXPECT_FALSE(converter.GetSelectedUserDictionarySpans(&spans));
  EXPECT_TRUE(spans.empty());
  // Candidate-level attributes alone do not establish a lexical span.
  candidate->user_dictionary_spans.clear();
  SetSegments(segments, &converter);
  EXPECT_FALSE(converter.GetSelectedUserDictionarySpans(&spans));
  EXPECT_TRUE(spans.empty());
  EXPECT_FALSE(converter.GetSelectedUserDictionarySpans(nullptr));
}

TEST_F(EngineConverterTest, SelectedProperNounSpansUseAbsoluteOffsets) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "きのう", "昨日");
  AddSegmentWithSingleCandidate(&segments, "とうきょうに", "東京に");
  converter::Candidate* candidate =
      segments.mutable_conversion_segment(1)->mutable_candidate(0);
  candidate->proper_noun_spans.push_back(
      {0, 0, "とうきょう", "東京", {"とうきょう"}, false, true});

  SetSegments(segments, &converter);
  SetState(EngineConverterInterface::CONVERSION, &converter);
  std::vector<converter::ProperNounSpan> spans;
  ASSERT_TRUE(converter.GetSelectedProperNounSpans(&spans));
  ASSERT_EQ(spans.size(), 1);
  EXPECT_EQ(spans[0].key, "とうきょう");
  EXPECT_EQ(spans[0].value, "東京");
  EXPECT_TRUE(spans[0].is_geographic_name);
  EXPECT_EQ(spans[0].key_offset, std::string("きのう").size());
  EXPECT_EQ(spans[0].value_offset, std::string("昨日").size());
}

TEST_F(EngineConverterTest, SelectedProperNounSpansRejectStaleCandidateText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "とうきょうに", "東京に");
  converter::Candidate* candidate =
      segments.mutable_conversion_segment(0)->mutable_candidate(0);
  candidate->proper_noun_spans.push_back(
      {0, 0, "とうきょう", "東京", {"とうきょう"}});
  // A rewriter may change the candidate without updating lexical metadata.
  candidate->value = "大阪に";
  candidate->content_value = candidate->value;

  SetSegments(segments, &converter);
  SetState(EngineConverterInterface::CONVERSION, &converter);
  std::vector<converter::ProperNounSpan> spans;
  EXPECT_FALSE(converter.GetSelectedProperNounSpans(&spans));
  EXPECT_TRUE(spans.empty());
}


// Exact candidate-only spellings must not commandeer automatic Japanese live
// conversion, even when the normal English rewriter placed them at TOP1.
TEST_F(EngineConverterTest, CandidateOnlyLivePrefersJapaneseButManualKeepsEnglish) {
  config_->set_enable_english_input_exceptions(true);
  config_->set_preedit_method(Config::ROMAN);
  auto* rule = config_->add_english_input_exceptions();
  rule->set_input("ai");
  rule->set_preferred("AI");
  rule->set_behavior(Config::EnglishInputException::CANDIDATE_ONLY);
  table_->InitializeWithRequestAndConfig(*request_, *config_);
  composer_ = std::make_unique<composer::Composer>(table_, *request_, *config_);
  for (char ch : std::string("ai")) {
    commands::KeyEvent key;
    key.set_key_code(ch);
    ASSERT_TRUE(composer_->InsertCharacterKeyEvent(key));
  }
  ASSERT_EQ(composer_->GetRawString(), "ai");
  auto backend = std::make_shared<MockConverter>();
  EngineConverter converter(backend, request_, config_);
  Segments prepared;
  Segment* part = prepared.add_segment();
  part->set_key(composer_->GetQueryForConversion());
  for (const char* value : {"AI", "ai", "愛"}) {
    converter::Candidate* candidate = part->add_candidate();
    candidate->key = part->key();
    candidate->content_key = candidate->key;
    candidate->value = value;
    candidate->content_value = value;
  }
  EXPECT_CALL(*backend, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(prepared), Return(true)));
  ConversionPreferences live = converter.conversion_preferences();
  live.prevent_candidate_only_english_auto_selection = true;
  ASSERT_TRUE(converter.Convert(*composer_, Context(), live));
  Segments live_segments;
  GetSegments(converter, &live_segments);
  EXPECT_EQ(live_segments.conversion_segment(0).candidate(0).value, "愛");
  Mock::VerifyAndClearExpectations(backend.get());
  converter.Cancel();
  EXPECT_CALL(*backend, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(prepared), Return(true)));
  live.prevent_candidate_only_english_auto_selection = false;
  ASSERT_TRUE(converter.Convert(*composer_, Context(), live));
  Segments manual_segments;
  GetSegments(converter, &manual_segments);
  EXPECT_EQ(manual_segments.conversion_segment(0).candidate(0).value, "AI");
}

TEST_F(EngineConverterTest,
       CandidateOnlyLivePrefersJapaneseButManualKeepsEnglishWithInternalSpace) {
  config_->set_enable_english_input_exceptions(true);
  config_->set_preedit_method(Config::ROMAN);
  auto* rule = config_->add_english_input_exceptions();
  rule->set_input("ai");
  rule->set_preferred("AI Assistant");
  rule->set_behavior(Config::EnglishInputException::CANDIDATE_ONLY);
  table_->InitializeWithRequestAndConfig(*request_, *config_);
  composer_ = std::make_unique<composer::Composer>(table_, *request_, *config_);
  for (char ch : std::string("ai")) {
    commands::KeyEvent key;
    key.set_key_code(ch);
    ASSERT_TRUE(composer_->InsertCharacterKeyEvent(key));
  }
  ASSERT_EQ(composer_->GetRawString(), "ai");
  auto backend = std::make_shared<MockConverter>();
  EngineConverter converter(backend, request_, config_);
  Segments prepared;
  Segment* part = prepared.add_segment();
  part->set_key(composer_->GetQueryForConversion());
  for (const char* value : {"AI Assistant", "ai", "愛"}) {
    converter::Candidate* candidate = part->add_candidate();
    candidate->key = part->key();
    candidate->content_key = candidate->key;
    candidate->value = value;
    candidate->content_value = value;
  }
  EXPECT_CALL(*backend, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(prepared), Return(true)));
  ConversionPreferences live = converter.conversion_preferences();
  live.prevent_candidate_only_english_auto_selection = true;
  ASSERT_TRUE(converter.Convert(*composer_, Context(), live));
  Segments live_segments;
  GetSegments(converter, &live_segments);
  EXPECT_EQ(live_segments.conversion_segment(0).candidate(0).value, "愛");
  Mock::VerifyAndClearExpectations(backend.get());
  converter.Cancel();
  EXPECT_CALL(*backend, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(prepared), Return(true)));
  live.prevent_candidate_only_english_auto_selection = false;
  ASSERT_TRUE(converter.Convert(*composer_, Context(), live));
  Segments manual_segments;
  GetSegments(converter, &manual_segments);
  EXPECT_EQ(manual_segments.conversion_segment(0).candidate(0).value, "AI Assistant");
}

// The ordinary prediction key can remove the final unresolved consonant in
// chatgpt. A full exact dictionary trigger must instead use the full key.
TEST_F(EngineConverterTest, CandidateOnlySuggestPreservesFullRomanQuery) {
  config_->set_enable_english_input_exceptions(true);
  config_->set_preedit_method(Config::ROMAN);
  auto* rule = config_->add_english_input_exceptions();
  rule->set_input("chatgpt");
  rule->set_preferred("ChatGPT");
  rule->set_behavior(Config::EnglishInputException::CANDIDATE_ONLY);
  table_->InitializeWithRequestAndConfig(*request_, *config_);
  composer_ = std::make_unique<composer::Composer>(table_, *request_, *config_);
  for (char ch : std::string("chatgpt")) {
    commands::KeyEvent key;
    key.set_key_code(ch);
    ASSERT_TRUE(composer_->InsertCharacterKeyEvent(key));
  }
  ASSERT_EQ(composer_->GetRawString(), "chatgpt");
  const std::string full_key = composer_->GetQueryForConversion();
  ASSERT_NE(full_key, "chatgpt");
  auto backend = std::make_shared<MockConverter>();
  EngineConverter converter(backend, request_, config_);
  EXPECT_CALL(*backend, StartPrediction(_, _))
      .WillOnce([&full_key](const ConversionRequest& request,
                            Segments* segments) {
        EXPECT_EQ(request.request_type(), ConversionRequest::SUGGESTION);
        EXPECT_EQ(request.key(), full_key);
        segments->InitForConvert(request.key());
        converter::Candidate* candidate =
            segments->mutable_conversion_segment(0)->add_candidate();
        candidate->key = std::string(request.key());
        candidate->content_key = candidate->key;
        candidate->value = "ChatGPT";
        candidate->content_value = candidate->value;
        return true;
      });
  ASSERT_TRUE(converter.Suggest(*composer_, Context()));
  Segments suggested_segments;
  GetSegments(converter, &suggested_segments);
  ASSERT_EQ(suggested_segments.conversion_segment(0).candidate(0).value,
            "ChatGPT");
}

TEST_F(EngineConverterTest, Convert) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  std::vector<int> expected_indices;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());
  expected_indices.push_back(0);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_result());
  EXPECT_TRUE(output.has_preedit());
  EXPECT_FALSE(output.has_candidate_window());

  const commands::Preedit& conversion = output.preedit();
  EXPECT_EQ(conversion.segment_size(), 1);
  EXPECT_EQ(conversion.segment(0).annotation(),
            commands::Preedit::Segment::HIGHLIGHT);
  EXPECT_EQ(conversion.segment(0).value(), kChars_Aiueo);
  EXPECT_EQ(conversion.segment(0).key(), kChars_Aiueo);

  // Converter should be active before submission
  EXPECT_TRUE(converter.IsActive());
  EXPECT_FALSE(IsCandidateListVisible(converter));

  converter.Commit(*composer_, Context::default_instance());
  composer_->Reset();
  output.Clear();
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_result());
  EXPECT_FALSE(output.has_preedit());
  EXPECT_FALSE(output.has_candidate_window());
  expected_indices.clear();
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  const commands::Result& result = output.result();
  EXPECT_EQ(result.value(), kChars_Aiueo);
  EXPECT_EQ(result.key(), kChars_Aiueo);

  // Converter should be inactive after submission
  EXPECT_FALSE(converter.IsActive());
  EXPECT_FALSE(IsCandidateListVisible(converter));
}

TEST_F(EngineConverterTest, ExactAlternativeUsesUnchangedViewport) {
  request_->set_candidate_page_size(6);
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  composer_->SetPreeditTextForTestOnly("あいた");
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "あいた", "空いた");
  Segment* segment = segments.mutable_conversion_segment(0);
  for (const char* text : {"開いた", "誤補正", "部分", "異読", "設定", "別頁"}) {
    auto* candidate = segment->add_candidate();
    candidate->key = "あいた";
    candidate->content_key = candidate->key;
    candidate->value = text;
    candidate->content_value = text;
  }
  segment->mutable_candidate(2)->attributes = converter::Attribute::TYPING_CORRECTION;
  segment->mutable_candidate(3)->attributes = converter::Attribute::PARTIALLY_KEY_CONSUMED;
  segment->mutable_candidate(4)->key = "ひらいた";
  segment->mutable_candidate(5)->attributes = converter::Attribute::COMMAND_CANDIDATE;
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_FALSE(converter.HasExactConversionAlternative("あいた", "開いた"));
  ASSERT_TRUE(converter.Convert(*composer_));
  converter.SetCandidateListVisible(false);
  EXPECT_TRUE(converter.HasExactConversionAlternative("あいた", "開いた"));
  EXPECT_FALSE(converter.HasExactConversionAlternative("ひらいた", "開いた"));
  for (const char* text : {"空いた", "誤補正", "部分", "異読", "設定", "別頁", "無"}) {
    EXPECT_FALSE(converter.HasExactConversionAlternative("あいた", text)) << text;
  }
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_EQ(GetSegments(converter).conversion_segment(0).candidate(0).value,
            "空いた");
}

TEST_F(EngineConverterTest, OrdinaryPreferencePreservesSelectionProvenance) {
  request_->set_candidate_page_size(3);
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  composer_->SetPreeditTextForTestOnly("こうしょう");
  Segments segments;
  segments.InitForConvert("こうしょう");
  auto* seg = segments.mutable_conversion_segment(0);
  for (const char* text : {"交渉", "考証", "高尚", "校章"}) {
    auto* c = seg->add_candidate();
    c->content_key = c->key = "こうしょう";
    c->content_value = c->value = text;
    c->cost = seg->candidates_size() * 100;
  }
  seg->mutable_candidate(0)->attributes = converter::Attribute::BEST_CANDIDATE;
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  EXPECT_FALSE(converter.PreferOrdinaryAlternative("こうしょう", "交渉", "校章"));
  EXPECT_FALSE(converter.PreferOrdinaryAlternative("こうしょう", "交渉", "校正"));
  EXPECT_FALSE(converter.PreferOrdinaryAlternative("こうしょう", "考証", "高尚"));
  request_->set_is_incognito_mode(true);
  EXPECT_FALSE(converter.PreferOrdinaryAlternative("こうしょう", "交渉", "高尚"));
  request_->set_is_incognito_mode(false);
  ASSERT_TRUE(converter.PreferOrdinaryAlternative("こうしょう", "交渉", "高尚"));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_EQ(GetCandidateList(converter).focused_id(), 0);
  const auto& result = GetSegments(converter).conversion_segment(0);
  ASSERT_EQ(result.candidates_size(), 4u);
  size_t index = 0;
  for (int source : {2, 0, 1, 3}) {
    const auto& before = seg->candidate(source);
    const auto& after = result.candidate(index++);
    EXPECT_EQ(after.value, before.value);
    EXPECT_EQ(after.cost, before.cost);
    EXPECT_EQ(after.attributes, before.attributes);
  }
  converter.CandidateMoveToId(1, *composer_);
  EXPECT_FALSE(converter.PreferOrdinaryAlternative("こうしょう", "高尚", "考証"));
  EXPECT_EQ(GetCandidateList(converter).focused_id(), 1);
  commands::Output out;
  converter.FillOutput(*composer_, &out);
  ASSERT_EQ(out.preedit().segment_size(), 1);
  EXPECT_EQ(out.preedit().segment(0).value(), "交渉");
}

TEST_F(EngineConverterTest, PromotePinnedCandidateWithoutReconversion) {
  request_->set_is_a11y_talkback_enabled(true);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->SetPreeditTextForTestOnly("こうしょう");
  Segments segments;
  segments.InitForConvert("こうしょう");
  Segment* segment = segments.mutable_conversion_segment(0);
  for (const char* text : {"交渉", "考証", "高尚"}) {
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = "こうしょう";
    candidate->content_key = candidate->key;
    candidate->value = text;
    candidate->content_value = candidate->value;
  }
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.CanPinCandidate(1, "こうじょう", "考証"));
  EXPECT_FALSE(converter.CanPinCandidate(1, "こうしょう", "存在しない候補"));
  EXPECT_FALSE(converter.CanPinCandidate(-1, "こうしょう", "考証"));
  EXPECT_FALSE(converter.CanPinCandidate(99, "こうしょう", "考証"));
  EXPECT_TRUE(converter.CanPinCandidate(1, "こうしょう", "考証"));
  EXPECT_FALSE(converter.PromotePinnedCandidate(1, "こうじょう", "考証"));
  EXPECT_FALSE(converter.PromotePinnedCandidate(1, "こうしょう", "存在しない候補"));
  EXPECT_EQ(GetSegments(converter).conversion_segment(0).candidate(0).value,
            "交渉");

  ASSERT_TRUE(converter.PromotePinnedCandidate(1, "こうしょう", "考証"));
  EXPECT_EQ(GetSegments(converter).conversion_segment(0).candidate(0).value,
            "考証");
  EXPECT_EQ(GetCandidateList(converter).focused_id(), 0);
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_TRUE(output.has_candidate_window());
  ASSERT_GT(output.candidate_window().candidate_size(), 0);
  EXPECT_EQ(output.candidate_window().candidate(0).value(), "考証");

  request_->set_is_incognito_mode(true);
  EXPECT_FALSE(converter.CanPinCandidate(1, "こうしょう", "交渉"));
  output.Clear();
  converter.FillOutput(*composer_, &output);
  ASSERT_TRUE(output.has_candidate_window());
  EXPECT_FALSE(output.candidate_window().has_pin_reading());
  for (const auto& row : output.candidate_window().candidate()) {
    EXPECT_FALSE(row.pin_eligible());
    EXPECT_FALSE(row.has_pinned());
  }
  request_->set_is_incognito_mode(false);

  config_->set_incognito_mode(true);
  EXPECT_FALSE(converter.CanPinCandidate(1, "こうしょう", "交渉"));
  EXPECT_FALSE(converter.PromotePinnedCandidate(1, "こうしょう", "交渉"));
}

TEST_F(EngineConverterTest, PinEligibilityRejectsMetaAndCommandCandidates) {
  request_->set_is_a11y_talkback_enabled(true);
  config_->set_use_cascading_window(false);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->SetPreeditTextForTestOnly("こうしょう");
  Segments segments;
  segments.InitForConvert("こうしょう");
  Segment* segment = segments.mutable_conversion_segment(0);
  for (const char* value : {"交渉", "考証", "設定変更"}) {
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = "こうしょう";
    candidate->content_key = candidate->key;
    candidate->value = value;
    candidate->content_value = candidate->value;
  }
  segment->mutable_candidate(2)->attributes |=
      converter::Attribute::COMMAND_CANDIDATE;
  FillT13Ns(&segments, composer_.get());
  const std::string meta_value = segment->meta_candidate(0).value;
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.CanPinCandidate(0, "こうしょう", "交渉"));
  EXPECT_TRUE(converter.CanPinCandidate(1, "こうしょう", "考証"));
  EXPECT_FALSE(converter.CanPinCandidate(2, "こうしょう", "設定変更"));
  EXPECT_FALSE(converter.CanPinCandidate(-1, "こうしょう", meta_value));
  EXPECT_FALSE(converter.PromotePinnedCandidate(2, "こうしょう", "設定変更"));
  EXPECT_FALSE(converter.PromotePinnedCandidate(-1, "こうしょう", meta_value));

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_TRUE(output.has_candidate_window());
  bool saw_regular = false;
  bool saw_command = false;
  for (const auto& item : output.candidate_window().candidate()) {
    if (item.value() == "考証") {
      EXPECT_TRUE(item.pin_eligible());
      saw_regular = true;
    }
    if (item.value() == "設定変更") {
      EXPECT_FALSE(item.pin_eligible());
      saw_command = true;
    }
    if (item.id() < 0) EXPECT_FALSE(item.pin_eligible());
  }
  EXPECT_TRUE(saw_regular);
  EXPECT_TRUE(saw_command);
}

TEST_F(EngineConverterTest, ShiftAsciiProtectsTopAndCommitFromSpanningHistory) {
  config_->set_use_live_conversion(true);
  config_->set_use_nagamochi_history(true);
  config_->set_shift_key_mode_switch(Config::ASCII_INPUT_MODE);
  composer_ = std::make_unique<composer::Composer>(table_, *request_, *config_);
  for (char ch : std::string("kyouGPThana")) {
    commands::KeyEvent key;
    key.set_key_code(ch);
    ASSERT_TRUE(composer_->InsertCharacterKeyEvent(key));
  }
  ASSERT_EQ(composer_->GetQueryForConversion(), "きょうGPTはな");
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "きょう", "今日");
  AddSegmentWithSingleCandidate(&segments, "GPT", "ジーピーティー");
  AddSegmentWithSingleCandidate(&segments, "はな", "花");
  auto* history = segments.mutable_conversion_segment(0)->push_front_candidate();
  history->key = history->content_key = "きょうGPTはな";
  history->value = history->content_value = "今日ＧＰＴ花";
  history->converted_segment_count = 3;
  history->attributes |= converter::Attribute::BEST_CANDIDATE;
  segments.mutable_conversion_segment(1)->mutable_candidate(0)->attributes |=
      converter::Attribute::BEST_CANDIDATE;
  EXPECT_CALL(*mock, StartConversion(_, _))
      .WillOnce([&](const ConversionRequest& request, Segments* dest) {
        EXPECT_EQ(request.key(), "きょうGPTはな");
        EXPECT_EQ(request.shift_ascii_spans().size(), 1);
        *dest = segments;
        return true;
      });
  auto live = converter.conversion_preferences();
  live.protect_shift_ascii = true;
  ASSERT_TRUE(converter.Convert(*composer_, Context(), live));
  const auto& result = GetSegments(converter);
  ASSERT_EQ(result.conversion_segments_size(), 3);
  EXPECT_EQ(result.conversion_segment(0).candidate(0).value, "今日");
  // Hidden full-phrase and phonetic alternatives must not be learned as
  // the default context of neighboring Japanese clauses.
  for (size_t i = 0; i < 2; ++i) {
    const auto& part = result.conversion_segment(i);
    ASSERT_GE(part.candidates_size(), 2);
    EXPECT_TRUE(part.candidate(0).attributes &
                converter::Attribute::BEST_CANDIDATE);
    EXPECT_FALSE(part.candidate(1).attributes &
                 converter::Attribute::BEST_CANDIDATE);
    EXPECT_FALSE(part.candidate(0).attributes & converter::Attribute::RERANKED);
  }
  const auto& literal = result.conversion_segment(1).candidate(0);
  EXPECT_EQ(literal.value, "GPT");
  EXPECT_EQ(literal.attributes & converter::Attribute::NO_LEARNING,
            converter::Attribute::NO_LEARNING);
  EXPECT_EQ(result.conversion_segment(1).candidate(1).value, "ジーピーティー");
  EXPECT_CALL(*mock, CommitSegmentValue(_, _, 0))
      .Times(3).WillRepeatedly(Return(true));
  EXPECT_CALL(*mock, FinishConversion(_, _));
  converter.Commit(*composer_, Context::default_instance());
  EXPECT_EQ(GetResult(converter).value(), "今日GPT花");
  EXPECT_FALSE(GetResult(converter).has_selected_alternative());
}

TEST_F(EngineConverterTest, ShiftAsciiRejectsMisalignmentOnlyForLive) {
  config_->set_use_live_conversion(true);
  config_->set_shift_key_mode_switch(Config::ASCII_INPUT_MODE);
  composer_ = std::make_unique<composer::Composer>(table_, *request_, *config_);
  for (char ch : std::string("kyouGPT")) {
    commands::KeyEvent key;
    key.set_key_code(ch);
    ASSERT_TRUE(composer_->InsertCharacterKeyEvent(key));
  }
  auto mock = std::make_shared<MockConverter>();
  EngineConverter converter(mock, request_, config_);
  Segments merged;
  AddSegmentWithSingleCandidate(&merged, "きょうGPT", "今日ＧＰＴ");
  EXPECT_CALL(*mock, StartConversion(_, _))
      .Times(2).WillRepeatedly(DoAll(SetArgPointee<1>(merged), Return(true)));
  auto live = converter.conversion_preferences();
  live.protect_shift_ascii = true;
  EXPECT_FALSE(converter.Convert(*composer_, Context(), live));
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(composer_->GetQueryForConversion(), "きょうGPT");
  ASSERT_TRUE(converter.Convert(*composer_));
  EXPECT_EQ(GetSegments(converter).conversion_segment(0).candidate(0).value,
            "今日ＧＰＴ");
}

TEST_F(EngineConverterTest, ExplicitZipcodeLiteralPriority) {
  for (const char* key : {"1000001", "100-0001"}) {
    for (const bool prefer_literal : {false, true}) {
      auto mock_converter = std::make_shared<MockConverter>();
      EngineConverter converter(mock_converter, request_, config_);
      // SetPreeditTextForTestOnly appends to the current composition.
      composer_->Reset();
      composer_->SetPreeditTextForTestOnly(key);
      Segments segments;
      segments.InitForConvert(key);
      Segment* segment = segments.mutable_conversion_segment(0);
      converter::Candidate* address = segment->add_candidate();
      address->key = key;
      address->content_key = key;
      address->value = "東京都千代田区千代田";
      address->content_value = address->value;
      converter::Candidate* literal = segment->add_candidate();
      literal->key = key;
      literal->content_key = key;
      literal->value = key;
      literal->content_value = literal->value;
      EXPECT_CALL(*mock_converter, StartConversion(_, _))
          .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
      ConversionPreferences preferences = converter.conversion_preferences();
      preferences.prefer_zipcode_literal_top = prefer_literal;
      ASSERT_TRUE(converter.Convert(*composer_, Context::default_instance(),
                                    preferences));
      const Segments& output_segments = GetSegments(converter);
      ASSERT_EQ(output_segments.conversion_segments_size(), 1);
      EXPECT_EQ(output_segments.conversion_segment(0).candidate(0).value,
                prefer_literal ? key : "東京都千代田区千代田");
    }
  }
}

TEST_F(EngineConverterTest, ExplicitZipcodeLiteralPriorityInSentence) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->SetPreeditTextForTestOnly("きょうは1000001です");
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "きょうは", "今日は");
  Segment* zipcode = segments.add_segment();
  zipcode->set_key("1000001");
  converter::Candidate* address = zipcode->add_candidate();
  address->key = "1000001";
  address->content_key = address->key;
  address->value = "東京都千代田区千代田";
  address->content_value = address->value;
  converter::Candidate* literal = zipcode->add_candidate();
  literal->key = "1000001";
  literal->content_key = literal->key;
  literal->value = "1000001";
  literal->content_value = literal->value;
  AddSegmentWithSingleCandidate(&segments, "です", "です");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ConversionPreferences preferences = converter.conversion_preferences();
  preferences.prefer_zipcode_literal_top = true;
  ASSERT_TRUE(converter.Convert(*composer_, Context::default_instance(),
                                preferences));
  const Segments& output = GetSegments(converter);
  ASSERT_EQ(output.conversion_segments_size(), 3);
  EXPECT_EQ(output.conversion_segment(0).candidate(0).value, "今日は");
  EXPECT_EQ(output.conversion_segment(1).candidate(0).value, "1000001");
  EXPECT_EQ(output.conversion_segment(1).candidate(1).value,
            "東京都千代田区千代田");
}

TEST_F(EngineConverterTest, ExplicitZipcodeLiteralFromMetaCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->SetPreeditTextForTestOnly("1000001");
  Segments segments;
  segments.InitForConvert("1000001");
  Segment* segment = segments.mutable_conversion_segment(0);
  converter::Candidate* address = segment->add_candidate();
  address->key = "1000001";
  address->value = "東京都千代田区千代田";
  converter::Candidate* literal = segment->add_meta_candidate();
  literal->key = "1000001";
  literal->value = "1000001";
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ConversionPreferences preferences = converter.conversion_preferences();
  preferences.prefer_zipcode_literal_top = true;
  ASSERT_TRUE(converter.Convert(*composer_, Context::default_instance(),
                                preferences));
  const Segments& output_segments = GetSegments(converter);
  ASSERT_EQ(output_segments.conversion_segments_size(), 1);
  EXPECT_EQ(output_segments.conversion_segment(0).candidate(0).value,
            "1000001");
}

TEST_F(EngineConverterTest, LiveZipcodeEnablesAliasAndPromotesLiteral) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  config_->set_use_zip_code_conversion(true);
  composer_->Reset();
  composer_->SetPreeditTextForTestOnly("1000001");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce([](const ConversionRequest& request, Segments* segments) {
        EXPECT_TRUE(request.options().use_zip_code_conversion);
        EXPECT_TRUE(request.options().enable_hyphenless_zipcode_alias);
        segments->InitForConvert(request.key());
        Segment* segment = segments->mutable_conversion_segment(0);
        converter::Candidate* address = segment->add_candidate();
        address->key = request.key();
        address->content_key = address->key;
        address->value = "東京都千代田区千代田";
        address->content_value = address->value;
        converter::Candidate* literal = segment->add_candidate();
        literal->key = request.key();
        literal->content_key = literal->key;
        literal->value = "1000001";
        literal->content_value = literal->value;
        return true;
      });
  ConversionPreferences preferences = converter.conversion_preferences();
  preferences.prefer_zipcode_literal_top = true;
  ASSERT_TRUE(converter.Convert(*composer_, Context::default_instance(),
                                preferences));
  const Segments& result = GetSegments(converter);
  ASSERT_EQ(result.conversion_segments_size(), 1);
  EXPECT_EQ(result.conversion_segment(0).candidate(0).value, "1000001");
  EXPECT_EQ(result.conversion_segment(0).candidate(1).value,
            "東京都千代田区千代田");
  EXPECT_TRUE(config_->use_zip_code_conversion());
}

TEST_F(EngineConverterTest, ZipcodeDisabledDoesNotPromoteLiveLiteral) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  config_->set_use_zip_code_conversion(false);
  composer_->Reset();
  composer_->SetPreeditTextForTestOnly("1000001");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce([](const ConversionRequest& request, Segments* segments) {
        EXPECT_FALSE(request.options().use_zip_code_conversion);
        EXPECT_FALSE(request.options().enable_hyphenless_zipcode_alias);
        segments->InitForConvert(request.key());
        Segment* segment = segments->mutable_conversion_segment(0);
        converter::Candidate* first = segment->add_candidate();
        first->key = request.key();
        first->value = "東京都千代田区千代田";
        converter::Candidate* literal = segment->add_candidate();
        literal->key = request.key();
        literal->value = "1000001";
        return true;
      });
  ConversionPreferences preferences = converter.conversion_preferences();
  // Live conversion still sends this preference. With ZIP disabled it must
  // have no effect on the engine converter's candidate order.
  preferences.prefer_zipcode_literal_top = true;
  ASSERT_TRUE(converter.Convert(*composer_, Context::default_instance(),
                                preferences));
  const Segments& result = GetSegments(converter);
  ASSERT_EQ(result.conversion_segments_size(), 1);
  EXPECT_EQ(result.conversion_segment(0).candidate(0).value,
            "東京都千代田区千代田");
  EXPECT_EQ(result.conversion_segment(0).candidate(1).value, "1000001");
}

TEST_F(EngineConverterTest, ConvertWithSpellingCorrection) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    segments.mutable_conversion_segment(0)->mutable_candidate(0)->attributes |=

        converter::Attribute::SPELLING_CORRECTION;
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());
  EXPECT_TRUE(IsCandidateListVisible(converter));
}

TEST_F(EngineConverterTest, ConvertWithA11yTalkbackEnabled) {
  request_->set_is_a11y_talkback_enabled(true);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());
  EXPECT_TRUE(IsCandidateListVisible(converter));
}

TEST_F(EngineConverterTest, ConvertToTransliteration) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterKeyAndPreedit("aiueo", kChars_Aiueo);
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HALF_ASCII));
  std::vector<int> expected_indices = {0};
  {  // Check the conversion #1
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "aiueo");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HALF_ASCII));
  {  // Check the conversion #2
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "AIUEO");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  {  // Check the conversion #3
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ＡＩＵＥＯ");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  converter.Commit(*composer_, Context::default_instance());
}

TEST_F(EngineConverterTest, ConvertToTransliterationWithMultipleSegments) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  {
    Segments segments;
    SetLike(&segments);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  // Convert
  EXPECT_TRUE(converter.Convert(*composer_));
  std::vector<int> expected_indices = {0, 0};
  {  // Check the conversion #1
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 2);
    EXPECT_EQ(conversion.segment(0).value(), "ぃ");
    EXPECT_EQ(conversion.segment(1).value(), "家");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  // Convert to half-width alphanumeric.
  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HALF_ASCII));
  {  // Check the conversion #2
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 2);
    EXPECT_EQ(conversion.segment(0).value(), "li");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }
}

TEST_F(EngineConverterTest, ConvertToTransliterationWithoutCascadigWindow) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    {
      Segment* segment;
      converter::Candidate* candidate;
      segment = segments.add_segment();
      segment->set_key("dvd");
      candidate = segment->add_candidate();
      candidate->value = "dvd";
      candidate = segment->add_candidate();
      candidate->value = "DVD";
    }
    {  // Set OperationPreferences
      converter.set_use_cascading_window(false);
      converter.set_selection_shortcut(config::Config::NO_SHORTCUT);
    }
    composer_->InsertCharacterKeyAndPreedit("dvd", "ｄｖｄ");
    FillT13Ns(&segments, composer_.get());

    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  std::vector<int> expected_indices = {0};
  {  // Check the conversion #1
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ｄｖｄ");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  {  // Check the conversion #2
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ＤＶＤ");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  {  // Check the conversion #3
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "Ｄｖｄ");
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }
}

TEST_F(EngineConverterTest, MultiSegmentsConversion) {
  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";

  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    SetKamaboko(&segments);
    composer_->InsertCharacterPreedit(kKamabokono + kInbou);
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  EXPECT_TRUE(converter.Convert(*composer_));
  std::vector<int> expected_indices = {0, 0};
  {
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    ASSERT_EQ(conversion.segment_size(), 2);
    EXPECT_EQ(conversion.segment(0).annotation(),
              commands::Preedit::Segment::HIGHLIGHT);
    EXPECT_EQ(conversion.segment(0).key(), kKamabokono);
    EXPECT_EQ(conversion.segment(0).value(), kKamabokono);

    EXPECT_EQ(conversion.segment(1).annotation(),
              commands::Preedit::Segment::UNDERLINE);
    EXPECT_EQ(conversion.segment(1).key(), kInbou);
    EXPECT_EQ(conversion.segment(1).value(), "陰謀");
  }

  // Test for candidates [CandidateNext]
  EXPECT_FALSE(IsCandidateListVisible(converter));
  converter.CandidateNext(*composer_);
  expected_indices[0] += 1;
  {
    EXPECT_TRUE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  // Test for candidates [CandidatePrev]
  converter.CandidatePrev();
  expected_indices[0] -= 1;
  {
    EXPECT_TRUE(IsCandidateListVisible(converter));
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 0);
    EXPECT_EQ(candidate_window.candidate(0).value(), kKamabokono);
    EXPECT_EQ(candidate_window.candidate(1).value(), "カマボコの");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for segment motion. [SegmentFocusRight]
  converter.SegmentFocusRight();
  {
    EXPECT_EQ(GetSegmentIndex(converter), 1);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 5);
    EXPECT_EQ(candidate_window.candidate(0).value(), "陰謀");
    EXPECT_EQ(candidate_window.candidate(1).value(), "印房");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for segment motion. [SegmentFocusLeft]
  converter.SegmentFocusLeft();
  {
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 0);
    EXPECT_EQ(candidate_window.candidate(0).value(), kKamabokono);
    EXPECT_EQ(candidate_window.candidate(1).value(), "カマボコの");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for segment motion. [SegmentFocusLeft] at the head of segments.
  // http://b/2990134
  // Focus changing at the tail of segments to right,
  // and at the head of segments to left, should work.
  converter.SegmentFocusLeft();
  {
    EXPECT_EQ(GetSegmentIndex(converter), 1);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 5);
    EXPECT_EQ(candidate_window.candidate(0).value(), "陰謀");
    EXPECT_EQ(candidate_window.candidate(1).value(), "印房");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for segment motion. [SegmentFocusRight] at the tail of segments.
  // http://b/2990134
  // Focus changing at the tail of segments to right,
  // and at the head of segments to left, should work.
  converter.SegmentFocusRight();
  {
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 0);
    EXPECT_EQ(candidate_window.candidate(0).value(), kKamabokono);
    EXPECT_EQ(candidate_window.candidate(1).value(), "カマボコの");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");
  }

  // Test for candidate motion. [CandidateNext]
  converter.SegmentFocusRight();  // Focus to the last segment.
  EXPECT_EQ(GetSegmentIndex(converter), 1);
  converter.CandidateNext(*composer_);
  expected_indices[1] += 1;
  {
    EXPECT_TRUE(IsCandidateListVisible(converter));
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 1);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 5);
    EXPECT_EQ(candidate_window.candidate(0).value(), "陰謀");
    EXPECT_EQ(candidate_window.candidate(1).value(), "印房");
    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment(0).value(), kKamabokono);
    EXPECT_EQ(conversion.segment(1).value(), "印房");
  }

  // Test for segment motion again [SegmentFocusLeftEdge] [SegmentFocusLast]
  // The positions of "陰謀" and "印房" should be swapped.
  {
    Segments fixed_segments;
    SetKamaboko(&fixed_segments);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    ASSERT_EQ(fixed_segments.segment(1).candidate(0).value, "陰謀");
    ASSERT_EQ(fixed_segments.segment(1).candidate(1).value, "印房");
    // swap the values.
    fixed_segments.mutable_segment(1)->mutable_candidate(0)->value.swap(
        fixed_segments.mutable_segment(1)->mutable_candidate(1)->value);
    ASSERT_EQ(fixed_segments.segment(1).candidate(0).value, "印房");
    ASSERT_EQ(fixed_segments.segment(1).candidate(1).value, "陰謀");
    EXPECT_CALL(*mock_converter, CommitSegmentValue(_, _, _))
        .WillRepeatedly(DoAll(SetArgPointee<0>(fixed_segments), Return(true)));
  }
  converter.SegmentFocusLeftEdge();
  {
    EXPECT_EQ(GetSegmentIndex(converter), 0);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SegmentFocusLast();
    EXPECT_EQ(GetSegmentIndex(converter), 1);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    converter.SetCandidateListVisible(true);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.focused_index(), 0);
    ASSERT_EQ(candidate_window.size(),
              3);  // two candidates + one t13n sub list.
    EXPECT_EQ(candidate_window.position(), 5);
    EXPECT_EQ(candidate_window.candidate(0).value(), "印房");

    EXPECT_EQ(candidate_window.candidate(1).value(), "陰謀");

    EXPECT_EQ(candidate_window.candidate(2).value(), "そのほかの文字種");

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment(0).value(), kKamabokono);
    EXPECT_EQ(conversion.segment(1).value(), "印房");
  }

  converter.Commit(*composer_, Context::default_instance());
  expected_indices.clear();
  {
    composer_->Reset();
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "かまぼこの印房");
    EXPECT_EQ(result.key(), "かまぼこのいんぼう");
    EXPECT_FALSE(converter.IsActive());
  }
}

TEST_F(EngineConverterTest, Transliterations) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterKeyAndPreedit("h", "く");
  composer_->InsertCharacterKeyAndPreedit("J", "ま");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("くま");
    segment->add_candidate()->value = "クマー";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(converter.Convert(*composer_));
  std::vector<int> expected_indices;
  expected_indices.push_back(0);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // Move to the t13n list.
  converter.CandidateNext(*composer_);
  expected_indices[0] = -1;
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_result());
  EXPECT_TRUE(output.has_preedit());
  EXPECT_TRUE(output.has_candidate_window());

  const commands::CandidateWindow& candidate_window = output.candidate_window();
  EXPECT_EQ(candidate_window.size(), 2);  // one candidate + one t13n sub list.
  EXPECT_EQ(candidate_window.focused_index(), 1);
  EXPECT_EQ(candidate_window.candidate(1).value(), "そのほかの文字種");

  std::vector<std::string> t13ns;
  composer_->GetTransliterations(&t13ns);

  EXPECT_TRUE(candidate_window.has_sub_candidate_window());
  EXPECT_EQ(candidate_window.sub_candidate_window().size(), t13ns.size());
  EXPECT_EQ(candidate_window.sub_candidate_window().candidate_size(), 9);

  for (size_t i = 0;
       i < candidate_window.sub_candidate_window().candidate_size(); ++i) {
    EXPECT_EQ(candidate_window.sub_candidate_window().candidate(i).value(),
              t13ns[i]);
  }
}

TEST_F(EngineConverterTest, T13NWithResegmentation) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  {
    Segments segments;
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    CHECK(segment);
    segment->set_key("かまぼこの");
    candidate = segment->add_candidate();
    CHECK(candidate);
    candidate->value = "かまぼこの";

    segment = segments.add_segment();
    CHECK(segment);
    segment->set_key("いんぼう");
    candidate = segment->add_candidate();
    CHECK(candidate);
    candidate->value = "いんぼう";

    InsertASCIISequence("kamabokonoinbou", composer_.get());
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  EXPECT_TRUE(converter.Convert(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  std::vector<int> expected_indices = {0, 0};
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // Test for segment motion. [SegmentFocusRight]
  converter.SegmentFocusRight();
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  // Shrink segment
  {
    Segments segments;
    Segment* segment;
    converter::Candidate* candidate;

    segments.Clear();
    segment = segments.add_segment();

    segment->set_key("かまぼこの");
    candidate = segment->add_candidate();
    candidate->value = "かまぼこの";
    candidate = segment->add_candidate();
    candidate->value = "カマボコの";

    segment = segments.add_segment();
    segment->set_key("いんぼ");
    candidate = segment->add_candidate();
    candidate->value = "インボ";

    segment = segments.add_segment();
    segment->set_key("う");
    candidate = segment->add_candidate();
    candidate->value = "ウ";

    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, ResizeSegment(_, _, _, _))
        .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  }
  converter.SegmentWidthShrink(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices.push_back(0);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // Convert to half katakana. Expected index should be 0.
  converter.ConvertToTransliteration(*composer_,
                                     transliteration::HALF_KATAKANA);
  expected_indices[0] = 0;
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    const commands::Preedit& preedit = output.preedit();
    EXPECT_EQ(preedit.segment_size(), 3);
    EXPECT_EQ(preedit.segment(1).value(), "ｲﾝﾎﾞ");
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }
}

TEST_F(EngineConverterTest, ConvertToHalfWidth) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  std::vector<int> expected_indices;
  composer_->InsertCharacterKeyAndPreedit("a", "あ");
  composer_->InsertCharacterKeyAndPreedit("b", "ｂ");
  composer_->InsertCharacterKeyAndPreedit("c", "ｃ");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("あｂｃ");
    segment->add_candidate()->value = "あべし";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.ConvertToHalfWidth(*composer_));
  expected_indices.push_back(0);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ｱbc");
  }

  // Composition will be transliterated to "ａｂｃ".
  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::FULL_ASCII));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ａｂｃ");
  }

  EXPECT_TRUE(converter.ConvertToHalfWidth(*composer_));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "abc");
  }

  EXPECT_TRUE(converter.ConvertToHalfWidth(*composer_));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ABC");
  }
}

TEST_F(EngineConverterTest, ConvertToHalfWidth2) {
  // http://b/2517514
  // ConvertToHalfWidth converts punctuations differently w/ or w/o kana.
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterKeyAndPreedit("q", "ｑ");
  composer_->InsertCharacterKeyAndPreedit(",", "、");
  composer_->InsertCharacterKeyAndPreedit(".", "。");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("ｑ、。");
    segment->add_candidate()->value = "q,.";
    segment->add_candidate()->value = "q､｡";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.ConvertToHalfWidth(*composer_));
  std::vector<int> expected_indices;
  expected_indices.push_back(0);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "q､｡");
  }
}

TEST_F(EngineConverterTest, SwitchKanaTypeFromCompositionMode) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterKeyAndPreedit("a", "あ");
  composer_->InsertCharacterKeyAndPreedit("b", "ｂ");
  composer_->InsertCharacterKeyAndPreedit("c", "ｃ");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("あｂｃ");
    segment->add_candidate()->value = "あべし";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  std::vector<int> expected_indices = {0};
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "アｂｃ");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ｱbc");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "あｂｃ");
  }
}

TEST_F(EngineConverterTest, SwitchKanaTypeFromConversionMode) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->EditErase();
  composer_->InsertCharacterKeyAndPreedit("ka", "か");
  composer_->InsertCharacterKeyAndPreedit("n", "ん");
  composer_->InsertCharacterKeyAndPreedit("ji", "じ");

  Segments segments;
  {  // Initialize segments.
    Segment* segment = segments.add_segment();
    segment->set_key("かんじ");
    segment->add_candidate()->value = "漢字";
  }
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Convert(*composer_));
  std::vector<int> expected_indices = {0};
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Make sure the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "漢字");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "かんじ");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "カンジ");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "ｶﾝｼﾞ");
  }

  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "かんじ");
  }
}

TEST_F(EngineConverterTest, ResizeSegmentsFailedInSwitchKanaType) {
  const auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // ResizeSegments() is called when the conversion result has multiple
  // segments. Let the underlying converter return the result with two segments.
  Segments segments;
  AddSegmentWithSingleCandidate(&segments, "かな", "カナ");
  AddSegmentWithSingleCandidate(&segments, "たいぷ", "タイプ");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  // Suppose that ResizeSegments() fails for "かな|たいぷ" (UTF8-length is 5).
  static constexpr std::array<const uint8_t, 1> new_sizes_array = {5};
  static constexpr absl::Span<const uint8_t> new_sizes = new_sizes_array;
  EXPECT_CALL(*mock_converter, ResizeSegments(_, _, 0, new_sizes))
      .WillOnce(Return(false));

  // FocusSegmentValue() is called in the last step.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 0))
      .WillOnce(Return(true));

  // Calling SwitchKanaType() with the above set up doesn't crash.
  EXPECT_TRUE(converter.SwitchKanaType(*composer_));
}

TEST_F(EngineConverterTest, NagamochiChecksEverySelectedSegmentBeforeLearning) {
  using A = converter::Attribute;
  struct TestCase {
    uint32_t first;
    uint32_t second;
    bool learnable;
  };
  constexpr TestCase cases[] = {
      {A::NO_HISTORY_LEARNING, A::DEFAULT_ATTRIBUTE, false},
      {A::DEFAULT_ATTRIBUTE, A::NO_LEARNING, false},
      {A::NO_SUGGEST_LEARNING, A::DEFAULT_ATTRIBUTE, true},
  };
  config_->set_use_nagamochi_history(true);
  composer_->InsertCharacterPreedit("かまぼこのいんぼう");
  for (const auto& test : cases) {
    SCOPED_TRACE(test.first);
    auto mock = std::make_shared<MockConverter>();
    EngineConverter converter(mock, request_, config_);
    Segments segments;
    SetKamaboko(&segments);
    // The unselected candidate must have no effect on eligibility.
    auto* first = segments.mutable_conversion_segment(0);
    first->mutable_candidate(0)->attributes |= A::NO_LEARNING;
    first->mutable_candidate(1)->attributes |= test.first;
    segments.mutable_conversion_segment(1)->mutable_candidate(0)->attributes |=
        test.second;
    EXPECT_CALL(*mock, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    ASSERT_TRUE(converter.Convert(*composer_));
    EXPECT_CALL(*mock, FocusSegmentValue(_, 0, 1)).WillOnce(Return(true));
    converter.CandidateNext(*composer_);
    EXPECT_CALL(*mock, CommitSegmentValue(_, 0, 1)).WillOnce(Return(true));
    EXPECT_CALL(*mock, CommitSegmentValue(_, 1, 0)).WillOnce(Return(true));
    EXPECT_CALL(*mock, FinishConversion(_, _));
    converter.Commit(*composer_, Context::default_instance());
    const auto& result = GetResult(converter);
    EXPECT_EQ(result.value(), "カマボコの陰謀");
    EXPECT_EQ(result.has_selected_alternative(), test.learnable);
    if (test.learnable) EXPECT_TRUE(result.selected_alternative());
  }
}

TEST_F(EngineConverterTest, CommitFirstSegment) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  composer_->InsertCharacterPreedit("かまぼこ");
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";

  composer_->InsertCharacterPreedit(kKamabokono + kInbou);
  EXPECT_TRUE(converter.Convert(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  std::vector<int> expected_indices = {0, 0};
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the conversion.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment(0).value(), kKamabokono);
    EXPECT_EQ(conversion.segment(1).value(), "陰謀");
  }

  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices[0] += 1;
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the conversion.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment(0).value(), "カマボコの");
    EXPECT_EQ(conversion.segment(1).value(), "陰謀");
  }

  {  // Initialization of CommitSegments.
    Segments segments_after_submit;
    Segment* segment = segments_after_submit.add_segment();
    segment->set_key("いんぼう");
    segment->add_candidate()->value = "陰謀";
    segment->add_candidate()->value = "印房";
    EXPECT_CALL(*mock_converter, CommitSegments(_, _))
        .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  }
  size_t size;
  converter.CommitFirstSegment(*composer_, Context::default_instance(), &size);
  expected_indices.erase(expected_indices.begin(),
                         expected_indices.begin() + 1);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_EQ(size, Util::CharsLen(kKamabokono));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
}

TEST_F(EngineConverterTest, CommitHeadToFocusedSegments) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  const std::string kIberiko = "いべりこ";
  const std::string kNekowo = "ねこを";
  const std::string kItadaita = "いただいた";
  {  // Three segments as the result of conversion.
    Segments segments;
    Segment* segment;
    converter::Candidate* candidate;

    segment = segments.add_segment();
    segment->set_key(kIberiko);
    candidate = segment->add_candidate();
    candidate->value = "イベリコ";

    segment = segments.add_segment();
    segment->set_key(kNekowo);
    candidate = segment->add_candidate();
    candidate->value = "猫を";

    segment = segments.add_segment();
    segment->set_key(kItadaita);
    candidate = segment->add_candidate();
    candidate->value = "頂いた";

    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }

  composer_->InsertCharacterPreedit(kIberiko + kNekowo + kItadaita);
  EXPECT_TRUE(converter.Convert(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  // Here [イベリコ]|猫を|頂いた

  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();
  // Here イベリコ|[猫を]|頂いた

  {  // Initialization of CommitSegments.
    Segments segments;
    Segment* segment;
    converter::Candidate* candidate;

    segment = segments.add_segment();
    segment->set_key(kItadaita);
    candidate = segment->add_candidate();
    candidate->value = "頂いた";
    EXPECT_CALL(*mock_converter, CommitSegments(_, _))
        .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  }
  size_t size;
  converter.CommitHeadToFocusedSegments(*composer_, Context::default_instance(),
                                        &size);
  // Here 頂いた
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_EQ(size, Util::CharsLen(kIberiko + kNekowo));
  EXPECT_TRUE(converter.IsActive());
}

TEST_F(EngineConverterTest, CommitHeadToFocusedSegmentsAtLastSegment) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  SetKamaboko(&segments);
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";

  composer_->InsertCharacterPreedit(kKamabokono + kInbou);
  EXPECT_TRUE(converter.Convert(*composer_));
  // Here [かまぼこの]|陰謀

  converter.SegmentFocusRight();
  // Here かまぼこの|[陰謀]

  size_t size;
  // All the segments should be committed.
  converter.CommitHeadToFocusedSegments(*composer_, Context::default_instance(),
                                        &size);
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_EQ(size, 0);
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, CommitConvertedBracketPairText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  const std::string kKakko = "かっこ";

  {  // Initialize segments.
    segments.Clear();
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kKakko);
    candidate = segment->add_candidate();
    candidate->value = "（）";
    candidate->key = kKakko;
    candidate->content_key = kKakko;
    candidate = segment->add_candidate();
    candidate->value = "「」";
    candidate->key = kKakko;
    candidate->content_key = kKakko;
  }

  composer_->InsertCharacterPreedit(kKakko);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the candidate list.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& preedit = output.preedit();
    EXPECT_EQ(preedit.segment_size(), 1);
    EXPECT_EQ(preedit.segment(0).value(), kKakko);

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), "（）");
    EXPECT_FALSE(candidate_window.has_focused_index());
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  // FinishConversion is expected to return empty Segments.
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SetArgPointee<1>(Segments()));

  size_t committed_key_size = 0;
  converter.CommitSuggestionByIndex(1, *composer_, Context::default_instance(),
                                    &committed_key_size);
  expected_indices.clear();
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(committed_key_size, EngineConverter::kConsumedAllCharacters);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "「」");
    EXPECT_EQ(result.key(), kKakko);
    EXPECT_EQ(result.cursor_offset(), -1);
    EXPECT_EQ(GetState(converter), EngineConverterInterface::COMPOSITION);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, CommitPreedit) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  std::vector<int> expected_indices;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  converter.CommitPreedit(*composer_, Context::default_instance());
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), kChars_Aiueo);
    EXPECT_EQ(result.key(), kChars_Aiueo);

    EXPECT_EQ(result.tokens_size(), 1);
    EXPECT_EQ(result.tokens(0).key(), kChars_Aiueo);
    EXPECT_EQ(result.tokens(0).value(), kChars_Aiueo);
    EXPECT_EQ(result.tokens(0).lid(), -1);
    EXPECT_EQ(result.tokens(0).rid(), -1);
  }
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, CommitPreeditBracketPairText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  std::vector<int> expected_indices;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  composer_->InsertCharacterPreedit("（）");
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  converter.CommitPreedit(*composer_, Context::default_instance());
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "（）");
    EXPECT_EQ(result.key(), "（）");
    EXPECT_EQ(result.cursor_offset(), -1);
  }

  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, ClearSegmentsBeforeSuggest) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Call Suggest() and sets the segments of converter to the following one.
  const Segments& segments = GetSegmentsTest();
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  composer_->InsertCharacterPreedit("てすと");
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);

  // Then, call Suggest() again. It should be called with brand new segments.
  Segments empty;
  EXPECT_CALL(*mock_converter,
              StartPrediction(_, Pointee(EqualsSegments(empty))))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
}

TEST_F(EngineConverterTest, PredictIsNotCalledInPredictionState) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Call Predict() and sets the segments of converter to the following one. By
  // calling Predict(), converter enters PREDICTION state.
  const Segments& segments = GetSegmentsTest();
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
  composer_->InsertCharacterPreedit("てすと");
  EXPECT_TRUE(converter.Predict(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);

  // Then, call Predict() again. PredictForRequest() is not called.
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .Times(0);
  EXPECT_CALL(*mock_converter, PrependCandidates(_, _, _))
      .WillOnce(SetArgPointee<2>(segments));
  EXPECT_TRUE(converter.Predict(*composer_));
}

TEST_F(EngineConverterTest, CommitSuggestionByIndex) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  {  // Initialize mock segments for suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->key = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->key = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& preedit = output.preedit();
    EXPECT_EQ(preedit.segment_size(), 1);
    EXPECT_EQ(preedit.segment(0).value(), kChars_Mo);

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_FALSE(candidate_window.has_focused_index());
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }

  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  // FinishConversion is expected to return empty Segments.
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SetArgPointee<1>(Segments()));

  size_t committed_key_size = 0;
  converter.CommitSuggestionByIndex(1, *composer_, Context::default_instance(),
                                    &committed_key_size);
  expected_indices.clear();
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(committed_key_size, EngineConverter::kConsumedAllCharacters);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), kChars_Momonga);
    EXPECT_EQ(result.key(), kChars_Momonga);
    EXPECT_EQ(GetState(converter), EngineConverterInterface::COMPOSITION);
    EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  }
}

TEST_F(EngineConverterTest, CommitSuggestionById) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  {  // Initialize mock segments for suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->key = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->key = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);

  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // FinishConversion is expected to return empty Segments.
  constexpr int kCandidateIndex = 1;
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SetArgPointee<1>(Segments()));
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, kCandidateIndex))
      .WillOnce(DoAll(SetArgPointee<0>(segments), Return(true)));
  size_t committed_key_size = 0;
  converter.CommitSuggestionById(kCandidateIndex, *composer_,
                                 Context::default_instance(),
                                 &committed_key_size);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices.clear();
  composer_->Reset();
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(committed_key_size, EngineConverter::kConsumedAllCharacters);
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), kChars_Momonga);
    EXPECT_EQ(result.key(), kChars_Momonga);
    EXPECT_EQ(GetState(converter), EngineConverterInterface::COMPOSITION);
  }
}

TEST_F(EngineConverterTest, PartialPrediction) {
  request_test_util::FillMobileRequest(request_.get());
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments1, segments2;
  Segments suggestion_segments;
  const std::string kChars_Kokode = "ここで";
  const std::string kChars_Hakimonowo = "はきものを";

  {  // Initialize mock segments for partial prediction
    Segment* segment = segments1.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Kokode);
    candidate = segment->add_candidate();
    candidate->value = "此処では";
    candidate->key = kChars_Kokode;
    candidate->content_key = kChars_Kokode;
    candidate->attributes = converter::Attribute::PARTIALLY_KEY_CONSUMED;
    candidate->consumed_key_size = Util::CharsLen(kChars_Kokode);
  }

  // Suggestion that matches to the same key by its prefix.
  // Should not be used by partial prediction.
  {
    Segment* segment = suggestion_segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Kokode);
    candidate = segment->add_candidate();
    candidate->value = "ここでは着物を";
    candidate->key = "ここではきものを";
    candidate->content_key = candidate->key;
    candidate = segment->add_candidate();
  }

  {  // Initialize mock segments for prediction
    Segment* segment = segments2.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Hakimonowo);
    candidate = segment->add_candidate();
    candidate->value = "此処では";
    candidate->key = kChars_Hakimonowo;
    candidate->content_key = kChars_Hakimonowo;
  }

  // "ここではきものを|"    ("|" is cursor position)
  composer_->InsertCharacterPreedit(kChars_Kokode + kChars_Hakimonowo);
  composer_->MoveCursorToEnd();
  // Prediction for "ここではきものを".
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(suggestion_segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // "|ここではきものを"    ("|" is cursor position)
  composer_->MoveCursorTo(0);

  // Prediction for "ここではきものを".
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(suggestion_segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // "ここで|はきものを"    ("|" is cursor position)
  composer_->MoveCursorTo(3);

  // Partial prediction for "ここで"
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments1), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // commit partial suggestion
  size_t committed_key_size = 0;
  EXPECT_CALL(*mock_converter,
              CommitPartialSuggestionSegmentValue(_, _, _, _, _))
      .WillOnce(DoAll(SetArgPointee<0>(segments2), Return(true)));
  converter.CommitSuggestionById(0, *composer_, Context::default_instance(),
                                 &committed_key_size);
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_EQ(committed_key_size, Util::CharsLen(kChars_Kokode));
  // Indices should be {0} since there is another segment.
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the result
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "此処では");
    EXPECT_EQ(result.key(), kChars_Kokode);
    EXPECT_EQ(GetState(converter), EngineConverterInterface::SUGGESTION);
  }
}

TEST_F(EngineConverterTest, SuggestAndPredict) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  const Segments suggest_segments = []() {
    // Initialize mock segments for suggestion
    Segments segments;
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
    return segments;
  }();
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Action 1. Suggest()
  // ["もずくす", "ももんが"] will be suggested.
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(suggest_segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));

  Mock::VerifyAndClearExpectations(&mock_converter);

  std::vector<int> expected_indices = {0};
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {  // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_TRUE(output.candidate_window().has_footer());
#if defined(CHANNEL_DEV) && defined(GOOGLE_JAPANESE_INPUT_BUILD)
    EXPECT_FALSE(output.candidate_window().footer().has_label());
    EXPECT_TRUE(output.candidate_window().footer().has_sub_label());
#else   // CHANNEL_DEV && GOOGLE_JAPANESE_INPUT_BUILD
    EXPECT_TRUE(output.candidate_window().footer().has_label());
    EXPECT_FALSE(output.candidate_window().footer().has_sub_label());
#endif  // CHANNEL_DEV && GOOGLE_JAPANESE_INPUT_BUILD
    EXPECT_FALSE(output.candidate_window().footer().index_visible());
    EXPECT_FALSE(output.candidate_window().footer().logo_visible());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_FALSE(candidate_window.has_focused_index());
  }

  // Action 2. Predict()
  // ["もずくす", "ももんが"] will be shown as prediction.
  // "もずくす" is focused.
  //
  // Since Suggest() was called, the converter stores its results internally. In
  // this case, the prediction is not triggered.
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .Times(0);
  // b/417900855: Post processing should be called for the previous segments.
  // We have different rewriter set for prediction and suggestion.
  EXPECT_CALL(*mock_converter,
              PrependCandidates(
                  _, EqualsSegment(suggest_segments.conversion_segment(0)), _))
      .WillOnce(SetArgPointee<2>(suggest_segments));
  EXPECT_TRUE(converter.Predict(*composer_));

  Mock::VerifyAndClearExpectations(&mock_converter);

  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_FALSE(output.candidate_window().footer().has_label());
    EXPECT_TRUE(output.candidate_window().footer().index_visible());
    EXPECT_FALSE(output.candidate_window().footer().logo_visible());

    // Check the conversion
    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), kChars_Mozukusu);

    // Check the candidate list
    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    // Candidates should be the same as suggestion
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_EQ(candidate_window.candidate(1).value(), kChars_Momonga);
    EXPECT_TRUE(candidate_window.has_focused_index());
    EXPECT_EQ(candidate_window.focused_index(), 0);
  }

  // Action 3. CandidateNext()
  // "ももんが" is focused.

  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  Mock::VerifyAndClearExpectations(&mock_converter);

  // Action 4. CandidateNext()
  // Prediction is expanded.
  // converter returns:
  // ["もずくす", "ももんが", "もずく", "ももんが", "モンドリアン"]
  // output is deduped:
  // ["もずくす", "ももんが", "もずく", "モンドリアン"]
  // "もずく" is focused.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 2))
      .WillOnce(Return(true));
  const Segments expanded_segments = []() {
    Segments segments;
    // Initialize mock segments for prediction
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    // From previous suggestion
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
    // From prediction
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozuku;
    candidate->content_key = kChars_Mozuku;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
    candidate = segment->add_candidate();
    candidate->value = "モンドリアン";
    candidate->content_key = "もんどりあん";
    return segments;
  }();
  EXPECT_CALL(*mock_converter,
              StartPredictionWithPreviousSuggestion(
                  _, EqualsSegment(suggest_segments.conversion_segment(0)), _))
      .WillRepeatedly(DoAll(SetArgPointee<2>(expanded_segments), Return(true)));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices[0] += 2;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  {
    // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    // Candidates should be merged with the previous suggestions.
    EXPECT_EQ(candidate_window.size(), 4);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_EQ(candidate_window.candidate(1).value(), kChars_Momonga);
    EXPECT_EQ(candidate_window.candidate(2).value(), kChars_Mozuku);
    EXPECT_EQ(candidate_window.candidate(3).value(), "モンドリアン");
    EXPECT_TRUE(candidate_window.has_focused_index());
  }

  // Action 5. CandidateNext()
  // "モンドリアン" is focused.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 4))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  expected_indices[0] += 1;
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);

  // Action 6. Commit()
  // Commit "モンドリアン".
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 4))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, FinishConversion(_, _));
  converter.Commit(*composer_, Context::default_instance());
  Mock::VerifyAndClearExpectations(&mock_converter);
  composer_->Reset();
  expected_indices.clear();
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {  // Check the submitted value
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Result& result = output.result();
    EXPECT_EQ(result.value(), "モンドリアン");
    EXPECT_EQ(result.key(), "もんどりあん");
  }

  // Action 7. Predict() (Next Word Prediction)
  // After commit, the state should be reset. Thus, calling prediction before
  // suggestion should trigger StartPrediction().
  const Segment kEmptySegment;
  const Segments nwp_segments = []() {
    Segments segments;
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    candidate = segment->add_candidate();
    candidate->value = "が";
    candidate->content_key = "が";
    candidate = segment->add_candidate();
    candidate->value = "の";
    candidate->content_key = "の";
    return segments;
  }();
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(
                                   _, EqualsSegment(kEmptySegment), _))
      .WillOnce(DoAll(SetArgPointee<2>(nwp_segments), Return(true)));
  expected_indices.push_back(0);
  EXPECT_TRUE(converter.Predict(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());
  EXPECT_SELECTED_CANDIDATE_INDICES_EQ(converter, expected_indices);
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    // Check the composition
    const commands::Preedit& composition = output.preedit();
    EXPECT_EQ(composition.segment_size(), 1);
    EXPECT_EQ(composition.segment(0).value(), "が");

    // Check the candidate list
    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    // Candidates should NOT be merged with the previous suggestions.
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), "が");
    EXPECT_EQ(candidate_window.candidate(1).value(), "の");
    EXPECT_TRUE(candidate_window.has_focused_index());
  }
}

TEST_F(EngineConverterTest, SuggestFillIncognitoCandidateWords) {
  Segments segments;
  {  // Initialize mock segments for suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // A matcher to test if the given conversion request sets incognito_mode().
  constexpr auto IsIncognitoConversionRequest = [](bool is_incognito) {
    return Property(&ConversionRequest::incognito_mode, Eq(is_incognito));
  };
  {
    request_->set_fill_incognito_candidate_words(false);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter,
                StartPrediction(IsIncognitoConversionRequest(false), _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_FALSE(output.has_incognito_candidate_words());
  }
  {
    request_->set_fill_incognito_candidate_words(true);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter,
                StartPrediction(IsIncognitoConversionRequest(false), _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    EXPECT_CALL(*mock_converter,
                StartPrediction(IsIncognitoConversionRequest(true), _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_TRUE(output.has_incognito_candidate_words());
  }
}

TEST_F(EngineConverterTest, SuggestFillIncognitoCandidateWordsEmptySegments) {
  Segments segments;
  {  // Initialize mock segments for suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // A matcher to test if the given conversion request sets incognito_mode().
  constexpr auto IsIncognitoConversionRequest = [](bool is_incognito) {
    return Property(&ConversionRequest::incognito_mode, Eq(is_incognito));
  };
  request_->set_fill_incognito_candidate_words(true);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Normal suggestion succeeds, but the incognito suggestion fails to produce
  // any candidates.  In this case |incognito_segments_| is left empty even
  // though the request asks to fill incognito candidate words.
  // FillOutput must not access out-of-bounds segments, and must not materialize
  // the field either, so has_incognito_candidate_words() stays false.
  EXPECT_CALL(*mock_converter,
              StartPrediction(IsIncognitoConversionRequest(false), _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_CALL(*mock_converter,
              StartPrediction(IsIncognitoConversionRequest(true), _))
      .WillOnce(Return(false));

  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_incognito_candidate_words());
}

TEST_F(EngineConverterTest, OnePhaseSuggestion) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  request_->set_mixed_conversion(true);
  Segments segments;
  {  // Initialize mock segments for suggestion (internally prediction)
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozuku;
    candidate->content_key = kChars_Mozuku;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
    candidate = segment->add_candidate();
    candidate->value = "モンドリアン";
    candidate->content_key = "もんどりあん";
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion (internally prediction)
  // Use "prediction" mock as this suggestion uses prediction internally.
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 3);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozuku);
    EXPECT_EQ(candidate_window.candidate(1).value(), kChars_Momonga);
    EXPECT_EQ(candidate_window.candidate(2).value(), "モンドリアン");
    EXPECT_FALSE(candidate_window.has_focused_index());
  }
}

TEST_F(EngineConverterTest, SuppressSuggestionWhenNotRequested) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _)).Times(0);
  // No candidates should be visible because we are on password field.

  ConversionPreferences conversion_preferences =
      converter.conversion_preferences();
  conversion_preferences.request_suggestion = false;
  EXPECT_FALSE(converter.Suggest(*composer_, Context::default_instance(),
                                 conversion_preferences));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, SuppressSuggestionOnPasswordField) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  composer_->SetInputFieldType(Context::PASSWORD);
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _)).Times(0);

  // No candidates should be visible because we are on password field.
  EXPECT_FALSE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_FALSE(IsCandidateListVisible(converter));
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, AppendCandidateList) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  SetState(EngineConverterInterface::CONVERSION, &converter);
  converter.set_use_cascading_window(true);
  Segments segments;

  {
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());

    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::CONVERSION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    // 3 == hiragana cand, katakana cand and sub candidate list.
    EXPECT_EQ(candidate_list.size(), 3);
    EXPECT_TRUE(candidate_list.focused());
    size_t sub_cand_list_count = 0;
    for (size_t i = 0; i < candidate_list.size(); ++i) {
      if (candidate_list.candidate(i).HasSubcandidateList()) {
        ++sub_cand_list_count;
      }
    }
    // Sub candidate list for T13N.
    EXPECT_EQ(sub_cand_list_count, 1);
  }
  {
    Segment* segment = segments.mutable_conversion_segment(0);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->value = "あいうえお_2";
    // New meta candidates.
    // They should be ignored.
    std::vector<converter::Candidate>* meta_candidates =
        segment->mutable_meta_candidates();
    meta_candidates->clear();
    meta_candidates->resize(1);
    meta_candidates->at(0).value = "t13nValue";
    meta_candidates->at(0).content_value = "t13nValue";
    meta_candidates->at(0).content_key = segment->key();

    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::CONVERSION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    // 4 == hiragana cand, katakana cand, hiragana cand2
    // and sub candidate list.
    EXPECT_EQ(candidate_list.size(), 4);
    EXPECT_TRUE(candidate_list.focused());
    size_t sub_cand_list_count = 0;
    std::set<int> id_set;
    for (size_t i = 0; i < candidate_list.size(); ++i) {
      if (candidate_list.candidate(i).HasSubcandidateList()) {
        ++sub_cand_list_count;
      } else {
        // No duplicate ids are expected.
        int id = candidate_list.candidate(i).id();
        // EXPECT_EQ(iterator, iterator) might cause compile error in specific
        // environment.
        EXPECT_TRUE(id_set.end() == id_set.find(id));
        id_set.insert(id);
      }
    }
    // Sub candidate list shouldn't be duplicated.
    EXPECT_EQ(sub_cand_list_count, 1);
  }
}

TEST_F(EngineConverterTest, AppendCandidateListForRequestTypes) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  SetState(EngineConverterInterface::SUGGESTION, &converter);
  Segments segments;

  {
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::SUGGESTION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    EXPECT_FALSE(candidate_list.focused());
  }

  segments.Clear();
  {
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::PARTIAL_SUGGESTION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    EXPECT_FALSE(candidate_list.focused());
  }

  segments.Clear();
  {
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    SetSegments(segments, &converter);
    AppendCandidateList(ConversionRequest::PARTIAL_PREDICTION, &converter);
    const CandidateList& candidate_list = GetCandidateList(converter);
    EXPECT_FALSE(candidate_list.focused());
  }
}

TEST_F(EngineConverterTest, ReloadConfig) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetAiueo(&segments);
  composer_->InsertCharacterPreedit("あいうえお");
  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("aiueo");
  EXPECT_TRUE(converter.Convert(*composer_));
  converter.SetCandidateListVisible(true);

  {  // Set OperationPreferences
    converter.set_use_cascading_window(false);
    converter.set_selection_shortcut(config::Config::SHORTCUT_123456789);
    EXPECT_TRUE(IsCandidateListVisible(converter));
  }
  {  // Check the config update
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.candidate(0).annotation().shortcut(), "1");
    EXPECT_EQ(candidate_window.candidate(1).annotation().shortcut(), "2");
  }

  {  // Set OperationPreferences #2
    converter.set_use_cascading_window(false);
    converter.set_selection_shortcut(config::Config::NO_SHORTCUT);
  }
  {  // Check the config update
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_TRUE(candidate_window.candidate(0).annotation().shortcut().empty());
    EXPECT_TRUE(candidate_window.candidate(1).annotation().shortcut().empty());
  }
}

TEST_F(EngineConverterTest, OutputAllCandidateWords) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetKamaboko(&segments);
  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";
  composer_->InsertCharacterPreedit(kKamabokono + kInbou);
  FillT13Ns(&segments, composer_.get());

  commands::Output output;

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Convert(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  {
    ASSERT_TRUE(converter.IsActive());
    EXPECT_FALSE(IsCandidateListVisible(converter));

    output.Clear();
    converter.PopOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());
    EXPECT_TRUE(output.has_all_candidate_words());

    EXPECT_EQ(output.all_candidate_words().focused_index(), 0);
    EXPECT_EQ(output.all_candidate_words().category(), commands::CONVERSION);
    // [ "かまぼこの", "カマボコの", "カマボコノ" (t13n), "かまぼこの" (t13n),
    //   "ｶﾏﾎﾞｺﾉ" (t13n) ]
    EXPECT_EQ(output.all_candidate_words().candidates_size(), 5);
  }

  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  {
    ASSERT_TRUE(converter.IsActive());
    EXPECT_TRUE(IsCandidateListVisible(converter));

    output.Clear();
    converter.PopOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());
    EXPECT_TRUE(output.has_all_candidate_words());

    EXPECT_EQ(output.all_candidate_words().focused_index(), 1);
    EXPECT_EQ(output.all_candidate_words().category(), commands::CONVERSION);
    // [ "かまぼこの", "カマボコの", "カマボコノ" (t13n), "かまぼこの" (t13n),
    //   "ｶﾏﾎﾞｺﾉ" (t13n) ]
    EXPECT_EQ(output.all_candidate_words().candidates_size(), 5);
  }

  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();
  Mock::VerifyAndClearExpectations(&mock_converter);
  {
    ASSERT_TRUE(converter.IsActive());
    EXPECT_FALSE(IsCandidateListVisible(converter));

    output.Clear();
    converter.PopOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());
    EXPECT_TRUE(output.has_all_candidate_words());

    EXPECT_EQ(output.all_candidate_words().focused_index(), 0);
    EXPECT_EQ(output.all_candidate_words().category(), commands::CONVERSION);
    // [ "陰謀", "印房", "インボウ" (t13n), "いんぼう" (t13n), "ｲﾝﾎﾞｳ" (t13n) ]
    EXPECT_EQ(output.all_candidate_words().candidates_size(), 5);
  }
}

TEST_F(EngineConverterTest, GetPreeditAndGetConversion) {
  Segments segments;

  Segment* segment;
  converter::Candidate* candidate;

  segment = segments.add_segment();
  segment->set_segment_type(Segment::HISTORY);
  segment->set_key("[key:history1]");
  candidate = segment->add_candidate();
  candidate->content_key = "[content_key:history1-1]";
  candidate = segment->add_candidate();
  candidate->content_key = "[content_key:history1-2]";

  segment = segments.add_segment();
  segment->set_segment_type(Segment::FREE);
  segment->set_key("[key:conversion1]");
  candidate = segment->add_candidate();
  candidate->key = "[key:conversion1-1]";
  candidate->content_key = "[content_key:conversion1-1]";
  candidate->value = "[value:conversion1-1]";
  candidate->content_value = "[content_value:conversion1-1]";
  candidate = segment->add_candidate();
  candidate->key = "[key:conversion1-2]";
  candidate->content_key = "[content_key:conversion1-2]";
  candidate->value = "[value:conversion1-2]";
  candidate->content_value = "[content_value:conversion1-2]";
  {
    // PREDICTION
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
    EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
        .WillOnce(Return(true));
    converter.Predict(*composer_);
    converter.CandidateNext(*composer_);
    std::string preedit;
    GetPreedit(converter, 0, 1, &preedit);
    EXPECT_EQ(preedit, "[content_key:conversion1-2]");
    std::string conversion;
    GetConversion(converter, 0, 1, &conversion);
    EXPECT_EQ(conversion, "[value:conversion1-2]");
  }
  {
    // SUGGESTION
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Suggest(*composer_, Context::default_instance());
    std::string preedit;
    GetPreedit(converter, 0, 1, &preedit);
    EXPECT_EQ(preedit, "[content_key:conversion1-1]");
    std::string conversion;
    GetConversion(converter, 0, 1, &conversion);
    EXPECT_EQ(conversion, "[value:conversion1-1]");
  }
  segment = segments.add_segment();
  segment->set_segment_type(Segment::FREE);
  segment->set_key("[key:conversion2]");
  candidate = segment->add_candidate();
  candidate->key = "[key:conversion2-1]";
  candidate->content_key = "[content_key:conversion2-1]";
  candidate->value = "[value:conversion2-1]";
  candidate->content_value = "[content_value:conversion2-1]";
  candidate = segment->add_candidate();
  candidate->key = "[key:conversion2-2]";
  candidate->content_key = "[content_key:conversion2-2]";
  candidate->value = "[value:conversion2-2]";
  candidate->content_value = "[content_value:conversion2-2]";
  {
    // CONVERSION
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
        .WillOnce(Return(true));
    converter.Convert(*composer_);
    converter.CandidateNext(*composer_);
    std::string preedit;
    GetPreedit(converter, 0, 2, &preedit);
    EXPECT_EQ(preedit, "[key:conversion1][key:conversion2]");
    std::string conversion;
    GetConversion(converter, 0, 2, &conversion);
    EXPECT_EQ(conversion, "[value:conversion1-2][value:conversion2-1]");
  }
}

TEST_F(EngineConverterTest, GetAndSetSegments) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;

  // Set history segments.
  const std::string kHistoryInput[] = {"車で", "行く"};
  for (size_t i = 0; i < std::size(kHistoryInput); ++i) {
    Segment* segment = segments.add_segment();
    segment->set_segment_type(Segment::HISTORY);
    converter::Candidate* candidate = segment->add_candidate();
    candidate->value = kHistoryInput[i];
  }
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SetArgPointee<1>(segments));
  converter.CommitPreedit(*composer_, Context::default_instance());

  Segments src;
  GetSegments(converter, &src);
  ASSERT_EQ(src.history_segments_size(), 2);
  EXPECT_EQ(src.history_segment(0).candidate(0).value, "車で");
  EXPECT_EQ(src.history_segment(1).candidate(0).value, "行く");

  src.mutable_history_segment(0)->mutable_candidate(0)->value = "歩いて";
  Segment* segment = src.add_segment();
  segment->set_segment_type(Segment::FREE);
  converter::Candidate* candidate = segment->add_candidate();
  candidate->value = "?";

  SetSegments(src, &converter);

  Segments dest;
  GetSegments(converter, &dest);

  ASSERT_EQ(dest.history_segments_size(), 2);
  ASSERT_EQ(dest.conversion_segments_size(), 1);
  EXPECT_EQ(dest.history_segment(0).candidate(0).value,
            src.history_segment(0).candidate(0).value);
  EXPECT_EQ(dest.history_segment(1).candidate(0).value,
            src.history_segment(1).candidate(0).value);
  EXPECT_EQ(dest.history_segment(2).candidate(0).value,
            src.history_segment(2).candidate(0).value);
}

TEST_F(EngineConverterTest, Clone) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter src(mock_converter, request_, config_);

  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";
  const std::string kInbouKanji = "陰謀";

  {  // create source converter
    Segments segments;
    SetKamaboko(&segments);

    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));

    src.set_use_cascading_window(false);
    src.set_selection_shortcut(config::Config::SHORTCUT_123456789);
  }

  {  // validation
    // Copy and validate
    std::unique_ptr<EngineConverter> dest(src.Clone());
    ASSERT_TRUE(dest.get() != nullptr);
    ExpectSameEngineConverter(src, *dest);

    // Convert source
    EXPECT_TRUE(src.Convert(*composer_));
    EXPECT_TRUE(src.IsActive());

    // Convert destination and validate
    EXPECT_TRUE(dest->Convert(*composer_));
    ExpectSameEngineConverter(src, *dest);

    // Copy converted and validate
    dest.reset(src.Clone());
    ASSERT_TRUE(dest.get() != nullptr);
    ExpectSameEngineConverter(src, *dest);
  }
}

// Suggest() in the suggestion state was not accepted.  (http://b/1948334)
TEST_F(EngineConverterTest, Issue1948334) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  {  // Initialize mock segments for the first suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }
  composer_->InsertCharacterPreedit(kChars_Mo);

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());

  segments.Clear();
  {  // Initialize mock segments for the second suggestion
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("もず");
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozukusu;
    candidate->content_key = kChars_Mozukusu;
  }
  composer_->InsertCharacterPreedit("もず");

  // Suggestion
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());

  {  // Check the candidate list
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    // Candidates should be merged with the previous suggestions.
    EXPECT_EQ(candidate_window.size(), 1);
    EXPECT_EQ(candidate_window.candidate(0).value(), kChars_Mozukusu);
    EXPECT_FALSE(candidate_window.has_focused_index());
  }
}

TEST_F(EngineConverterTest, Issue1960362) {
  // Testcase against http://b/1960362, a candidate list was not
  // updated when ConvertToTransliteration changed the size of segments.

  table_->AddRule("zyu", "ZYU", "");
  table_->AddRule("jyu", "ZYU", "");
  table_->AddRule("tt", "XTU", "t");
  table_->AddRule("ta", "TA", "");

  composer_->InsertCharacter("j");
  composer_->InsertCharacter("y");
  composer_->InsertCharacter("u");
  composer_->InsertCharacter("t");

  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* segment;
    converter::Candidate* candidate;

    segment = segments.add_segment();
    segment->set_key("ZYU");
    candidate = segment->add_candidate();
    candidate->value = "[ZYU]";
    candidate->content_key = "[ZYU]";

    segment = segments.add_segment();
    segment->set_key("t");
    candidate = segment->add_candidate();
    candidate->value = "[t]";
    candidate->content_key = "[t]";
  }

  Segments resized_segments;
  {
    Segment* segment = resized_segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("ZYUt");
    candidate = segment->add_candidate();
    candidate->value = "[ZYUt]";
    candidate->content_key = "[ZYUt]";
  }
  FillT13Ns(&segments, composer_.get());
  FillT13Ns(&resized_segments, composer_.get());

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillRepeatedly(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_CALL(*mock_converter, ResizeSegment(_, _, _, _))
      .WillRepeatedly(DoAll(SetArgPointee<0>(resized_segments), Return(true)));
  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HALF_ASCII));
  EXPECT_FALSE(IsCandidateListVisible(converter));

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_result());
  EXPECT_TRUE(output.has_preedit());
  EXPECT_FALSE(output.has_candidate_window());

  const commands::Preedit& conversion = output.preedit();
  EXPECT_EQ(conversion.segment(0).value(), "jyut");
}

TEST_F(EngineConverterTest, Issue1978201) {
  // This is a unittest against http://b/1978201
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  composer_->InsertCharacterPreedit(kChars_Mo);

  {  // Initialize mock segments for prediction
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key(kChars_Mo);
    candidate = segment->add_candidate();
    candidate->value = kChars_Mozuku;
    candidate->content_key = kChars_Mozuku;
    candidate = segment->add_candidate();
    candidate->value = kChars_Momonga;
    candidate->content_key = kChars_Momonga;
  }

  // Prediction
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillRepeatedly(DoAll(SetArgPointee<2>(segments), Return(true)));

  EXPECT_TRUE(converter.Predict(*composer_));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the conversion
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), kChars_Mozuku);
  }

  // Meaningless segment manipulations.
  converter.SegmentWidthShrink(*composer_);
  converter.SegmentFocusLeft();
  converter.SegmentFocusLast();

  {  // Check the conversion again
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), kChars_Mozuku);
  }
}

TEST_F(EngineConverterTest, Issue1981020) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  // "〜〜〜〜" U+301C * 4
  const std::string wave_dash_301c = "〜〜〜〜";
  composer_->InsertCharacterPreedit(wave_dash_301c);
  Segments segments;
  EXPECT_CALL(*mock_converter, FinishConversion(_, _))
      .WillOnce(SaveArgPointee<1>(&segments));
  converter.CommitPreedit(*composer_, Context::default_instance());

#ifdef _WIN32
  // "～～～～" U+FF5E * 4
  const std::string fullwidth_tilde_ff5e = "～～～～";
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).value,
            fullwidth_tilde_ff5e);
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).content_value,
            fullwidth_tilde_ff5e);
#else   // _WIN32
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).value, wave_dash_301c);
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).content_value,
            wave_dash_301c);
#endif  // _WIN32
}

TEST_F(EngineConverterTest, Issue2029557) {
  // Unittest against http://b/2029557
  // a<tab><F6> raised a DCHECK error.
  auto mock_converter = std::make_shared<MockConverter>();

  EngineConverter converter(mock_converter, request_, config_);
  // Composition (as "a")
  composer_->InsertCharacterPreedit("a");

  // Prediction (as <tab>)
  Segments segments;
  SetAiueo(&segments);
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
  EXPECT_TRUE(converter.Predict(*composer_));
  EXPECT_TRUE(converter.IsActive());

  // Transliteration (as <F6>)
  segments.Clear();
  Segment* segment = segments.add_segment();
  segment->set_key("a");
  converter::Candidate* candidate = segment->add_candidate();
  candidate->value = "a";

  FillT13Ns(&segments, composer_.get());
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  EXPECT_TRUE(converter.ConvertToTransliteration(*composer_,
                                                 transliteration::HIRAGANA));
  EXPECT_TRUE(converter.IsActive());
}

TEST_F(EngineConverterTest, Issue2031986) {
  // Unittest against http://b/2031986
  // aaaaa<Shift+Enter> raised a CRT error.
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  {  // Initialize a suggest result triggered by "aaaa".
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("aaaa");
    converter::Candidate* candidate;
    candidate = segment->add_candidate();
    candidate->value = "AAAA";
    candidate = segment->add_candidate();
    candidate->value = "Aaaa";
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  }
  // Get suggestion
  composer_->InsertCharacterPreedit("aaaa");
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_TRUE(converter.IsActive());

  {  // Initialize no suggest result triggered by "aaaaa".
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("aaaaa");
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(false)));
  }
  // Hide suggestion
  composer_->InsertCharacterPreedit("a");
  EXPECT_FALSE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_FALSE(converter.IsActive());
}

TEST_F(EngineConverterTest, Issue2040116) {
  // Unittest against http://b/2040116
  //
  // It happens when the first Predict returns results but the next
  // MaybeExpandPrediction does not return any results.  That's a
  // trick by GoogleSuggest.
  auto mock_converter = std::make_shared<MockConverter>();

  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterPreedit("G");

  {
    // Initialize no predict result.
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("G");
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .WillOnce(DoAll(SetArgPointee<2>(segments), Return(false)));
  }
  // Get prediction
  EXPECT_FALSE(converter.Predict(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_FALSE(converter.IsActive());

  {
    // Initialize a suggest result triggered by "G".
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("G");
    converter::Candidate* candidate;
    candidate = segment->add_candidate();
    candidate->value = "GoogleSuggest";
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .WillOnce(DoAll(SetArgPointee<2>(segments), Return(true)));
  }
  // Get prediction again
  EXPECT_TRUE(converter.Predict(*composer_));
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());

  {  // Check the conversion.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "GoogleSuggest");
  }

  {
    // Initialize no predict result triggered by "G".  It's possible
    // by Google Suggest.
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("G");
    EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
        .Times(0);
  }
  // Hide prediction
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 0));
  converter.CandidateNext(*composer_);
  Mock::VerifyAndClearExpectations(&mock_converter);
  EXPECT_TRUE(converter.IsActive());

  {  // Check the conversion.
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::Preedit& conversion = output.preedit();
    EXPECT_EQ(conversion.segment_size(), 1);
    EXPECT_EQ(conversion.segment(0).value(), "GoogleSuggest");

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.candidate_size(), 1);
  }
}

TEST_F(EngineConverterTest, GetReadingText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  const char* kKanjiAiueo = "阿伊宇江於";
  // Set up Segments for reverse conversion.
  Segments reverse_segments;
  Segment* segment;
  segment = reverse_segments.add_segment();
  segment->set_key(kKanjiAiueo);
  converter::Candidate* candidate;
  candidate = segment->add_candidate();
  // For reverse conversion, key is the original kanji string.
  candidate->key = kKanjiAiueo;
  candidate->value = kChars_Aiueo;
  EXPECT_CALL(*mock_converter,
              StartReverseConversion(_, absl::string_view(kKanjiAiueo)))
      .WillOnce(DoAll(SetArgPointee<0>(reverse_segments), Return(true)));
  std::string reading;
  EXPECT_TRUE(converter.GetReadingText(kKanjiAiueo, &reading));
  EXPECT_EQ(reading, kChars_Aiueo);
}

TEST_F(EngineConverterTest, ZeroQuerySuggestion) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Set up a mock suggestion result.
  Segments segments;
  Segment* segment;
  segment = segments.add_segment();
  segment->set_key("");
  segment->add_candidate()->value = "search";
  segment->add_candidate()->value = "input";
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(composer_->Empty());
  EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_TRUE(IsCandidateListVisible(converter));
  EXPECT_TRUE(converter.IsActive());

  {  // Check the output
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_FALSE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    const commands::CandidateWindow& candidate_window =
        output.candidate_window();
    EXPECT_EQ(candidate_window.size(), 2);
    EXPECT_EQ(candidate_window.candidate(0).value(), "search");
    EXPECT_EQ(candidate_window.candidate(1).value(), "input");
  }
}

TEST(EngineConverterResetTest, Reset) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter);
  EXPECT_CALL(*mock_converter, ResetConversion(_));
  converter.Reset();
}

TEST(EngineConverterRevertTest, Revert) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter);
  EXPECT_CALL(*mock_converter, RevertConversion(_));
  converter.Revert();
}

TEST(EngineConverterRevertTest, ConfirmLastCommitLearning) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter);
  EXPECT_CALL(*mock_converter, DiscardConversionRevertState(_));
  EXPECT_CALL(*mock_converter, RevertConversion(_)).Times(0);
  converter.ConfirmLastCommitLearning();
}

TEST_F(EngineConverterTest, DeleteCandidateFromHistory) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  EXPECT_CALL(*mock_converter, DeleteCandidateFromHistory(_, _, _))
      .WillRepeatedly(Return(true));

  // No valid segments / focused candidate list
  EXPECT_FALSE(converter.DeleteCandidateFromHistory(std::nullopt));
  EXPECT_FALSE(converter.DeleteCandidateFromHistory(1));

  {
    // Set segments
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit(kChars_Aiueo);
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    converter.Convert(*composer_);
  }
  EXPECT_TRUE(converter.DeleteCandidateFromHistory(std::nullopt));
  EXPECT_TRUE(converter.DeleteCandidateFromHistory(1));
  // Invalid candidate id
  EXPECT_FALSE(converter.DeleteCandidateFromHistory(-100));
}

TEST_F(EngineConverterTest, CommitHead) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  composer_->InsertCharacterPreedit(kChars_Aiueo);

  size_t committed_size;
  converter.CommitHead(1, *composer_, &committed_size);
  EXPECT_EQ(committed_size, 1);
  composer_->DeleteAt(0);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_result());
  EXPECT_FALSE(output.has_candidate_window());

  const commands::Result& result = output.result();
  EXPECT_EQ(result.value(), "あ");
  EXPECT_EQ(result.key(), "あ");
  std::string preedit = composer_->GetStringForPreedit();
  EXPECT_EQ(preedit, "いうえお");

  converter.CommitHead(3, *composer_, &committed_size);
  EXPECT_EQ(committed_size, 3);
  composer_->DeleteAt(0);
  composer_->DeleteAt(0);
  composer_->DeleteAt(0);
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_result());
  EXPECT_FALSE(output.has_candidate_window());

  const commands::Result& result2 = output.result();
  EXPECT_EQ(result2.value(), "いうえ");
  EXPECT_EQ(result2.key(), "いうえ");
  preedit = composer_->GetStringForPreedit();
  EXPECT_EQ(preedit, "お");
}

TEST_F(EngineConverterTest, CommandCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  SetAiueo(&segments);
  composer_->InsertCharacterPreedit("あいうえお");
  FillT13Ns(&segments, composer_.get());
  // set COMMAND_CANDIDATE.
  SetCommandCandidate(&segments, 0, 0, converter::Candidate::DEFAULT_COMMAND);
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_));

  converter.Commit(*composer_, Context::default_instance());
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_FALSE(output.has_result());
}

TEST_F(EngineConverterTest, CommandCandidateWithCommitCommands) {
  const std::string kKamabokono = "かまぼこの";
  const std::string kInbou = "いんぼう";
  composer_->InsertCharacterPreedit(kKamabokono + kInbou);

  {
    // The first candidate is a command candidate, so
    // CommitFirstSegment resets all conversion.
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetKamaboko(&segments);
    SetCommandCandidate(&segments, 0, 0, converter::Candidate::DEFAULT_COMMAND);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Convert(*composer_);

    size_t committed_size = 0;
    converter.CommitFirstSegment(*composer_, Context::default_instance(),
                                 &committed_size);
    EXPECT_EQ(committed_size, 0);

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(converter.IsActive());
    EXPECT_FALSE(output.has_result());
  }

  {
    // The second candidate is a command candidate, so
    // CommitFirstSegment commits all conversion.
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetKamaboko(&segments);
    SetCommandCandidate(&segments, 1, 0, converter::Candidate::DEFAULT_COMMAND);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Convert(*composer_);

    size_t committed_size = 0;
    converter.CommitFirstSegment(*composer_, Context::default_instance(),
                                 &committed_size);
    EXPECT_EQ(committed_size, Util::CharsLen(kKamabokono));

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(converter.IsActive());
    EXPECT_TRUE(output.has_result());
  }

  {
    // The selected suggestion with Id is a command candidate.
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0, converter::Candidate::DEFAULT_COMMAND);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Suggest(*composer_, Context::default_instance());

    size_t committed_size = 0;
    EXPECT_FALSE(converter.CommitSuggestionById(
        0, *composer_, Context::default_instance(), &committed_size));
    EXPECT_EQ(committed_size, 0);
  }

  {
    // The selected suggestion with Index is a command candidate.
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 1, converter::Candidate::DEFAULT_COMMAND);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    converter.Suggest(*composer_, Context::default_instance());

    size_t committed_size = 0;
    EXPECT_FALSE(converter.CommitSuggestionByIndex(
        1, *composer_, Context::default_instance(), &committed_size));
    EXPECT_EQ(committed_size, 0);
  }
}

TEST_F(EngineConverterTest, ExecuteCommandCandidate) {
  // Enable Incognito mode
  {
    config_->set_incognito_mode(false);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0,
                        converter::Candidate::ENABLE_INCOGNITO_MODE);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    composer_->InsertCharacterPreedit(kChars_Aiueo);
    EXPECT_TRUE(converter.Convert(*composer_));

    converter.Commit(*composer_, Context::default_instance());
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());

    // The config in the |output| has the updated value, but |config_| keeps
    // the previous value.
    EXPECT_TRUE(output.has_config());
    EXPECT_TRUE(output.config().incognito_mode());
    EXPECT_FALSE(config_->incognito_mode());
  }

  // Disable Incognito mode
  {
    config_->set_incognito_mode(false);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0,
                        converter::Candidate::DISABLE_INCOGNITO_MODE);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    composer_->InsertCharacterPreedit(kChars_Aiueo);
    EXPECT_TRUE(converter.Convert(*composer_));

    converter.Commit(*composer_, Context::default_instance());
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());

    // The config in the |output| has the updated value, but |config_| keeps
    // the previous value.
    EXPECT_TRUE(output.has_config());
    EXPECT_FALSE(output.config().incognito_mode());
    EXPECT_FALSE(config_->incognito_mode());
  }

  // Enable Presentation mode
  {
    config_->set_presentation_mode(false);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0,
                        converter::Candidate::ENABLE_PRESENTATION_MODE);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    composer_->InsertCharacterPreedit(kChars_Aiueo);
    EXPECT_TRUE(converter.Convert(*composer_));

    converter.Commit(*composer_, Context::default_instance());
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());

    // The config in the |output| has the updated value, but |config_| keeps
    // the previous value.
    EXPECT_TRUE(output.has_config());
    EXPECT_TRUE(output.config().presentation_mode());
    EXPECT_FALSE(config_->presentation_mode());
  }

  // Disable Presentation mode
  {
    config_->set_incognito_mode(true);
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    Segments segments;
    SetAiueo(&segments);
    SetCommandCandidate(&segments, 0, 0,
                        converter::Candidate::DISABLE_PRESENTATION_MODE);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    composer_->InsertCharacterPreedit(kChars_Aiueo);
    EXPECT_TRUE(converter.Convert(*composer_));

    converter.Commit(*composer_, Context::default_instance());
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());

    // The config in the |output| has the updated value, but |config_| keeps
    // the previous value.
    EXPECT_TRUE(output.has_config());
    EXPECT_FALSE(output.config().presentation_mode());
    EXPECT_FALSE(config_->presentation_mode());
  }
}

TEST_F(EngineConverterTest, ExecuteLiveCommandCandidates) {
  using Candidate = converter::Candidate;
  const Candidate::Command commands_to_test[] = {
      Candidate::ENABLE_LIVE_CONVERSION,
      Candidate::DISABLE_LIVE_CONVERSION,
      Candidate::ENABLE_ZENZ_LIVE_CORRECTION,
      Candidate::DISABLE_ZENZ_LIVE_CORRECTION,
  };
  for (const bool live : {false, true}) {
    for (const bool zenz : {false, true}) {
      for (const Candidate::Command command : commands_to_test) {
        SCOPED_TRACE(::testing::Message()
                     << "live=" << live << " zenz=" << zenz
                     << " command=" << command);
        config_->set_use_live_conversion(live);
        config_->set_use_zenz_live_correction(zenz);
        const Config before = *config_;
        Config expected = before;
        switch (command) {
          case Candidate::ENABLE_LIVE_CONVERSION:
            expected.set_use_live_conversion(true);
            break;
          case Candidate::DISABLE_LIVE_CONVERSION:
            expected.set_use_live_conversion(false);
            break;
          case Candidate::ENABLE_ZENZ_LIVE_CORRECTION:
            expected.set_use_zenz_live_correction(true);
            break;
          case Candidate::DISABLE_ZENZ_LIVE_CORRECTION:
            expected.set_use_zenz_live_correction(false);
            break;
          default:
            FAIL() << "Unexpected command";
        }
        auto mock_converter = std::make_shared<MockConverter>();
        EngineConverter converter(mock_converter, request_, config_);
        Segments segments;
        SetAiueo(&segments);
        SetCommandCandidate(&segments, 0, 0, command);
        EXPECT_CALL(*mock_converter, StartConversion(_, _))
            .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
        EXPECT_CALL(*mock_converter, CommitSegmentValue(_, _, _)).Times(0);
        EXPECT_CALL(*mock_converter, FinishConversion(_, _)).Times(0);
        composer_->Reset();
        composer_->InsertCharacterPreedit(kChars_Aiueo);
        ASSERT_TRUE(converter.Convert(*composer_));
        commands::Output output;
        converter.FillOutput(*composer_, &output);
        EXPECT_FALSE(output.has_config());
        converter.Commit(*composer_, Context::default_instance());
        output.Clear();
        converter.PopOutput(*composer_, &output);
        EXPECT_FALSE(output.has_result());
        ASSERT_TRUE(output.has_config());
        EXPECT_EQ(output.config().SerializeAsString(),
                  expected.SerializeAsString());
        EXPECT_EQ(config_->SerializeAsString(), before.SerializeAsString());
        output.Clear();
        converter.PopOutput(*composer_, &output);
        EXPECT_FALSE(output.has_config());
      }
    }
  }
}

TEST_F(EngineConverterTest, PropagateConfigToRenderer) {
  // Disable information_list_config()
  {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

    commands::Output output;
    composer_->InsertCharacterPreedit(kChars_Aiueo);
    converter.Convert(*composer_);

    EXPECT_FALSE(IsCandidateListVisible(converter));
    output.Clear();
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_config());

    converter.CandidateNext(*composer_);
    EXPECT_TRUE(IsCandidateListVisible(converter));
    output.Clear();
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_config());
  }
}

TEST_F(EngineConverterTest, ConversionFail) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // Conversion fails.
  {
    // segments doesn't have any candidates.
    Segments segments;
    segments.add_segment()->set_key(kChars_Aiueo);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(false)));
    composer_->InsertCharacterPreedit(kChars_Aiueo);

    // Falls back to composition state.
    EXPECT_FALSE(converter.Convert(*composer_));
    Mock::VerifyAndClearExpectations(&mock_converter);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_TRUE(converter.CheckState(EngineConverterInterface::COMPOSITION));

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());
    EXPECT_FALSE(IsCandidateListVisible(converter));
  }

  composer_->Reset();

  // Suggestion succeeds and conversion fails.
  {
    Segments segments;
    SetAiueo(&segments);
    EXPECT_CALL(*mock_converter, StartPrediction(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    composer_->InsertCharacterPreedit(kChars_Aiueo);

    EXPECT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
    Mock::VerifyAndClearExpectations(&mock_converter);
    EXPECT_TRUE(IsCandidateListVisible(converter));
    EXPECT_TRUE(converter.CheckState(EngineConverterInterface::SUGGESTION));

    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_TRUE(output.has_candidate_window());

    segments.Clear();
    output.Clear();

    // segments doesn't have any candidates.
    segments.add_segment()->set_key(kChars_Aiueo);
    EXPECT_CALL(*mock_converter, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(false)));

    // Falls back to composition state.
    EXPECT_FALSE(converter.Convert(*composer_));
    Mock::VerifyAndClearExpectations(&mock_converter);
    EXPECT_FALSE(IsCandidateListVisible(converter));
    EXPECT_TRUE(converter.CheckState(EngineConverterInterface::COMPOSITION));

    converter.FillOutput(*composer_, &output);
    EXPECT_FALSE(output.has_result());
    EXPECT_TRUE(output.has_preedit());
    EXPECT_FALSE(output.has_candidate_window());
  }
}

TEST_F(EngineConverterTest, ResetByClientRevision) {
  const int32_t kRevision = 0x1234;

  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Context context;

  // Initialize the session converter with given context age.
  EXPECT_CALL(*mock_converter, ResetConversion(_));
  context.set_revision(kRevision);
  converter.OnStartComposition(context);
  EXPECT_CALL(*mock_converter, RevertConversion(_));
  converter.Revert();

  // OnStartComposition with different context age causes Reset()
  EXPECT_CALL(*mock_converter, ResetConversion(_));
  context.set_revision(kRevision + 1);
  converter.OnStartComposition(context);
}

TEST_F(EngineConverterTest, ResetByPrecedingText) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  // no preceding_text -> Reset should not be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    converter.OnStartComposition(Context::default_instance());
    EXPECT_CALL(*mock_converter, RevertConversion(_));
    converter.Revert();
  }

  // preceding_text == history_segments -> Reset should not be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    Context context;
    context.set_preceding_text(kChars_Aiueo);
    converter.OnStartComposition(context);
    EXPECT_CALL(*mock_converter, RevertConversion(_));
    converter.Revert();
  }

  // preceding_text == "" && history_segments != "" -> Reset should be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    Context context;
    context.set_preceding_text("");
    EXPECT_CALL(*mock_converter, ResetConversion(_));
    converter.OnStartComposition(context);
    EXPECT_CALL(*mock_converter, RevertConversion(_));
    converter.Revert();
  }

  // preceding_text != "" && preceding_text.EndsWith(history_segments).
  //    -> Reset should not be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    Context context;
    context.set_preceding_text(kChars_Aiueo);
    converter.OnStartComposition(context);
  }

  // preceding_text != "" && history_segments.EndsWith(preceding_text).
  //    -> Reset should not be called.
  {
    Segments segments;
    SetAiueo(&segments);
    composer_->InsertCharacterPreedit("あいうえお");
    FillT13Ns(&segments, composer_.get());
    for (Segment& segment : segments) {
      segment.set_segment_type(Segment::HISTORY);
    }
    SetSegments(segments, &converter);
    Context context;
    context.set_preceding_text(kChars_Aiueo);
    converter.OnStartComposition(context);
    EXPECT_CALL(*mock_converter, RevertConversion(_));
    converter.Revert();
  }
}

TEST_F(EngineConverterTest, ReconstructHistoryByPrecedingText) {
  constexpr uint16_t kId = 1234;
  constexpr char kKey[] = "1";
  constexpr char kValue[] = "1";

  // Set up the result which mock_converter.ReconstructHistory() returns.
  Segments mock_result;
  {
    Segment* segment = mock_result.add_segment();
    segment->set_key(kKey);
    segment->set_segment_type(Segment::HISTORY);
    converter::Candidate* candidate = segment->push_back_candidate();
    candidate->rid = kId;
    candidate->lid = kId;
    candidate->content_key = kKey;
    candidate->key = kKey;
    candidate->content_value = kValue;
    candidate->value = kValue;
    candidate->attributes = converter::Attribute::NO_LEARNING;
  }

  // With revision
  {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    EXPECT_CALL(*mock_converter, ReconstructHistory(_, absl::string_view(kKey)))
        .WillOnce(DoAll(SetArgPointee<0>(mock_result), Return(true)));

    Context context;
    context.set_revision(0);
    context.set_preceding_text(kKey);
    // History segments should be reconstructed by this call.
    converter.OnStartComposition(context);
    EXPECT_THAT(GetSegments(converter), EqualsSegments(mock_result));

    // Increment the revision. Since the history segments for kKey was already
    // constructed, ReconstructHistory should not be called.
    context.set_revision(1);
    context.set_preceding_text(kKey);
    converter.OnStartComposition(context);
  }

  // Without revision
  {
    auto mock_converter = std::make_shared<MockConverter>();
    EngineConverter converter(mock_converter, request_, config_);

    EXPECT_CALL(*mock_converter, ReconstructHistory(_, absl::string_view(kKey)))
        .WillOnce(DoAll(SetArgPointee<0>(mock_result), Return(true)));

    Context context;
    context.set_preceding_text(kKey);
    converter.OnStartComposition(context);
    // History segments should be reconstructed by this call.
    converter.OnStartComposition(context);
    EXPECT_THAT(GetSegments(converter), EqualsSegments(mock_result));

    // Revision is not present but, since the history segments for kKey was
    // already constructed, ReconstructHistory should not be called.
    context.set_preceding_text(kKey);
    converter.OnStartComposition(context);
  }
}

TEST_F(EngineConverterTest, ContinuousViewportAfterPredictionExpansion) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  const auto make_segments = [](int count, int moved_last) {
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key(kChars_Aiueo);
    for (int i = 0; i < count; ++i) {
      auto* candidate = segment->add_candidate();
      candidate->key = kChars_Aiueo;
      candidate->content_key = candidate->key;
      candidate->value = (moved_last >= 0 ? "expanded" : "suggested") +
                         std::to_string(i);
      if (i == moved_last) {
        candidate->value = "suggested4";
      }
      candidate->content_value = candidate->value;
    }
    return segments;
  };
  const Segments initial = make_segments(5, -1);
  const Segments expanded = make_segments(20, 12);
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, _, _))
      .WillRepeatedly(Return(true));
  EXPECT_CALL(*mock_converter, StartPrediction(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(initial), Return(true)));
  composer_->InsertCharacterPreedit(kChars_Aiueo);
  ASSERT_TRUE(converter.Suggest(*composer_, Context::default_instance()));
  EXPECT_CALL(*mock_converter, PrependCandidates(_, _, _))
      .WillOnce(SetArgPointee<2>(initial));
  ASSERT_TRUE(converter.Predict(*composer_));
  for (int i = 0; i < 4; ++i) {
    converter.CandidateNext(*composer_);
  }
  ASSERT_EQ(GetCandidateList(converter).focused_id(), 4);
  ASSERT_EQ(GetCandidateList(converter).GetVisibleRange(),
            (std::pair<size_t, size_t>{0, 5}));

  // The old last candidate has moved to id 12. Keep its relative row (4)
  // across rebuilding, then move to its successor rather than reuse id 4.
  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillOnce(DoAll(SetArgPointee<2>(expanded), Return(true)));
  converter.CandidateNext(*composer_);
  EXPECT_EQ(GetCandidateList(converter).focused_id(), 13);
  EXPECT_EQ(GetCandidateList(converter).GetVisibleRange(),
            (std::pair<size_t, size_t>{8, 17}));
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  ASSERT_TRUE(output.has_candidate_window());
  const auto& window = output.candidate_window();
  ASSERT_EQ(window.candidate_size(), 9);
  EXPECT_EQ(window.focused_index(), 13);
  EXPECT_EQ(window.candidate(0).index(), 8);
  EXPECT_EQ(window.candidate(4).value(), "suggested4");
  EXPECT_EQ(window.candidate(5).value(), "expanded13");
}

TEST_F(EngineConverterTest, CandidateScrollingConfigAndFixedPageClone) {
  auto mock_converter = std::make_shared<MockConverter>();
  config_->mutable_candidate_window_presentation()->set_scroll_margin(2);
  config_->set_selection_shortcut(Config::SHORTCUT_123456789);
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  Segment* segment = segments.add_segment();
  segment->set_key("こう");
  for (int i = 0; i < 12; ++i) {
    auto* candidate = segment->add_candidate();
    candidate->key = "こう";
    candidate->value = "candidate" + std::to_string(i);
  }
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  composer_->InsertCharacterPreedit("こう");
  ASSERT_TRUE(converter.Convert(*composer_));
  for (int i = 0; i < 7; ++i) {
    converter.CandidateNext(*composer_);
  }
  commands::Output sliding;
  converter.FillOutput(*composer_, &sliding);
  ASSERT_EQ(sliding.candidate_window().candidate_size(), 9);
  EXPECT_EQ(sliding.candidate_window().candidate(0).index(), 1);
  EXPECT_FALSE(sliding.candidate_window().footer().has_page_guide());

  auto fixed = std::make_shared<Config>(*config_);
  fixed->mutable_candidate_window_presentation()->set_fixed_pages(true);
  converter.SetConfig(fixed);
  EXPECT_EQ(GetCandidateList(converter).GetVisibleRange().first, 0);
  converter.CandidateNext(*composer_);
  converter.CandidateNext(*composer_);
  std::unique_ptr<EngineConverter> clone(converter.Clone());
  commands::Output result;
  clone->FillOutput(*composer_, &result);
  const auto& window = result.candidate_window();
  ASSERT_EQ(window.candidate_size(), 3);
  EXPECT_EQ(window.focused_index(), 9);
  EXPECT_EQ(window.footer().page_guide(), "2/2");
  EXPECT_EQ(window.candidate(0).index(), 9);
  EXPECT_EQ(window.candidate(0).annotation().shortcut(), "1");
  EXPECT_EQ(result.all_candidate_words().candidates_size(), 12);
  EXPECT_FALSE(clone->CandidateMoveToShortcut('4'));
  ASSERT_TRUE(clone->CandidateMoveToShortcut('3'));
  EXPECT_EQ(GetCandidateList(*clone).focused_id(), 11);
}

TEST_F(EngineConverterTest, ContinuousViewportShortcutAndClone) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  Segments segments;
  Segment* segment = segments.add_segment();
  segment->set_key("あいうえお");
  for (int i = 0; i < 12; ++i) {
    auto* candidate = segment->add_candidate();
    candidate->key = "あいうえお";
    candidate->value = "candidate" + std::to_string(i);
  }
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
  composer_->InsertCharacterPreedit("あいうえお");
  ASSERT_TRUE(converter.Convert(*composer_));
  ASSERT_EQ(GetCandidateList(converter).size(), 12);
  for (int i = 0; i < 11; ++i) {
    converter.CandidateNext(*composer_);
  }
  converter.CandidatePrev();
  converter.CandidatePrev();
  converter.set_selection_shortcut(config::Config::SHORTCUT_123456789);
  commands::Output original;
  converter.FillOutput(*composer_, &original);
  ASSERT_TRUE(original.has_candidate_window());
  ASSERT_EQ(original.candidate_window().focused_index(), 9);
  ASSERT_EQ(original.candidate_window().candidate_size(), 9);
  ASSERT_EQ(original.candidate_window().candidate(0).index(), 3);
  ASSERT_EQ(original.candidate_window().candidate(0).annotation().shortcut(),
            "1");
  ASSERT_EQ(original.all_candidate_words().candidates_size(), 12);

  std::unique_ptr<EngineConverter> clone(converter.Clone());
  ASSERT_NE(clone, nullptr);
  commands::Output cloned;
  clone->FillOutput(*composer_, &cloned);
  // Check generated fields directly before comparing the complete payload.
  // This isolates viewport correctness from the reflection-based test helper.
  ASSERT_TRUE(cloned.has_candidate_window());
  const auto& original_window = original.candidate_window();
  const auto& cloned_window = cloned.candidate_window();
  ASSERT_TRUE(cloned_window.has_focused_index());
  EXPECT_EQ(cloned_window.focused_index(), 9);
  EXPECT_EQ(cloned_window.size(), 12);
  EXPECT_EQ(cloned_window.page_size(), 9);
  ASSERT_EQ(cloned_window.candidate_size(), 9);
  for (int i = 0; i < cloned_window.candidate_size(); ++i) {
    SCOPED_TRACE(i);
    const auto& candidate = cloned_window.candidate(i);
    EXPECT_EQ(candidate.index(), i + 3);
    ASSERT_TRUE(candidate.has_id());
    EXPECT_EQ(candidate.id(), i + 3);
    EXPECT_EQ(candidate.value(), "candidate" + std::to_string(i + 3));
    ASSERT_TRUE(candidate.has_annotation());
    EXPECT_EQ(candidate.annotation().shortcut(), std::to_string(i + 1));
  }
  // CandidateWindow contains no map fields. Compare its complete serialized
  // contents, including field presence, nested messages and row order.
  std::string original_bytes;
  std::string cloned_bytes;
  ASSERT_TRUE(original_window.SerializeToString(&original_bytes));
  ASSERT_TRUE(cloned_window.SerializeToString(&cloned_bytes));
  EXPECT_EQ(original_bytes, cloned_bytes);
  // The app-owned TSF list still exposes fixed pages of the flat list.
  // Candidate 9 is the first item of that page, not viewport row 0 (id 3).
  EXPECT_TRUE(clone->CandidateMoveToShortcut('1', 9));
  EXPECT_EQ(GetCandidateList(*clone).focused_id(), 9);
  EXPECT_FALSE(clone->CandidateMoveToShortcut('4', 9));
  EXPECT_EQ(GetCandidateList(*clone).focused_id(), 9);
  // The host-specific choice is per operation and must not leak into the
  // normal renderer's subsequent shortcut handling.
  EXPECT_TRUE(clone->CandidateMoveToShortcut('1'));
  EXPECT_EQ(GetCandidateList(*clone).focused_id(), 3);
  EXPECT_EQ(GetCandidateList(converter).focused_id(), 9);

  converter.set_selection_shortcut(config::Config::SHORTCUT_ASDFGHJKL);
  commands::Output alphabet;
  converter.FillOutput(*composer_, &alphabet);
  ASSERT_EQ(alphabet.candidate_window().candidate(0).annotation().shortcut(),
            "a");
  EXPECT_TRUE(converter.CandidateMoveToShortcut('a'));
  EXPECT_EQ(GetCandidateList(converter).focused_id(), 3);
}

// Test whether Request::candidate_page_size is correctly propagated to
// CandidateList.page_size in EngineConverter.  The tests for the behavior
// of CandidateList.page_size is in session/internal/candidate_list_test.cc
TEST_F(EngineConverterTest, CandidatePageSize) {
  constexpr size_t kPageSize = 3;
  request_->set_candidate_page_size(kPageSize);
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);
  EXPECT_EQ(GetCandidateList(converter).page_size(), kPageSize);
}

// Test output.result.tokens is filled on commit.
TEST_F(EngineConverterTest, ResultTokens) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("きょうは");
    candidate = segment->add_candidate();
    candidate->key = "きょうは";
    candidate->value = "今日は";
    candidate->content_key = "きょう";
    candidate->content_value = "今日";
    candidate->lid = 100;
    candidate->rid = 101;
  }
  {
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("はれ");
    candidate = segment->add_candidate();
    candidate->key = "はれ";
    candidate->value = "晴れ";
    candidate->content_key = candidate->key;
    candidate->content_value = candidate->value;
    candidate->lid = 200;
    candidate->rid = 201;
  }
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうははれ");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  commands::Output output;
  converter.Commit(*composer_, Context::default_instance());
  converter.FillOutput(*composer_, &output);

  EXPECT_TRUE(output.has_result());
  EXPECT_EQ(output.result().tokens_size(), 3);
  EXPECT_EQ(output.result().tokens(0).key(), "きょう");
  EXPECT_EQ(output.result().tokens(0).value(), "今日");
  EXPECT_EQ(output.result().tokens(0).lid(), 100);
  EXPECT_EQ(output.result().tokens(0).rid(), -1);

  EXPECT_EQ(output.result().tokens(1).key(), "は");
  EXPECT_EQ(output.result().tokens(1).value(), "は");
  EXPECT_EQ(output.result().tokens(1).lid(), -1);
  EXPECT_EQ(output.result().tokens(1).rid(), 101);

  EXPECT_EQ(output.result().tokens(2).key(), "はれ");
  EXPECT_EQ(output.result().tokens(2).value(), "晴れ");
  EXPECT_EQ(output.result().tokens(2).lid(), 200);
  EXPECT_EQ(output.result().tokens(2).rid(), 201);
}

TEST_F(EngineConverterTest, ResultTokensWithInnerSegements) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* segment = segments.add_segment();
    converter::Candidate* candidate;
    segment->set_key("きょうははれ");
    candidate = segment->add_candidate();
    candidate->key = "きょうははれ";
    candidate->value = "今日は晴れ";
    candidate->content_key = "きょうははれ";
    candidate->content_value = "今日は晴れ";
    candidate->lid = 100;
    candidate->rid = 201;
    candidate->inner_segment_boundary = converter::BuildInnerSegmentBoundary(
        {// len("きょうは"), len("今日"), len("きょう"), len("今日")
         {12, 9, 9, 6},
         // len("はれ"), len("晴れ"), len("はれ"), len("晴れ")
         {6, 6, 6, 6}},
        candidate->key, candidate->value);
  }
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうははれ");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  commands::Output output;
  converter.Commit(*composer_, Context::default_instance());
  converter.FillOutput(*composer_, &output);

  EXPECT_TRUE(output.has_result());
  EXPECT_EQ(output.result().tokens_size(), 3);
  EXPECT_EQ(output.result().tokens(0).key(), "きょう");
  EXPECT_EQ(output.result().tokens(0).value(), "今日");
  EXPECT_EQ(output.result().tokens(0).lid(), 100);
  EXPECT_EQ(output.result().tokens(0).rid(), -1);

  EXPECT_EQ(output.result().tokens(1).key(), "は");
  EXPECT_EQ(output.result().tokens(1).value(), "は");
  EXPECT_EQ(output.result().tokens(1).lid(), -1);
  EXPECT_EQ(output.result().tokens(1).rid(), -1);

  EXPECT_EQ(output.result().tokens(2).key(), "はれ");
  EXPECT_EQ(output.result().tokens(2).value(), "晴れ");
  EXPECT_EQ(output.result().tokens(2).lid(), -1);
  EXPECT_EQ(output.result().tokens(2).rid(), 201);
}

TEST_F(EngineConverterTest, CommitContext) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  EXPECT_CALL(*mock_converter, CommitContext(_)).WillOnce(Return());
  converter.CommitContext(*composer_, Context::default_instance());
}

TEST_F(EngineConverterTest, FullSentenceCandidateInConversion) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("わたしは");
    converter::Candidate* cand0 = seg0->add_candidate();
    cand0->value = "私";
    cand0->key = "わたし";
    cand0->content_key = "わたし";

    converter::Candidate* cand1 = seg0->add_candidate();
    cand1->value = "私は";
    cand1->key = "わたしは";
    cand1->content_key = "わたしは";
    cand1->converted_segment_count = 2;
    cand1->lid = 10;
    cand1->rid = 20;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("は");
    converter::Candidate* cand2 = seg1->add_candidate();
    cand2->value = "は";
    cand2->key = "は";
    cand2->content_key = "は";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしは");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Default: candidate 0 is focused -> 2 segments rendered
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "私");
    EXPECT_EQ(output.preedit().segment(1).value(), "は");
  }

  // Move candidate to candidate 1 (FULL_SENTENCE)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Now candidate 1 is focused -> 1 segment rendered for the full sentence
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 1);
    EXPECT_EQ(output.preedit().segment(0).value(), "私は");
  }

  // Commit the conversion with candidate 1 (FULL_SENTENCE)
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, FinishConversion(_, _)).WillOnce(Return());

  commands::Output output;
  converter.Commit(*composer_, Context::default_instance());
  converter.FillOutput(*composer_, &output);

  EXPECT_TRUE(output.has_result());
  EXPECT_EQ(output.result().value(), "私は");
  EXPECT_EQ(output.result().key(), "わたしは");
}

TEST_F(EngineConverterTest, MultiSegmentCandidateAtNonZeroIndex) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("きょう");
    converter::Candidate* cand0 = seg0->add_candidate();
    cand0->value = "今日";
    cand0->key = "きょう";
    cand0->content_key = "きょう";

    Segment* seg1 = segments.add_segment();
    seg1->set_key("はいい");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "は";
    cand1_0->key = "は";
    cand1_0->content_key = "は";

    converter::Candidate* cand1_1 = seg1->add_candidate();
    cand1_1->value = "は良い";
    cand1_1->key = "はいい";
    cand1_1->content_key = "はいい";
    cand1_1->converted_segment_count = 2;

    Segment* seg2 = segments.add_segment();
    seg2->set_key("いい");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "良い";
    cand2_0->key = "いい";
    cand2_0->content_key = "いい";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうはいい");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Focus segment 1
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();

  // Select candidate 1 on segment 1 (converted_segment_count = 2)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 1, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Preedit should show 2 segments: seg 0 ("今日", unfocused) and seg 1
  // ("は良い", focused)
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "今日");
    EXPECT_EQ(output.preedit().segment(1).value(), "は良い");
  }
}

TEST_F(EngineConverterTest, ResizeMultiSegmentCandidateWidth) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("わたしの");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "私の";
    cand0_0->key = "わたしの";
    cand0_0->content_key = "わたしの";

    converter::Candidate* cand0_1 = seg0->add_candidate();
    cand0_1->value = "私の名前は";
    cand0_1->key = "わたしのなまえは";
    cand0_1->content_key = "わたしのなまえは";
    cand0_1->converted_segment_count = 2;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("なまえは");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "名前は";
    cand1_0->key = "なまえは";
    cand1_0->content_key = "なまえは";

    Segment* seg2 = segments.add_segment();
    seg2->set_key("なかのです");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "中野です";
    cand2_0->key = "なかのです";
    cand2_0->content_key = "なかのです";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしのなまえはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Select candidate 1 on segment 0 ("私の名前は", key length = 8)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Shrink segment width by 1.
  // Original segment 0 has key_len = 4, but selected candidate has key_len = 8.
  // Target key length is 8 - 1 = 7, so offset_length should be 7 - 4 = 3.
  EXPECT_CALL(*mock_converter, ResizeSegment(_, _, 0, 3))
      .WillOnce(Return(true));
  converter.SegmentWidthShrink(*composer_);
}

TEST_F(EngineConverterTest, FocusRightAfterMultiSegmentCandidateSelection) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("わたしの");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "私の";
    cand0_0->key = "わたしの";
    cand0_0->content_key = "わたしの";

    converter::Candidate* cand0_1 = seg0->add_candidate();
    cand0_1->value = "私の名前は";
    cand0_1->key = "わたしのなまえは";
    cand0_1->content_key = "わたしのなまえは";
    cand0_1->converted_segment_count = 2;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("なまえは");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "名前は";
    cand1_0->key = "なまえは";
    cand1_0->content_key = "なまえは";

    Segment* seg2 = segments.add_segment();
    seg2->set_key("なかのです");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "中野です";
    cand2_0->key = "なかのです";
    cand2_0->content_key = "なかのです";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしのなまえはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Select candidate 1 on segment 0 ("私の名前は", converted_segment_count = 2)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Focus right. SegmentFix commits segment 0 candidate 1.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();

  // The focused segment should now be "なかのです" (index 2 in the 3-segment
  // list when converter mock does not resize segments). Shrinking this segment
  // should invoke ResizeSegment on index 2 with offset -1.
  EXPECT_CALL(*mock_converter, ResizeSegment(_, _, 2, -1))
      .WillOnce(Return(true));
  converter.SegmentWidthShrink(*composer_);
}

TEST_F(EngineConverterTest, FocusLeftAfterMultiSegmentCandidateSelection) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("わたしの");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "私の";
    cand0_0->key = "わたしの";
    cand0_0->content_key = "わたしの";
    converter::Candidate* cand0_1 = seg0->add_candidate();
    cand0_1->value = "私の名前は";
    cand0_1->key = "わたしのなまえは";
    cand0_1->content_key = "わたしのなまえは";
    cand0_1->converted_segment_count = 2;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("なまえは");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "名前は";
    cand1_0->key = "なまえは";
    cand1_0->content_key = "なまえは";

    Segment* seg2 = segments.add_segment();
    seg2->set_key("なかのです");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "中野です";
    cand2_0->key = "なかのです";
    cand2_0->content_key = "なかのです";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしのなまえはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Select candidate 1 on segment 0 ("私の名前は", converted_segment_count = 2)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Focus right -> moves to "中野です" (index 2).
  // CommitSegmentValue moves candidate to position 0 without erasing segments.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce([](Segments* segs, size_t seg_idx, int cand_idx) {
        segs->mutable_conversion_segment(0)->set_segment_type(
            Segment::FIXED_VALUE);
        segs->mutable_conversion_segment(0)->move_candidate(cand_idx, 0);
        return true;
      });
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 2);

  // Focus left -> moves back to "私の名前は" (index 0) because
  // GetSegmentSpan(0) == 2.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 2, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusLeft();
  EXPECT_EQ(GetSegmentIndex(converter), 0);

  // Check preedit with "私の名前は" selected: [私の名前は] 中野です
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "私の名前は");
    EXPECT_EQ(output.preedit().segment(1).value(), "中野です");
  }

  // Change candidate on segment 0 back to single-segment candidate "私の"
  // (index 1 after move).
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Preedit should now restore "名前は": [私の] 名前は 中野です
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 3);
    EXPECT_EQ(output.preedit().segment(0).value(), "私の");
    EXPECT_EQ(output.preedit().segment(1).value(), "名前は");
    EXPECT_EQ(output.preedit().segment(2).value(), "中野です");
  }
}

TEST_F(EngineConverterTest, FocusNavigationWithSpan3Candidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("とうきょう");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "東京";
    cand0_0->key = "とうきょう";
    converter::Candidate* cand0_1 = seg0->add_candidate();
    cand0_1->value = "東京都渋谷区";
    cand0_1->key = "とうきょうとしぶやく";
    cand0_1->converted_segment_count = 3;

    Segment* seg1 = segments.add_segment();
    seg1->set_key("と");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "都";
    cand1_0->key = "と";

    Segment* seg2 = segments.add_segment();
    seg2->set_key("しぶやく");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "渋谷区";
    cand2_0->key = "しぶやく";

    Segment* seg3 = segments.add_segment();
    seg3->set_key("に");
    converter::Candidate* cand3_0 = seg3->add_candidate();
    cand3_0->value = "に";
    cand3_0->key = "に";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("とうきょうとしぶやくに");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Select candidate 1 on segment 0 ("東京都渋谷区", converted_segment_count =
  // 3)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Focus right -> moves to "に" (index 3).
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 1))
      .WillOnce([](Segments* segs, size_t seg_idx, int cand_idx) {
        segs->mutable_conversion_segment(0)->set_segment_type(
            Segment::FIXED_VALUE);
        segs->mutable_conversion_segment(0)->move_candidate(cand_idx, 0);
        return true;
      });
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 3);

  // Focus left -> moves back to "東京都渋谷区" (index 0) because
  // GetSegmentSpan(0) == 3.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 3, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusLeft();
  EXPECT_EQ(GetSegmentIndex(converter), 0);

  // Check preedit: [東京都渋谷区] に
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 2);
    EXPECT_EQ(output.preedit().segment(0).value(), "東京都渋谷区");
    EXPECT_EQ(output.preedit().segment(1).value(), "に");
  }

  // Change back to single-segment candidate "東京" (index 1 after move).
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Preedit should restore all segments: [東京] 都 渋谷区 に
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 4);
    EXPECT_EQ(output.preedit().segment(0).value(), "東京");
    EXPECT_EQ(output.preedit().segment(1).value(), "都");
    EXPECT_EQ(output.preedit().segment(2).value(), "渋谷区");
    EXPECT_EQ(output.preedit().segment(3).value(), "に");
  }
}

TEST_F(EngineConverterTest,
       FocusNavigationWithMiddleSegmentMultiSegmentCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  {
    Segment* seg0 = segments.add_segment();
    seg0->set_key("きょうは");
    converter::Candidate* cand0_0 = seg0->add_candidate();
    cand0_0->value = "今日は";
    cand0_0->key = "きょうは";

    Segment* seg1 = segments.add_segment();
    seg1->set_key("いい");
    converter::Candidate* cand1_0 = seg1->add_candidate();
    cand1_0->value = "良い";
    cand1_0->key = "いい";
    converter::Candidate* cand1_1 = seg1->add_candidate();
    cand1_1->value = "いい天気";
    cand1_1->key = "いいてんき";
    cand1_1->converted_segment_count = 2;

    Segment* seg2 = segments.add_segment();
    seg2->set_key("てんき");
    converter::Candidate* cand2_0 = seg2->add_candidate();
    cand2_0->value = "天気";
    cand2_0->key = "てんき";

    Segment* seg3 = segments.add_segment();
    seg3->set_key("ですね");
    converter::Candidate* cand3_0 = seg3->add_candidate();
    cand3_0->value = "ですね";
    cand3_0->key = "ですね";
  }

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうはいいてんきですね");
  EXPECT_TRUE(converter.Convert(*composer_));
  ASSERT_TRUE(converter.IsActive());

  // Focus right from seg 0 to seg 1.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 1);

  // Select candidate 1 on segment 1 ("いい天気", converted_segment_count = 2)
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 1, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Focus right -> moves to "ですね" (index 3).
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 1, 1))
      .WillOnce([](Segments* segs, size_t seg_idx, int cand_idx) {
        segs->mutable_conversion_segment(1)->set_segment_type(
            Segment::FIXED_VALUE);
        segs->mutable_conversion_segment(1)->move_candidate(cand_idx, 0);
        return true;
      });
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 3);

  // Focus left -> moves back to "いい天気" (index 1) because GetSegmentSpan(1)
  // == 2.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 3, 0))
      .WillOnce(Return(true));
  converter.SegmentFocusLeft();
  EXPECT_EQ(GetSegmentIndex(converter), 1);

  // Check preedit: 今日は [いい天気] ですね
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 3);
    EXPECT_EQ(output.preedit().segment(0).value(), "今日は");
    EXPECT_EQ(output.preedit().segment(1).value(), "いい天気");
    EXPECT_EQ(output.preedit().segment(2).value(), "ですね");
  }

  // Change back to single-segment candidate "良い" (index 1 after move).
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 1, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);

  // Preedit should restore segment 2: 今日は [良い] 天気 ですね
  {
    commands::Output output;
    converter.FillOutput(*composer_, &output);
    EXPECT_TRUE(output.has_preedit());
    EXPECT_EQ(output.preedit().segment_size(), 4);
    EXPECT_EQ(output.preedit().segment(0).value(), "今日は");
    EXPECT_EQ(output.preedit().segment(1).value(), "良い");
    EXPECT_EQ(output.preedit().segment(2).value(), "天気");
    EXPECT_EQ(output.preedit().segment(3).value(), "ですね");
  }
}

TEST_F(EngineConverterTest, Commit_FullSentenceCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("わたしは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "私は中野です";
  cand0->key = "わたしはなかのです";
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("なかのです");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "中野です";
  cand1->key = "なかのです";

  composer_->InsertCharacterPreedit("わたしはなかのです");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(converter.Convert(*composer_));

  // Commit with full-sentence candidate selected on segment 0 (L1441).
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, FinishConversion(_, _));
  converter.Commit(*composer_, commands::Context::default_instance());
  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_result());
  EXPECT_EQ(output.result().value(), "私は中野です");
}

TEST_F(EngineConverterTest, GetSegmentSpan_TruncatedWhenFocusIsInsideSpan) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("きょうは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "今日は";
  cand0->key = "きょうは";
  cand0->converted_segment_count = 1;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("いいてんき");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "いい天気";
  cand1->key = "いいてんき";
  cand1->converted_segment_count = 2;

  Segment* seg2 = segments.add_segment();
  seg2->set_key("ですね");
  converter::Candidate* cand2 = seg2->push_back_candidate();
  cand2->value = "ですね";
  cand2->key = "ですね";
  cand2->converted_segment_count = 1;

  composer_->InsertCharacterPreedit("きょうはいいてんきですね");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(converter.Convert(*composer_));

  // Initially focus is at seg0.
  EXPECT_EQ(GetSegmentIndex(converter), 0);
  EXPECT_EQ(GetSegmentSpan(converter, 0), 1);
  EXPECT_EQ(GetSegmentSpan(converter, 1), 2);
  EXPECT_EQ(GetSegmentSpan(converter, 2), 1);

  // Focus right from seg0 to seg1, modifying seg0's candidate count to 2.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce([](Segments* segs, size_t seg_idx, int cand_idx) {
        segs->mutable_conversion_segment(0)
            ->mutable_candidate(0)
            ->converted_segment_count = 2;
        return true;
      });
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 1);

  // When segment_index_ is 1, GetSegmentSpan(0) has current_index(0) <
  // focused_index(1) and 0 + 2 > 1, so span is truncated to 1 - 0 = 1 (L1633).
  EXPECT_EQ(GetSegmentSpan(converter, 0), 1);
  // GetSegmentSpan for current and later segments should return their normal
  // counts.
  EXPECT_EQ(GetSegmentSpan(converter, 1), 2);
  EXPECT_EQ(GetSegmentSpan(converter, 2), 1);

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_TRUE(output.has_preedit());
  ASSERT_EQ(output.preedit().segment_size(), 2);
  EXPECT_EQ(output.preedit().segment(0).value(), "今日は");
  EXPECT_EQ(output.preedit().segment(1).value(), "いい天気");
  EXPECT_EQ(output.preedit().segment(1).annotation(),
            commands::Preedit::Segment::HIGHLIGHT);
}

TEST_F(EngineConverterTest, GetPreeditWithMultiSegmentCandidateKey) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("わたし");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "私の名前は";
  cand0->key = "わたしのなまえは";
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("のなまえは");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "の名前は";
  cand1->key = "のなまえは";

  Segment* seg2 = segments.add_segment();
  seg2->set_key("なかのです");
  converter::Candidate* cand2 = seg2->push_back_candidate();
  cand2->value = "中野です";
  cand2->key = "なかのです";
  cand2->converted_segment_count = 1;

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしのなまえはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));

  // Multi-segment candidate on segment 0 (span = 2) + single segment 2:
  std::string preedit;
  GetPreedit(converter, 0, 3, &preedit);
  EXPECT_EQ(preedit, "わたしのなまえはなかのです");

  // Partial ranges:
  preedit.clear();
  GetPreedit(converter, 0, 2, &preedit);
  EXPECT_EQ(preedit, "わたしのなまえは");

  preedit.clear();
  GetPreedit(converter, 2, 1, &preedit);
  EXPECT_EQ(preedit, "なかのです");
}

TEST_F(EngineConverterTest, GetPreedit_FallbackWhenCandidateKeyIsEmpty) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("わたしは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "私は";
  cand0->key = "";  // Empty candidate key with converted_segment_count = 2.
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("なかのです");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "中野です";
  cand1->key = "なかのです";
  cand1->converted_segment_count = 1;

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("わたしはなかのです");
  EXPECT_TRUE(converter.Convert(*composer_));

  // When cand0->key is empty on a 2-span candidate, it falls back to
  // segment(0).key() ("わたしは") and advances span (2), so only "わたしは"
  // is returned for range [0, 2).
  std::string preedit;
  GetPreedit(converter, 0, 2, &preedit);
  EXPECT_EQ(preedit, "わたしは");
}

TEST_F(EngineConverterTest, IsFullSentenceCandidateSelected) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("わたしは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "私は中野です";
  cand0->key = "わたしはなかのです";
  cand0->converted_segment_count = 3;

  converter::Candidate* cand1 = seg0->push_back_candidate();
  cand1->value = "私の名前は";
  cand1->key = "わたしのなまえは";
  cand1->converted_segment_count = 2;

  converter::Candidate* cand2 = seg0->push_back_candidate();
  cand2->value = "私は";
  cand2->key = "わたしは";
  cand2->converted_segment_count = 1;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("なか");
  converter::Candidate* cand1_0 = seg1->push_back_candidate();
  cand1_0->value = "中";
  cand1_0->key = "なか";

  Segment* seg2 = segments.add_segment();
  seg2->set_key("のです");
  converter::Candidate* cand2_0 = seg2->push_back_candidate();
  cand2_0->value = "野です";
  cand2_0->key = "のです";

  composer_->InsertCharacterPreedit("わたしはなかのです");
  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  EXPECT_TRUE(converter.Convert(*composer_));

  // 1. Full-sentence candidate covering all 3 segments (cand0, count = 3 >= 3).
  EXPECT_TRUE(IsFullSentenceCandidateSelected(converter));

  // 2. Partial multi-segment candidate (cand1, count = 2 < 3): returns false.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 1))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  EXPECT_FALSE(IsFullSentenceCandidateSelected(converter));

  // 3. Single-segment candidate (cand2, count = 1 < 3): returns false.
  EXPECT_CALL(*mock_converter, FocusSegmentValue(_, 0, 2))
      .WillOnce(Return(true));
  converter.CandidateNext(*composer_);
  EXPECT_FALSE(IsFullSentenceCandidateSelected(converter));

  // 4. Focus right to segment 1. Now segment_index_ != 0, so returns false.
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 2))
      .WillOnce(Return(true));
  converter.SegmentFocusRight();
  EXPECT_EQ(GetSegmentIndex(converter), 1);
  EXPECT_FALSE(IsFullSentenceCandidateSelected(converter));
}

TEST_F(EngineConverterTest, CommitFirstSegmentFullSentenceCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("きょうは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "今日は良い天気ですね";
  cand0->key = "きょうはいいてんきですね";
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("いいてんきですね");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "良い天気ですね";
  cand1->key = "いいてんきですね";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうはいいてんきですね");
  EXPECT_TRUE(converter.Convert(*composer_));

  // When full-sentence candidate is selected at segment 0, CommitFirstSegment
  // should commit all segments at once via Commit().
  EXPECT_CALL(*mock_converter, CommitSegmentValue(_, 0, 0))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_converter, FinishConversion(_, _));

  commands::Context context;
  size_t consumed_key_size = 12345;
  converter.CommitFirstSegment(*composer_, context, &consumed_key_size);
  EXPECT_FALSE(converter.IsActive());
  EXPECT_EQ(consumed_key_size, 0);
}

TEST_F(EngineConverterTest, CommitFirstSegmentSingleSegmentCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("きょうは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "今日は";
  cand0->key = "きょうは";
  cand0->converted_segment_count = 1;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("いいてんきですね");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "良い天気ですね";
  cand1->key = "いいてんきですね";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("きょうはいいてんきですね");
  EXPECT_TRUE(converter.Convert(*composer_));

  // Single-segment candidate at segment 0 commits only the first segment.
  EXPECT_CALL(*mock_converter, CommitSegments(_, _)).WillOnce(Return(true));

  commands::Context context;
  size_t consumed_key_size = 0;
  converter.CommitFirstSegment(*composer_, context, &consumed_key_size);
  EXPECT_TRUE(converter.IsActive());
  EXPECT_EQ(consumed_key_size, Util::CharsLen("きょうは"));
}


TEST_F(EngineConverterTest, CommitFirstSegmentPartialMultiSegmentCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("ここでは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "ここで履物を";
  cand0->key = "ここではきものを";
  cand0->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("きものを");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "着物を";
  cand1->key = "きものを";

  Segment* seg2 = segments.add_segment();
  seg2->set_key("ぬぐ");
  converter::Candidate* cand2 = seg2->push_back_candidate();
  cand2->value = "脱ぐ";
  cand2->key = "ぬぐ";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("ここではきものをぬぐ");
  EXPECT_TRUE(converter.Convert(*composer_));

  EXPECT_CALL(*mock_converter, CommitSegments(_, ::testing::ElementsAre(0)))
      .WillOnce([](Segments* segs, absl::Span<const size_t> ids) {
        segs->mutable_conversion_segment(0)->set_segment_type(
            Segment::SUBMITTED);
        segs->erase_segments(segs->history_segments_size(), 1);
        return true;
      });

  commands::Context context;
  size_t consumed_key_size = 0;
  converter.CommitFirstSegment(*composer_, context, &consumed_key_size);
  EXPECT_TRUE(converter.IsActive());
  EXPECT_EQ(consumed_key_size, Util::CharsLen("ここではきものを"));

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.result().value(), "ここで履物を");
  EXPECT_EQ(output.result().key(), "ここではきものを");
}

TEST_F(EngineConverterTest, CommitHeadToFocusedSegmentsMultiSegmentCandidate) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  Segments segments;
  Segment* seg0 = segments.add_segment();
  seg0->set_key("ここでは");
  converter::Candidate* cand0 = seg0->push_back_candidate();
  cand0->value = "ここでは";
  cand0->key = "ここでは";
  converter::Candidate* cand0_multi = seg0->push_back_candidate();
  cand0_multi->value = "ここで履物を";
  cand0_multi->key = "ここではきものを";
  cand0_multi->converted_segment_count = 2;

  Segment* seg1 = segments.add_segment();
  seg1->set_key("きものを");
  converter::Candidate* cand1 = seg1->push_back_candidate();
  cand1->value = "着物を";
  cand1->key = "きものを";

  Segment* seg2 = segments.add_segment();
  seg2->set_key("ぬぐ");
  converter::Candidate* cand2 = seg2->push_back_candidate();
  cand2->value = "脱ぐ";
  cand2->key = "ぬぐ";

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));

  composer_->InsertCharacterPreedit("ここではきものをぬぐ");
  EXPECT_TRUE(converter.Convert(*composer_));
  converter.CandidateMoveToId(1, *composer_);

  EXPECT_CALL(*mock_converter, CommitSegments(_, ::testing::ElementsAre(1)))
      .WillOnce([](Segments* segs, absl::Span<const size_t> ids) {
        segs->mutable_conversion_segment(0)->set_segment_type(
            Segment::SUBMITTED);
        segs->erase_segments(segs->history_segments_size(), 1);
        return true;
      });

  commands::Context context;
  size_t consumed_key_size = 0;
  converter.CommitHeadToFocusedSegments(*composer_, context,
                                        &consumed_key_size);
  EXPECT_TRUE(converter.IsActive());
  EXPECT_EQ(consumed_key_size, Util::CharsLen("ここではきものを"));

  commands::Output output;
  converter.FillOutput(*composer_, &output);
  EXPECT_EQ(output.result().value(), "ここで履物を");
  EXPECT_EQ(output.result().key(), "ここではきものを");
}

TEST_F(EngineConverterTest, ConvertWithContext) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  commands::Context context;
  context.set_preceding_text("left_context");
  context.set_following_text("right_context");

  EXPECT_CALL(*mock_converter, StartConversion(_, _))
      .WillOnce([&](const ConversionRequest& req, Segments* segments) {
        EXPECT_EQ(req.context().preceding_text(), "left_context");
        EXPECT_EQ(req.context().following_text(), "right_context");
        SetAiueo(segments);
        return true;
      });

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Convert(*composer_, context));
}

TEST_F(EngineConverterTest, PredictWithContext) {
  auto mock_converter = std::make_shared<MockConverter>();
  EngineConverter converter(mock_converter, request_, config_);

  commands::Context context;
  context.set_preceding_text("left_context");
  context.set_following_text("right_context");

  EXPECT_CALL(*mock_converter, StartPredictionWithPreviousSuggestion(_, _, _))
      .WillOnce([&](const ConversionRequest& req,
                    const Segment& previous_suggestions, Segments* segments) {
        EXPECT_EQ(req.context().preceding_text(), "left_context");
        EXPECT_EQ(req.context().following_text(), "right_context");
        SetAiueo(segments);
        return true;
      });

  composer_->InsertCharacterPreedit(kChars_Aiueo);
  EXPECT_TRUE(converter.Predict(*composer_, context));
}

}  // namespace engine
}  // namespace mozc

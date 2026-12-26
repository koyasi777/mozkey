#include "rewriter/zenz_feedback_candidate_rewriter.h"

#include <cstdint>
#include <string>
#include <utility>

#include "base/file/temp_dir.h"
#include "base/system_util.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "session/zenz_feedback_store.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace {
#if defined(_WIN32) || defined(__APPLE__)

// Redirect the same profile API that ZenzFeedbackStore uses. Each test owns a
// unique directory; restore the previous profile before deleting that directory.
class ScopedUserProfileForZenzFeedbackCandidateRewriterTest {
 public:
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest()
      : previous_(SystemUtil::GetUserProfileDirectory()),
        profile_dir_(testing::MakeTempDirectoryOrDie()) {
    SystemUtil::SetUserProfileDirectory(profile_dir_.path());
  }

  ~ScopedUserProfileForZenzFeedbackCandidateRewriterTest() {
    SystemUtil::SetUserProfileDirectory(previous_);
  }

  bool ok() const {
    return !profile_dir_.path().empty() &&
           SystemUtil::GetUserProfileDirectory() == profile_dir_.path();
  }

 private:
  const std::string previous_;
  const TempDirectory profile_dir_;
};

void AddSegment(absl::string_view key,
                absl::string_view value,
                Segments* segments) {
  Segment* segment = segments->push_back_segment();
  segment->set_key(key);

  converter::Candidate* candidate = segment->add_candidate();
  candidate->key = std::string(key);
  candidate->content_key = std::string(key);
  candidate->value = std::string(value);
  candidate->content_value = std::string(value);
  candidate->attributes = converter::Attribute::BEST_CANDIDATE;
}

ConversionRequest CreateZenzFeedbackConversionRequest(
    bool enable_minimum_key_length = true,
    absl::string_view reading = "かれはてんてきです",
    bool allow_zenz_emoji_changes = false) {
  config::Config config;
  config.set_use_zenz_feedback_learning(true);
  config.set_use_zenz_feedback_reuse(true);
  config.set_use_zenz_feedback_min_key_length(enable_minimum_key_length);
  config.set_allow_zenz_emoji_changes(allow_zenz_emoji_changes);
  config.set_history_learning_level(config::Config::DEFAULT_HISTORY);

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;
  options.incognito_mode = false;

  return ConversionRequestBuilder()
      .SetConfig(config)
      .SetOptions(std::move(options))
      .SetRequestType(ConversionRequest::CONVERSION)
      .SetKey(reading)
      .Build();
}

TEST(ZenzFeedbackCandidateRewriterTest, FeedbackReuseWithNagamochiHistory) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());
  session::ZenzFeedbackStore store;
  constexpr char kKey[] = "かれはてんてきです";
  constexpr char kValue[] = "彼は天敵です";
  store.RecordAccepted(kKey, "empty", kValue);

  config::Config config;
  config.set_use_nagamochi_history(true);
  config.set_use_zenz_feedback_reuse(true);
  ConversionRequest::Options options;
  options.enable_user_history_for_conversion = true;
  ZenzFeedbackCandidateRewriter rewriter;
  const auto reuse = [&] {
    const ConversionRequest request =
        ConversionRequestBuilder()
            .SetConfig(config)
            .SetOptions(options)
            .SetRequestType(ConversionRequest::CONVERSION)
            .SetKey(kKey)
            .Build();
    Segments segments;
    AddSegment(kKey, "彼は点滴です", &segments);
    return rewriter.Rewrite(request, &segments);
  };

  // Reusing existing feedback never requires recording new observations.
  config.set_use_zenz_feedback_recording(false);
  EXPECT_TRUE(reuse());
  config.set_use_zenz_feedback_recording(true);
  EXPECT_TRUE(reuse());
  config.set_use_zenz_feedback_reuse(false);
  EXPECT_FALSE(reuse());
  config.set_use_zenz_feedback_reuse(true);
  options.incognito_mode = true;
  EXPECT_FALSE(reuse());
  options.incognito_mode = false;
  options.enable_user_history_for_conversion = false;
  EXPECT_FALSE(reuse());
  options.enable_user_history_for_conversion = true;
  EXPECT_TRUE(reuse());
  store.RecordRejected(kKey, "empty", kValue, "hard_reject");
  EXPECT_FALSE(reuse());
}

TEST(ZenzFeedbackCandidateRewriterTest, BlockOnlyNeverPromotesSavedFeedback) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());
  constexpr char kKey[] = "かれはてんてきです";
  session::ZenzFeedbackStore store;
  store.RecordAccepted(kKey, "empty", "彼は天敵です");

  config::Config config;
  config.set_use_zenz_feedback_reuse(true);
  config.set_use_zenz_auto_block_rejected_correction(true);
  ConversionRequest::Options options;
  options.enable_user_history_for_conversion = true;
  ZenzFeedbackCandidateRewriter rewriter;
  for (bool promote : {false, true, false}) {
    SCOPED_TRACE(promote);
    config.set_use_zenz_feedback_promotion(promote);
    const ConversionRequest request = ConversionRequestBuilder()
        .SetConfig(config)
        .SetOptions(options)
        .SetRequestType(ConversionRequest::CONVERSION)
        .SetKey(kKey)
        .Build();
    Segments segments;
    AddSegment(kKey, "彼は点滴です", &segments);
    EXPECT_EQ(rewriter.capability(request),
              promote ? RewriterInterface::CONVERSION
                      : RewriterInterface::NOT_AVAILABLE);
    EXPECT_EQ(rewriter.Rewrite(request, &segments), promote);
    if (!promote) {
      EXPECT_EQ(segments.conversion_segment(0).candidates_size(), 1);
      EXPECT_EQ(segments.conversion_segment(0).candidate(0).value, "彼は点滴です");
    }
  }
}

TEST(ZenzFeedbackCandidateRewriterTest,
     StrictReadingDisablesUnvalidatedFeedbackRewriterOnly) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());
  session::ZenzFeedbackStore store;
  store.RecordAccepted("かれはてんてきです", "empty", "彼は天敵です");
  Segments segments;
  AddSegment("かれはてんてきです", "彼は点滴です", &segments);

  config::Config strict_config;
  strict_config.set_use_zenz_feedback_reuse(true);
  strict_config.set_use_zenz_strict_reading_preservation(true);
  ConversionRequest::Options options = [] {
    ConversionRequest::Options o;
    o.request_type = ConversionRequest::CONVERSION;
    o.enable_user_history_for_conversion = true;
    o.incognito_mode = false;
    return o;
  }();
  const ConversionRequest strict_request = ConversionRequestBuilder()
      .SetConfig(strict_config)
      .SetOptions(std::move(options))
      .SetRequestType(ConversionRequest::CONVERSION)
      .SetKey("かれはてんてきです")
      .Build();
  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_EQ(rewriter.capability(strict_request),
            RewriterInterface::NOT_AVAILABLE);
  EXPECT_FALSE(rewriter.Rewrite(strict_request, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).value, "彼は点滴です");
}

TEST(ZenzFeedbackCandidateRewriterTest,
     ReusesSingleChangedSegmentWithoutCollapsingNativeBoundaries) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  // Full-key feedback may only change one segment candidate, never
  // collapse the converter-owned phrase boundaries.
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");

  Segments segments;
  AddSegment("かれは", "彼は", &segments);
  AddSegment("てんてきです", "点滴です", &segments);

  ASSERT_EQ(segments.conversion_segments_size(), 2);
  ASSERT_EQ(segments.conversion_segment(0).candidate(0).value, "彼は");
  ASSERT_EQ(segments.conversion_segment(1).candidate(0).value, "点滴です");

  const ConversionRequest request = CreateZenzFeedbackConversionRequest();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_EQ(rewriter.capability(request), RewriterInterface::CONVERSION);
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));

  ASSERT_EQ(segments.conversion_segments_size(), 2);
  EXPECT_EQ(segments.conversion_segment(0).key(), "かれは");
  EXPECT_EQ(segments.conversion_segment(0).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).value, "彼は");
  const Segment& changed = segments.conversion_segment(1);
  EXPECT_EQ(changed.key(), "てんてきです");
  ASSERT_EQ(changed.candidates_size(), 2);
  EXPECT_EQ(changed.candidate(0).value, "点滴です");
  EXPECT_EQ(changed.candidate(1).key, "てんてきです");
  EXPECT_EQ(changed.candidate(1).value, "天敵です");
  EXPECT_TRUE(changed.candidate(1).attributes & converter::Attribute::RERANKED);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     ShortReadingDoesNotReuseFeedbackWithDefaultSevenCharacterPolicy) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());
  session::ZenzFeedbackStore store;
  store.RecordAccepted("はし", "empty", "橋");

  Segments segments;
  AddSegment("はし", "箸", &segments);
  const ConversionRequest request = CreateZenzFeedbackConversionRequest();
  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  ASSERT_EQ(segments.conversion_segment(0).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).value, "箸");
}

TEST(ZenzFeedbackCandidateRewriterTest,
     InsertsSingleSegmentConversionByFeedbackAdjustedCost) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  // The rewriter queries feedback with context_class="empty".  Feedback learned
  // while safe left context existed, such as japanese_only, must still promote
  // the same full-key correction in ordinary conversion.
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");

  Segments segments;
  AddSegment("かれはてんてきです", "彼は点滴です", &segments);

  ASSERT_EQ(segments.conversion_segments_size(), 1);
  ASSERT_EQ(segments.conversion_segment(0).candidate(0).value, "彼は点滴です");

  const ConversionRequest request = CreateZenzFeedbackConversionRequest();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_EQ(rewriter.capability(request), RewriterInterface::CONVERSION);
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));

  ASSERT_EQ(segments.conversion_segments_size(), 1);

  const Segment& segment = segments.conversion_segment(0);
  EXPECT_EQ(segment.key(), "かれはてんてきです");
  ASSERT_GE(segment.candidates_size(), 2);

  // With the default zero-cost test candidate, one accepted Zenz feedback
  // entry is not allowed to hard-promote itself above the existing Mozc top
  // candidate.  It participates in the same candidate set instead.
  EXPECT_EQ(segment.candidate(0).key, "かれはてんてきです");
  EXPECT_EQ(segment.candidate(0).content_key, "かれはてんてきです");
  EXPECT_EQ(segment.candidate(0).value, "彼は点滴です");
  EXPECT_EQ(segment.candidate(0).content_value, "彼は点滴です");
  EXPECT_TRUE(segment.candidate(0).attributes &
              converter::Attribute::BEST_CANDIDATE);

  EXPECT_EQ(segment.candidate(1).key, "かれはてんてきです");
  EXPECT_EQ(segment.candidate(1).content_key, "かれはてんてきです");
  EXPECT_EQ(segment.candidate(1).value, "彼は天敵です");
  EXPECT_EQ(segment.candidate(1).content_value, "彼は天敵です");
  EXPECT_TRUE(segment.candidate(1).attributes & converter::Attribute::RERANKED);
  EXPECT_TRUE(segment.candidate(1).attributes &
              converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
  EXPECT_FALSE(segment.candidate(1).attributes &
               converter::Attribute::BEST_CANDIDATE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     SyntheticCandidateDoesNotInheritUserDictionaryNodePath) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");

  Segments segments;
  AddSegment("かれはてんてきです", "彼は点滴です", &segments);
  converter::Candidate* base =
      segments.mutable_conversion_segment(0)->mutable_candidate(0);
  base->attributes |= converter::Attribute::USER_DICTIONARY;
  // The unchanged prefix still matches both offsets in the synthetic value.
  // Surface matching alone cannot establish a dictionary node path.
  base->user_dictionary_spans.push_back({0, 0, "かれ", "彼", 10, 11});

  const ConversionRequest request = CreateZenzFeedbackConversionRequest();
  ZenzFeedbackCandidateRewriter rewriter;
  ASSERT_TRUE(rewriter.Rewrite(request, &segments));

  const Segment& segment = segments.conversion_segment(0);
  ASSERT_EQ(segment.candidates_size(), 2);
  EXPECT_EQ(segment.candidate(0).value, "彼は点滴です");
  ASSERT_EQ(segment.candidate(0).user_dictionary_spans.size(), 1u);
  EXPECT_EQ(segment.candidate(0).user_dictionary_spans[0].value, "彼");
  EXPECT_EQ(segment.candidate(1).value, "彼は天敵です");
  EXPECT_TRUE(segment.candidate(1).user_dictionary_spans.empty())
      << "synthetic candidate must not inherit lattice provenance";
}

TEST(ZenzFeedbackCandidateRewriterTest,
     PromotesStrongFeedbackWhenAdjustedCostBecomesBest) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");

  Segments segments;
  AddSegment("かれはてんてきです", "彼は点滴です", &segments);
  segments.mutable_conversion_segment(0)->mutable_candidate(0)->cost = 1000;
  segments.mutable_conversion_segment(0)->mutable_candidate(0)->wcost = 1000;

  const ConversionRequest request = CreateZenzFeedbackConversionRequest();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));

  const Segment& segment = segments.conversion_segment(0);
  ASSERT_GE(segment.candidates_size(), 2);
  EXPECT_EQ(segment.candidate(0).value, "彼は天敵です");
  EXPECT_TRUE(segment.candidate(0).attributes & converter::Attribute::RERANKED);
  EXPECT_TRUE(segment.candidate(0).attributes &
              converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
  EXPECT_TRUE(segment.candidate(0).attributes &
              converter::Attribute::BEST_CANDIDATE);
  EXPECT_EQ(segment.candidate(1).value, "彼は点滴です");
  EXPECT_FALSE(segment.candidate(1).attributes &
               converter::Attribute::BEST_CANDIDATE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotRewriteMultiSegmentConversionWithoutFeedback) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  // Multi-segment conversion is outside this rewriter's responsibility.
  // Phrase boundaries must be preserved regardless of feedback availability.

  Segments segments;
  AddSegment("かれは", "彼は", &segments);
  AddSegment("てんてきです", "点滴です", &segments);

  const ConversionRequest request = CreateZenzFeedbackConversionRequest();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));

  ASSERT_EQ(segments.conversion_segments_size(), 2);
  EXPECT_EQ(segments.conversion_segment(0).key(), "かれは");
  EXPECT_EQ(segments.conversion_segment(1).key(), "てんてきです");
}

TEST(ZenzFeedbackCandidateRewriterTest,
     RepositionsExistingCandidateByFeedbackAdjustedCost) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");

  Segments segments;
  AddSegment("かれはてんてきです", "彼は点滴です", &segments);
  Segment* segment = segments.mutable_conversion_segment(0);
  segment->mutable_candidate(0)->cost = 0;
  segment->mutable_candidate(0)->wcost = 0;

  converter::Candidate* existing = segment->add_candidate();
  existing->key = "かれはてんてきです";
  existing->content_key = "かれはてんてきです";
  existing->value = "彼は天敵です";
  existing->content_value = "彼は天敵です";
  existing->cost = 1600;
  existing->wcost = 1600;
  existing->attributes |= converter::Attribute::USER_DICTIONARY;
  existing->user_dictionary_spans.push_back(
      {std::string("かれは").size(), std::string("彼は").size(),
       "てんてき", "天敵", 10, 11});

  const ConversionRequest request = CreateZenzFeedbackConversionRequest();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));

  ASSERT_EQ(segment->candidates_size(), 2);
  EXPECT_EQ(segment->candidate(0).value, "彼は点滴です");
  EXPECT_TRUE(segment->candidate(0).attributes &
              converter::Attribute::BEST_CANDIDATE);
  EXPECT_EQ(segment->candidate(1).value, "彼は天敵です");
  EXPECT_EQ(segment->candidate(1).cost, 1100);
  ASSERT_EQ(segment->candidate(1).user_dictionary_spans.size(), 1u);
  const auto& span = segment->candidate(1).user_dictionary_spans[0];
  EXPECT_EQ(span.key_offset, std::string("かれは").size());
  EXPECT_EQ(span.value_offset, std::string("彼は").size());
  EXPECT_EQ(span.key, "てんてき");
  EXPECT_EQ(span.value, "天敵");
  EXPECT_EQ(span.lid, 10);
  EXPECT_EQ(span.rid, 11);
  EXPECT_TRUE(segment->candidate(1).attributes & converter::Attribute::RERANKED);
  EXPECT_TRUE(segment->candidate(1).attributes &
              converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
  EXPECT_FALSE(segment->candidate(1).attributes &
               converter::Attribute::BEST_CANDIDATE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotPromoteSingleSegmentConversionWithSensitiveLikeFeedbackOnly) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("かれはてんてきです", "sensitive_like", "彼は天敵です");
  store.RecordAccepted("かれはてんてきです", "sensitive_like", "彼は天敵です");
  store.RecordAccepted("かれはてんてきです", "sensitive_like", "彼は天敵です");

  Segments segments;
  AddSegment("かれはてんてきです", "彼は点滴です", &segments);

  const ConversionRequest request = CreateZenzFeedbackConversionRequest();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));

  ASSERT_EQ(segments.conversion_segments_size(), 1);

  const Segment& segment = segments.conversion_segment(0);
  ASSERT_EQ(segment.candidates_size(), 1);
  EXPECT_EQ(segment.key(), "かれはてんてきです");
  EXPECT_EQ(segment.candidate(0).key, "かれはてんてきです");
  EXPECT_EQ(segment.candidate(0).value, "彼は点滴です");
}

TEST(ZenzFeedbackCandidateRewriterTest,
     KeepsSoftRejectedFeedbackCandidateButReducesItsBonus) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");
  store.RecordRejected("かれはてんてきです", "japanese_only", "彼は天敵です",
                       "space_revert_zenz_to_mozc");

  Segments segments;
  AddSegment("かれはてんてきです", "彼は点滴です", &segments);
  Segment* segment = segments.mutable_conversion_segment(0);
  segment->mutable_candidate(0)->cost = 0;
  segment->mutable_candidate(0)->wcost = 0;

  converter::Candidate* existing = segment->add_candidate();
  existing->key = "かれはてんてきです";
  existing->content_key = "かれはてんてきです";
  existing->value = "彼は天敵です";
  existing->content_value = "彼は天敵です";
  existing->cost = 1600;
  existing->wcost = 1600;

  const ConversionRequest request = CreateZenzFeedbackConversionRequest();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));

  ASSERT_EQ(segment->candidates_size(), 2);
  EXPECT_EQ(segment->candidate(0).value, "彼は点滴です");
  EXPECT_TRUE(segment->candidate(0).attributes &
              converter::Attribute::BEST_CANDIDATE);

  // A Space-derived rejection is a soft negative signal.  It reduces the
  // accepted feedback bonus, but it must not delete or hard-suppress the
  // candidate while the total feedback score remains positive.
  EXPECT_EQ(segment->candidate(1).value, "彼は天敵です");
  EXPECT_EQ(segment->candidate(1).cost, 1175);
  EXPECT_EQ(segment->candidate(1).wcost, 1175);
  EXPECT_TRUE(segment->candidate(1).attributes & converter::Attribute::RERANKED);
  EXPECT_TRUE(segment->candidate(1).attributes &
              converter::Attribute::USER_SEGMENT_HISTORY_REWRITER);
  EXPECT_FALSE(segment->candidate(1).attributes &
               converter::Attribute::BEST_CANDIDATE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotInsertOrPromoteHardRejectedFeedbackCandidate) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");
  store.RecordRejected("かれはてんてきです", "japanese_only", "彼は天敵です",
                       "hard_reject");

  Segments segments;
  AddSegment("かれはてんてきです", "彼は点滴です", &segments);

  const ConversionRequest request = CreateZenzFeedbackConversionRequest();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));

  ASSERT_EQ(segments.conversion_segments_size(), 1);
  const Segment& segment = segments.conversion_segment(0);
  ASSERT_EQ(segment.candidates_size(), 1);
  EXPECT_EQ(segment.candidate(0).value, "彼は点滴です");
  EXPECT_TRUE(segment.candidate(0).attributes &
              converter::Attribute::BEST_CANDIDATE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotInsertOrPromoteAutoBlockedFeedbackCandidate) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("かれはてんてきです", "empty", "彼は天敵です");
  store.RecordAccepted("かれはてんてきです", "empty", "彼は天敵です");
  store.RecordAccepted("かれはてんてきです", "empty", "彼は天敵です");
  store.RecordRejected("かれはてんてきです", "empty", "彼は天敵です",
                       "space_revert_zenz_to_mozc");
  store.RecordRejected("かれはてんてきです", "empty", "彼は天敵です",
                       "space_revert_zenz_to_mozc");

  Segments segments;
  AddSegment("かれはてんてきです", "彼は点滴です", &segments);

  config::Config config;
  config.set_use_zenz_feedback_learning(true);
  config.set_use_zenz_feedback_reuse(true);
  config.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  config.set_use_zenz_auto_block_rejected_correction(true);
  config.set_zenz_auto_block_reject_threshold(2);
  config.set_zenz_auto_block_minimum_reject_percentage(40);

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;
  options.incognito_mode = false;

  const ConversionRequest request =
      ConversionRequestBuilder()
          .SetConfig(config)
          .SetOptions(std::move(options))
          .SetRequestType(ConversionRequest::CONVERSION)
          .SetKey("かれはてんてきです")
          .Build();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));

  ASSERT_EQ(segments.conversion_segments_size(), 1);
  const Segment& segment = segments.conversion_segment(0);
  ASSERT_EQ(segment.candidates_size(), 1);
  EXPECT_EQ(segment.candidate(0).value, "彼は点滴です");
  EXPECT_TRUE(segment.candidate(0).attributes &
              converter::Attribute::BEST_CANDIDATE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotInsertOrPromoteRejectDominantFeedbackCandidate) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("かれはてんてきです", "empty", "彼は天敵です");
  store.RecordRejected("かれはてんてきです", "empty", "彼は天敵です",
                       "space_revert_zenz_to_mozc");
  store.RecordRejected("かれはてんてきです", "empty", "彼は天敵です",
                       "space_revert_zenz_to_mozc");

  Segments segments;
  AddSegment("かれはてんてきです", "彼は点滴です", &segments);

  const ConversionRequest request = CreateZenzFeedbackConversionRequest();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));

  ASSERT_EQ(segments.conversion_segments_size(), 1);
  const Segment& segment = segments.conversion_segment(0);
  ASSERT_EQ(segment.candidates_size(), 1);
  EXPECT_EQ(segment.candidate(0).value, "彼は点滴です");
  EXPECT_TRUE(segment.candidate(0).attributes &
              converter::Attribute::BEST_CANDIDATE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotDuplicateFeedbackWhenMozcTopAlreadyMatches) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("かれはてんてきです", "japanese_only", "彼は天敵です");

  Segments segments;
  AddSegment("かれはてんてきです", "彼は天敵です", &segments);

  const ConversionRequest request = CreateZenzFeedbackConversionRequest();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));

  ASSERT_EQ(segments.conversion_segments_size(), 1);
  const Segment& segment = segments.conversion_segment(0);
  ASSERT_EQ(segment.candidates_size(), 1);
  EXPECT_EQ(segment.candidate(0).value, "彼は天敵です");
  EXPECT_TRUE(segment.candidate(0).attributes &
              converter::Attribute::BEST_CANDIDATE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     IsNotAvailableForIncognitoOrConvertWithoutHistory) {
  config::Config config;
  config.set_use_zenz_feedback_learning(true);
  config.set_use_zenz_feedback_reuse(true);
  config.set_history_learning_level(config::Config::DEFAULT_HISTORY);

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;
  options.incognito_mode = true;

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_EQ(rewriter.capability(ConversionRequestBuilder()
                                    .SetConfig(config)
                                    .SetOptions(options)
                                    .SetRequestType(ConversionRequest::CONVERSION)
                                    .SetKey("かれはてんてきです")
                                    .Build()),
            RewriterInterface::NOT_AVAILABLE);

  options.incognito_mode = false;
  options.enable_user_history_for_conversion = false;
  EXPECT_EQ(rewriter.capability(ConversionRequestBuilder()
                                    .SetConfig(config)
                                    .SetOptions(options)
                                    .SetRequestType(ConversionRequest::CONVERSION)
                                    .SetKey("かれはてんてきです")
                                    .Build()),
            RewriterInterface::NOT_AVAILABLE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     IsAvailableAcrossMozcHistoryLearningLevels) {
  config::Config config;
  config.set_use_zenz_feedback_learning(true);
  config.set_use_zenz_feedback_reuse(true);

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;
  options.incognito_mode = false;

  const config::Config::HistoryLearningLevel levels[] = {
      config::Config::READ_ONLY, config::Config::NO_HISTORY};

  ZenzFeedbackCandidateRewriter rewriter;
  for (const config::Config::HistoryLearningLevel level : levels) {
    config.set_history_learning_level(level);
    EXPECT_EQ(rewriter.capability(ConversionRequestBuilder()
                                      .SetConfig(config)
                                      .SetOptions(options)
                                      .SetRequestType(
                                          ConversionRequest::CONVERSION)
                                      .SetKey("かれはてんてきです")
                                      .Build()),
              RewriterInterface::CONVERSION)
        << "history_learning_level=" << level;
  }
}

TEST(ZenzFeedbackCandidateRewriterTest,
     ReusesFeedbackAcrossMozcHistoryLearningLevels) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("かれはてんてきです", "japanese_only",
                       "彼は天敵です");

  config::Config config;
  config.set_use_zenz_feedback_learning(true);
  config.set_use_zenz_feedback_reuse(true);

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;
  options.incognito_mode = false;

  const config::Config::HistoryLearningLevel levels[] = {
      config::Config::READ_ONLY, config::Config::NO_HISTORY};

  ZenzFeedbackCandidateRewriter rewriter;
  for (const config::Config::HistoryLearningLevel level : levels) {
    config.set_history_learning_level(level);

    Segments segments;
    AddSegment("かれはてんてきです", "彼は点滴です", &segments);

    const ConversionRequest request =
        ConversionRequestBuilder()
            .SetConfig(config)
            .SetOptions(options)
            .SetRequestType(ConversionRequest::CONVERSION)
            .SetKey("かれはてんてきです")
            .Build();

    EXPECT_TRUE(rewriter.Rewrite(request, &segments))
        << "history_learning_level=" << level;

    bool found_feedback_candidate = false;
    const Segment& segment = segments.conversion_segment(0);
    for (size_t i = 0; i < segment.candidates_size(); ++i) {
      if (segment.candidate(i).value == "彼は天敵です") {
        found_feedback_candidate = true;
        break;
      }
    }
    EXPECT_TRUE(found_feedback_candidate)
        << "history_learning_level=" << level;
  }
}

TEST(ZenzFeedbackCandidateRewriterTest,
     IsNotAvailableWhenZenzFeedbackReuseIsDisabled) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  config::Config config;
  config.set_use_zenz_feedback_learning(true);
  config.set_use_zenz_feedback_reuse(false);
  config.set_history_learning_level(config::Config::DEFAULT_HISTORY);

  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;

  const ConversionRequest request =
      ConversionRequestBuilder()
          .SetConfig(config)
          .SetOptions(std::move(options))
          .SetRequestType(ConversionRequest::CONVERSION)
          .SetKey("かれはてんてきです")
          .Build();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_EQ(rewriter.capability(request), RewriterInterface::NOT_AVAILABLE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     ExplicitReuseWorksWithLegacyLearningDisabled) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());
  session::ZenzFeedbackStore store;
  store.RecordAccepted("かれはてんてきです", "empty", "彼は天敵です");

  config::Config config;
  config.set_use_zenz_feedback_learning(false);
  config.set_use_zenz_feedback_reuse(true);
  config.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;

  const ConversionRequest request =
      ConversionRequestBuilder()
          .SetConfig(config)
          .SetOptions(std::move(options))
          .SetRequestType(ConversionRequest::CONVERSION)
          .SetKey("かれはてんてきです")
          .Build();

  Segments segments;
  AddSegment("かれはてんてきです", "彼は点滴です", &segments);
  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_EQ(rewriter.capability(request), RewriterInterface::CONVERSION);
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));
  bool found = false;
  for (const auto& candidate : segments.conversion_segment(0).candidates()) {
    found |= candidate->value == "彼は天敵です";
  }
  EXPECT_TRUE(found);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     LegacyLearningOnDoesNotOverrideExplicitReuseOff) {
  config::Config config;
  config.set_use_zenz_feedback_learning(true);
  config.set_use_zenz_feedback_reuse(false);
  ConversionRequest::Options options;
  options.request_type = ConversionRequest::CONVERSION;
  options.enable_user_history_for_conversion = true;
  const ConversionRequest request =
      ConversionRequestBuilder()
          .SetConfig(config)
          .SetOptions(std::move(options))
          .SetRequestType(ConversionRequest::CONVERSION)
          .SetKey("かれはてんてきです")
          .Build();
  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_EQ(rewriter.capability(request), RewriterInterface::NOT_AVAILABLE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     RepairsUnrequestedTrailingPunctuationInLearnedFeedback) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("あしたはあめ", "japanese_only", "明日は雨!");

  Segments segments;
  AddSegment("あしたはあめ", "明日は飴", &segments);

  // Verify the original safety/repair behavior independently of the
  // newly enabled default minimum-key-length gate.
  const ConversionRequest request = CreateZenzFeedbackConversionRequest(false);

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));

  const Segment& segment = segments.conversion_segment(0);
  ASSERT_GE(segment.candidates_size(), 2);
  EXPECT_EQ(segment.candidate(0).value, "明日は飴");
  EXPECT_EQ(segment.candidate(1).value, "明日は雨");
}

TEST(ZenzFeedbackCandidateRewriterTest,
     SkipsLearnedFeedbackThatBecomesSameAsMozcAfterSymbolRepair) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("するな", "japanese_only", "するな!");

  Segments segments;
  AddSegment("するな", "するな", &segments);

  // Verify the original safety/repair behavior independently of the
  // newly enabled default minimum-key-length gate.
  const ConversionRequest request = CreateZenzFeedbackConversionRequest(false);

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));

  const Segment& segment = segments.conversion_segment(0);
  ASSERT_EQ(segment.candidates_size(), 1);
  EXPECT_EQ(segment.candidate(0).value, "するな");
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotReintroduceMutatedTechnicalTokenFeedback) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("しーぷらすぷらす", "empty", "C#");

  Segments segments;
  AddSegment("しーぷらすぷらす", "C++", &segments);

  const ConversionRequest request = CreateZenzFeedbackConversionRequest();

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));

  ASSERT_EQ(segments.conversion_segments_size(), 1);
  const Segment& segment = segments.conversion_segment(0);
  ASSERT_EQ(segment.candidates_size(), 1);
  EXPECT_EQ(segment.candidate(0).value, "C++");
  EXPECT_TRUE(segment.candidate(0).attributes &
              converter::Attribute::BEST_CANDIDATE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotReintroduceUnlicensedAlphabeticFeedback) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("とうきょう", "empty", "Tokyo");

  Segments segments;
  AddSegment("とうきょう", "東京", &segments);

  // Verify the original safety/repair behavior independently of the
  // newly enabled default minimum-key-length gate.
  const ConversionRequest request = CreateZenzFeedbackConversionRequest(false);

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));

  ASSERT_EQ(segments.conversion_segments_size(), 1);
  const Segment& segment = segments.conversion_segment(0);
  ASSERT_EQ(segment.candidates_size(), 1);
  EXPECT_EQ(segment.candidate(0).value, "東京");
  EXPECT_TRUE(segment.candidate(0).attributes &
              converter::Attribute::BEST_CANDIDATE);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotInsertFeedbackCandidateMissingInputPrefix) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  store.RecordAccepted("いっしょにいって", "japanese_only", "行って");

  Segments segments;
  AddSegment("いっしょにいって", "一緒に行って", &segments);
  const ConversionRequest request =
      CreateZenzFeedbackConversionRequest(true, "いっしょにいって");

  // This assertion prevents the test from passing when the feedback fixture
  // is never queried for the intended reading.
  const auto ranked = store.GetRankedCandidates("いっしょにいって", "empty");
  ASSERT_FALSE(ranked.empty());
  EXPECT_EQ(ranked.front().value, "行って");

  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  ASSERT_EQ(segments.conversion_segments_size(), 1);
  ASSERT_EQ(segments.conversion_segment(0).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).value, "一緒に行って");
}


TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotReinsertUnrequestedEmojiFromSavedFeedback) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());
  session::ZenzFeedbackStore store;
  store.RecordAccepted("くらっかー", "japanese_only", "🎉");

  Segments segments;
  AddSegment("くらっかー", "クラッカー", &segments);
  const ConversionRequest request =
      CreateZenzFeedbackConversionRequest(false, "くらっかー");
  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  ASSERT_EQ(segments.conversion_segment(0).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(0).candidate(0).value, "クラッカー");
}

TEST(ZenzFeedbackCandidateRewriterTest,
     ExplicitOptInRestoresSavedEmojiFeedback) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());
  session::ZenzFeedbackStore store;
  store.RecordAccepted("くらっかー", "japanese_only", "🎉");

  Segments segments;
  AddSegment("くらっかー", "クラッカー", &segments);
  const ConversionRequest request =
      CreateZenzFeedbackConversionRequest(false, "くらっかー", true);
  ZenzFeedbackCandidateRewriter rewriter;
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));
  bool found_emoji = false;
  const Segment& segment = segments.conversion_segment(0);
  for (size_t i = 0; i < segment.candidates_size(); ++i) {
    found_emoji |= segment.candidate(i).value == "🎉";
  }
  EXPECT_TRUE(found_emoji);
}

// Phase 2 experiment: feedback for a complete reading can be projected onto
// precisely one native segment without changing the surrounding boundaries.
TEST(ZenzFeedbackCandidateRewriterTest,
     ReusesKanaOrthographyWithinActualThreeMozcSegments) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  const std::string reading = "もうすこしわかりやすくおしえてください";
  const std::string accepted = "もう少しわかりやすく教えてください";
  ASSERT_TRUE(store.RecordAccepted(reading, "japanese_only", accepted));

  // Matches the native Mozc segment structure observed on the user's PC:
  // もう少しわかり易く | 教えて | ください
  // The correction changes the surface of segment 0, not the boundaries.
  Segments segments;
  AddSegment("もうすこしわかりやすく", "もう少しわかり易く", &segments);
  AddSegment("おしえて", "教えて", &segments);
  AddSegment("ください", "ください", &segments);

  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request =
      CreateZenzFeedbackConversionRequest(true, reading);
  ASSERT_TRUE(rewriter.Rewrite(request, &segments));
  ASSERT_EQ(segments.conversion_segments_size(), 3);
  const Segment& changed = segments.conversion_segment(0);
  EXPECT_EQ(changed.key(), "もうすこしわかりやすく");
  ASSERT_EQ(changed.candidates_size(), 2);
  EXPECT_EQ(changed.candidate(0).value, "もう少しわかり易く");
  EXPECT_EQ(changed.candidate(1).key, "もうすこしわかりやすく");
  EXPECT_EQ(changed.candidate(1).value, "もう少しわかりやすく");
  EXPECT_TRUE(changed.candidate(1).attributes & converter::Attribute::RERANKED);
  EXPECT_EQ(segments.conversion_segment(1).key(), "おしえて");
  EXPECT_EQ(segments.conversion_segment(1).candidate(0).value, "教えて");
  EXPECT_EQ(segments.conversion_segment(2).key(), "ください");
  EXPECT_EQ(segments.conversion_segment(2).candidate(0).value, "ください");
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotProjectFeedbackChangingTwoNativeSegments) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("かれはてんてきです", "japanese_only",
                                   "彼が天敵です"));

  Segments segments;
  AddSegment("かれは", "彼は", &segments);
  AddSegment("てんてきです", "点滴です", &segments);

  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request = CreateZenzFeedbackConversionRequest();
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  ASSERT_EQ(segments.conversion_segments_size(), 2);
  EXPECT_EQ(segments.conversion_segment(0).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(1).candidates_size(), 1);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     ReusesExistingLocalCandidateWithoutDuplicatingIt) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("かれはてんてきです", "japanese_only",
                                   "彼は天敵です"));

  Segments segments;
  AddSegment("かれは", "彼は", &segments);
  AddSegment("てんてきです", "点滴です", &segments);
  Segment* second = segments.mutable_conversion_segment(1);
  converter::Candidate* existing = second->add_candidate();
  *existing = second->candidate(0);
  existing->value = "天敵です";
  existing->content_value = "天敵です";
  existing->cost = 1600;
  existing->wcost = 1600;

  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request = CreateZenzFeedbackConversionRequest();
  EXPECT_TRUE(rewriter.Rewrite(request, &segments));
  EXPECT_EQ(segments.conversion_segments_size(), 2);
  EXPECT_EQ(segments.conversion_segment(1).candidates_size(), 2);
  EXPECT_EQ(segments.conversion_segment(1).candidate(1).value, "天敵です");
  EXPECT_TRUE(segments.conversion_segment(1).candidate(1).attributes &
              converter::Attribute::RERANKED);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotProjectWhenRequestReadingDiffersFromSegmentKeys) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("かれはてんてきです", "japanese_only",
                                   "彼は天敵です"));
  Segments segments;
  AddSegment("かれは", "彼は", &segments);
  AddSegment("てんてき", "点滴", &segments);

  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request = CreateZenzFeedbackConversionRequest();
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  EXPECT_EQ(segments.conversion_segment(1).candidates_size(), 1);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotProjectIntoNativeNoModificationCandidate) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("かれはてんてきです", "japanese_only",
                                   "彼は天敵です"));
  Segments segments;
  AddSegment("かれは", "彼は", &segments);
  AddSegment("てんてきです", "点滴です", &segments);
  segments.mutable_conversion_segment(1)->mutable_candidate(0)->attributes |=
      converter::Attribute::NO_MODIFICATION;

  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request = CreateZenzFeedbackConversionRequest();
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  EXPECT_EQ(segments.conversion_segment(1).candidates_size(), 1);
}

// In a multi-segment projection, a protected non-top candidate must not be
// rescored or moved, even when its surface matches the accepted Zenz value.
TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotModifyProtectedLowerRankedLocalCandidate) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());
  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("かれはてんてきです", "japanese_only",
                                   "彼は天敵です"));
  const ConversionRequest request = CreateZenzFeedbackConversionRequest();
  ZenzFeedbackCandidateRewriter rewriter;

  const uint32_t protected_flags[] = {
      converter::Attribute::NO_MODIFICATION,
      converter::Attribute::DISABLE_RESCORING,
      converter::Attribute::PARTIALLY_KEY_CONSUMED,
      converter::Attribute::NO_HISTORY_LEARNING,
      converter::Attribute::USER_DICTIONARY,
  };
  for (const uint32_t flag : protected_flags) {
    Segments segments;
    AddSegment("かれは", "彼は", &segments);
    AddSegment("てんてきです", "点滴です", &segments);
    Segment* second = segments.mutable_conversion_segment(1);
    converter::Candidate* existing = second->add_candidate();
    *existing = second->candidate(0);
    existing->value = "天敵です";
    existing->content_value = "天敵です";
    existing->attributes = flag;
    existing->cost = 1600;
    existing->wcost = 1600;

    EXPECT_FALSE(rewriter.Rewrite(request, &segments)) << "flag=" << flag;
    ASSERT_EQ(segments.conversion_segments_size(), 2);
    ASSERT_EQ(segments.conversion_segment(1).candidates_size(), 2);
    EXPECT_EQ(segments.conversion_segment(1).candidate(0).value, "点滴です");
    const converter::Candidate& protected_candidate =
        segments.conversion_segment(1).candidate(1);
    EXPECT_EQ(protected_candidate.value, "天敵です");
    EXPECT_EQ(protected_candidate.attributes, flag);
    EXPECT_EQ(protected_candidate.cost, 1600);
    EXPECT_EQ(protected_candidate.wcost, 1600);
  }
}

TEST(ZenzFeedbackCandidateRewriterTest,
     DoesNotProjectHardRejectedMultiSegmentFeedback) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted("かれはてんてきです", "japanese_only",
                                   "彼は天敵です"));
  store.RecordRejected("かれはてんてきです", "japanese_only",
                       "彼は天敵です", "hard_reject");
  Segments segments;
  AddSegment("かれは", "彼は", &segments);
  AddSegment("てんてきです", "点滴です", &segments);

  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request = CreateZenzFeedbackConversionRequest();
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  EXPECT_EQ(segments.conversion_segment(1).candidates_size(), 1);
}


// Phase 3: a single full-reading observation can safely project onto more
// than one converter-owned segment without changing their native boundaries.
TEST(ZenzFeedbackCandidateRewriterTest,
     ReusesTwoNonAdjacentOrthographyChangesInThreeNativeSegments) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  const std::string reading = "もうすこしわかりやすくおしえてください";
  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted(reading, "japanese_only",
                                   "もう少しわかりやすく教えてください"));

  Segments segments;
  AddSegment("もうすこしわかりやすく", "もう少しわかり易く", &segments);
  AddSegment("おしえて", "教えて", &segments);
  AddSegment("ください", "下さい", &segments);

  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request =
      CreateZenzFeedbackConversionRequest(true, reading);
  ASSERT_TRUE(rewriter.Rewrite(request, &segments));
  ASSERT_EQ(segments.conversion_segments_size(), 3);

  const Segment& first = segments.conversion_segment(0);
  EXPECT_EQ(first.key(), "もうすこしわかりやすく");
  ASSERT_EQ(first.candidates_size(), 2);
  EXPECT_EQ(first.candidate(0).value, "もう少しわかり易く");
  EXPECT_EQ(first.candidate(1).key, "もうすこしわかりやすく");
  EXPECT_EQ(first.candidate(1).value, "もう少しわかりやすく");
  EXPECT_TRUE(first.candidate(1).attributes & converter::Attribute::RERANKED);

  const Segment& middle = segments.conversion_segment(1);
  EXPECT_EQ(middle.key(), "おしえて");
  ASSERT_EQ(middle.candidates_size(), 1);
  EXPECT_EQ(middle.candidate(0).value, "教えて");

  const Segment& last = segments.conversion_segment(2);
  EXPECT_EQ(last.key(), "ください");
  ASSERT_EQ(last.candidates_size(), 2);
  EXPECT_EQ(last.candidate(0).value, "下さい");
  EXPECT_EQ(last.candidate(1).key, "ください");
  EXPECT_EQ(last.candidate(1).value, "ください");
  EXPECT_TRUE(last.candidate(1).attributes & converter::Attribute::RERANKED);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     ReusesExistingLocalCandidateAndAddsOtherChangedSegment) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  const std::string reading = "もうすこしわかりやすくおしえてください";
  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted(reading, "japanese_only",
                                   "もう少しわかりやすく教えてください"));
  Segments segments;
  AddSegment("もうすこしわかりやすく", "もう少しわかり易く", &segments);
  AddSegment("おしえて", "教えて", &segments);
  AddSegment("ください", "下さい", &segments);

  Segment* last = segments.mutable_conversion_segment(2);
  converter::Candidate* existing = last->add_candidate();
  *existing = last->candidate(0);
  existing->value = "ください";
  existing->content_value = "ください";
  existing->cost = 1600;
  existing->wcost = 1600;

  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request =
      CreateZenzFeedbackConversionRequest(true, reading);
  ASSERT_TRUE(rewriter.Rewrite(request, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidates_size(), 2);
  EXPECT_EQ(segments.conversion_segment(1).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(2).candidates_size(), 2);
  EXPECT_EQ(segments.conversion_segment(2).candidate(1).value, "ください");
  EXPECT_TRUE(segments.conversion_segment(2).candidate(1).attributes &
              converter::Attribute::RERANKED);
  EXPECT_LT(segments.conversion_segment(2).candidate(1).cost, 1600);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     ProtectedSecondChangeRejectsWholeProjectionWithoutPartialMutation) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  const std::string reading = "もうすこしわかりやすくおしえてください";
  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted(reading, "japanese_only",
                                   "もう少しわかりやすく教えてください"));
  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request =
      CreateZenzFeedbackConversionRequest(true, reading);

  const uint32_t protected_flags[] = {
      converter::Attribute::NO_MODIFICATION,
      converter::Attribute::DISABLE_RESCORING,
      converter::Attribute::NO_HISTORY_LEARNING,
      converter::Attribute::PARTIALLY_KEY_CONSUMED,
      converter::Attribute::USER_DICTIONARY,
  };
  for (uint32_t flag : protected_flags) {
    Segments segments;
    AddSegment("もうすこしわかりやすく", "もう少しわかり易く", &segments);
    AddSegment("おしえて", "教えて", &segments);
    AddSegment("ください", "下さい", &segments);

    Segment* last = segments.mutable_conversion_segment(2);
    converter::Candidate* protected_candidate = last->add_candidate();
    *protected_candidate = last->candidate(0);
    protected_candidate->value = "ください";
    protected_candidate->content_value = "ください";
    protected_candidate->cost = 1600;
    protected_candidate->wcost = 1600;
    protected_candidate->attributes = flag;

    EXPECT_FALSE(rewriter.Rewrite(request, &segments)) << "flag=" << flag;
    EXPECT_EQ(segments.conversion_segment(0).candidates_size(), 1);
    EXPECT_EQ(segments.conversion_segment(0).candidate(0).value,
              "もう少しわかり易く");
    EXPECT_EQ(segments.conversion_segment(1).candidates_size(), 1);
    ASSERT_EQ(segments.conversion_segment(2).candidates_size(), 2);
    EXPECT_EQ(segments.conversion_segment(2).candidate(1).cost, 1600);
    EXPECT_EQ(segments.conversion_segment(2).candidate(1).attributes, flag);
  }
}

TEST(ZenzFeedbackCandidateRewriterTest,
     RejectsAmbiguousRepeatedAnchorAcrossTwoChanges) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  const std::string reading = "こうあおつ";
  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted(reading, "japanese_only", "丁ああ丙"));
  Segments segments;
  AddSegment("こう", "甲", &segments);
  AddSegment("あ", "あ", &segments);
  AddSegment("おつ", "乙", &segments);

  // Both 丁 | あ | あ丙 and 丁あ | あ | 丙 are possible. Neither may win.
  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request =
      CreateZenzFeedbackConversionRequest(false, reading);
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  for (size_t i = 0; i < segments.conversion_segments_size(); ++i) {
    EXPECT_EQ(segments.conversion_segment(i).candidates_size(), 1);
  }
}

TEST(ZenzFeedbackCandidateRewriterTest,
     RejectsTwoAdjacentUnverifiedChangedSegments) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  const std::string reading = "かれはてんてきです";
  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted(reading, "japanese_only",
                                   "彼が天敵です"));
  Segments segments;
  AddSegment("かれは", "彼は", &segments);
  AddSegment("てんてきです", "点滴です", &segments);

  // Zenz provides neither of the two replacement boundaries.
  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request = CreateZenzFeedbackConversionRequest();
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(1).candidates_size(), 1);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     AllowsAdjacentChangesOnlyWhenAnExistingFullKeyCandidateAnchorsThem) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  const std::string reading = "かれはてんてきですまる";
  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted(reading, "japanese_only",
                                   "彼が天敵です。"));
  Segments segments;
  AddSegment("かれは", "彼は", &segments);
  AddSegment("てんてきです", "点滴です", &segments);
  AddSegment("まる", "。", &segments);

  Segment* first = segments.mutable_conversion_segment(0);
  converter::Candidate* existing = first->add_candidate();
  *existing = first->candidate(0);
  existing->value = "彼が";
  existing->content_value = "彼が";
  existing->cost = 1600;
  existing->wcost = 1600;

  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request =
      CreateZenzFeedbackConversionRequest(true, reading);
  ASSERT_TRUE(rewriter.Rewrite(request, &segments));
  EXPECT_EQ(segments.conversion_segments_size(), 3);
  EXPECT_EQ(segments.conversion_segment(0).candidates_size(), 2);
  EXPECT_EQ(segments.conversion_segment(0).candidate(1).value, "彼が");
  EXPECT_EQ(segments.conversion_segment(1).candidates_size(), 2);
  EXPECT_EQ(segments.conversion_segment(1).candidate(1).value, "天敵です");
  EXPECT_EQ(segments.conversion_segment(2).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(2).candidate(0).value, "。");
}

TEST(ZenzFeedbackCandidateRewriterTest,
     RejectsAdjacentCandidateWithNonmatchingNativeReading) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  const std::string reading = "かれはてんてきですまる";
  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted(reading, "japanese_only",
                                   "彼が天敵です。"));
  Segments segments;
  AddSegment("かれは", "彼は", &segments);
  AddSegment("てんてきです", "点滴です", &segments);
  AddSegment("まる", "。", &segments);

  Segment* first = segments.mutable_conversion_segment(0);
  converter::Candidate* existing = first->add_candidate();
  *existing = first->candidate(0);
  existing->key = "かれ";  // Does not consume this segment's full reading.
  existing->value = "彼が";
  existing->content_value = "彼が";

  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request =
      CreateZenzFeedbackConversionRequest(true, reading);
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidates_size(), 2);
  EXPECT_EQ(segments.conversion_segment(1).candidates_size(), 1);
}

TEST(ZenzFeedbackCandidateRewriterTest,
     ReusesThreeSeparatedChangesWithoutAlteringFiveNativeBoundaries) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  const std::string reading = "できればほんのすこしだけください";
  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted(reading, "japanese_only",
                                   "できればほんのすこしだけください"));
  Segments segments;
  AddSegment("できれば", "出来れば", &segments);
  AddSegment("ほんの", "ほんの", &segments);
  AddSegment("すこし", "少し", &segments);
  AddSegment("だけ", "だけ", &segments);
  AddSegment("ください", "下さい", &segments);

  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request =
      CreateZenzFeedbackConversionRequest(true, reading);
  ASSERT_TRUE(rewriter.Rewrite(request, &segments));
  ASSERT_EQ(segments.conversion_segments_size(), 5);
  EXPECT_EQ(segments.conversion_segment(0).candidate(1).value, "できれば");
  EXPECT_EQ(segments.conversion_segment(1).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(2).candidate(1).value, "すこし");
  EXPECT_EQ(segments.conversion_segment(3).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(4).candidate(1).value, "ください");
}

TEST(ZenzFeedbackCandidateRewriterTest,
     ProtectedTopCandidateInLaterChangePreventsEarlierInsertion) {
  ScopedUserProfileForZenzFeedbackCandidateRewriterTest profile;
  ASSERT_TRUE(profile.ok());

  const std::string reading = "もうすこしわかりやすくおしえてください";
  session::ZenzFeedbackStore store;
  ASSERT_TRUE(store.RecordAccepted(reading, "japanese_only",
                                   "もう少しわかりやすく教えてください"));
  Segments segments;
  AddSegment("もうすこしわかりやすく", "もう少しわかり易く", &segments);
  AddSegment("おしえて", "教えて", &segments);
  AddSegment("ください", "下さい", &segments);
  segments.mutable_conversion_segment(2)->mutable_candidate(0)->attributes |=
      converter::Attribute::NO_MODIFICATION;

  ZenzFeedbackCandidateRewriter rewriter;
  const ConversionRequest request =
      CreateZenzFeedbackConversionRequest(true, reading);
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  EXPECT_EQ(segments.conversion_segment(0).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(1).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(2).candidates_size(), 1);
  EXPECT_EQ(segments.conversion_segment(2).candidate(0).value, "下さい");
}

#else

TEST(ZenzFeedbackCandidateRewriterTest, UnsupportedFeedbackStore) {
  GTEST_SKIP() << "Persistent feedback requires Windows or Apple platforms.";
}

#endif  // defined(_WIN32) || defined(__APPLE__)

}  // namespace
}  // namespace mozc
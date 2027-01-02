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
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/strings/match.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/config_file_stream.h"
#include "base/file_util.h"
#include "base/strings/japanese.h"
#include "base/util.h"
#include "base/vlog.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/inner_segment.h"
#include "converter/segments.h"
#include "dictionary/pos_group.h"
#include "dictionary/pos_matcher.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "storage/lru_storage.h"

namespace mozc {
namespace {

using ::mozc::config::Config;
using ::mozc::dictionary::PosGroup;
using ::mozc::dictionary::PosMatcher;
using ::mozc::storage::LruStorage;

constexpr uint32_t kValueSize = 4;
constexpr uint32_t kLruSize = 20000;
constexpr uint32_t kSeedValue = 0xf28defe3;
constexpr uint32_t kMaxCandidatesSize = 255;
// Size of candidates to be reranked to the top at one sorting operation.
// Note, if sorting operation is called twice, up to 10 (= 5 * 2) candidates
// could be reranked in total.
constexpr size_t kMaxRerankSize = 5;

constexpr char kFileName[] = "user://segment.db";

constexpr size_t kRevertCacheSize = 16;

bool UseInnerSegments(const ConversionRequest& request) {
  return request.request().mixed_conversion();
}

class FeatureValue {
 public:
  FeatureValue() : feature_type_(1), reserved_(0) {}
  bool IsValid() const { return (feature_type_ == 1); }

 private:
  uint32_t feature_type_ : 1;                // always 1
  [[maybe_unused]] uint32_t reserved_ : 31;  // this area is reserved for future
};

bool IsPunctuationInternal(absl::string_view str) {
  return (str == "。" || str == "｡" || str == "、" || str == "､" ||
          str == "，" || str == "," || str == "．" || str == ".");
}

class KeyTriggerValue {
 public:
  KeyTriggerValue() : feature_type_(0), reserved_(0), candidates_size_(0) {}

  bool IsValid() const { return (feature_type_ == 0); }

  uint32_t candidates_size() const { return candidates_size_; }

  void set_candidates_size(uint32_t size) {
    candidates_size_ = std::min(size, kMaxCandidatesSize);
  }

 private:
  uint32_t feature_type_ : 1;                // always 0
  [[maybe_unused]] uint32_t reserved_ : 23;  // this area is reserved for future
  // want to encode POS, freq etc.
  uint32_t candidates_size_ : 8;  // candidate size
};

// return the first candidate which has "BEST_CANDIDATE" attribute
inline int GetDefaultCandidateIndex(const Segment& segment) {
  // Check up to kMaxRerankSize + 1 candidates because candidate with
  // BEST_CANDIDATE is highly possibly in that range (http://b/9992330).
  const int size = std::min<int>(segment.candidates_size(), kMaxRerankSize + 1);
  for (int i = 0; i < size; ++i) {
    if (segment.candidate(i).attributes &
        converter::Attribute::BEST_CANDIDATE) {
      return i;
    }
  }
  MOZC_VLOG(2) << "Cannot find default candidate. " << "key: " << segment.key()
               << ", " << "candidates_size: " << segment.candidates_size();
  return 0;
}

// Returns nullptr if `segment` has no regular candidates.
inline const converter::Candidate* absl_nullable GetDefaultCandidate(
    const Segment& segment) {
  if (segment.candidates_size() == 0) {
    return nullptr;
  }
  return &segment.candidate(GetDefaultCandidateIndex(segment));
}

template <typename... Strings>
std::string StrJoinWithTabs(const Strings&... strings) {
  // Make sure we use the string_view overload so the buffer is preallocated.
  return absl::StrJoin({static_cast<absl::string_view>(strings)...}, "\t");
}

class FeatureKey {
 public:
  FeatureKey(const Segments& segments, const PosMatcher& pos_matcher,
             size_t index)
      : segments_(segments), pos_matcher_(pos_matcher), index_(index) {}

  std::string LeftRight(absl::string_view base_key,
                        absl::string_view base_value) const;
  std::string LeftLeft(absl::string_view base_key,
                       absl::string_view base_value) const;
  std::string RightRight(absl::string_view base_key,
                         absl::string_view base_value) const;
  std::string Left(absl::string_view base_key,
                   absl::string_view base_value) const;
  std::string Right(absl::string_view base_key,
                    absl::string_view base_value) const;
  std::string Current(absl::string_view base_key,
                      absl::string_view base_value) const;
  std::string Single(absl::string_view base_key,
                     absl::string_view base_value) const;
  std::string LeftNumber(absl::string_view base_key,
                         absl::string_view base_value) const;
  std::string RightNumber(absl::string_view base_key,
                          absl::string_view base_value) const;

 private:
  const Segments& segments_;
  const PosMatcher& pos_matcher_;
  const size_t index_;
};

inline std::string NormalizeValue(absl::string_view value) {
  return japanese::FullWidthAsciiToHalfWidthAscii(value);
}

// Feature "Left Right"
std::string FeatureKey::LeftRight(absl::string_view base_key,
                                  absl::string_view base_value) const {
  if (index_ + 1 >= segments_.segments_size() || index_ <= 0) {
    return "";
  }
  const converter::Candidate* left =
      GetDefaultCandidate(segments_.segment(index_ - 1));
  const converter::Candidate* right =
      GetDefaultCandidate(segments_.segment(index_ + 1));
  if (left == nullptr || right == nullptr) {
    return "";
  }
  return StrJoinWithTabs("LR", base_key, NormalizeValue(left->value),
                         NormalizeValue(base_value),
                         NormalizeValue(right->value));
}

// Feature "Left Left"
std::string FeatureKey::LeftLeft(absl::string_view base_key,
                                 absl::string_view base_value) const {
  if (index_ < 2) {
    return "";
  }
  const converter::Candidate* left2 =
      GetDefaultCandidate(segments_.segment(index_ - 2));
  const converter::Candidate* left1 =
      GetDefaultCandidate(segments_.segment(index_ - 1));
  if (left2 == nullptr || left1 == nullptr) {
    return "";
  }
  return StrJoinWithTabs("LL", base_key, NormalizeValue(left2->value),
                         NormalizeValue(left1->value),
                         NormalizeValue(base_value));
}

// Feature "Right Right"
std::string FeatureKey::RightRight(absl::string_view base_key,
                                   absl::string_view base_value) const {
  if (index_ + 2 >= segments_.segments_size()) {
    return "";
  }
  const converter::Candidate* right1 =
      GetDefaultCandidate(segments_.segment(index_ + 1));
  const converter::Candidate* right2 =
      GetDefaultCandidate(segments_.segment(index_ + 2));
  if (right1 == nullptr || right2 == nullptr) {
    return "";
  }
  return StrJoinWithTabs("RR", base_key, NormalizeValue(base_value),
                         NormalizeValue(right1->value),
                         NormalizeValue(right2->value));
}

// Feature "Left"
std::string FeatureKey::Left(absl::string_view base_key,
                             absl::string_view base_value) const {
  if (index_ < 1) {
    return "";
  }
  const converter::Candidate* left =
      GetDefaultCandidate(segments_.segment(index_ - 1));
  if (left == nullptr) {
    return "";
  }
  return StrJoinWithTabs("L", base_key, NormalizeValue(left->value),
                         NormalizeValue(base_value));
}

// Feature "Right"
std::string FeatureKey::Right(absl::string_view base_key,
                              absl::string_view base_value) const {
  if (index_ + 1 >= segments_.segments_size()) {
    return "";
  }
  const converter::Candidate* right =
      GetDefaultCandidate(segments_.segment(index_ + 1));
  if (right == nullptr) {
    return "";
  }
  return StrJoinWithTabs("R", base_key, NormalizeValue(base_value),
                         NormalizeValue(right->value));
}

// Feature "Current"
std::string FeatureKey::Current(absl::string_view base_key,
                                absl::string_view base_value) const {
  return StrJoinWithTabs("C", base_key, NormalizeValue(base_value));
}

// Feature "Single"
std::string FeatureKey::Single(absl::string_view base_key,
                               absl::string_view base_value) const {
  if (segments_.conversion_segments_size() != 1) {
    return "";
  }
  return StrJoinWithTabs("S", base_key, NormalizeValue(base_value));
}

// Feature "Left Number"
std::string FeatureKey::LeftNumber(absl::string_view base_key,
                                   absl::string_view base_value) const {
  if (index_ < 1) {
    return "";
  }
  const converter::Candidate* candidate =
      GetDefaultCandidate(segments_.segment(index_ - 1));
  if (candidate == nullptr) {
    return "";
  }
  if (pos_matcher_.IsNumber(candidate->rid) ||
      pos_matcher_.IsKanjiNumber(candidate->rid) ||
      Util::GetScriptType(candidate->value) == Util::NUMBER) {
    return StrJoinWithTabs("LN", base_key, NormalizeValue(base_value));
  }
  return "";
}

// Feature "Right Number"
std::string FeatureKey::RightNumber(absl::string_view base_key,
                                    absl::string_view base_value) const {
  if (index_ + 1 >= segments_.segments_size()) {
    return "";
  }
  const converter::Candidate* candidate =
      GetDefaultCandidate(segments_.segment(index_ + 1));
  if (candidate == nullptr) {
    return "";
  }
  if (pos_matcher_.IsNumber(candidate->lid) ||
      pos_matcher_.IsKanjiNumber(candidate->lid) ||
      Util::GetScriptType(candidate->value) == Util::NUMBER) {
    return StrJoinWithTabs("RN", base_key, NormalizeValue(base_value));
  }
  return "";
}

bool IsNumberSegment(const Segment& segment) {
  if (segment.key().empty()) {
    return false;
  }
  bool is_number = true;
  for (size_t i = 0; i < segment.key().size(); ++i) {
    if (!isdigit(static_cast<unsigned char>(segment.key()[i]))) {
      is_number = false;
      break;
    }
  }
  return is_number;
}

// Gets the candidate index which has same value as given candidate.
// This function returns false if not found.
// When candidate is in meta candidate,
// set meta candidate index, (-index-1) to position.
bool GetSameValueCandidatePosition(const Segment* segment,
                                   const converter::Candidate* candidate,
                                   int* position) {
  DCHECK(position);
  for (size_t i = 0; i < segment->candidates_size(); ++i) {
    if (segment->candidate(i).value == candidate->value) {
      *position = i;
      return true;
    }
  }
  for (size_t i = 0; i < segment->meta_candidates_size(); ++i) {
    if (segment->meta_candidate(i).value == candidate->value) {
      *position = (-static_cast<int>(i) - 1);  // meta candidate index
      return true;
    }
  }
  return false;
}

bool IsT13NCandidate(const converter::Candidate& cand) {
  // The cand with 0-id can be the transliterated candidate.
  return (cand.lid == 0 && cand.rid == 0);
}

size_t LongestCommittedPrefixSuffixSize(absl::string_view committed_value,
                                        absl::string_view preceding_text) {
  for (size_t size = committed_value.size(); size > 0; --size) {
    if (absl::EndsWith(preceding_text, committed_value.substr(0, size))) {
      return size;
    }
  }
  return 0;
}

}  // namespace

thread_local std::optional<UserSegmentHistoryRewriter::PendingRevert>
    UserSegmentHistoryRewriter::pending_revert_;

void UpdateBestCandidateAfterUserSegmentHistoryRewrite(Segment* segment) {
  DCHECK(segment);
  if (segment->candidates_size() == 0) {
    return;
  }

  // UserSegmentHistoryRewriter physically moves the learned candidate to
  // candidate(0).  The previous default candidate may still have
  // BEST_CANDIDATE because Rewrite() marks the old candidate(0) before
  // reranking.
  //
  // Some output paths consult BEST_CANDIDATE rather than blindly using
  // candidate(0), so keeping the stale marker makes the UI/commit path show
  // the old default value even after SortCandidates() has promoted the learned
  // value.
  for (size_t i = 0; i < segment->candidates_size(); ++i) {
    segment->mutable_candidate(i)->attributes &=
        ~converter::Attribute::BEST_CANDIDATE;
  }

  segment->mutable_candidate(0)->attributes |=
      converter::Attribute::BEST_CANDIDATE;
  segment->mutable_candidate(0)->attributes |=
      converter::Attribute::USER_SEGMENT_HISTORY_REWRITER;
}

bool UserSegmentHistoryRewriter::SortCandidates(
    absl::Span<const ScoreCandidate> sorted_scores, Segment* segment) const {
  const uint32_t top_score = sorted_scores[0].score;
  constexpr uint32_t kScoreGap = 20;  // TODO(taku): no justification
  absl::btree_set<std::string> seen;

  size_t next_pos = 0;
  for (size_t n = 0; n < sorted_scores.size() && next_pos < kMaxRerankSize;
       ++n) {
    // Move candidates when the score is close to the top score.
    if (kScoreGap < (top_score - sorted_scores[n].score)) {
      break;
    }
    const converter::Candidate* candidate = sorted_scores[n].candidate;
    DCHECK(candidate);
    int old_position = 0;

    if (!GetSameValueCandidatePosition(segment, candidate, &old_position)) {
      LOG(ERROR) << "cannot find the candidate: " << sorted_scores[0].candidate;
      return false;
    }

    const std::string seen_key =
        (candidate->attributes & converter::Attribute::NO_VARIANTS_EXPANSION)
            ? candidate->value
            : NormalizeValue(candidate->value);
    if (seen.insert(seen_key).second) {
      segment->move_candidate(old_position, next_pos);
      // Mark the actual destination, even when it stayed in place or was
      // materialized from a meta candidate. Never weaken an existing guard.
      segment->mutable_candidate(next_pos)->ranking_constraints |=
          sorted_scores[n].has_context
              ? converter::RankingConstraint::HISTORY_PLACEMENT
              : converter::RankingConstraint::GENERAL_HISTORY;
      ++next_pos;
    }
  }
  return true;
}

UserSegmentHistoryRewriter::UserSegmentHistoryRewriter(
    const PosMatcher& pos_matcher, const PosGroup& pos_group)
    : storage_(std::make_unique<LruStorage>()),
      pos_matcher_(&pos_matcher),
      pos_group_(&pos_group),
      revert_cache_(kRevertCacheSize) {
  Reload();

  CHECK_EQ(sizeof(uint32_t), sizeof(FeatureValue));
  CHECK_EQ(sizeof(uint32_t), sizeof(KeyTriggerValue));
}

UserSegmentHistoryRewriter::Score UserSegmentHistoryRewriter::GetScore(
    const ConversionRequest& request, const Segments& segments,
    size_t segment_index, int candidate_index) const {
  const size_t segments_size = segments.conversion_segments_size();
  const converter::Candidate& top_candidate =
      segments.segment(segment_index).candidate(0);
  const converter::Candidate& candidate =
      segments.segment(segment_index).candidate(candidate_index);
  absl::string_view all_value = candidate.value;
  absl::string_view content_value = candidate.content_value;
  absl::string_view all_key = segments.segment(segment_index).key();
  absl::string_view content_key = candidate.content_key;
  // if the segments are resized by user OR
  // either top/target candidate has CONTEXT_SENSITIVE flags,
  // don't apply UNIGRAM model
  const bool context_sensitive =
      segments.resized() ||
      (candidate.attributes & converter::Attribute::CONTEXT_SENSITIVE) ||
      (segments.segment(segment_index).candidate(0).attributes &
       converter::Attribute::CONTEXT_SENSITIVE);

  const uint32_t trigram_weight = (segments_size == 3) ? 180 : 30;
  const uint32_t bigram_weight = (segments_size == 2) ? 60 : 10;
  const uint32_t bigram_number_weight = (segments_size == 2) ? 50 : 8;
  const uint32_t unigram_weight = (segments_size == 1) ? 36 : 6;
  const uint32_t single_weight = (segments_size == 1) ? 90 : 15;

  Score score = {0, 0};
  FeatureKey fkey(segments, *pos_matcher_, segment_index);
  // In noun | number | counter, the number alone cannot identify the
  // counted noun. Keep both exact-number and number-class hits in the
  // native score. A matching longer feature still protects the choice.
  const std::string left_number = fkey.LeftNumber(content_key, content_value);
  const std::string right_number = fkey.RightNumber(content_key, content_value);
  Score general = {0, 0};
  Score& left = segment_index >= 2 && !left_number.empty() ? general : score;
  Score& right =
      segment_index + 2 < segments.segments_size() && !right_number.empty()
          ? general
          : score;

  const auto add_context = [&](absl::string_view key, absl::string_view value,
                               uint32_t divisor) {
    score.Update(Fetch(fkey.LeftRight(key, value), trigram_weight / divisor));
    score.Update(Fetch(fkey.LeftLeft(key, value), trigram_weight / divisor));
    score.Update(Fetch(fkey.RightRight(key, value), trigram_weight / divisor));
    left.Update(Fetch(fkey.Left(key, value), bigram_weight / divisor));
    right.Update(Fetch(fkey.Right(key, value), bigram_weight / divisor));
    score.Update(Fetch(fkey.Single(key, value), single_weight / divisor));
  };
  add_context(all_key, all_value, 1);
  left.Update(Fetch(left_number, bigram_number_weight));
  right.Update(Fetch(right_number, bigram_number_weight));

  const bool replaceable = Replaceable(request, top_candidate, candidate);
  if (replaceable) {
    add_context(content_key, content_value, 2);
  }
  // Each maximum (weight and time) is unchanged. Only the distinction
  // between a specific context and a general preference affects ranking.
  score.has_context = score.score != 0;
  score.Update(general);
  if (!context_sensitive && replaceable) {
    score.Update(Fetch(fkey.Current(all_key, all_value), unigram_weight));
    score.Update(
        Fetch(fkey.Current(content_key, content_value), unigram_weight / 2));
  }

  return score;
}

// Returns true if |best_candidate| can be replaceable with |target_candidate|.
// Here, "best candidate" means the candidate from converter before applying
// personalization.
bool UserSegmentHistoryRewriter::Replaceable(
    const ConversionRequest& request,
    const converter::Candidate& best_candidate,
    const converter::Candidate& target_candidate) const {
  const bool same_functional_value = (best_candidate.functional_value() ==
                                      target_candidate.functional_value());
  const bool same_pos_group = (pos_group_->GetPosGroup(best_candidate.lid) ==
                               pos_group_->GetPosGroup(target_candidate.lid));
  return (same_functional_value &&
          (same_pos_group || IsT13NCandidate(best_candidate) ||
           IsT13NCandidate(target_candidate)));
}

void UserSegmentHistoryRewriter::RememberFirstCandidate(
    const ConversionRequest& request, const Segments& segments,
    size_t segment_index, size_t value_begin, size_t value_end,
    PendingRevert& changes) {
  const Segment& seg = segments.segment(segment_index);
  const converter::Candidate& candidate = seg.candidate(0);

  // http://b/issue?id=3156109
  // Do not remember the preference of Punctuations
  if (IsPunctuation(seg, candidate)) {
    return;
  }

  const bool context_sensitive =
      segments.resized() ||
      (candidate.attributes & converter::Attribute::CONTEXT_SENSITIVE);
  absl::string_view all_value = candidate.value;
  absl::string_view content_value = candidate.content_value;
  absl::string_view all_key = seg.key();
  absl::string_view content_key = candidate.content_key;

  const bool force_insert =
      ((candidate.attributes & converter::Attribute::RERANKED) != 0);

  const int top_index = GetDefaultCandidateIndex(seg);
  const bool is_replaceable_with_top =
      ((top_index == 0) ||
       Replaceable(request, seg.candidate(top_index), candidate));

  FeatureKey fkey(segments, *pos_matcher_, segment_index);

  const FeatureValue feature;
  auto insert = [&](absl::string_view key, size_t end) {
    Insert(key, reinterpret_cast<const char*>(&feature), end, force_insert,
           changes);
  };

  insert(fkey.LeftRight(all_key, all_value), value_end);
  insert(fkey.LeftLeft(all_key, all_value), value_end);
  insert(fkey.RightRight(all_key, all_value), value_end);
  insert(fkey.Left(all_key, all_value), value_end);
  insert(fkey.Right(all_key, all_value), value_end);
  insert(fkey.LeftNumber(all_key, all_value), value_end);
  insert(fkey.RightNumber(all_key, all_value), value_end);
  insert(fkey.Single(all_key, all_value), value_end);
  if (!context_sensitive && is_replaceable_with_top) {
    insert(fkey.Current(all_key, all_value), value_end);
  }

  if (all_value != content_value && all_key != content_key &&
      is_replaceable_with_top) {
    const size_t content_value_end = value_begin + content_value.size();

    insert(fkey.LeftRight(content_key, content_value), content_value_end);
    insert(fkey.LeftLeft(content_key, content_value), content_value_end);
    insert(fkey.RightRight(content_key, content_value), content_value_end);
    insert(fkey.Left(content_key, content_value), content_value_end);
    insert(fkey.Right(content_key, content_value), content_value_end);
    insert(fkey.LeftNumber(content_key, content_value), content_value_end);
    insert(fkey.RightNumber(content_key, content_value), content_value_end);
    insert(fkey.Single(content_key, content_value), content_value_end);
    if (!context_sensitive) {
      insert(fkey.Current(content_key, content_value), content_value_end);
    }
  }

  absl::string_view close_bracket_key;
  absl::string_view close_bracket_value;
  if (Util::IsOpenBracket(content_key, &close_bracket_key) &&
      Util::IsOpenBracket(content_value, &close_bracket_value)) {
    const size_t close_bracket_value_end =
        value_begin + close_bracket_value.size();

    insert(fkey.Single(close_bracket_key, close_bracket_value),
           close_bracket_value_end);
    if (!context_sensitive) {
      insert(fkey.Current(close_bracket_key, close_bracket_value),
             close_bracket_value_end);
    }
  }
}

bool UserSegmentHistoryRewriter::IsAvailable(const ConversionRequest& request,
                                             const Segments& segments) const {
  if (request.incognito_mode() ||
      request.context().input_field_type() == commands::Context::PASSWORD) {
    return false;
  }

  if (!request.options().enable_user_history_for_conversion) {
    MOZC_VLOG(2) << "user history for conversion is disabled";
    return false;
  }

  if (storage_ == nullptr) {
    MOZC_VLOG(2) << "storage is NULL";
    return false;
  }

  // check that all segments have candidate
  for (const Segment& segment : segments) {
    if (segment.candidates_size() == 0) {
      LOG(ERROR) << "candidate size is 0";
      return false;
    }
  }

  if (DisableLaegacyRewriterInMixedConversion(request,
                                              kDisableUserSegmentHistory) ||
      DisableLegacyRewriter(request, kDisableUserSegmentHistory)) {
    return false;
  }

  return true;
}

// Returns segments for learning.
// Inner segments boundary will be expanded.
Segments UserSegmentHistoryRewriter::MakeLearningSegmentsFromInnerSegments(
    const ConversionRequest& request, const Segments& segments) {
  Segments ret;
  for (const Segment& segment : segments) {
    const converter::Candidate& candidate = segment.candidate(0);
    if (candidate.inner_segment_boundary.empty()) {
      // No inner segment info
      Segment* seg = ret.add_segment();
      *seg = segment;
      continue;
    }
    int index = 0;
    for (const auto& iter : candidate.inner_segments()) {
      absl::string_view key = iter.GetKey();
      Segment* seg = ret.add_segment();
      seg->set_segment_type(segment.segment_type());
      seg->set_key(key);
      seg->clear_candidates();

      converter::Candidate* cand = seg->add_candidate();
      cand->attributes = candidate.attributes;
      cand->key = key;
      cand->content_key = iter.GetContentKey();
      cand->value = iter.GetValue();
      cand->content_value = iter.GetContentValue();
      // Fill IDs for the first and last inner segment.
      if (index == 0) {
        cand->lid = candidate.lid;
        cand->rid = candidate.lid;
      } else if (index == candidate.inner_segments().size() - 1) {
        cand->lid = candidate.rid;
        cand->rid = candidate.rid;
      }
      ++index;
    }
  }
  return ret;
}

void UserSegmentHistoryRewriter::PrepareForSuggestionLearning(
    const ConversionRequest& request) {
  // Undo is normally finalized by Rewrite(). A suggestion can instead be
  // committed immediately, without an intervening ordinary conversion.
  // Flush *before* the temporary full-reading probe, so its displayed-rank
  // comparison cannot consult a preference scheduled for deletion.
  if (request.request_type() == ConversionRequest::CONVERSION &&
      request.config().history_learning_level() == Config::DEFAULT_HISTORY &&
      !request.incognito_mode()) {
    MaybeApplyPendingRevert(request);
  }
}

void UserSegmentHistoryRewriter::FinishWithSuggestionLearningSegments(
    const ConversionRequest& request, const Segments& committed_segments,
    const Segments* suggestion_learning_segments) {
  // Share the original commit's revert_id; do not cause a second history
  // write. Normal conversion and an unverified suggestion use the original.
  if (suggestion_learning_segments != nullptr &&
      suggestion_learning_segments->revert_id() ==
          committed_segments.revert_id() &&
      suggestion_learning_segments->conversion_segments_size() > 0) {
    Finish(request, *suggestion_learning_segments);
    return;
  }
  Finish(request, committed_segments);
}

void UserSegmentHistoryRewriter::Finish(const ConversionRequest& request,
                                        const Segments& segments) {
  if (request.request_type() != ConversionRequest::CONVERSION) {
    return;
  }

  if (!IsAvailable(request, segments)) {
    return;
  }

  if (request.config().history_learning_level() != Config::DEFAULT_HISTORY) {
    MOZC_VLOG(2) << "history_learning_level is not DEFAULT_HISTORY";
    return;
  }

  // A new commit must never be followed by an older Undo's deferred delete.
  // This also protects paths that do not run the optional suggestion probe.
  MaybeApplyPendingRevert(request);

  PendingRevert changes;
  changes.external = request.options().reversible_external_learning;

  const Segments target_segments =
      UseInnerSegments(request)
          ? MakeLearningSegmentsFromInnerSegments(request, segments)
          : segments;
  std::string& committed_value = changes.committed_value;
  for (size_t i = target_segments.history_segments_size();
       i < target_segments.segments_size(); ++i) {
    const Segment& segment = target_segments.segment(i);
    if (segment.candidates_size() <= 0 ||
        segment.segment_type() != Segment::FIXED_VALUE ||
        segment.candidate(0).attributes &
            converter::Attribute::NO_HISTORY_LEARNING) {
      continue;
    }
    const size_t value_begin = committed_value.size();
    if (segment.candidates_size() > 0) {
      absl::StrAppend(&committed_value, segment.candidate(0).value);
    }
    const size_t value_end = committed_value.size();

    if (IsNumberSegment(segment)) {
      continue;
    }

    InsertTriggerKey(segment, value_begin, changes);
    RememberFirstCandidate(request, target_segments, i, value_begin, value_end,
                           changes);
  }

  if (!changes.entries.empty()) {
    revert_cache_.Insert(segments.revert_id(), std::move(changes));
  }
}

bool UserSegmentHistoryRewriter::Sync() { return true; }

bool UserSegmentHistoryRewriter::Reload() {
  // An explicit reload can replace the mapping, even at the same path.
  if (storage_ && !storage_->filename().empty()) ClearRevertState();
  if (storage_ == nullptr) {
    storage_ = std::make_unique<LruStorage>();
  }
  const std::string filename = ConfigFileStream::GetFileName(kFileName);
  if (!storage_->OpenOrCreate(filename.c_str(), kValueSize, kLruSize,
                              kSeedValue)) {
    LOG(WARNING) << "cannot initialize UserSegmentHistoryRewriter";
    storage_.reset();
    // Cached snapshots belong to the previous storage.
    revert_cache_.Clear();
    return false;
  }

  constexpr char kFileSuffix[] = ".merge_pending";
  const std::string merge_pending_file = filename + kFileSuffix;

  // merge pending file does not always exist.
  if (absl::Status s = FileUtil::FileExists(merge_pending_file); s.ok()) {
    ClearRevertState();
    storage_->Merge(merge_pending_file.c_str());
    FileUtil::UnlinkOrLogError(merge_pending_file);
  } else if (!absl::IsNotFound(s)) {
    LOG(ERROR) << "Cannot check if " << merge_pending_file << " exists: " << s;
  }

  return true;
}

bool UserSegmentHistoryRewriter::ShouldRewrite(
    const Segment& segment, size_t* max_candidates_size) const {
  if (segment.candidates_size() == 0) {
    LOG(ERROR) << "candidate size is 0";
    return false;
  }

  DCHECK(storage_.get());
  const KeyTriggerValue* v1 =
      reinterpret_cast<const KeyTriggerValue*>(storage_->Lookup(segment.key()));

  const KeyTriggerValue* v2 = nullptr;
  if (segment.key() != segment.candidate(0).content_key) {
    v2 = reinterpret_cast<const KeyTriggerValue*>(
        storage_->Lookup(segment.candidate(0).content_key));
  }

  const size_t v1_size =
      (v1 == nullptr || !v1->IsValid()) ? 0 : v1->candidates_size();
  const size_t v2_size =
      (v2 == nullptr || !v2->IsValid()) ? 0 : v2->candidates_size();

  *max_candidates_size = std::max(v1_size, v2_size);

  return *max_candidates_size > 0;
}

void UserSegmentHistoryRewriter::InsertTriggerKey(
    const Segment& segment, size_t value_begin, PendingRevert& changes) {
  if (!(segment.candidate(0).attributes & converter::Attribute::RERANKED)) {
    MOZC_VLOG(2) << "InsertTriggerKey is skipped";
    return;
  }

  DCHECK(storage_.get());

  KeyTriggerValue v;
  static_assert(sizeof(uint32_t) == sizeof(v),
                "KeyTriggerValue must be 32-bit int size.");

  v.set_candidates_size(segment.candidates_size());

  auto insert = [&](absl::string_view key) {
    // Keep the trigger if even a partial content preference survives.
    Insert(key, reinterpret_cast<const char*>(&v), value_begin + 1,
           /*force=*/true, changes);
  };

  insert(segment.key());
  if (segment.key() != segment.candidate(0).content_key) {
    insert(segment.candidate(0).content_key);
  }

  absl::string_view close_bracket_key;
  if (Util::IsOpenBracket(segment.key(), &close_bracket_key)) {
    insert(close_bracket_key);
  }
}

bool UserSegmentHistoryRewriter::Rewrite(const ConversionRequest& request,
                                         Segments* segments) const {
  if (!request.options().skip_pending_revert_for_suggestion_learning &&
      (request.request_type() == ConversionRequest::CONVERSION ||
       !request.key().empty())) {
    MaybeApplyPendingRevert(request);
  }

  if (!IsAvailable(request, *segments)) {
    return false;
  }

  if (request.config().history_learning_level() == Config::NO_HISTORY) {
    MOZC_VLOG(2) << "history_learning_level is NO_HISTORY";
    return false;
  }

  // set BEST_CANDIDATE marker in advance
  for (Segment& segment : *segments) {
    DCHECK_GT(segment.candidates_size(), 0);
    segment.mutable_candidate(0)->attributes |=
        converter::Attribute::BEST_CANDIDATE;
  }

  bool modified = false;
  for (size_t i = segments->history_segments_size();
       i < segments->segments_size(); ++i) {
    Segment* segment = segments->mutable_segment(i);
    DCHECK(segment);
    DCHECK_GT(segment->candidates_size(), 0);

    if (segment->segment_type() == Segment::FIXED_VALUE) {
      continue;
    }

    if (IsPunctuation(*segment, segment->candidate(0))) {
      continue;
    }

    if (IsNumberSegment(*segment)) {
      continue;
    }

    size_t max_candidates_size = 0;
    if (!ShouldRewrite(*segment, &max_candidates_size)) {
      continue;
    }

    if (segment->candidates_size() < max_candidates_size) {
      MOZC_DVLOG(2)
          << "Cannot expand candidates. ignored. Rewrite may be failed";
    }

    // for each all candidates expanded
    std::vector<ScoreCandidate> scores;
    for (size_t l = 0; l < segment->candidates_size(); ++l) {
      const Score score = GetScore(request, *segments, i, l);
      if (score.score > 0) {
        scores.emplace_back(score, &segment->candidate(l));
      }
    }
    for (size_t k = 0; k < segment->meta_candidates_size(); ++k) {
      const int j = -static_cast<int>(k) - 1;
      const Score score = GetScore(request, *segments, i, j);
      if (score.score > 0) {
        scores.emplace_back(score, &segment->candidate(j));
      }
    }

    if (scores.empty()) {
      continue;
    }

    absl::c_stable_sort(scores, std::greater<ScoreCandidate>());

    const std::string old_top_value = segment->candidate(0).value;
    const bool sorted = SortCandidates(scores, segment);
    modified |= sorted;

    if (sorted && segment->candidate(0).value != old_top_value) {
      UpdateBestCandidateAfterUserSegmentHistoryRewrite(segment);
    } else if (sorted &&
               !(segment->candidate(0).attributes &
                 converter::Attribute::BEST_CANDIDATE)) {
      segment->mutable_candidate(0)->attributes |=
          converter::Attribute::USER_SEGMENT_HISTORY_REWRITER;
    }
  }
  return modified;
}

void UserSegmentHistoryRewriter::ClearRevertState() {
  // LruCache keeps the values of erased elements on a free list.
  for (auto& entry : revert_cache_) entry.value = {};
  revert_cache_.Clear();
  if (pending_revert_ && storage_ &&
      pending_revert_->filename == storage_->filename()) {
    pending_revert_.reset();
  }
}

void UserSegmentHistoryRewriter::Clear() {
  ClearRevertState();
  if (storage_) storage_->Clear();
}

void UserSegmentHistoryRewriter::Revert(const Segments& segments) {
  RevertImpl(segments.revert_id(), /*whole_commit=*/false);
}

void UserSegmentHistoryRewriter::RevertCommit(const Segments& segments) {
  RevertImpl(segments.revert_id(), /*whole_commit=*/true);
}

void UserSegmentHistoryRewriter::RevertImpl(uint64_t id, bool whole_commit) {
  if (!storage_) return;
  auto* record = revert_cache_.MutableLookupWithoutInsert(id);
  if (!record) return;

  // A later commit can update the same key to identical bytes within the
  // same second. Check ownership before comparing values and timestamps.
  // The cache iterates newest first and undo lookups never reorder it.
  PendingRevert changes = std::move(*record);
  for (const auto& later : revert_cache_) {
    if (later.key == id) break;
    for (const auto& write : later.value.entries) {
      std::erase_if(changes.entries, [&](const RevertEntry& entry) {
        return entry.key == write.key;
      });
    }
  }
  revert_cache_.Erase(id);
  if (changes.entries.empty()) return;
  if (whole_commit || changes.external) {
    Restore(changes, 0);
  } else {
    changes.filename = std::string(storage_->filename());
    pending_revert_ = std::move(changes);
  }
}

void UserSegmentHistoryRewriter::DiscardRevert(const Segments& segments) {
  const uint64_t id = segments.revert_id();
  if (id == 0) return;
  auto* record = revert_cache_.MutableLookupWithoutInsert(id);
  if (!record) return;

  // A confirmed write permanently supersedes older snapshots for the same
  // key. Keep newer handles intact so they can be reverted in reverse order.
  bool older = false;
  for (auto& item : revert_cache_) {
    if (item.key == id) {
      older = true;
    } else if (older) {
      for (const auto& write : record->entries) {
        std::erase_if(item.value.entries, [&](const RevertEntry& entry) {
          return entry.key == write.key;
        });
      }
    }
  }
  *record = {};
  revert_cache_.Erase(id);
}

void UserSegmentHistoryRewriter::Restore(const PendingRevert& changes,
                                         size_t retained_size) const {
  for (auto it = changes.entries.rbegin(); it != changes.entries.rend(); ++it) {
    if (retained_size && it->value_end <= retained_size) continue;
    uint32_t timestamp;
    const char* current = storage_->Lookup(it->key, &timestamp);
    if (!current || timestamp != it->written_time ||
        absl::string_view(current, kValueSize) != it->written) {
      continue;  // Deleted, evicted or replaced; never recreate a missing key.
    }
    if (it->previous.empty()) {
      storage_->Delete(it->key);
    } else {
      storage_->RestoreExisting(it->key, it->previous, it->previous_time);
    }
  }
}

void UserSegmentHistoryRewriter::MaybeApplyPendingRevert(
    const ConversionRequest& request) const {
  if (!pending_revert_ || !storage_ ||
      pending_revert_->filename != storage_->filename() ||
      request.incognito_mode() || request.context().is_private_input() ||
      request.context().input_field_type() == commands::Context::PASSWORD ||
      request.config().history_learning_level() != Config::DEFAULT_HISTORY ||
      !request.options().enable_user_history_for_conversion) {
    return;
  }

  std::string preceding_text(request.context().preceding_text());

  if (!request.key().empty() && absl::EndsWith(preceding_text, request.key())) {
    preceding_text.resize(preceding_text.size() - request.key().size());
  }

  const size_t retained_size = LongestCommittedPrefixSuffixSize(
      pending_revert_->committed_value, preceding_text);

  Restore(*pending_revert_, retained_size);
  pending_revert_.reset();
}

bool UserSegmentHistoryRewriter::ClearHistoryEntry(const Segments& segments,
                                                   size_t segment_index,
                                                   int candidate_index) {
  if (storage_ == nullptr || segment_index >= segments.segments_size()) {
    return false;
  }
  const Segment& segment = segments.segment(segment_index);
  if (candidate_index == std::numeric_limits<int>::min() ||
      !segment.is_valid_index(candidate_index)) {
    return false;
  }
  const converter::Candidate& candidate = segment.candidate(candidate_index);
  FeatureKey fkey(segments, *pos_matcher_, segment_index);

  auto delete_features = [&](absl::string_view key, absl::string_view value) {
    bool deleted = false;
    deleted |= DeleteEntry(fkey.LeftRight(key, value));
    deleted |= DeleteEntry(fkey.LeftLeft(key, value));
    deleted |= DeleteEntry(fkey.RightRight(key, value));
    deleted |= DeleteEntry(fkey.Left(key, value));
    deleted |= DeleteEntry(fkey.Right(key, value));
    deleted |= DeleteEntry(fkey.LeftNumber(key, value));
    deleted |= DeleteEntry(fkey.RightNumber(key, value));
    deleted |= DeleteEntry(fkey.Single(key, value));
    deleted |= DeleteEntry(fkey.Current(key, value));
    return deleted;
  };

  const absl::string_view base_key =
      candidate.key.empty() ? segment.key() : absl::string_view(candidate.key);
  bool result = delete_features(base_key, candidate.value);
  if (segment.key() != base_key) {
    result |= delete_features(segment.key(), candidate.value);
  }
  if (!candidate.content_key.empty() && !candidate.content_value.empty() &&
      (candidate.content_key != base_key ||
       candidate.content_value != candidate.value)) {
    result |= delete_features(candidate.content_key, candidate.content_value);
  }
  return result;
}

bool UserSegmentHistoryRewriter::IsPunctuation(
    const Segment& seg, const converter::Candidate& candidate) const {
  return (pos_matcher_->IsJapanesePunctuations(candidate.lid) &&
          candidate.lid == candidate.rid && IsPunctuationInternal(seg.key()) &&
          IsPunctuationInternal(candidate.value));
}

UserSegmentHistoryRewriter::Score UserSegmentHistoryRewriter::Fetch(
    const absl::string_view key, const uint32_t weight) const {
  if (storage_ != nullptr && !key.empty()) {
    uint32_t atime;
    const FeatureValue* v = std::launder(
        reinterpret_cast<const FeatureValue*>(storage_->Lookup(key, &atime)));
    if (v && v->IsValid()) {
      return {weight, atime};
    }
  }
  return {0, 0};
}

void UserSegmentHistoryRewriter::Insert(absl::string_view key, const char* value,
                                        size_t value_end, bool force,
                                        PendingRevert& changes) {
  if (key.empty()) return;
  uint32_t previous_time = 0;
  const char* previous = storage_->Lookup(key, &previous_time);
  // TryInsert normally reports success even for a missing key. Do not claim
  // a write in that case. External learning may not evict unrelated history.
  if (!previous && (!force || (changes.external &&
                              storage_->used_size() >= storage_->size()))) {
    return;
  }

  // A trigger, a content key or a repeated segment can touch the same key
  // more than once. Save the state before its first write exactly once.
  auto it = std::find_if(changes.entries.begin(), changes.entries.end(),
                         [&](const RevertEntry& e) { return e.key == key; });
  const bool added = it == changes.entries.end();
  if (added) {
    RevertEntry& entry = changes.entries.emplace_back();
    entry.key = std::string(key);
    entry.value_end = value_end;
    if (previous) {
      entry.previous.assign(previous, kValueSize);
      entry.previous_time = previous_time;
    }
    it = std::prev(changes.entries.end());
  }
  if (!storage_->Insert(key, value)) {
    if (added) changes.entries.pop_back();
    return;
  }
  it->written.assign(value, kValueSize);
  storage_->Lookup(key, &it->written_time);
}

void UserSegmentHistoryRewriter::ForgetKey(absl::string_view key) {
  auto matches = [&](const RevertEntry& e) { return e.key == key; };
  for (auto& item : revert_cache_) {
    std::erase_if(item.value.entries, matches);
  }
  if (pending_revert_ && pending_revert_->filename == storage_->filename()) {
    std::erase_if(pending_revert_->entries, matches);
    if (pending_revert_->entries.empty()) pending_revert_.reset();
  }
}

bool UserSegmentHistoryRewriter::DeleteEntry(absl::string_view key) {
  if (key.empty() || storage_ == nullptr || storage_->Lookup(key) == nullptr) {
    return false;
  }
  ForgetKey(key);
  storage_->Delete(key);
  return true;
}

}  // namespace mozc

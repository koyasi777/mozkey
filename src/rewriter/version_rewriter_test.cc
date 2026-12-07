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

#include "rewriter/version_rewriter.h"

#include <cstddef>
#include <string>
#include <utility>

#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/port.h"
#include "base/version.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "protocol/commands.pb.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace {

constexpr absl::string_view kDummyDataVersion = "dataversion";

class VersionRewriterTest : public testing::TestWithTempUserProfile {
 protected:
  static void AddSegment(std::string key, std::string value,
                         Segments* segments) {
    Segment* segment = segments->push_back_segment();
    segment->set_key(key);
    AddCandidate(std::move(key), std::move(value), segment);
  }

  static void AddCandidate(std::string key, std::string value,
                           Segment* segment) {
    converter::Candidate* candidate = segment->add_candidate();
    candidate->value = value;
    candidate->content_value = std::move(value);
    candidate->content_key = std::move(key);
  }
};

TEST_F(VersionRewriterTest, CapabilityTest) {
  // Default request.
  const ConversionRequest request;
  VersionRewriter rewriter(kDummyDataVersion);
  EXPECT_EQ(rewriter.capability(request), RewriterInterface::CONVERSION);
}

TEST_F(VersionRewriterTest, MobileEnvironmentTest) {
  commands::Request request;
  VersionRewriter rewriter(kDummyDataVersion);

  {
    request.set_mixed_conversion(true);
    const ConversionRequest convreq =
        ConversionRequestBuilder().SetRequest(request).Build();
    EXPECT_EQ(rewriter.capability(convreq), RewriterInterface::ALL);
  }

  {
    request.set_mixed_conversion(false);
    const ConversionRequest convreq =
        ConversionRequestBuilder().SetRequest(request).Build();
    EXPECT_EQ(rewriter.capability(convreq), RewriterInterface::CONVERSION);
  }
}

TEST_F(VersionRewriterTest, RewriteTestVersion) {
  VersionRewriter rewriter(kDummyDataVersion);
  const ConversionRequest request;
  constexpr struct {
    absl::string_view key;
    absl::string_view value;
  } kCases[] = {
      {"ばーじょん", "バージョン"},
      {"う゛ぁーじょん", "ヴァージョン"},
      {"ゔぁーじょん", "ヴァージョン"},
      {"Version", "Version"},
  };
  for (const auto& [key, value] : kCases) {
    SCOPED_TRACE(key);
    Segments segments;
    Segment* segment = segments.push_back_segment();
    segment->set_key(std::string(key));
    converter::Candidate* base = segment->add_candidate();
    base->value = std::string(value);
    base->lid = 12;
    base->rid = 34;
    base->cost = 567;

    ASSERT_TRUE(rewriter.Rewrite(request, &segments));
#ifdef GOOGLE_JAPANESE_INPUT_BUILD
    ASSERT_EQ(segment->candidates_size(), 2);
    EXPECT_EQ(segment->candidate(1).value,
              absl::StrCat("GoogleJapaneseInput-", Version::GetMozcVersion(),
                           "+", kDummyDataVersion));
#else
    ASSERT_EQ(segment->candidates_size(), 3);
    const std::string release =
        absl::StrCat("Mozkey ", Version::GetMozkeyReleaseVersion());
    EXPECT_EQ(segment->candidate(1).value, release);
    const std::string& detail = segment->candidate(2).value;
    const std::string suffix =
        absl::StrCat("; Mozc-", Version::GetMozcVersion(), "+",
                     kDummyDataVersion, ")");
    EXPECT_TRUE(detail.starts_with(absl::StrCat(release, " (")));
    EXPECT_TRUE(detail.ends_with(suffix));
    if constexpr (port::IsMacos()) {
      EXPECT_TRUE(detail.starts_with(absl::StrCat(release, " (macOS ")));
    } else if constexpr (port::IsWindows()) {
      EXPECT_TRUE(detail.starts_with(absl::StrCat(release, " (Windows ")));
    } else if constexpr (port::IsLinux()) {
      EXPECT_TRUE(detail.starts_with(absl::StrCat(release, " (Linux ")));
    }
#if defined(_M_ARM64EC)
    EXPECT_NE(detail.find(" ARM64EC; "), std::string::npos);
#elif defined(__aarch64__) || defined(__arm64__) || defined(_M_ARM64)
    EXPECT_NE(detail.find(" ARM64; "), std::string::npos);
#elif defined(__x86_64__) || defined(_M_X64) || defined(_M_AMD64)
    EXPECT_NE(detail.find(" x64; "), std::string::npos);
#endif
#endif  // GOOGLE_JAPANESE_INPUT_BUILD
    EXPECT_EQ(segment->candidate(0).value, value);
    for (size_t i = 1; i < segment->candidates_size(); ++i) {
      const converter::Candidate& c = segment->candidate(static_cast<int>(i));
      EXPECT_EQ(c.key, key);
      EXPECT_EQ(c.content_key, key);
      EXPECT_EQ(c.content_value, c.value);
      EXPECT_EQ(c.lid, 12);
      EXPECT_EQ(c.rid, 34);
      EXPECT_EQ(c.cost, 567);
      EXPECT_EQ(c.attributes & converter::Attribute::NO_LEARNING,
                converter::Attribute::NO_LEARNING);
    }
    const size_t size = segment->candidates_size();
    EXPECT_FALSE(rewriter.Rewrite(request, &segments));
    EXPECT_EQ(segment->candidates_size(), size);
  }
}

TEST_F(VersionRewriterTest, PreserveInsertionRankAndOriginalOrder) {
  VersionRewriter rewriter(kDummyDataVersion);
  const ConversionRequest request;
  Segments segments;
  Segment* segment = segments.push_back_segment();
  segment->set_key("ばーじょん");
  AddCandidate("ばーじょん", "バージョン", segment);
  for (int i = 1; i < 12; ++i) {
    AddCandidate("ばーじょん", absl::StrCat("original", i), segment);
  }
  ASSERT_TRUE(rewriter.Rewrite(request, &segments));
#ifdef GOOGLE_JAPANESE_INPUT_BUILD
  constexpr int kAdded = 1;
  EXPECT_TRUE(segment->candidate(9).value.starts_with("GoogleJapaneseInput-"));
#else
  constexpr int kAdded = 2;
  const std::string release =
      absl::StrCat("Mozkey ", Version::GetMozkeyReleaseVersion());
  EXPECT_EQ(segment->candidate(9).value, release);
  EXPECT_TRUE(segment->candidate(10).value.starts_with(
      absl::StrCat(release, " (")));
#endif
  ASSERT_EQ(segment->candidates_size(), 12 + kAdded);
  EXPECT_EQ(segment->candidate(0).value, "バージョン");
  for (int i = 1; i < 12; ++i) {
    EXPECT_EQ(segment->candidate(i < 9 ? i : i + kAdded).value,
              absl::StrCat("original", i));
  }
}

TEST_F(VersionRewriterTest, RequiresMatchingKeyAndBaseCandidate) {
  VersionRewriter rewriter(kDummyDataVersion);
  const ConversionRequest request;
  Segments segments;
  AddSegment("ばーじょん", "別の候補", &segments);
  AddSegment("べつのよみ", "バージョン", &segments);
  EXPECT_FALSE(rewriter.Rewrite(request, &segments));
  for (const Segment& segment : segments) {
    EXPECT_EQ(segment.candidates_size(), 1);
  }
}

}  // namespace
}  // namespace mozc

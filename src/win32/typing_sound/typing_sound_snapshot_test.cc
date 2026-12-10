// Copyright 2026 The Mozkey Authors.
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

#include "win32/typing_sound/typing_sound_snapshot.h"

#include <vector>

#include "testing/gunit.h"

namespace mozc::win32::typing_sound {
namespace {
TEST(TypingSoundSnapshotTest, DefaultsAndDisabledRoundTrip) {
  Snapshot s;
  EXPECT_FALSE(Audible(s));
  EXPECT_EQ(s.settings.preset, 7);
  EXPECT_EQ(s.settings.volume, 25);
  const auto default_decoded = DecodeSnapshot(EncodeSnapshot(s));
  ASSERT_TRUE(default_decoded.valid);
  EXPECT_FALSE(default_decoded.settings.enabled);
  EXPECT_FALSE(Audible(default_decoded));
  EXPECT_EQ(default_decoded.settings.preset, 7);
  EXPECT_EQ(default_decoded.settings.volume, 25);
  s.settings.enabled = true;
  const auto enabled_decoded = DecodeSnapshot(EncodeSnapshot(s));
  ASSERT_TRUE(enabled_decoded.valid);
  EXPECT_TRUE(enabled_decoded.settings.enabled);
  EXPECT_TRUE(Audible(enabled_decoded));
  s.settings.enabled = false;
  s.settings.volume = 0;
  const auto bytes = EncodeSnapshot(s);
  ASSERT_FALSE(bytes.empty());
  const auto decoded = DecodeSnapshot(bytes);
  EXPECT_TRUE(decoded.valid);
  EXPECT_FALSE(Audible(decoded));
  EXPECT_EQ(decoded.settings.preset, 7);
  EXPECT_EQ(decoded.settings.volume, 0);
}
TEST(TypingSoundSnapshotTest, AllEightCustomSoundsRoundTrip) {
  Snapshot s;
  for (int i = 0; i < core::kCustomCount; ++i) {
    std::vector<int> samples(12000, i * 1000);
    samples.front() = samples.back() = 0;
    s.sounds[i] = core::wave::Encode(samples, 48000);
    s.settings.custom_mask |= uint32_t{1} << i;
  }
  s.settings.preset = core::kFirstCustom + 7;
  auto bytes = EncodeSnapshot(s);
  EXPECT_EQ(bytes.size(), kMaxSnapshotBytes);
  auto decoded = DecodeSnapshot(bytes);
  ASSERT_TRUE(decoded.valid);
  EXPECT_EQ(decoded.settings.custom_mask, 255u);
  EXPECT_EQ(decoded.sounds, s.sounds);
  EXPECT_TRUE(SameSound(s, decoded));
  decoded.settings.volume = 90;
  EXPECT_TRUE(SameSound(s, decoded));
  decoded.sounds[7][46] ^= 1;
  EXPECT_FALSE(SameSound(s, decoded));
}
TEST(TypingSoundSnapshotTest, RejectsEveryTruncatedDefaultAndCorruption) {
  const auto bytes = EncodeSnapshot(Snapshot{});
  for (size_t n = 0; n < bytes.size(); ++n) {
    auto decoded = DecodeSnapshot(std::span(bytes).first(n));
    EXPECT_FALSE(decoded.valid);
    EXPECT_FALSE(Audible(decoded));
  }
  for (int offset : {0, 4, 8, 12, 16, 20}) {
    auto corrupt = bytes;
    corrupt[offset] = 255;
    EXPECT_FALSE(DecodeSnapshot(corrupt).valid);
  }
  auto trailing = bytes;
  trailing.push_back(0);
  EXPECT_FALSE(DecodeSnapshot(trailing).valid);
  EXPECT_FALSE(DecodeSnapshot(std::vector<uint8_t>(kMaxSnapshotBytes + 1)).valid);
}
TEST(TypingSoundSnapshotTest, RejectsMissingAndInvalidCustom) {
  Snapshot s;
  s.settings.preset = core::kFirstCustom;
  EXPECT_TRUE(EncodeSnapshot(s).empty());
  s.settings.custom_mask = 1;
  EXPECT_TRUE(EncodeSnapshot(s).empty());
  s.sounds[0] = {1, 2, 3};
  EXPECT_TRUE(EncodeSnapshot(s).empty());
}
}  // namespace
}  // namespace mozc::win32::typing_sound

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

#include "mac/typing_sound_wave.h"

#include <random>
#include <vector>

#include "gtest/gtest.h"

namespace mozc::mac::typing_sound::wave {
namespace {
TEST(TypingSoundWaveTest, CanonicalMonoAndSignedSamples) {
  for (int rate : {44100, 48000}) {
    std::vector<int> samples(rate / 10, -32768);
    samples[70] = 32767;
    const auto input = Encode(samples, rate);
    const auto result = Canonicalize(input.data(), input.size());
    ASSERT_TRUE(IsCanonical(result.data(), result.size()));
    EXPECT_EQ(Sample(result.data() + 44), 0);
    EXPECT_EQ(Sample(result.data() + 44 + 100 * 2), -kPeak);
    EXPECT_GT(Sample(result.data() + 44 + 70 * 2), 0);
    EXPECT_EQ(Sample(result.data() + result.size() - 2), 0);
  }
}
TEST(TypingSoundWaveTest, StereoIsDownmixed) {
  std::vector<int> interleaved(480 * 2);
  for (size_t i = 0; i < interleaved.size(); i += 2) {
    interleaved[i] = 20000;
    interleaved[i + 1] = -10000;
  }
  auto stereo = Encode(interleaved, 48000);
  stereo[22] = 2;
  stereo[32] = 4;
  const uint32_t byte_rate = 48000 * 4;
  for (int i = 0; i < 4; ++i) stereo[28 + i] = uint8_t(byte_rate >> (8 * i));
  const auto result = Canonicalize(stereo.data(), stereo.size());
  ASSERT_TRUE(IsCanonical(result.data(), result.size()));
  EXPECT_EQ(result.size(), 44 + 480 * 2);
  EXPECT_EQ(Sample(result.data() + 44 + 100 * 2), 5000);
}
TEST(TypingSoundWaveTest, RejectsInvalidContainersAndOversizedAudio) {
  const auto input = Encode(std::vector<int>(4800, 1), 48000);
  for (size_t n = 0; n < input.size(); ++n) {
    EXPECT_TRUE(Canonicalize(input.data(), n).empty());
  }
  auto bad = input;
  bad[20] = 3;
  EXPECT_TRUE(Canonicalize(bad.data(), bad.size()).empty());
  bad = input;
  for (int i = 40; i < 44; ++i) bad[i] = 255;
  EXPECT_TRUE(Canonicalize(bad.data(), bad.size()).empty());
  const auto long_wave = Encode(std::vector<int>(12001, 0), 48000);
  EXPECT_TRUE(Canonicalize(long_wave.data(), long_wave.size()).empty());
  const auto too_short = Encode(std::vector<int>(239, 0), 48000);
  EXPECT_TRUE(Canonicalize(too_short.data(), too_short.size()).empty());
  const auto too_loud = Encode(std::vector<int>(480, 32767), 48000);
  EXPECT_FALSE(IsCanonical(too_loud.data(), too_loud.size()));
}
TEST(TypingSoundWaveTest, StrictImportMinimumAndLegacyCompatibility) {
  for (int rate : {44100, 48000}) {
    const int minimum = (rate + 199) / 200;
    auto short_wave = Encode(std::vector<int>(minimum - 1, 0), rate);
    EXPECT_TRUE(Canonicalize(short_wave.data(), short_wave.size()).empty());
    EXPECT_EQ(IsCanonical(short_wave.data(), short_wave.size()), rate == 44100);
    auto input = Encode(std::vector<int>(minimum, 0), rate);
    const auto result = Canonicalize(input.data(), input.size());
    EXPECT_TRUE(IsCanonical(result.data(), result.size()));
  }
}
TEST(TypingSoundWaveTest, RandomBytesDoNotProduceUnsafeOutput) {
  std::mt19937 random(42);
  for (int i = 0; i < 50000; ++i) {
    std::vector<uint8_t> input(random() % 512);
    for (auto& byte : input) byte = uint8_t(random());
    const auto result = Canonicalize(input.data(), input.size());
    if (!result.empty()) EXPECT_TRUE(IsCanonical(result.data(), result.size()));
  }
}
TEST(TypingSoundWaveTest, MutationDoesNotProduceUnsafeOutput) {
  const auto input = Encode(std::vector<int>(480, 100), 48000);
  std::mt19937 random(1);
  for (int i = 0; i < 10000; ++i) {
    auto mutated = input;
    mutated[random() % mutated.size()] = uint8_t(random());
    const auto result = Canonicalize(mutated.data(), mutated.size());
    if (!result.empty()) EXPECT_TRUE(IsCanonical(result.data(), result.size()));
  }
}
}  // namespace
}  // namespace mozc::mac::typing_sound::wave

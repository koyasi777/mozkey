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

#include "typing_sound/typing_sound_synthesis.h"

#include <cstdint>
#include <set>
#include <string_view>

#include "gtest/gtest.h"
#include "typing_sound/typing_sound.h"
#include "typing_sound/typing_sound_wave.h"

namespace mozc::typing_sound {
namespace {
TEST(TypingSoundSynthesisTest, AllBuiltinsAreDeterministicPcm) {
  std::set<std::string_view> names;
  for (int preset = 1; preset <= kBuiltinCount; ++preset) {
    SCOPED_TRACE(preset);
    const auto bytes = MakeBuiltinWave(preset);
    ASSERT_GE(bytes.size(), 44u);
    EXPECT_EQ(bytes, MakeBuiltinWave(preset));
    EXPECT_TRUE(wave::Is(bytes.data(), "RIFF"));
    EXPECT_EQ(wave::Read(bytes.data() + 4, 4), bytes.size() - 8);
    EXPECT_TRUE(wave::Is(bytes.data() + 8, "WAVE"));
    EXPECT_TRUE(wave::Is(bytes.data() + 12, "fmt "));
    EXPECT_EQ(wave::Read(bytes.data() + 16, 4), 16u);
    EXPECT_EQ(wave::Read(bytes.data() + 20, 2), 1u);
    EXPECT_EQ(wave::Read(bytes.data() + 22, 2), 1u);
    EXPECT_EQ(wave::Read(bytes.data() + 24, 4), 48000u);
    EXPECT_EQ(wave::Read(bytes.data() + 28, 4), 96000u);
    EXPECT_EQ(wave::Read(bytes.data() + 32, 2), 2u);
    EXPECT_EQ(wave::Read(bytes.data() + 34, 2), 16u);
    EXPECT_TRUE(wave::Is(bytes.data() + 36, "data"));
    EXPECT_EQ(wave::Read(bytes.data() + 40, 4), bytes.size() - 44);
    EXPECT_EQ((bytes.size() - 44) % 2, 0u);
    EXPECT_GE(bytes.size(), 44u + 48000u * 2u * 25u / 1000u);
    EXPECT_LE(bytes.size(), 44u + 48000u * 2u * 120u / 1000u);
    EXPECT_EQ(wave::Sample(bytes.data() + 44), 0);
    EXPECT_EQ(wave::Sample(bytes.data() + bytes.size() - 2), 0);
    bool audible = false;
    for (size_t i = 44; i + 1 < bytes.size(); i += 2) {
      audible |= wave::Sample(bytes.data() + i) != 0;
    }
    EXPECT_TRUE(audible);
    EXPECT_FALSE(std::string_view(PresetName(preset)).empty());
    EXPECT_TRUE(names.insert(PresetName(preset)).second);
  }
  EXPECT_EQ(std::string_view(PresetName(kDefaultPreset)), "Silent");
}

TEST(TypingSoundSynthesisTest, RejectsNonBuiltinIds) {
  for (int preset : {-1, 0, kFirstCustom, kFirstCustom + kCustomCount, 10000}) {
    EXPECT_TRUE(MakeBuiltinWave(preset).empty());
    EXPECT_TRUE(std::string_view(PresetName(preset)).empty());
  }
}
}  // namespace
}  // namespace mozc::typing_sound

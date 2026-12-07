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

#include "win32/typing_sound/typing_sound_player.h"

#include <array>
#include <chrono>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "typing_sound/typing_sound_wave.h"

namespace mozc::win32::typing_sound {
namespace {
TEST(TypingSoundPlayerTest, EmptyAndInvalidRequestsDoNotInitializeAudio) {
  Player player;
  EXPECT_FALSE(player.Ready());
  EXPECT_EQ(player.TryPlay(), Player::PlayResult::kUnavailable);
  EXPECT_FALSE(player.PrepareBuiltin(0, 25));
  EXPECT_FALSE(player.PrepareBuiltin(31, 25));
  EXPECT_FALSE(player.PrepareBuiltin(7, 0));
  EXPECT_FALSE(player.PrepareBuiltin(7, 101));
  const std::array<uint8_t, 44> bad{};
  EXPECT_FALSE(player.PrepareCustom(bad, 25));
  EXPECT_FALSE(player.PrepareCustom({}, 25));
  EXPECT_FALSE(player.SetVolume(25));
  EXPECT_FALSE(player.SetVolume(0));
  player.Reset();
  player.Reset();
  EXPECT_FALSE(player.Ready());
}

// Explicit interactive test only; generic CI must not require an audio device.
TEST(TypingSoundPlayerTest, DISABLED_NativePlayback) {
  std::thread([] {
    using namespace std::chrono_literals;
    Player player;
    ASSERT_TRUE(player.PrepareBuiltin(7, 25));
    ASSERT_TRUE(player.Ready());
    EXPECT_EQ(player.TryPlay(), Player::PlayResult::kSubmitted);
    std::this_thread::sleep_for(180ms);
    // Deep Thock exceeds the custom-import amplitude limit by design. It must
    // use the original synthesis bytes rather than pass through normalization.
    ASSERT_TRUE(player.PrepareBuiltin(1, 25));
    EXPECT_EQ(player.TryPlay(), Player::PlayResult::kSubmitted);
    std::this_thread::sleep_for(180ms);
    ASSERT_TRUE(player.SetVolume(15));
    EXPECT_EQ(player.TryPlay(), Player::PlayResult::kSubmitted);
    std::this_thread::sleep_for(180ms);
    // Exercise both supported sample rates and stop while a buffer is in use.
    const auto custom = ::mozc::typing_sound::wave::Encode(
        std::vector<int>(4410, 0), 44100);
    ASSERT_TRUE(player.PrepareCustom(custom, 25));
    EXPECT_EQ(player.TryPlay(), Player::PlayResult::kSubmitted);
    EXPECT_FALSE(player.SetVolume(0));
    EXPECT_FALSE(player.Ready());
    EXPECT_EQ(player.TryPlay(), Player::PlayResult::kUnavailable);
    ASSERT_TRUE(player.PrepareBuiltin(7, 25));
    EXPECT_EQ(player.TryPlay(), Player::PlayResult::kSubmitted);
    std::this_thread::sleep_for(180ms);
    player.Reset();
    EXPECT_FALSE(player.Ready());
  }).join();
}
}  // namespace
}  // namespace mozc::win32::typing_sound

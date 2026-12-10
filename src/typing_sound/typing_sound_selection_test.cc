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

#include "typing_sound/typing_sound.h"
#include "typing_sound/typing_sound_selection.h"
#include "typing_sound/typing_sound_synthesis.h"

#include "gtest/gtest.h"
namespace mozc::typing_sound {
namespace {
static_assert(!ResolveSelection(0,1,30,0).enabled);
static_assert(ResolveSelection(0,24,30,0).preset==24);
static_assert(ResolveSelection(24,1,30,0).enabled);
static_assert(ResolveSelection(24,1,30,0).preset==24);
static_assert(ResolveSelection(0,38,30,128).preset==38);
static_assert(ResolveSelection(0,38,30,0).preset==kDefaultPreset);
static_assert(!ResolveSelection(38,24,30,0).enabled);
static_assert(ResolveSelection(38,24,30,0).preset==24);
static_assert(ResolveSelection(38,1,0,128).enabled);
static_assert(ResolveSelection(38,1,0,128).volume==0);
static_assert(ResolveSelection(-1,999,101,0).preset==kDefaultPreset);
static_assert(ResolveSelection(-1,999,101,0).volume==kDefaultVolume);
static_assert(!Settings{}.enabled);
static_assert(!ResolveInitialSelection(false, 0).enabled);
static_assert(ResolveInitialSelection(false, 0).preset == 7);
static_assert(ResolveInitialSelection(false, 0).volume == 25);
static_assert(!ResolveInitialSelection(true, 0).enabled);
static_assert(ResolveInitialSelection(true, 24).enabled);
static_assert(ResolveInitialSelection(true, 24).preset == 24);
static_assert(ResolveInitialSelection(true, 24).volume == 30);
static_assert(!ResolveInitialSelection(true, -1).enabled);
static_assert(!ResolveInitialSelection(true, 31).enabled);
static_assert(ResolveSelection(0, 24, 0, 0).volume == 0);
static_assert(!ValidPreset(0,255));
static_assert(!ValidPreset(-1,255));
static_assert(!ValidPreset(39,255));
static_assert(ValidPreset(31,1));
static_assert(!ValidPreset(31,0));

TEST(TypingSoundSelectionTest, PreserveFieldsAndRestoreSelection) {
  auto s = ResolveSelection(24, 1, 70, 128);
  ASSERT_TRUE(ApplySettingChange(s, SettingChange::kPreset, 38));
  EXPECT_EQ(s.volume, 70);
  ASSERT_TRUE(ApplySettingChange(s, SettingChange::kVolume, 20));
  EXPECT_EQ(s.preset, 38);
  ASSERT_TRUE(ApplySettingChange(s, SettingChange::kEnabled, 0));
  EXPECT_FALSE(s.enabled);
  EXPECT_FALSE(ApplySettingChange(s, SettingChange::kPreset, 2));
  EXPECT_FALSE(ApplySettingChange(s, SettingChange::kVolume, 30));
  ASSERT_TRUE(ApplySettingChange(s, SettingChange::kEnabled, 1));
  EXPECT_EQ(s.preset, 38);
  EXPECT_EQ(s.volume, 20);
  EXPECT_EQ(s.custom_mask, 128u);
}
TEST(TypingSoundSelectionTest, ResetRetainsRegisteredSounds) {
  auto s = ResolveSelection(38, 1, 99, 128);
  ASSERT_TRUE(ApplySettingChange(s, SettingChange::kReset, 0));
  EXPECT_FALSE(s.enabled);
  EXPECT_EQ(s.preset, kDefaultPreset);
  EXPECT_EQ(s.volume, kDefaultVolume);
  EXPECT_EQ(s.custom_mask, 128u);
}
TEST(TypingSoundSelectionTest, RejectsInvalidMutations) {
  auto s = ResolveSelection(24, 1, 30, 0);
  EXPECT_FALSE(ApplySettingChange(s, SettingChange::kPreset, 31));
  EXPECT_FALSE(ApplySettingChange(s, SettingChange::kPreset, 0));
  EXPECT_FALSE(ApplySettingChange(s, SettingChange::kVolume, -1));
  EXPECT_FALSE(ApplySettingChange(s, SettingChange::kVolume, 101));
  EXPECT_FALSE(ApplySettingChange(s, SettingChange::kEnabled, 2));
  EXPECT_TRUE(s.enabled);
  EXPECT_EQ(s.preset, 24);
  EXPECT_EQ(s.volume, 30);
}
}  // namespace
TEST(TypingSoundEditStateTest, DraftAndAppliedAreIndependent) {
  EditState applied;
  EXPECT_FALSE(applied.settings.enabled);
  EXPECT_FALSE(EditSetting(applied, SettingChange::kVolume, 70));
  ASSERT_TRUE(EditSetting(applied, SettingChange::kEnabled, 1));
  EditState draft = applied;
  EXPECT_TRUE(ValidEditState(draft));
  EXPECT_TRUE(EditSetting(draft, SettingChange::kVolume, 70));
  EXPECT_FALSE(draft == applied);
  EXPECT_EQ(applied.settings.volume, kDefaultVolume);
  EXPECT_TRUE(EditSetting(draft, SettingChange::kVolume, kDefaultVolume));
  EXPECT_TRUE(draft == applied);
  auto wave = MakeBuiltinWave(kDefaultPreset);
  auto canonical = mozc::typing_sound::wave::Canonicalize(wave.data(), wave.size());
  ASSERT_TRUE(EditImport(draft, 0, canonical));
  EXPECT_TRUE(ValidEditState(draft));
  EXPECT_FALSE(draft == applied);
  EXPECT_TRUE(applied.sounds[0].empty());
  EXPECT_TRUE(EditSetting(draft, SettingChange::kReset));
  EXPECT_FALSE(draft.settings.enabled);
  EXPECT_FALSE(draft.sounds[0].empty());
  ASSERT_TRUE(EditSetting(draft, SettingChange::kEnabled, 1));
  EXPECT_TRUE(EditRemove(draft, 0));
  EXPECT_TRUE(draft == applied);
}

}  // namespace mozc::typing_sound

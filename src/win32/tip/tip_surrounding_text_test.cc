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

#include "win32/tip/tip_surrounding_text.h"

#include <textstor.h>

#include <cstddef>
#include <string>

#include "base/win32/wide_char.h"
#include "testing/gunit.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

TEST(TipSurroundingTextInfoTest, DefaultsToNoLegacyImm32Fallback) {
  const TipSurroundingTextInfo info;
  EXPECT_FALSE(info.is_private_input_scope);
  EXPECT_FALSE(info.used_legacy_imm32_fallback);
}

TEST(TipSurroundingTextInfoTest, Phase17IndependentLocalScope) {
  TipSurroundingTextInfo info;
  EXPECT_FALSE(info.local_lexicon_normal_input);
  for (const auto scope : {IS_TEXT, IS_DEFAULT, IS_CHAT}) {
    info.SetInputScopes({scope});
    EXPECT_TRUE(info.local_lexicon_normal_input);
    info.SetInputScopes({});
    EXPECT_FALSE(info.local_lexicon_normal_input);
    EXPECT_FALSE(info.typing_sound_scope_blocked);
  }
  info.SetInputScopes({IS_TEXT, IS_CHAT});
  EXPECT_TRUE(info.allows_empty_context);
  EXPECT_FALSE(info.local_lexicon_normal_input);
  for (const auto scope : {IS_PASSWORD, IS_PRIVATE, IS_NUMERIC_PIN,
                           IS_NUMERIC_PASSWORD, IS_PHRASELIST}) {
    info.SetInputScopes({IS_TEXT});
    info.SetInputScopes({scope});
    EXPECT_FALSE(info.local_lexicon_normal_input);
    EXPECT_TRUE(info.typing_sound_scope_blocked);
    EXPECT_FALSE(info.allows_empty_context);
  }
}

TEST(TipSurroundingTextInfoTest, MitsumeCheckRequiresExactValueFailure) {
  TipSurroundingTextInfo info;
  info.has_selected_text = info.has_preceding_text = info.has_following_text =
      true;
  EXPECT_FALSE(info.CanCheckMitsumePreedit({}));
  info.scope_value_read_failed = true;
  EXPECT_TRUE(info.CanCheckMitsumePreedit({}));
  EXPECT_FALSE(info.AllowsMitsume());
  EXPECT_FALSE(info.local_lexicon_normal_input);
  EXPECT_FALSE(info.allows_empty_context);
  info.preceding_text = L"あ";
  EXPECT_FALSE(info.CanCheckMitsumePreedit({}));
  info.in_composition = true;
  EXPECT_TRUE(info.CanCheckMitsumePreedit({IS_DEFAULT}));
  EXPECT_FALSE(info.AllowsMitsume());
  info.preceding_text.clear();
  EXPECT_FALSE(info.CanCheckMitsumePreedit({}));
}

TEST(TipSurroundingTextInfoTest, MitsumePreeditVetoesUnsafeReads) {
  TipSurroundingTextInfo base;
  base.has_selected_text = base.has_preceding_text = base.has_following_text =
      true;
  base.scope_value_read_failed = true;
  for (const auto scope : {IS_PASSWORD, IS_PRIVATE, IS_NUMERIC_PASSWORD,
                           IS_NUMERIC_PIN, IS_ALPHANUMERIC_PIN,
                           IS_ALPHANUMERIC_PIN_SET, IS_PHRASELIST}) {
    EXPECT_FALSE(base.CanCheckMitsumePreedit({IS_DEFAULT, scope}));
    auto info = base;
    info.SetInputScopes({scope});
    EXPECT_FALSE(info.CanCheckMitsumePreedit({}));
  }
  for (int scenario = 0; scenario < 10; ++scenario) {
    auto info = base;
    switch (scenario) {
      case 0: info.has_selected_text = false; break;
      case 1: info.has_preceding_text = false; break;
      case 2: info.has_following_text = false; break;
      case 3: info.selected_text = L"選択"; break;
      case 4: info.following_text = L"後"; break;
      case 5: info.used_legacy_imm32_fallback = true; break;
      case 6: info.is_password_input_scope = true; break;
      case 7: info.is_private_input_scope = true; break;
      case 8: info.SetInputScopes({IS_DEFAULT}); break;
      case 9: info.SetInputScopes({}); break;
    }
    EXPECT_FALSE(info.CanCheckMitsumePreedit({}));
  }
}

TEST(TipSurroundingTextInfoTest, MitsumeAtBlankStartUsesGenericRead) {
  TipSurroundingTextInfo info;
  info.has_preceding_text = info.has_following_text = true;
  info.has_selected_text = true;
  EXPECT_FALSE(info.AllowsMitsume());  // Scope query failed.
  info.SetInputScopes({});
  EXPECT_TRUE(info.AllowsMitsume());
  EXPECT_FALSE(info.local_lexicon_normal_input);
  EXPECT_FALSE(TipSurroundingTextUtil::VerifiedEmptySurroundings(info, info));

  info.has_selected_text = false;
  EXPECT_FALSE(info.AllowsMitsume());
  info.has_selected_text = true;
  info.selected_text = L"x";
  EXPECT_FALSE(info.AllowsMitsume());
  info.selected_text.clear();
  info.has_following_text = false;
  EXPECT_FALSE(info.AllowsMitsume());
  info.has_following_text = true;
  info.following_text = L"x";
  EXPECT_TRUE(info.AllowsMitsume());
  info.has_preceding_text = false;
  EXPECT_FALSE(info.AllowsMitsume());
  info.has_preceding_text = true;
  info.preceding_text = L"prefix";
  EXPECT_TRUE(info.AllowsMitsume());
  info.used_legacy_imm32_fallback = true;
  EXPECT_FALSE(info.AllowsMitsume());
}

TEST(TipSurroundingTextInfoTest, MitsumeRejectsRestrictedScopesOnEveryKey) {
  TipSurroundingTextInfo info;
  info.has_preceding_text = info.has_following_text = true;
  info.has_selected_text = true;
  for (bool composing : {false, true}) {
    info.in_composition = composing;
    info.SetInputScopes({IS_TEXT});
    EXPECT_TRUE(info.AllowsMitsume());
    for (const auto scope :
         {IS_PASSWORD, IS_PRIVATE, IS_NUMERIC_PIN, IS_NUMERIC_PASSWORD,
          IS_ALPHANUMERIC_PIN, IS_ALPHANUMERIC_PIN_SET, IS_PHRASELIST}) {
      info.SetInputScopes({IS_TEXT, scope});
      EXPECT_FALSE(info.AllowsMitsume());
      EXPECT_EQ(info.scope_status,
                TipSurroundingTextInfo::ScopeStatus::kRestricted);
    }
  }
}

TEST(TipSurroundingTextUtilTest, EmptySurroundingsRequireTrustedTsfReads) {
  TipSurroundingTextInfo generic;
  generic.has_preceding_text = generic.has_following_text = true;
  generic.SetInputScopes({IS_DEFAULT});
  TipSurroundingTextInfo extended = generic;
  const auto verified = [&] {
    return TipSurroundingTextUtil::VerifiedEmptySurroundings(generic, extended);
  };
  EXPECT_FALSE(verified());
  generic.has_selected_text = true;
  EXPECT_TRUE(verified());
  generic.selected_text = L"x";
  EXPECT_FALSE(verified());
  generic.selected_text.clear();
  generic.used_legacy_imm32_fallback = true;
  EXPECT_FALSE(verified());
  generic.used_legacy_imm32_fallback = false;
  for (auto* info : {&generic, &extended}) {
    info->SetInputScopes({});
    EXPECT_FALSE(info->typing_sound_scope_blocked);
    EXPECT_FALSE(verified());
    for (const auto scope : {IS_PASSWORD, IS_PRIVATE, IS_NUMERIC_PASSWORD,
                             IS_NUMERIC_PIN, IS_ALPHANUMERIC_PIN,
                             IS_ALPHANUMERIC_PIN_SET, IS_PHRASELIST}) {
      info->SetInputScopes({IS_DEFAULT, scope});
      EXPECT_TRUE(info->typing_sound_scope_blocked);
      EXPECT_FALSE(info->allows_empty_context);
      EXPECT_EQ(info->is_password_input_scope, scope == IS_PASSWORD);
      EXPECT_EQ(info->is_private_input_scope, scope == IS_PRIVATE);
      EXPECT_FALSE(verified());
    }
    info->SetInputScopes({IS_TEXT});
    EXPECT_TRUE(verified());
    info->in_composition = true;
    EXPECT_FALSE(verified());
    info->in_composition = false;
    info->is_password_input_scope = true;
    EXPECT_FALSE(verified());
    info->is_password_input_scope = false;
    info->is_private_input_scope = true;
    EXPECT_FALSE(verified());
    info->is_private_input_scope = false;
    info->has_preceding_text = false;
    EXPECT_FALSE(verified());
    info->has_preceding_text = true;
    info->following_text = L"x";
    EXPECT_FALSE(verified());
    info->following_text.clear();
    EXPECT_TRUE(verified());
  }
}

TEST(TipSurroundingTextUtilTest,
     SecurityS3MixedScopesRequireTwoFreshOrdinaryReads) {
  TipSurroundingTextInfo generic;
  generic.has_preceding_text = generic.has_following_text = true;
  generic.has_selected_text = true;
  generic.SetInputScopes({IS_TEXT});
  TipSurroundingTextInfo extended = generic;
  const auto verified = [&] {
    return TipSurroundingTextUtil::VerifiedEmptySurroundings(generic, extended);
  };
  ASSERT_TRUE(verified());

  // Keep the strings empty throughout. Both flags must survive a mixed
  // scope, even when the host also supplies a normal scope.
  generic.SetInputScopes({IS_TEXT, IS_PRIVATE, IS_PASSWORD});
  extended.SetInputScopes({IS_PASSWORD, IS_PRIVATE, IS_TEXT});
  for (const auto* info : {&generic, &extended}) {
    EXPECT_TRUE(info->is_private_input_scope);
    EXPECT_TRUE(info->is_password_input_scope);
    EXPECT_TRUE(info->typing_sound_scope_blocked);
    EXPECT_FALSE(info->local_lexicon_normal_input);
  }
  EXPECT_FALSE(verified());

  // The two TSF reads can disagree during a transition. Missing scope
  // clears the old flags but still cannot authorize empty context.
  generic.SetInputScopes({});
  EXPECT_FALSE(generic.is_private_input_scope);
  EXPECT_FALSE(generic.is_password_input_scope);
  EXPECT_FALSE(generic.local_lexicon_normal_input);
  extended.SetInputScopes({IS_CHAT});
  EXPECT_TRUE(extended.local_lexicon_normal_input);
  EXPECT_FALSE(verified());
  generic.SetInputScopes({IS_CHAT});
  EXPECT_TRUE(generic.local_lexicon_normal_input);
  EXPECT_TRUE(verified());
}

TEST(TipSurroundingTextUtilTest, ExplicitSelectionNeedsTsfProvenance) {
  TipSurroundingTextInfo info;
  EXPECT_FALSE(TipSurroundingTextUtil::HasExplicitlySelectedTextForReconversion(
      info));

  // A text string without a verified TSF selection is not sufficient.
  info.selected_text = L"x";
  EXPECT_FALSE(TipSurroundingTextUtil::HasExplicitlySelectedTextForReconversion(
      info));

  info.has_selected_text = true;
  EXPECT_TRUE(TipSurroundingTextUtil::HasExplicitlySelectedTextForReconversion(
      info));

  info.selected_text = L"xyz";
  EXPECT_TRUE(TipSurroundingTextUtil::HasExplicitlySelectedTextForReconversion(
      info));

  // IMM32 may return an adjacent one-character target with no selection.
  info.used_legacy_imm32_fallback = true;
  EXPECT_FALSE(TipSurroundingTextUtil::HasExplicitlySelectedTextForReconversion(
      info));
  info.selected_text = L"x";
  EXPECT_FALSE(TipSurroundingTextUtil::HasExplicitlySelectedTextForReconversion(
      info));
}

TEST(TipSurroundingTextUtilTest, ContainsEmbeddedObject) {
  EXPECT_FALSE(TipSurroundingTextUtil::ContainsEmbeddedObject(L""));
  EXPECT_FALSE(TipSurroundingTextUtil::ContainsEmbeddedObject(L"abc"));

  const std::wstring embedded(1, static_cast<wchar_t>(TS_CHAR_EMBEDDED));
  EXPECT_TRUE(TipSurroundingTextUtil::ContainsEmbeddedObject(embedded));
  EXPECT_TRUE(
      TipSurroundingTextUtil::ContainsEmbeddedObject(L"before" + embedded));
}

TEST(TipSurroundingTextUtilTest, ShouldMoveAnchorForReconversion) {
  TipSurroundingTextInfo info;

  EXPECT_FALSE(TipSurroundingTextUtil::ShouldMoveAnchorForReconversion(
      false, true, info));
  EXPECT_TRUE(TipSurroundingTextUtil::ShouldMoveAnchorForReconversion(
      true, false, info));

  // Failed or unavailable selected-text retrieval must not mutate selection.
  EXPECT_FALSE(TipSurroundingTextUtil::ShouldMoveAnchorForReconversion(
      true, true, info));

  info.has_selected_text = true;
  EXPECT_FALSE(TipSurroundingTextUtil::ShouldMoveAnchorForReconversion(
      true, true, info));

  info.selected_text = L"selected";
  EXPECT_TRUE(TipSurroundingTextUtil::ShouldMoveAnchorForReconversion(
      true, true, info));

  info.selected_text.assign(1, static_cast<wchar_t>(TS_CHAR_EMBEDDED));
  EXPECT_FALSE(TipSurroundingTextUtil::ShouldMoveAnchorForReconversion(
      true, true, info));
}

TEST(TipSurroundingTextUtilTest, MissingScopeDoesNotVetoTypingSound) {
  TipSurroundingTextInfo info;
  EXPECT_FALSE(info.typing_sound_scope_blocked);
  EXPECT_FALSE(TipSurroundingTextUtil::BlocksTypingSound({}));
  info.used_legacy_imm32_fallback = true;
  EXPECT_FALSE(info.typing_sound_scope_blocked);
  EXPECT_FALSE(TipSurroundingTextUtil::BlocksTypingSound({IS_DEFAULT}));
  EXPECT_FALSE(TipSurroundingTextUtil::BlocksTypingSound({IS_HIRAGANA, IS_TEXT}));
}

TEST(TipSurroundingTextUtilTest, ExplicitSensitiveOrUnsupportedScopesVetoSound) {
  for (const auto scope : {IS_PASSWORD, IS_PRIVATE, IS_NUMERIC_PASSWORD,
                           IS_NUMERIC_PIN, IS_ALPHANUMERIC_PIN,
                           IS_ALPHANUMERIC_PIN_SET, IS_PHRASELIST}) {
    EXPECT_TRUE(TipSurroundingTextUtil::BlocksTypingSound({scope}));
    EXPECT_TRUE(TipSurroundingTextUtil::BlocksTypingSound({IS_DEFAULT, scope}));
    EXPECT_TRUE(TipSurroundingTextUtil::BlocksTypingSound({scope, IS_DEFAULT}));
  }
}

TEST(TipSurroundingTextUtilTest, ContainsPasswordInputScope) {
  EXPECT_FALSE(TipSurroundingTextUtil::ContainsPasswordInputScope({}));
  EXPECT_FALSE(TipSurroundingTextUtil::ContainsPasswordInputScope(
      std::vector<InputScope>{IS_DEFAULT, IS_URL}));
  EXPECT_TRUE(TipSurroundingTextUtil::ContainsPasswordInputScope(
      std::vector<InputScope>{IS_PASSWORD}));
  EXPECT_TRUE(TipSurroundingTextUtil::ContainsPasswordInputScope(
      std::vector<InputScope>{IS_URL, IS_PASSWORD, IS_HIRAGANA}));
}

TEST(TipSurroundingTextUtilTest, ContainsPrivateInputScope) {
  EXPECT_FALSE(TipSurroundingTextUtil::ContainsPrivateInputScope({}));
  EXPECT_FALSE(TipSurroundingTextUtil::ContainsPrivateInputScope(
      std::vector<InputScope>{IS_DEFAULT, IS_URL}));
  EXPECT_TRUE(TipSurroundingTextUtil::ContainsPrivateInputScope(
      std::vector<InputScope>{IS_PRIVATE}));
  EXPECT_TRUE(TipSurroundingTextUtil::ContainsPrivateInputScope(
      std::vector<InputScope>{IS_URL, IS_PRIVATE, IS_HIRAGANA}));
}

TEST(TipSurroundingTextUtilTest, MeasureCharactersBackward) {
  {
    constexpr char kSource[] = "abcde";
    const std::wstring source = Utf8ToWide(kSource);
    size_t characters_in_utf16 = 0;
    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        source, 0, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 0);

    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        source, 1, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 1);

    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        source, 5, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 5);

    EXPECT_FALSE(TipSurroundingTextUtil::MeasureCharactersBackward(
        source, 6, &characters_in_utf16));
  }
  {
    constexpr char kSource[] = "𠮟咤";
    const std::wstring source = Utf8ToWide(kSource);
    size_t characters_in_utf16 = 0;
    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        source, 1, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 1);

    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        source, 2, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 3);

    EXPECT_FALSE(TipSurroundingTextUtil::MeasureCharactersBackward(
        source, 3, &characters_in_utf16));
  }

  const wchar_t kHighSurrogateStart = 0xd800;
  const wchar_t kLowSurrogateStart = 0xdc00;

  // Only Low surrogate.
  {
    const wchar_t kSource[] = {kLowSurrogateStart, kLowSurrogateStart, L'\0'};
    size_t characters_in_utf16 = 0;

    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        kSource, 0, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 0);

    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        kSource, 1, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 1);

    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        kSource, 2, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 2);

    EXPECT_FALSE(TipSurroundingTextUtil::MeasureCharactersBackward(
        kSource, 3, &characters_in_utf16));
  }

  // Only High surrogate.
  {
    const wchar_t kSource[] = {kHighSurrogateStart, kHighSurrogateStart, L'\0'};
    size_t characters_in_utf16 = 0;
    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        kSource, 0, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 0);

    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        kSource, 1, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 1);

    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        kSource, 2, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 2);

    EXPECT_FALSE(TipSurroundingTextUtil::MeasureCharactersBackward(
        kSource, 3, &characters_in_utf16));
  }

  // An isolated high surrogate and one surrogate pair.
  {
    const wchar_t kSource[] = {kHighSurrogateStart, kHighSurrogateStart,
                               kLowSurrogateStart, L'\0'};
    size_t characters_in_utf16 = 0;
    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        kSource, 0, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 0);

    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        kSource, 1, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 2);

    EXPECT_TRUE(TipSurroundingTextUtil::MeasureCharactersBackward(
        kSource, 2, &characters_in_utf16));
    EXPECT_EQ(characters_in_utf16, 3);

    EXPECT_FALSE(TipSurroundingTextUtil::MeasureCharactersBackward(
        kSource, 3, &characters_in_utf16));
  }
}

}  // namespace
}  // namespace tsf
}  // namespace win32
}  // namespace mozc

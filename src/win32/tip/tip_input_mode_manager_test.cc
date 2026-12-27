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

#include "win32/tip/tip_input_mode_manager.h"

#include <inputscope.h>

#include <vector>

#include "testing/gunit.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

typedef TipInputModeManagerImpl::StatePair StatePair;
class TestableTipInputModeManagerImpl : public TipInputModeManagerImpl {
 public:
  using TipInputModeManagerImpl::GetOverriddenState;
};

TipInputModeManager::Config GetGlobalMode() {
  TipInputModeManager::Config config;
  config.use_global_mode = true;
  return config;
}

TipInputModeManager::Config GetThreadLocalMode() {
  TipInputModeManager::Config config;
  config.use_global_mode = false;
  return config;
}

constexpr DWORD kNativeHiragana =
    IME_CMODE_NATIVE | IME_CMODE_FULLSHAPE | IME_CMODE_ROMAN;
constexpr DWORD kNativeHalfAlpha = IME_CMODE_ROMAN;

TEST(TipInputModeManagerTest, FocusIndicatorIsOneShotAfterModeSync) {
  TipInputModeManager manager(GetThreadLocalMode());
  manager.OnInitialize(false, kNativeHiragana);
  manager.BeginFocusIndicatorRequest(1000);
  EXPECT_FALSE(manager.ShowPendingFocusIndicator(1001));
  manager.MarkFocusIndicatorReady();
  EXPECT_TRUE(manager.ShowPendingFocusIndicator(1010));
  EXPECT_TRUE(manager.IsIndicatorVisible());
  EXPECT_TRUE(manager.IsFocusIndicatorVisible());
  EXPECT_FALSE(manager.GetEffectiveOpenClose());
  EXPECT_FALSE(manager.ShowPendingFocusIndicator(1011));
  manager.ResetFocusIndicator();
  EXPECT_FALSE(manager.IsIndicatorVisible());
  manager.OnInitialize(true, kNativeHiragana);
  manager.BeginFocusIndicatorRequest(1100);
  manager.MarkFocusIndicatorReady();
  EXPECT_TRUE(manager.ShowPendingFocusIndicator(1101));
  EXPECT_TRUE(manager.GetEffectiveOpenClose());
}

TEST(TipInputModeManagerTest, FocusIndicatorExpiresAndCanBeCancelled) {
  TipInputModeManager manager(GetThreadLocalMode());
  manager.BeginFocusIndicatorRequest(1000);
  manager.MarkFocusIndicatorReady();
  EXPECT_FALSE(manager.ShowPendingFocusIndicator(1500));
  EXPECT_FALSE(manager.IsIndicatorVisible());
  manager.BeginFocusIndicatorRequest(2000);
  manager.CancelFocusIndicatorRequest();
  manager.MarkFocusIndicatorReady();
  EXPECT_FALSE(manager.ShowPendingFocusIndicator(2001));
  manager.BeginFocusIndicatorRequest(3000);
  manager.MarkFocusIndicatorReady();
  manager.ResetFocusIndicator();
  EXPECT_FALSE(manager.ShowPendingFocusIndicator(3001));
}

TEST(TipInputModeManagerTest, FocusIndicatorDoesNotReappearAfterRefreshWindow) {
  TipInputModeManager manager(GetThreadLocalMode());
  manager.BeginFocusIndicatorRequest(1000);
  manager.MarkFocusIndicatorReady();
  EXPECT_TRUE(manager.ShowPendingFocusIndicator(1001));
  manager.ExpireFocusIndicator(1500);
  EXPECT_TRUE(manager.IsIndicatorVisible());
  manager.ExpireFocusIndicator(1501);
  EXPECT_FALSE(manager.IsIndicatorVisible());
  EXPECT_FALSE(manager.ShowPendingFocusIndicator(1502));
}

TEST(TipInputModeManagerTest, ResetFocusIndicatorPreservesExplicitModeChange) {
  TipInputModeManager manager(GetThreadLocalMode());
  manager.BeginFocusIndicatorRequest(1000);
  manager.MarkFocusIndicatorReady();
  EXPECT_TRUE(manager.ShowPendingFocusIndicator(1001));
  manager.ShowModeIndicator();
  EXPECT_FALSE(manager.IsFocusIndicatorVisible());
  manager.ResetFocusIndicator();
  EXPECT_TRUE(manager.IsIndicatorVisible());
}

TEST(TipInputModeManagerTest, FocusMouseHoldDefersUntilRelease) {
  TipInputModeManager manager(GetThreadLocalMode());
  manager.BeginFocusIndicatorRequest(1000, true);
  manager.MarkFocusIndicatorReady();
  EXPECT_TRUE(manager.HasPendingFocusIndicatorRequest(3000));
  EXPECT_TRUE(manager.IsFocusIndicatorWaitingForMouseRelease());
  EXPECT_FALSE(manager.HasReadyFocusIndicatorRequest(3000));
  EXPECT_FALSE(manager.ShowPendingFocusIndicator(3000));
  EXPECT_FALSE(manager.IsIndicatorVisible());
  EXPECT_TRUE(manager.ReleaseFocusIndicatorMouse(3000));
  EXPECT_FALSE(manager.IsFocusIndicatorWaitingForMouseRelease());
  EXPECT_TRUE(manager.ShowPendingFocusIndicator(3499));
  EXPECT_FALSE(manager.ShowPendingFocusIndicator(3499));
  EXPECT_FALSE(manager.ReleaseFocusIndicatorMouse(3500));
}

TEST(TipInputModeManagerTest, FocusMouseReleaseBeforeModeSync) {
  TipInputModeManager manager(GetThreadLocalMode());
  manager.BeginFocusIndicatorRequest(1000, true);
  EXPECT_TRUE(manager.ReleaseFocusIndicatorMouse(1800));
  EXPECT_FALSE(manager.ShowPendingFocusIndicator(1800));
  manager.MarkFocusIndicatorReady();
  EXPECT_TRUE(manager.ShowPendingFocusIndicator(1801));
}

TEST(TipInputModeManagerTest, FocusMouseHoldTimeoutAndCancellation) {
  TipInputModeManager manager(GetThreadLocalMode());
  manager.BeginFocusIndicatorRequest(1000, true);
  manager.MarkFocusIndicatorReady();
  EXPECT_FALSE(manager.HasPendingFocusIndicatorRequest(31000));
  EXPECT_FALSE(manager.ReleaseFocusIndicatorMouse(31000));
  EXPECT_FALSE(manager.ShowPendingFocusIndicator(31001));
  manager.BeginFocusIndicatorRequest(32000, true);
  manager.CancelFocusIndicatorRequest();
  EXPECT_FALSE(manager.ReleaseFocusIndicatorMouse(32001));
  manager.BeginFocusIndicatorRequest(33000, true);
  manager.ResetFocusIndicator();
  EXPECT_FALSE(manager.ReleaseFocusIndicatorMouse(33001));
  manager.BeginFocusIndicatorRequest(34000, true);
  manager.MarkFocusIndicatorReady();
  EXPECT_TRUE(manager.ReleaseFocusIndicatorMouse(35000));
  EXPECT_FALSE(manager.ShowPendingFocusIndicator(35500));
}

TEST(TipInputModeManagerTest, FocusMouseHoldDefersAutomaticModeChange) {
  TipInputModeManager manager(GetThreadLocalMode());
  manager.OnInitialize(true, kNativeHiragana);
  manager.BeginFocusIndicatorRequest(1000, true);
  std::vector<InputScope> scopes = {IS_URL};
  EXPECT_EQ(manager.OnSetFocus(true, kNativeHiragana, scopes),
            TipInputModeManager::kUpdateUI);
  EXPECT_FALSE(manager.GetEffectiveOpenClose());
  EXPECT_FALSE(manager.IsIndicatorVisible());
  scopes.clear();
  EXPECT_EQ(manager.OnChangeInputScope(S_OK, scopes),
            TipInputModeManager::kUpdateUI);
  EXPECT_TRUE(manager.GetEffectiveOpenClose());
  EXPECT_FALSE(manager.IsIndicatorVisible());
  manager.MarkFocusIndicatorReady();
  EXPECT_TRUE(manager.ReleaseFocusIndicatorMouse(2000));
  EXPECT_TRUE(manager.ShowPendingFocusIndicator(2001));
  EXPECT_TRUE(manager.IsIndicatorVisible());
}

TEST(TipInputModeManagerTest, FocusMouseHoldDoesNotBlockExplicitModeIndicator) {
  TipInputModeManager manager(GetThreadLocalMode());
  manager.BeginFocusIndicatorRequest(1000, true);
  manager.MarkFocusIndicatorReady();
  // The real key path cancels the pending focus request before showing the
  // existing explicit mode-change indicator.
  manager.CancelFocusIndicatorRequest();
  EXPECT_EQ(manager.ShowModeIndicator(), TipInputModeManager::kUpdateUI);
  EXPECT_TRUE(manager.IsIndicatorVisible());
  EXPECT_FALSE(manager.IsFocusIndicatorVisible());
  EXPECT_FALSE(manager.ReleaseFocusIndicatorMouse(2000));
}

TEST(TipInputModeManagerTest, InputResumeUsesInclusiveIdleThreshold) {
  TipInputModeManager manager(GetThreadLocalMode());
  manager.RecordInputIndicatorActivity(1000);
  EXPECT_FALSE(manager.TryBeginInputResumeIndicator(1001));
  EXPECT_FALSE(manager.TryBeginInputResumeIndicator(2999));
  EXPECT_TRUE(manager.TryBeginInputResumeIndicator(3000));
  EXPECT_FALSE(manager.TryBeginInputResumeIndicator(3001));
  EXPECT_FALSE(manager.ShowPendingFocusIndicator(3010));
  EXPECT_TRUE(manager.ReleaseFocusIndicatorMouse(3100));
  EXPECT_TRUE(manager.ShowPendingFocusIndicator(3101));
  EXPECT_FALSE(manager.TryBeginInputResumeIndicator(5100));
  EXPECT_TRUE(manager.TryBeginInputResumeIndicator(5101));
}

TEST(TipInputModeManagerTest, InputResumeWithoutActivityAndKeyReset) {
  TipInputModeManager manager(GetThreadLocalMode());
  EXPECT_TRUE(manager.TryBeginInputResumeIndicator(1));
  manager.CancelFocusIndicatorRequest();
  manager.RecordInputIndicatorActivity(2000);
  EXPECT_FALSE(manager.TryBeginInputResumeIndicator(3999));
  manager.RecordInputIndicatorActivity(3900);
  EXPECT_FALSE(manager.TryBeginInputResumeIndicator(4000));
  EXPECT_TRUE(manager.TryBeginInputResumeIndicator(5900));
  manager.CancelFocusIndicatorRequest();
  EXPECT_FALSE(manager.ReleaseFocusIndicatorMouse(5901));
}

TEST(TipInputModeManagerTest, FocusGainBypassesInputResumeThreshold) {
  TipInputModeManager manager(GetThreadLocalMode());
  manager.RecordInputIndicatorActivity(1000);
  EXPECT_FALSE(manager.TryBeginInputResumeIndicator(1001));
  manager.BeginFocusIndicatorRequest(1002, true);
  manager.MarkFocusIndicatorReady();
  EXPECT_TRUE(manager.ReleaseFocusIndicatorMouse(1003));
  EXPECT_TRUE(manager.ShowPendingFocusIndicator(1004));
}

TEST(TipInputModeManagerImplTest, GetOverriddenState) {
  // Check if input scopes for turning off IME temporarily.
  {
    std::vector<InputScope> input_scope_off = {IS_NUMBER,
                                               IS_EMAIL_SMTPEMAILADDRESS};
    {
      const StatePair state =
          TestableTipInputModeManagerImpl::GetOverriddenState(
              StatePair(false, TipInputModeManagerImpl::kHiragana),
              input_scope_off);
      EXPECT_FALSE(state.open_close);
      EXPECT_EQ(state.conversion_mode, TipInputModeManagerImpl::kHiragana);
    }
    {
      const StatePair state =
          TestableTipInputModeManagerImpl::GetOverriddenState(
              StatePair(true, TipInputModeManagerImpl::kHiragana),
              input_scope_off);
      EXPECT_FALSE(state.open_close) << "Should be temporarily off.";
      EXPECT_EQ(state.conversion_mode, TipInputModeManagerImpl::kHiragana);
    }
  }

  // Check if input scopes for turning on IME temporarily.
  {
    std::vector<InputScope> input_scope_full_hiragana = {IS_HIRAGANA};
    {
      const StatePair state =
          TestableTipInputModeManagerImpl::GetOverriddenState(
              StatePair(false, TipInputModeManagerImpl::kHiragana),
              input_scope_full_hiragana);
      EXPECT_TRUE(state.open_close) << "Should be temporarily on.";
      EXPECT_EQ(state.conversion_mode, TipInputModeManagerImpl::kHiragana);
    }
    {
      const StatePair state =
          TestableTipInputModeManagerImpl::GetOverriddenState(
              StatePair(true, TipInputModeManagerImpl::kHiragana),
              input_scope_full_hiragana);
      EXPECT_TRUE(state.open_close) << "Should be temporarily on.";
      EXPECT_EQ(state.conversion_mode, TipInputModeManagerImpl::kHiragana);
    }
    {
      const StatePair state =
          TestableTipInputModeManagerImpl::GetOverriddenState(
              StatePair(true, TipInputModeManagerImpl::kFullAscii),
              input_scope_full_hiragana);
      EXPECT_TRUE(state.open_close) << "Should be temporarily on.";
      EXPECT_EQ(state.conversion_mode, TipInputModeManagerImpl::kHiragana)
          << "Should be temporarily Hiragana";
    }
  }

  // If there are multiple input scopes and they are not aggregatable, use the
  // original state as is.
  {
    std::vector<InputScope> input_scope_invalid = {IS_HIRAGANA,
                                                   IS_KATAKANA_FULLWIDTH};
    {
      const StatePair state =
          TestableTipInputModeManagerImpl::GetOverriddenState(
              StatePair(false, TipInputModeManagerImpl::kHiragana),
              input_scope_invalid);
      EXPECT_FALSE(state.open_close);
      EXPECT_EQ(state.conversion_mode, TipInputModeManagerImpl::kHiragana);
    }
    {
      const StatePair state =
          TestableTipInputModeManagerImpl::GetOverriddenState(
              StatePair(true, TipInputModeManagerImpl::kHiragana),
              input_scope_invalid);
      EXPECT_TRUE(state.open_close);
      EXPECT_EQ(state.conversion_mode, TipInputModeManagerImpl::kHiragana);
    }
    {
      const StatePair state =
          TestableTipInputModeManagerImpl::GetOverriddenState(
              StatePair(true, TipInputModeManagerImpl::kFullAscii),
              input_scope_invalid);
      EXPECT_TRUE(state.open_close);
      EXPECT_EQ(state.conversion_mode, TipInputModeManagerImpl::kFullAscii);
    }
  }
}

TEST(TipInputModeManagerTest, IgnoreConversionModeByGlobalConfig_Issue8583505) {
  // When per-session input mode is enabled, mode change notification from the
  // application should be ignored.
  TipInputModeManager input_mode_manager(GetGlobalMode());

  // Initialize (Off + Hiragana)
  input_mode_manager.OnInitialize(false, kNativeHiragana);

  // SetFocus (Off + Hiragana)
  std::vector<InputScope> input_scope_empty;
  auto action =
      input_mode_manager.OnSetFocus(false, kNativeHiragana, input_scope_empty);
  EXPECT_EQ(action, TipInputModeManager::kDoNothing);
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());
  EXPECT_FALSE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHiragana);

  // On
  input_mode_manager.OnReceiveCommand(true, TipInputModeManager::kHiragana,
                                      TipInputModeManager::kHiragana);
  EXPECT_TRUE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_TRUE(input_mode_manager.IsIndicatorVisible());

  // Key
  action = input_mode_manager.OnKey(VirtualKey(), true, true);
  EXPECT_TRUE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());

  // Hiragana -> HalfAlpha (ignored)
  action = input_mode_manager.OnChangeConversionMode(kNativeHalfAlpha);
  EXPECT_EQ(action, TipInputModeManager::kDoNothing);
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHiragana);
}

TEST(TipInputModeManagerTest, HonorConversionMode_Issue8583505) {
  // When thread local input mode is enabled, mode change notification from the
  // application should be honored.
  TipInputModeManager input_mode_manager(GetThreadLocalMode());

  // Initialize (Off + Hiragana)
  input_mode_manager.OnInitialize(false, kNativeHiragana);

  // SetFocus (Off + Hiragana)
  std::vector<InputScope> input_scope_empty;
  auto action =
      input_mode_manager.OnSetFocus(false, kNativeHiragana, input_scope_empty);
  EXPECT_EQ(action, TipInputModeManager::kDoNothing);
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());
  EXPECT_FALSE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHiragana);

  // On
  input_mode_manager.OnReceiveCommand(true, TipInputModeManager::kHiragana,
                                      TipInputModeManager::kHiragana);
  EXPECT_TRUE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_TRUE(input_mode_manager.IsIndicatorVisible());

  // Key
  action = input_mode_manager.OnKey(VirtualKey(), true, true);
  EXPECT_TRUE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());

  // Hiragana -> HalfAlpha (honored)
  action = input_mode_manager.OnChangeConversionMode(kNativeHalfAlpha);
  EXPECT_EQ(action, TipInputModeManager::kUpdateUI);
  EXPECT_TRUE(input_mode_manager.IsIndicatorVisible());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHalfAscii);
}

TEST(TipInputModeManagerTest, ChangeInputScope) {
  TipInputModeManager input_mode_manager(GetThreadLocalMode());

  // Initialize (Off + Hiragana)
  input_mode_manager.OnInitialize(false, kNativeHiragana);

  // SetFocus (Off + Hiragana)
  std::vector<InputScope> input_scope_empty;
  auto action =
      input_mode_manager.OnSetFocus(false, kNativeHiragana, input_scope_empty);
  EXPECT_EQ(action, TipInputModeManager::kDoNothing);
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());
  EXPECT_FALSE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHiragana);

  std::vector<InputScope> input_scope_full_katakana = {IS_KATAKANA_FULLWIDTH};

  // InputScope: IS_KATAKANA_FULLWIDTH
  // This should change the mode and make indicator visible.
  action = input_mode_manager.OnChangeInputScope(S_OK,
                                                 input_scope_full_katakana);
  EXPECT_EQ(action, TipInputModeManager::kUpdateUI);
  EXPECT_TRUE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kFullKatakana);
  EXPECT_TRUE(input_mode_manager.IsIndicatorVisible());

  action = input_mode_manager.OnKey(VirtualKey(), true, true);
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());

  // InputScope: IS_EMAIL_SMTPEMAILADDRESS
  // This should change the mode and make indicator visible.
  std::vector<InputScope> input_scope_email = {IS_EMAIL_SMTPEMAILADDRESS};
  action = input_mode_manager.OnChangeInputScope(S_OK, input_scope_email);
  EXPECT_EQ(action, TipInputModeManager::kUpdateUI);
  EXPECT_FALSE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHiragana);
  EXPECT_TRUE(input_mode_manager.IsIndicatorVisible());

  // OnKey
  // This should make indicator invisible.
  action = input_mode_manager.OnKey(VirtualKey(), true, true);
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());

  // InputScope: IS_NUMBER
  // This should not change the mode and keep indicator invisible.
  std::vector<InputScope> input_scope_number = {IS_NUMBER};
  action = input_mode_manager.OnChangeInputScope(S_OK, input_scope_number);
  EXPECT_EQ(action, TipInputModeManager::kDoNothing);
  EXPECT_FALSE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHiragana);
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());
}

TEST(TipInputModeManagerTest, HonorOpenCloseModeFromApps_Issue8661096) {
  TipInputModeManager input_mode_manager(GetGlobalMode());

  // Initialize (Off + Hiragana)
  input_mode_manager.OnInitialize(false, kNativeHiragana);

  // An application calls ImmSetOpenStatus(himc, TRUE)
  auto action = input_mode_manager.OnChangeOpenClose(true);
  EXPECT_EQ(action, TipInputModeManager::kUpdateUI);
  EXPECT_TRUE(input_mode_manager.IsIndicatorVisible());
  EXPECT_TRUE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_TRUE(input_mode_manager.GetTsfOpenClose());
}

TEST(TipInputModeManagerTest, InputScopeOnSetFocus_GitHubIssue826) {
  TipInputModeManager input_mode_manager(GetThreadLocalMode());

  // Initialize (Off + Hiragana)
  input_mode_manager.OnInitialize(false, kNativeHiragana);

  // SetFocus (Off + Hiragana)
  std::vector<InputScope> input_scope_email = {IS_EMAIL_SMTPEMAILADDRESS};
  auto action =
      input_mode_manager.OnSetFocus(false, kNativeHiragana, input_scope_email);
  EXPECT_EQ(action, TipInputModeManager::kDoNothing);
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());
  EXPECT_FALSE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHiragana);

  // On -> (On + Hiragana)
  input_mode_manager.OnReceiveCommand(true, TipInputModeManager::kHiragana,
                                      TipInputModeManager::kHiragana);
  EXPECT_TRUE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_TRUE(input_mode_manager.IsIndicatorVisible());

  // SetFocus again with the same InputScope -> (Off + Hiragana)
  action =
      input_mode_manager.OnSetFocus(true, kNativeHiragana, input_scope_email);
  EXPECT_EQ(action, TipInputModeManager::kUpdateUI);
  EXPECT_TRUE(input_mode_manager.IsIndicatorVisible());
  EXPECT_FALSE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHiragana);
}

TEST(TipInputModeManagerTest, PrivateInputScopeOnSetFocusUpdatesUiOnly) {
  TipInputModeManager input_mode_manager(GetThreadLocalMode());
  input_mode_manager.OnInitialize(true, kNativeHiragana);

  std::vector<InputScope> normal_scopes;
  auto action =
      input_mode_manager.OnSetFocus(true, kNativeHiragana, normal_scopes);
  EXPECT_EQ(action, TipInputModeManager::kDoNothing);
  EXPECT_FALSE(input_mode_manager.IsPrivateInput());
  EXPECT_TRUE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHiragana);
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());

  std::vector<InputScope> private_scopes = {IS_DEFAULT, IS_PRIVATE};
  action =
      input_mode_manager.OnSetFocus(true, kNativeHiragana, private_scopes);
  EXPECT_EQ(action, TipInputModeManager::kUpdateUI);
  EXPECT_TRUE(input_mode_manager.IsPrivateInput());
  EXPECT_TRUE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHiragana);
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());

  action =
      input_mode_manager.OnSetFocus(true, kNativeHiragana, private_scopes);
  EXPECT_EQ(action, TipInputModeManager::kDoNothing);
  EXPECT_TRUE(input_mode_manager.IsPrivateInput());

  action = input_mode_manager.OnSetFocus(true, kNativeHiragana, normal_scopes);
  EXPECT_EQ(action, TipInputModeManager::kUpdateUI);
  EXPECT_FALSE(input_mode_manager.IsPrivateInput());
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());
}

TEST(TipInputModeManagerTest, FailedReadPreservesScopeUntilSuccessOrFocus) {
  TipInputModeManager manager(GetThreadLocalMode());
  manager.OnInitialize(true, kNativeHiragana);
  const std::vector<InputScope> restricted = {IS_PRIVATE};
  const std::vector<InputScope> empty;
  manager.OnSetFocus(true, kNativeHiragana, restricted);
  EXPECT_EQ(manager.OnChangeInputScope(E_FAIL, empty),
            TipInputModeManager::kDoNothing);
  EXPECT_EQ(manager.CachedInputScopesForVeto(), restricted);
  EXPECT_TRUE(manager.IsPrivateInput());
  EXPECT_EQ(manager.OnChangeInputScope(S_OK, empty),
            TipInputModeManager::kUpdateUI);
  EXPECT_TRUE(manager.CachedInputScopesForVeto().empty());
  EXPECT_FALSE(manager.IsPrivateInput());

  const std::vector<InputScope> pin = {IS_NUMERIC_PIN};
  manager.OnChangeInputScope(S_OK, pin);
  manager.OnChangeInputScope(E_FAIL, empty);
  EXPECT_EQ(manager.CachedInputScopesForVeto(), pin);
  manager.OnSetFocus(true, kNativeHiragana, empty);
  EXPECT_TRUE(manager.CachedInputScopesForVeto().empty());
}

TEST(TipInputModeManagerTest, PrivateInputScopeChangeUpdatesUiOnly) {
  TipInputModeManager input_mode_manager(GetThreadLocalMode());
  input_mode_manager.OnInitialize(true, kNativeHiragana);

  std::vector<InputScope> normal_scopes;
  auto action =
      input_mode_manager.OnSetFocus(true, kNativeHiragana, normal_scopes);
  EXPECT_EQ(action, TipInputModeManager::kDoNothing);

  std::vector<InputScope> private_scopes = {IS_PRIVATE};
  action = input_mode_manager.OnChangeInputScope(S_OK, private_scopes);
  EXPECT_EQ(action, TipInputModeManager::kUpdateUI);
  EXPECT_TRUE(input_mode_manager.IsPrivateInput());
  EXPECT_TRUE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHiragana);
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());

  action = input_mode_manager.OnChangeInputScope(S_OK, private_scopes);
  EXPECT_EQ(action, TipInputModeManager::kDoNothing);
  EXPECT_TRUE(input_mode_manager.IsPrivateInput());

  action = input_mode_manager.OnChangeInputScope(S_OK, normal_scopes);
  EXPECT_EQ(action, TipInputModeManager::kUpdateUI);
  EXPECT_FALSE(input_mode_manager.IsPrivateInput());
  EXPECT_TRUE(input_mode_manager.GetEffectiveOpenClose());
  EXPECT_EQ(input_mode_manager.GetEffectiveConversionMode(),
            TipInputModeManager::kHiragana);
  EXPECT_FALSE(input_mode_manager.IsIndicatorVisible());
}

}  // namespace
}  // namespace tsf
}  // namespace win32
}  // namespace mozc

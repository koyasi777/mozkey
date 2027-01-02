// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/fcitx5/bridge.h"

#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/event.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/textformatflags.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputpanel.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "client/client_mock.h"
#include "protocol/commands.pb.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "unix/fcitx5/candidate_compat.h"
#include "unix/fcitx5/menu.h"
#include "unix/fcitx5/surrounding_access.h"

namespace mozc::fcitx5 {
namespace {
using ::testing::_;
using ::testing::NiceMock;
using ::testing::Return;
using Flag = fcitx::CapabilityFlag;
using Cmd = commands::SessionCommand;
using commands::Context;
using commands::KeyEvent;
using commands::Output;

// Uses the real Fcitx focus, input panel, candidate list and event loop.
// Only the IPC endpoint and application are test doubles.
class Field final : public fcitx::InputContext {
 public:
  explicit Field(fcitx::InputContextManager& manager,
                 const std::string& program = {})
      : InputContext(manager, program) {
    created();
    setCapabilityFlags(fcitx::CapabilityFlags(Flag::Preedit) |
                       Flag::SurroundingText);
    focusIn();
  }
  ~Field() override { destroy(); }
  const char* frontend() const override { return "mozkey-test"; }
  void commitStringImpl(const std::string& text) override {
    commits.push_back(text);
  }
  void deleteSurroundingTextImpl(int offset, unsigned int count) override {
    deleted.emplace_back(offset, count);
  }
  void forwardKeyImpl(const fcitx::ForwardKeyEvent&) override {}
  void updatePreeditImpl() override {}
  std::vector<std::string> commits;
  std::vector<std::pair<int, unsigned>> deleted;
};

void Show(Output* output, const std::string& value) {
  output->set_consumed(true);
  auto* preedit = output->mutable_preedit();
  preedit->set_cursor(1);
  auto* segment = preedit->add_segment();
  segment->set_value(value);
  segment->set_value_length(2);
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
}

void Delay(Output* output) {
  Show(output, "かな");
  auto* callback = output->mutable_callback();
  callback->set_delay_millisec(1);
  auto* cmd = callback->mutable_session_command();
  cmd->set_type(Cmd::APPLY_LIVE_CONVERSION);
  cmd->set_live_conversion_generation(747);
  cmd->set_live_conversion_key("かな");
}

class BridgeTest : public ::testing::Test {
 protected:
  bool romaji_key = false;
  bool mode_indicator = true;
  bool on_focus = false;
  bool presenting = false;
  bool preview_reading = false;
  bool preview_usage = true;
  void StartRetained() {
    Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
          false, true);
  }

  void Start(bool jp = true, bool incognito = false,
             config::Config::LinuxCandidateMenuKey menu_key =
                 config::Config::MENU_KEY_ONLY,
             std::optional<uint32_t> pending_dimness = std::nullopt,
             bool panel_over_selection = false,
             bool panel_for_typing = false,
             bool panel_reconversion = false,
             bool reconversion_only = false, bool config_available = true,
             config::Config::PreeditMethod method = config::Config::ROMAN,
             config::Config::LinuxKanaLayout kana_layout =
                 config::Config::LINUX_KANA_AUTO,
             config::Config::YenSignCharacter yen = config::Config::YEN_SIGN) {
    auto client = std::make_unique<NiceMock<client::ClientMock>>();
    mock = client.get();
    ON_CALL(*mock, EnsureConnection()).WillByDefault(Return(true));
    ON_CALL(*mock, GetConfig(_))
        .WillByDefault([=, this](config::Config* config) {
          if (!config_available) return false;
          config->set_preedit_method(method);
          config->set_use_keyboard_to_change_preedit_method(romaji_key);
          config->set_linux_kana_layout(kana_layout);
          config->set_yen_sign_character(yen);
          config->set_use_mode_indicator(mode_indicator);
          if (on_focus) config->set_use_mode_indicator_on_focus(true);
          config->set_presentation_mode(presenting);
          config->set_linux_candidate_menu_key(menu_key);
          config->set_linux_panel_over_selection(panel_over_selection);
          config->set_linux_panel_reconversion(panel_reconversion);
          config->set_linux_reconversion_only(reconversion_only);
          if (panel_for_typing) {
            config->set_linux_preedit_placement(
                config::Config::LINUX_PREEDIT_PANEL);
          }
          config->set_incognito_mode(incognito);
          config->set_linux_show_focused_reading(preview_reading);
          config->set_linux_show_usage_preview(preview_usage);
          config->set_show_live_conversion_ruby_window(true);
          if (pending_dimness) {
            config->set_dim_pending_roman_input(true);
            config->set_pending_roman_dimness_percent(*pending_dimness);
          }
          return true;
        });
    bridge = std::make_shared<Bridge>(*field, loop, std::move(client), 42, jp);
    bridge->SetSurroundingAvailable(true);
  }
  bool Press(fcitx::Key key = fcitx::Key(FcitxKey_a), bool up = false) {
    fcitx::KeyEvent event(field.get(), key, up);
    return bridge->Key(event);
  }
  void Pump(uint64_t delay = 30000) {
    auto stop =
        loop.addTimeEvent(CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + delay,
                          1000, [this](auto*, auto) {
                            loop.exit();
                            return false;
                          });
    loop.exec();
  }
  void CheckPhysicalUndo(bool moved, bool notify, bool selected_first = false);
  void CheckUndoAcrossCursorMove(bool notify);
  void CheckRetainedSelectionResume(bool replaced);
  void CheckResumeAfterFieldChange(bool change_focus, bool success);
  void CheckResumeAfterNewKey(bool success);

  fcitx::InputContextManager manager;
  fcitx::EventLoop loop;
  std::unique_ptr<Field> field = std::make_unique<Field>(manager);
  client::ClientMock* mock = nullptr;
  std::shared_ptr<Bridge> bridge;
};

TEST_F(BridgeTest, PanelForTypingSurvivesUnselectedEcho) {
  field->surroundingText().setText("前日本語後", 4, 4);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.is_private_input());
        Show(out, "かな");
        return true;
      })
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("仮名");
        return true;
      });
  ASSERT_TRUE(Press());
  bridge->SetSurroundingAvailable(true);
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_EQ(field->inputPanel().preedit().toString(), "かな");
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
  EXPECT_EQ(field->commits, std::vector<std::string>{"仮名"});
  EXPECT_TRUE(field->inputPanel().preedit().empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, PrivateInputNeverRoutesToTypingPanel) {
  field->setCapabilityFlags(field->capabilityFlags() | Flag::Sensitive);
  field->surroundingText().setText("前日本語後", 4, 4);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.is_private_input());
        EXPECT_FALSE(ctx.has_preceding_text());
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_TRUE(field->inputPanel().preedit().empty());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
}

TEST_F(BridgeTest, PanelReadingSurvivesEchoAndCommitsOnce) {
  field->surroundingText().setText("前日本語後", 4, 1);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        Show(out, "かな");
        return true;
      })
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("仮名");
        return true;
      });
  ASSERT_TRUE(Press());
  bridge->SetSurroundingAvailable(true);
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_EQ(field->inputPanel().preedit().toString(), "かな");
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
  EXPECT_EQ(field->commits, std::vector<std::string>{"仮名"});
  EXPECT_TRUE(field->inputPanel().preedit().empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, CursorOnlyVetoDoesNotGrantContextAfterReset) {
  field->surroundingText().setText("前日本語後", 1, 4);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, true);
  bridge->SetSurroundingAvailable(false);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_EQ(field->inputPanel().preedit().toString(), "かな");
  bridge->SetSurroundingAvailable(true);
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ReplacedPanelTargetRetiresPendingConversion) {
  field->surroundingText().setText("前日本語後", 1, 4);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Delay(out);
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_EQ(field->inputPanel().preedit().toString(), "かな");
  field->surroundingText().setText("前ひらな後", 1, 4);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->inputPanel().preedit().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, PrivateInputNeverRoutesToSelectionPanel) {
  field->setCapabilityFlags(field->capabilityFlags() | Flag::Sensitive);
  field->surroundingText().setText("前日本語後", 4, 1);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.is_private_input());
        EXPECT_FALSE(ctx.has_preceding_text());
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_TRUE(field->inputPanel().preedit().empty());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
}

TEST_F(BridgeTest, ManualConversionDoesNotChangeVisibleReadingOrMode) {
  Start();
  bool manual = false;
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .Times(3)
      .WillRepeatedly([&](const KeyEvent&, const Context& ctx, Output* out) {
        EXPECT_EQ(ctx.linux_manual_conversion(), manual);
        EXPECT_FALSE(ctx.vertical_writing());
        EXPECT_EQ(ctx.revision(), 42);
        Show(out, "かな");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Left)));
  for (bool next : {true, false}) {
    manual = next;
    bridge->SetManualConversion(manual);
    EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
    ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Left)));
  }
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, WritingDirectionDoesNotRotateKeysOrRestartComposition) {
  Start();
  bool vertical = false;
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .Times(3)
      .WillRepeatedly([&](const KeyEvent& key, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.has_vertical_writing());
        EXPECT_EQ(ctx.vertical_writing(), vertical);
        EXPECT_EQ(ctx.revision(), 42);
        EXPECT_EQ(key.special_key(), KeyEvent::LEFT);
        Show(out, "かな");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Left)));
  for (bool next : {true, false}) {
    vertical = next;
    bridge->SetVerticalWriting(next);
    EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
    ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Left)));
  }
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, DelayedCommandUsesCurrentDirectionWithoutNewPermissions) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const KeyEvent&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.vertical_writing());
        Delay(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& command, const Context& ctx, Output* out) {
        EXPECT_EQ(command.type(), Cmd::APPLY_LIVE_CONVERSION);
        EXPECT_TRUE(ctx.vertical_writing());
        EXPECT_EQ(ctx.revision(), 42);
        EXPECT_FALSE(ctx.has_linux_session_feedback_eligible());
        EXPECT_FALSE(ctx.has_local_lexicon_normal_input());
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        Show(out, "仮名");
        return true;
      });
  ASSERT_TRUE(Press());
  bridge->SetVerticalWriting(true);
  Pump();
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "仮名");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, VerticalWritingPreservesPrivateFieldBoundaries) {
  field->setCapabilityFlags(field->capabilityFlags() | Flag::Sensitive);
  field->surroundingText().setText("前後", 1, 1);
  Start();
  bridge->SetVerticalWriting(true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const KeyEvent&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.vertical_writing());
        EXPECT_TRUE(ctx.is_private_input());
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        EXPECT_FALSE(ctx.local_lexicon_normal_input());
        Show(out, "かな");
        return true;
      });
  EXPECT_TRUE(Press());
}

TEST_F(BridgeTest, AGrantWithoutNotificationCannotExposeCachedSelection) {
  const fcitx::CapabilityFlags initial(Flag::Preedit);
  const auto granted = initial | Flag::SurroundingText;
  field->setCapabilityFlags(initial);
  field->surroundingText().setText("前東京後", 3, 1);
  Start();
  field->setCapabilityFlags(granted);
  bridge->GrantSurrounding();
  ASSERT_TRUE(bridge->valid());
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const KeyEvent&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        EXPECT_FALSE(ctx.local_lexicon_normal_input());
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        Show(out, "あ");
        return true;
      });
  EXPECT_TRUE(Press());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, OnlyOneBridgeCanConsumeANotification) {
  const fcitx::CapabilityFlags initial(Flag::Preedit);
  const auto granted = initial | Flag::SurroundingText;
  field->setCapabilityFlags(initial);
  SurroundingAccess access;
  access.Update(*field, true);
  EXPECT_FALSE(access.Take());
  access.CancelPending();
  field->setCapabilityFlags(granted);
  access.Capabilities(initial, *field, true);
  EXPECT_FALSE(access.Take());
  field->setCapabilityFlags(initial);
  access.Update(*field, true);
  field->setCapabilityFlags(granted);
  access.Capabilities(initial, *field, true);
  EXPECT_TRUE(access.Take());
  EXPECT_FALSE(access.Take());
  access.Update(*field, true);
  EXPECT_TRUE(access.Take());
  EXPECT_FALSE(access.Take());
}

TEST_F(BridgeTest, CursorAfterRegrantCannotReviveAnUnauthorizedBuffer) {
  using Change = SurroundingAccess::Change;
  const fcitx::CapabilityFlags denied(Flag::Preedit);
  const auto granted = denied | Flag::SurroundingText;
  SurroundingAccess access;
  field->setCapabilityFlags(granted);
  field->surroundingText().setText("東京", 2, 0);
  access.Update(*field, true);
  ASSERT_TRUE(access.Take());
  field->setCapabilityFlags(denied);
  ASSERT_EQ(access.Capabilities(granted, *field, true), Change::kReset);
  field->surroundingText().setText("大阪", 2, 0);
  access.Update(*field, true);
  EXPECT_FALSE(access.Take());
  access.Discard();
  field->setCapabilityFlags(granted);
  ASSERT_EQ(access.Capabilities(denied, *field, true), Change::kGrant);
  EXPECT_FALSE(access.Take());
  field->surroundingText().setCursor(0, 2);
  access.Update(*field, true);
  EXPECT_FALSE(access.Take());
  EXPECT_EQ(field->surroundingText().text(), "大阪");

  // An inactive reset does not authorize a later cursor update.
  field->surroundingText().setText("", 0, 0);
  access.Update(*field, false);
  field->surroundingText().setText("京都", 2, 0);
  access.Update(*field, true);
  EXPECT_FALSE(access.Take());
  field->surroundingText().setText("", 0, 0);
  access.Update(*field, true);
  EXPECT_TRUE(access.Take());
  field->surroundingText().setText("京都", 2, 0);
  access.Update(*field, true);
  EXPECT_TRUE(access.Take());
  EXPECT_FALSE(access.Take());
}

TEST_F(BridgeTest, RestrictedBufferRemainsUnavailableAcrossReset) {
  const fcitx::CapabilityFlags granted(Flag::SurroundingText);
  SurroundingAccess access;
  field->setCapabilityFlags(granted | Flag::Sensitive);
  field->surroundingText().setText("東京", 2, 0);
  access.Update(*field, true);
  access.Discard();
  field->setCapabilityFlags(granted);
  field->surroundingText().setCursor(0, 2);
  access.Update(*field, true);
  EXPECT_FALSE(access.Take());
  field->surroundingText().setText("", 0, 0);
  access.Update(*field, true);
  EXPECT_TRUE(access.Take());
}

TEST_F(BridgeTest, ClearedOnRegrantNeedsANewReportForPanelReconversion) {
  const auto normal = field->capabilityFlags();
  const auto restricted = normal | Flag::Sensitive;
  SurroundingAccess access;
  auto& cache = field->surroundingText();
  field->setCapabilityFlags(restricted);
  access.Capabilities(normal, *field, true);
  cache.setText("前大阪後", 1, 3);
  access.Update(*field, true);
  ASSERT_FALSE(access.Take());
  cache.invalidate();
  access.Update(*field, true);
  ASSERT_FALSE(access.Take());

  field->setCapabilityFlags(normal);
  access.Capabilities(restricted, *field, true);
  ASSERT_FALSE(access.Take());
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, true, true);
  bridge->SetSurroundingAvailable(false);
  cache.setText("前仮名後", 3, 1);
  access.Update(*field, true);
  const bool fresh = access.Take();
  ASSERT_TRUE(fresh);
  ASSERT_FALSE(access.Take());
  bridge->SetSurroundingAvailable(fresh);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        EXPECT_TRUE(ctx.suppress_selection_space_fallback());
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& command, auto&, Output* out) {
        EXPECT_EQ(command.type(), Cmd::CONVERT_REVERSE);
        EXPECT_EQ(command.text(), "仮名");
        EXPECT_TRUE(command.reconversion_source_retained());
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_EQ(field->inputPanel().preedit().toString(), "かな");
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EarlierClearCannotAuthorizeALaterRestrictedBuffer) {
  const auto normal = field->capabilityFlags();
  const auto restricted = normal | Flag::Sensitive;
  SurroundingAccess access;
  auto& cache = field->surroundingText();
  field->setCapabilityFlags(restricted);
  access.Capabilities(normal, *field, true);
  cache.setText("", 0, 0);
  access.Update(*field, true);
  cache.setText("前大阪後", 1, 3);
  access.Update(*field, true);
  field->setCapabilityFlags(normal);
  access.Capabilities(restricted, *field, true);
  EXPECT_FALSE(access.Take());
  cache.setCursor(3, 1);
  access.Update(*field, true);
  EXPECT_FALSE(access.Take());
  cache.setText("前東京後", 3, 1);
  access.Update(*field, true);
  EXPECT_FALSE(access.Take());
}

TEST_F(BridgeTest, NativeKanaUsesTheConfiguredMethod) {
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, false, false, true, config::Config::KANA);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const KeyEvent& key, const Context&, Output* out) {
        EXPECT_EQ(key.key_string(), "ょ");
        EXPECT_EQ(key.key_code(), 0x3087u);
        EXPECT_EQ(key.modifier_keys_size(), 0);
        Show(out, "ょ");
        return true;
      });
  const fcitx::Key key(FcitxKey_kana_yo, fcitx::KeyState::Shift);
  EXPECT_TRUE(Press(key));
  EXPECT_FALSE(Press(key, true));
}

TEST_F(BridgeTest, DictionarySuppressionIsLocalToTheHintedToolSession) {
  for (const auto* program : {"mozc_tool", "editor", "mozc_tool-copy", ""}) {
    Field input(manager, program);
    for (bool hint : {true, false}) {
      input.setCapabilityFlags(hint ? fcitx::CapabilityFlags(Flag::Preedit) | Flag::NoSpellCheck
                                    : fcitx::CapabilityFlags(Flag::Preedit));
      auto client = std::make_unique<NiceMock<client::ClientMock>>();
      EXPECT_CALL(*client, set_client_capability(_))
          .WillOnce([&](const commands::Capability& caps) {
            EXPECT_EQ(caps.suppress_live_conversion(),
                      hint && input.program() == "mozc_tool");
            EXPECT_EQ(caps.text_deletion(),
                      commands::Capability::DELETE_PRECEDING_TEXT);
          });
      Bridge session(input, loop, std::move(client), 42, true);
    }
  }
}

TEST_F(BridgeTest, RomajiKeySeparatesReleasesFromPanelActions) {
  romaji_key = true;
  Start();
  const auto toggle = fcitx::Key(FcitxKey_Romaji);
  const auto f = fcitx::Key(FcitxKey_f);
  for (bool kana : {true, false}) {
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([kana](const KeyEvent& key, const Context&, Output* out) {
          EXPECT_EQ(key.key_string(), kana ? "は" : "");
          out->set_consumed(true);
          return true;
        });
    EXPECT_TRUE(Press(toggle));
    EXPECT_FALSE(Press(toggle, true));
    EXPECT_TRUE(Press(f));
    EXPECT_FALSE(Press(f, true));
  }
}

TEST_F(BridgeTest, RomanYenUsesUserPreference) {
  using C = config::Config;
  for (auto yen : {C::BACKSLASH, C::YEN_SIGN}) {
    Start(true, false, C::MENU_KEY_ONLY, std::nullopt, false, false,
          false, false, true, C::ROMAN, C::LINUX_KANA_AUTO, yen);
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .Times(yen == C::BACKSLASH ? 1 : 0)
        .WillRepeatedly([](const KeyEvent& key, const Context&, Output* out) {
          EXPECT_EQ(key.key_code(), '\\');
          out->set_consumed(true);
          return true;
        });
    const auto key = fcitx::Key(FcitxKey_yen, fcitx::KeyStates(), 132);
    EXPECT_EQ(Press(key), yen == C::BACKSLASH);
    EXPECT_FALSE(Press(key, true));
    bridge.reset();
  }
}

TEST_F(BridgeTest, ExplicitKanaLayoutOverridesGroup) {
  const auto check = [&](bool jp, config::Config::LinuxKanaLayout choice,
                         const char* expected) {
    Start(jp, false, config::Config::MENU_KEY_ONLY, std::nullopt, false, false,
          false, false, true, config::Config::KANA, choice);
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([expected](const KeyEvent& key, const Context&, Output* out) {
          EXPECT_EQ(key.key_string(), expected);
          Show(out, expected);
          return true;
        });
    const auto key = fcitx::Key(FcitxKey_bracketleft, fcitx::KeyStates(), 34);
    EXPECT_TRUE(Press(key));
    EXPECT_FALSE(Press(key, true));
    bridge.reset();
  };
  check(false, config::Config::LINUX_KANA_AUTO, "゛");
  check(true, config::Config::LINUX_KANA_US, "゛");
  check(false, config::Config::LINUX_KANA_JP, "゜");
  check(false, config::Config::LINUX_KANA_POSITION_JP, "゛");
  check(true, config::Config::LINUX_KANA_POSITION_US, "゛");
}

TEST_F(BridgeTest, PositionalKanaOnFrenchDigitRow) {
  Start(false, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, false, false, true, config::Config::KANA,
        config::Config::LINUX_KANA_POSITION_JP);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const KeyEvent& key, const Context&, Output* out) {
        EXPECT_EQ(key.key_code(), 0xe9u);
        EXPECT_EQ(key.key_string(), "ふ");
        Show(out, "ふ");
        return true;
      });
  const auto key = fcitx::Key(FcitxKey_eacute, fcitx::KeyStates(), 11);
  EXPECT_TRUE(Press(key));
  EXPECT_FALSE(Press(key, true));
}

TEST_F(BridgeTest, PositionalKanaOnCzechDigitRow) {
  Start(false, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, false, false, true, config::Config::KANA,
        config::Config::LINUX_KANA_POSITION_JP);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const KeyEvent& key, const Context&, Output* out) {
        EXPECT_EQ(key.key_code(), 0x11bu);
        EXPECT_EQ(key.key_string(), "ふ");
        Show(out, "ふ");
        return true;
      });
  const auto key = fcitx::Key(FcitxKey_ecaron, fcitx::KeyStates(), 11);
  EXPECT_TRUE(Press(key));
  EXPECT_FALSE(Press(key, true));
}

TEST_F(BridgeTest, JapaneseKanaUsesXkbPositionsAndResolvedLevels) {
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, false, false, true, config::Config::KANA);
  const auto check = [&](fcitx::Key raw, const char* expected) {
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([=](const KeyEvent& key, const Context&, Output* out) {
          EXPECT_EQ(key.key_string(), expected);
          EXPECT_EQ(key.modifier_keys_size(), 0);
          Show(out, expected);
          return true;
        });
    EXPECT_TRUE(Press(raw));
    EXPECT_FALSE(Press(raw, true));
  };
  check(fcitx::Key(FcitxKey_asciitilde, fcitx::KeyState::Shift, 19), "を");
  check(fcitx::Key(FcitxKey_asciitilde, fcitx::KeyState::Shift, 21), "へ");
  check(fcitx::Key(FcitxKey_backslash, fcitx::KeyStates(), 132), "ー");
  check(fcitx::Key(FcitxKey_backslash, fcitx::KeyStates(), 97), "ろ");
  check(fcitx::Key(static_cast<fcitx::KeySym>(0x0100ff9e)), "゛");
  check(fcitx::Key(static_cast<fcitx::KeySym>(0x010030e7)), "ょ");
  check(fcitx::Key(static_cast<fcitx::KeySym>(0x010030ac)), "が");
  check(fcitx::Key(static_cast<fcitx::KeySym>(0x01003071)), "ぱ");
  check(fcitx::Key(static_cast<fcitx::KeySym>(0x010030f4)), "ゔ");
  check(fcitx::Key(static_cast<fcitx::KeySym>(0x010030f1)), "ゑ");
  check(fcitx::Key(static_cast<fcitx::KeySym>(0x010030f6)), "ゖ");
}

TEST_F(BridgeTest, ApplicationKanaShortcutDoesNotTriggerModifierCommand) {
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, false, false, true, config::Config::KANA);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).Times(0);
  const fcitx::Key alt(FcitxKey_Alt_L);
  const fcitx::Key chord(FcitxKey_kana_A, fcitx::KeyState::Alt);
  EXPECT_FALSE(Press(alt));
  EXPECT_FALSE(Press(chord));
  EXPECT_FALSE(Press(chord, true));
  EXPECT_FALSE(Press(alt, true));
}

TEST_F(BridgeTest, AlternateKeysReachTheSharedKeymapExactlyOnce) {
  Start();
  const auto check = [&](fcitx::Key raw, KeyEvent::SpecialKey special,
                         bool shift) {
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([=](const KeyEvent& key, const Context&, Output* out) {
          EXPECT_EQ(key.special_key(), special);
          EXPECT_EQ(key.modifier_keys_size(), shift ? 1 : 0);
          if (key.modifier_keys_size()) {
            EXPECT_EQ(key.modifier_keys(0), KeyEvent::SHIFT);
          }
          Show(out, "か");
          return true;
        });
    EXPECT_TRUE(Press(raw));
    EXPECT_FALSE(Press(raw, true));
  };
  check(fcitx::Key(FcitxKey_ISO_Left_Tab), KeyEvent::TAB, true);
  check(fcitx::Key(FcitxKey_ISO_Left_Tab, fcitx::KeyState::Shift),
        KeyEvent::TAB, true);
  check(fcitx::Key(FcitxKey_Tab), KeyEvent::TAB, false);
  check(fcitx::Key(FcitxKey_KP_Separator), KeyEvent::COMMA, false);
  check(fcitx::Key(FcitxKey_KP_Decimal), KeyEvent::DECIMAL, false);
  check(fcitx::Key(FcitxKey_KP_Begin), KeyEvent::CLEAR, false);
  check(fcitx::Key(FcitxKey_KP_Enter), KeyEvent::ENTER, false);
  check(fcitx::Key(FcitxKey_KP_F1), KeyEvent::F1, false);
  check(fcitx::Key(FcitxKey_KP_F4), KeyEvent::F4, false);
  check(fcitx::Key(FcitxKey_ISO_Enter), KeyEvent::ENTER, false);
}

TEST_F(BridgeTest, OneConversionActionPerPhysicalSpacePress) {
  Start();
  int calls = 0;
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillRepeatedly([&](const KeyEvent&, const Context&, Output* out) {
        ++calls;
        Show(out, calls == 1 ? "かな" : "仮名");
        if (calls > 1) out->mutable_preedit()->set_highlighted_position(0);
        return true;
      });
  const fcitx::Key space(FcitxKey_space);
  const fcitx::Key repeat(FcitxKey_space, fcitx::KeyState::Repeat);
  ASSERT_TRUE(Press());
  ASSERT_TRUE(Press(space));
  EXPECT_TRUE(Press(repeat));
  EXPECT_TRUE(Press(repeat));
  EXPECT_EQ(calls, 2);
  EXPECT_FALSE(Press(space, true));
  EXPECT_TRUE(Press(space));
  EXPECT_EQ(calls, 3);
  // Even when a release was lost, a fresh press is a distinct action.
  EXPECT_TRUE(Press(space));
  EXPECT_TRUE(Press(repeat));
  EXPECT_EQ(calls, 4);
  EXPECT_FALSE(Press(space, true));
  EXPECT_TRUE(field->commits.empty());
}

TEST_F(BridgeTest, LiteralSpaceAndUnmarkedPreeditKeepRepeat) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .Times(3)
      .WillRepeatedly([](const KeyEvent&, const Context&, Output* out) {
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_space, fcitx::KeyState::Repeat)));
}

TEST_F(BridgeTest, RawKeyReleaseRepeatAndUnicodeCursor) {
  field->surroundingText().setText("猫🐈鳥", 2, 2);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const KeyEvent& key, const Context& ctx, Output* out) {
        EXPECT_EQ(key.key_code(), 'A');
        EXPECT_TRUE(key.activated());
        EXPECT_EQ(ctx.revision(), 42);
        EXPECT_EQ(ctx.preceding_text(), "猫🐈");
        EXPECT_EQ(ctx.following_text(), "鳥");
        EXPECT_TRUE(ctx.local_lexicon_normal_input());
        EXPECT_TRUE(ctx.linux_session_feedback_eligible());
        Show(out, "🐈鳥");
        return true;
      });
  EXPECT_FALSE(Press(fcitx::Key(FcitxKey_space, fcitx::KeyState::Super)));
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_A, fcitx::KeyState::Repeat)));
  EXPECT_EQ(field->inputPanel().clientPreedit().cursor(), 4);
  EXPECT_FALSE(Press(fcitx::Key(FcitxKey_A), true));
}

TEST_F(BridgeTest, CorrectionKeepsFocusAndExcludesPendingRoman) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Show(out, "𠮷田");
        out->set_zenz_live_correction_applied(true);
        auto* last = out->mutable_preedit()->add_segment();
        last->set_annotation(commands::Preedit::Segment::UNDERLINE);
        last->set_is_pending_roman(true);
        last->set_value("k");
        last->set_value_length(1);
        out->mutable_preedit()->set_cursor(3);
        return true;
      });
  ASSERT_TRUE(Press());
  const auto& text = field->inputPanel().clientPreedit();
  EXPECT_EQ(text.toString(), "𠮷田k");
  EXPECT_EQ(text.cursor(), 8);
  EXPECT_TRUE(text.formatAt(0).test(fcitx::TextFormatFlag::Bold));
  EXPECT_TRUE(text.formatAt(0).test(fcitx::TextFormatFlag::HighLight));
  EXPECT_FALSE(text.formatAt(1).test(fcitx::TextFormatFlag::Bold));
  EXPECT_TRUE(text.formatAt(1).test(fcitx::TextFormatFlag::Underline));
  EXPECT_FALSE(text.formatAt(1).test(fcitx::TextFormatFlag::Italic));
}

TEST_F(BridgeTest, OptInMarksOnlyUnresolvedTextOnClientAndPanel) {
  using Format = fcitx::TextFormatFlag;
  for (bool client : {true, false}) {
    field->setCapabilityFlags(client ? Flag::Preedit : Flag::SurroundingText);
    for (uint32_t percent : {0u, 85u}) {
      Start(true, false, config::Config::MENU_KEY_ONLY, percent);
      EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
          .WillOnce([](auto&, auto&, Output* out) {
            Show(out, "𠮷田");
            out->set_zenz_live_correction_applied(true);
            auto* tail = out->mutable_preedit()->add_segment();
            tail->set_annotation(commands::Preedit::Segment::UNDERLINE);
            tail->set_value("k");
            tail->set_value_length(1);
            tail->set_is_pending_roman(true);
            out->mutable_preedit()->set_cursor(3);
            return true;
          });
      ASSERT_TRUE(Press());
      const auto& panel = field->inputPanel();
      const auto& text = client ? panel.clientPreedit() : panel.preedit();
      ASSERT_EQ(text.toString(), "𠮷田k");
      ASSERT_EQ(text.size(), 2);
      EXPECT_EQ(text.cursor(), 8);
      EXPECT_TRUE(text.formatAt(0).test(Format::Bold));
      EXPECT_TRUE(text.formatAt(0).test(Format::HighLight));
      EXPECT_FALSE(text.formatAt(0).test(Format::Italic));
      EXPECT_TRUE(text.formatAt(1).test(Format::Underline));
      EXPECT_FALSE(text.formatAt(1).test(Format::Bold));
      EXPECT_EQ(text.formatAt(1).test(Format::Italic), percent > 0);
      EXPECT_FALSE(text.formatAt(1).test(Format::DontCommit));
      EXPECT_TRUE(field->commits.empty());
      EXPECT_TRUE(field->deleted.empty());
      bridge->Close();
      bridge.reset();
    }
  }
}

TEST_F(BridgeTest, PasswordAndDisabledNeverDispatch) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).Times(0);
  field->setCapabilityFlags(Flag::Password);
  EXPECT_FALSE(Press());
  field->setCapabilityFlags(Flag::Disable);
  EXPECT_FALSE(Press());
}

TEST_F(BridgeTest, SensitiveIsPrivateWithoutContextOrLearningPermission) {
  field->setCapabilityFlags(fcitx::CapabilityFlags(Flag::Sensitive) |
                            Flag::SurroundingText);
  field->surroundingText().setText("合成", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const KeyEvent&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.is_private_input());
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        EXPECT_FALSE(ctx.local_lexicon_normal_input());
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        EXPECT_EQ(ctx.mitsume_context_policy(), Context::MITSUME_BLOCKED);
        Show(out, "かな");
        return true;
      });
  EXPECT_TRUE(Press());
  EXPECT_EQ(field->inputPanel().preedit().toString(), "かな");
}

TEST_F(BridgeTest, StructuredAndRestrictedFieldsDoNotOpenFeedback) {
  const auto normal = fcitx::CapabilityFlags(Flag::Preedit) | Flag::SurroundingText;
  for (Flag purpose : {Flag::Terminal, Flag::Email, Flag::Url, Flag::Sensitive,
                       Flag::Digit, Flag::Number, Flag::Dialable, Flag::Alpha,
                       Flag::Name, Flag::Date, Flag::Time}) {
    SCOPED_TRACE(static_cast<uint64_t>(purpose));
    const auto flags = normal | purpose;
    field->setCapabilityFlags(flags);
    field->surroundingText().setText("合成", 1, 1);
    Start();
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([flags](auto&, const Context& ctx, Output* out) {
          EXPECT_FALSE(ctx.linux_session_feedback_eligible());
          if (!SurroundingAccess::MayRead(flags)) {
            EXPECT_FALSE(ctx.has_preceding_text());
            EXPECT_FALSE(ctx.has_following_text());
          }
          Show(out, "かな");
          return true;
        });
    EXPECT_TRUE(Press());
    SurroundingAccess access;
    EXPECT_EQ(access.Capabilities(normal, *field, true),
              SurroundingAccess::Change::kReset);
  }
}

TEST_F(BridgeTest, FeedbackRequiresAnAuthorizedSnapshotAndIsKeyOnly) {
  field->surroundingText().setText("", 0, 0);
  Start();
  bridge->SetSurroundingAvailable(false);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        Show(out, "かな");
        return true;
      })
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.linux_session_feedback_eligible());
        EXPECT_FALSE(ctx.has_suppress_selection_space_fallback());
        Show(out, "かな");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const Context& ctx, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::SWITCH_COMPOSITION_MODE);
        EXPECT_FALSE(ctx.has_linux_session_feedback_eligible());
        out->set_consumed(true);
        return true;
      });
  EXPECT_TRUE(Press());
  bridge->SetSurroundingAvailable(true);
  EXPECT_TRUE(Press());
  bridge->SwitchMode(commands::FULL_KATAKANA);
}

TEST_F(BridgeTest, DelayedCommandPreservesPayloadAndRevision) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Delay(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const Context& ctx, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::APPLY_LIVE_CONVERSION);
        EXPECT_EQ(cmd.live_conversion_generation(), 747);
        EXPECT_FALSE(ctx.has_linux_session_feedback_eligible());
        EXPECT_EQ(cmd.live_conversion_key(), "かな");
        EXPECT_EQ(ctx.revision(), 42);
        EXPECT_FALSE(ctx.has_preceding_text());
        Show(out, "仮名");
        return true;
      });
  ASSERT_TRUE(Press());
  Pump();
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "仮名");
}

TEST_F(BridgeTest, KeySupersedesTimer) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Delay(out);
        return true;
      })
      .WillOnce([](auto&, auto&, Output* out) {
        Show(out, "かな");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  ASSERT_TRUE(Press());
  Pump();
}

TEST_F(BridgeTest, DestructionInvalidatesTimer) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Delay(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field.reset();
  Pump();
}

TEST_F(BridgeTest, FocusLossInvalidatesTimer) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Delay(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field->focusOut();
  Pump();
}

TEST_F(BridgeTest, ClickMapsSignedIdAndRejectsOldOrForeignPage) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Show(out, "かな");
        auto* page = out->mutable_candidate_window();
        page->set_position(0);
        page->set_size(10);
        page->set_focused_index(7);
        auto* candidate = page->add_candidate();
        candidate->set_index(7);
        candidate->set_id(-5);
        candidate->set_value("カナ");
        candidate->mutable_annotation()->set_shortcut("8");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& command, auto&, Output* out) {
        EXPECT_EQ(command.type(), Cmd::SELECT_CANDIDATE);
        EXPECT_EQ(command.id(), -5);
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("カナ");
        return true;
      });
  ASSERT_TRUE(Press());
  auto page = field->inputPanel().candidateList();
  ASSERT_TRUE(page);
  EXPECT_EQ(page->cursorIndex(), 0);
  EXPECT_TRUE(page->toPageable()->hasNext());
  Field other(manager);
  page->candidate(0).select(&other);
  EXPECT_TRUE(field->commits.empty());
  page->candidate(0).select(field.get());
  page->candidate(0).select(field.get());
  EXPECT_EQ(field->commits, std::vector<std::string>({"カナ"}));
}

TEST_F(BridgeTest, AbandonedSelectionWaitsWithoutRetryOrStaleGrant) {
  field->surroundingText().setText("前仮名後", 1, 3);
  StartRetained();
  ON_CALL(*mock, IsRetiringSession()).WillByDefault(Return(true));
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      })
      .WillOnce(Return(false))  // still retiring, protect selected text
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.preceding_text().empty());
        EXPECT_TRUE(ctx.following_text().empty());
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output*) {
        EXPECT_EQ(cmd.type(), Cmd::CONVERT_REVERSE);
        return false;
      });
  for (int i = 0; i < 3; ++i) {
    EXPECT_TRUE(Press(fcitx::Key(FcitxKey_space)));
    ASSERT_TRUE(bridge->valid());
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, PartialKanaDoesNotReconvertOrInsertFallback) {
  field->surroundingText().setText("前か\u3099後", 2, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.local_lexicon_normal_input());
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_TRUE(ctx.suppress_selection_space_fallback());
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ModifierSideReachesTheSharedKeymap) {
  using K = commands::KeyEvent;
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const K& key, auto&, Output* out) {
        int mask = 0;
        for (const auto mod : key.modifier_keys()) mask |= mod;
        EXPECT_EQ(mask, K::CTRL | K::RIGHT_CTRL);
        EXPECT_EQ(key.key_code(), 'k');
        out->set_consumed(true);
        return true;
      });
  EXPECT_FALSE(Press(fcitx::Key(FcitxKey_Control_R)));
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_k, fcitx::KeyState::Ctrl)));
  EXPECT_FALSE(Press(fcitx::Key(FcitxKey_Control_R), true));
}

TEST_F(BridgeTest, AltSideReachesTheSharedKeymap) {
  using K = commands::KeyEvent;
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const K& key, auto&, Output* out) {
        int mask = 0;
        for (const auto mod : key.modifier_keys()) mask |= mod;
        EXPECT_EQ(mask, K::ALT | K::RIGHT_ALT);
        EXPECT_EQ(key.key_code(), 'k');
        out->set_consumed(true);
        return true;
      });
  EXPECT_FALSE(Press(fcitx::Key(FcitxKey_Alt_R)));
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_k, fcitx::KeyState::Alt)));
  EXPECT_FALSE(Press(fcitx::Key(FcitxKey_Alt_R), true));
}

TEST_F(BridgeTest, NoPanelNeverSubmitsOrDeletesSelection) {
  field->surroundingText().setText("前仮名後", 1, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.local_lexicon_normal_input());
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        EXPECT_TRUE(ctx.suppress_selection_space_fallback());
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value(" ");
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_TRUE(field->inputPanel().preedit().empty());
  EXPECT_FALSE(field->inputPanel().auxUp().empty());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
  EXPECT_TRUE(field->inputPanel().auxUp().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ProfilePrivacyWithholdsTextAndKeepsSelectionVeto) {
  for (bool loaded : {true, false}) {
    Start(true, loaded, config::Config::MENU_KEY_ONLY, std::nullopt, false,
          false, true, false, loaded);
    EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
    for (unsigned anchor : {1u, 3u}) {
      field->surroundingText().setText("前仮名後", 1, anchor);
      bridge->SetSurroundingAvailable(true);
      EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
          .WillOnce([anchor](const auto&, const Context& ctx, Output* out) {
            EXPECT_TRUE(ctx.is_private_input());
            EXPECT_FALSE(ctx.has_preceding_text());
            EXPECT_FALSE(ctx.has_following_text());
            EXPECT_FALSE(ctx.local_lexicon_normal_input());
            EXPECT_FALSE(ctx.linux_session_feedback_eligible());
            EXPECT_EQ(ctx.mitsume_context_policy(), Context::MITSUME_BLOCKED);
            EXPECT_EQ(ctx.suppress_selection_space_fallback(), anchor != 1);
            out->set_consumed(true);
            if (anchor != 1) {
              out->mutable_callback()->mutable_session_command()->set_type(
                  Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
            }
            return true;
          });
      ASSERT_TRUE(Press());
    }
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, InvalidReportKeepsVetoUntilNewCaret) {
  field->surroundingText().setText("前仮名後", 1, 3);
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  field->surroundingText().invalidate();
  bridge->SetSurroundingAvailable(true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.suppress_selection_space_fallback());
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value(" ");
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      })
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.suppress_selection_space_fallback());
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value(" ");
        return true;
      });
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_TRUE(field->commits.empty());
  field->surroundingText().setText("前仮名後", 3, 3);
  bridge->SetSurroundingAvailable(true);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_EQ(field->commits, std::vector<std::string>{" "});
}

TEST_F(BridgeTest, PanelRefusalConsumesConfirmationWithoutEdit) {
  field->surroundingText().setText("前仮名後", 1, 3);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto& cmd, auto&, Output* out) {
        EXPECT_TRUE(cmd.reconversion_source_retained());
        out->set_consumed(true);
        return true;
      });
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  ASSERT_FALSE(field->inputPanel().auxUp().empty());
  // Neither a repeated selection nor an unconfirmed collapse is an
  // acknowledgment. Enter must not replace the selection with a newline.
  bridge->SetSurroundingAvailable(true);
  EXPECT_FALSE(field->inputPanel().auxUp().empty());
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_F7)));
  bridge->SetSurroundingAvailable(false);
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
  EXPECT_TRUE(field->inputPanel().auxUp().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ExplicitPanelReverseKeepsConfirmationWithoutPermission) {
  for (bool sensitive : {false, true}) {
    auto flags = fcitx::CapabilityFlags(Flag::Preedit);
    if (sensitive) flags |= Flag::Sensitive;
    field->setCapabilityFlags(flags);
    Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
          false, true, false);
    EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](const auto&, const Context& ctx, Output* out) {
          EXPECT_FALSE(ctx.has_suppress_selection_space_fallback());
          EXPECT_FALSE(ctx.has_preceding_text());
          EXPECT_FALSE(ctx.has_following_text());
          out->set_consumed(true);
          out->mutable_callback()->mutable_session_command()->set_type(
              Cmd::CONVERT_REVERSE);
          return true;
        });
    ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Henkan)));
    ASSERT_FALSE(field->inputPanel().auxUp().empty());
    EXPECT_TRUE(Press(fcitx::Key(FcitxKey_space)));
    EXPECT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
    EXPECT_TRUE(field->inputPanel().auxUp().empty());
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, OnlySameFieldPrivacyTransitionsCanKeepConfirmation) {
  using Access = SurroundingAccess;
  const auto normal = fcitx::CapabilityFlags(Flag::SurroundingText);
  const auto sensitive = normal | Flag::Sensitive;
  const auto hidden = fcitx::CapabilityFlags(Flag::Sensitive);
  EXPECT_TRUE(Access::PrivacyTransition(normal, sensitive));
  EXPECT_TRUE(Access::PrivacyTransition(sensitive, normal));
  EXPECT_TRUE(Access::PrivacyTransition(normal, hidden | Flag::NoSpellCheck));
  EXPECT_FALSE(Access::PrivacyTransition(normal, normal));
  EXPECT_FALSE(Access::PrivacyTransition(normal, normal | Flag::SpellCheck));
  EXPECT_FALSE(Access::PrivacyTransition(normal, sensitive | Flag::Preedit));
  for (Flag type : {Flag::Password, Flag::Disable, Flag::Digit, Flag::Terminal,
                    Flag::Url, Flag::Email, Flag::Name}) {
    EXPECT_FALSE(Access::PrivacyTransition(normal, sensitive | type));
    EXPECT_FALSE(Access::PrivacyTransition(normal | type, sensitive | type));
  }
}

TEST_F(BridgeTest, InterruptedNoticeKeepsNoReadingOrEditingPermission) {
  field->setCapabilityFlags(field->capabilityFlags() | Flag::Sensitive);
  field->surroundingText().setText("前仮名後", 1, 3);
  // Even a lost profile connection must not allow Enter to replace the
  // selection. No old request, profile or candidate may be restored.
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, false, false, /*config_available=*/false);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_FALSE(bridge->OwnsReconversionConfirmation());
  bridge->RestoreReconversionNotice();
  ASSERT_TRUE(bridge->OwnsReconversionConfirmation());
  EXPECT_TRUE(field->inputPanel().preedit().empty());
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_F7)));
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
  EXPECT_FALSE(bridge->OwnsReconversionConfirmation());
  EXPECT_TRUE(field->inputPanel().auxUp().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, OnlyFreshCaretReleasesInterruptedNoticeBeforeEnter) {
  field->surroundingText().setText("前仮名後", 1, 3);
  Start();
  bridge->RestoreReconversionNotice();
  field->surroundingText().setCursor(3, 3);
  bridge->SetSurroundingAvailable(false);
  EXPECT_TRUE(bridge->OwnsReconversionConfirmation());
  bridge->SetSurroundingAvailable(true);
  EXPECT_FALSE(bridge->OwnsReconversionConfirmation());
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(false);
        return true;
      });
  EXPECT_FALSE(Press(fcitx::Key(FcitxKey_Return)));
}

TEST_F(BridgeTest, PrivatePanelRefusalRetainsConfirmation) {
  field->setCapabilityFlags(fcitx::CapabilityFlags(Flag::Sensitive) |
                            Flag::SurroundingText);
  field->surroundingText().setText("前日本語後", 4, 1);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, true, true);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const auto&, const commands::Context& ctx,
                   commands::Output* out) {
        EXPECT_TRUE(ctx.suppress_selection_space_fallback());
        EXPECT_TRUE(ctx.is_private_input());
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        out->set_consumed(true);
        // Even a server that returns its old fallback cannot write it.
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        out->mutable_callback()->mutable_session_command()->set_type(
            commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_FALSE(field->inputPanel().auxUp().empty());
  EXPECT_TRUE(bridge->OwnsReconversionConfirmation());
  // Neither a repeated selection nor an unconfirmed collapse is an
  // acknowledgment. Enter must not replace the selection with a newline.
  bridge->SetSurroundingAvailable(true);
  EXPECT_FALSE(field->inputPanel().auxUp().empty());
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_F7)));
  bridge->SetSurroundingAvailable(false);
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
  EXPECT_TRUE(field->inputPanel().auxUp().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ReconversionOnlyVetoesUnreportedSelection) {
  field->surroundingText().setText("前日本語後", 4, 4);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, true, true);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const auto&, const commands::Context& ctx,
                   commands::Output* out) {
        EXPECT_TRUE(ctx.suppress_selection_space_fallback());
        out->set_consumed(true);
        // Even a server that returns its old fallback cannot write it.
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        out->mutable_callback()->mutable_session_command()->set_type(
            commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_FALSE(field->inputPanel().auxUp().empty());
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
  EXPECT_TRUE(field->inputPanel().auxUp().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, UnavailablePanelDismissesWithoutEditing) {
  field->surroundingText().setText("前日本語後", 4, 1);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, true);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .Times(2)
      .WillRepeatedly([](const auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        EXPECT_TRUE(ctx.suppress_selection_space_fallback());
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  for (bool new_target : {false, true}) {
    bridge->SetSurroundingAvailable(false);
    ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
    const auto message = field->inputPanel().auxUp().toString();
    EXPECT_FALSE(message.empty());
    EXPECT_EQ(message.find("日本語"), std::string::npos);
    EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
    if (new_target) {
      field->surroundingText().setText("別の場所", 0, 0);
      bridge->SetSurroundingAvailable(true);
    } else {
      EXPECT_TRUE(Press(fcitx::Key(FcitxKey_F7)));
      EXPECT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
    }
    EXPECT_TRUE(field->inputPanel().auxUp().empty());
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, RetainedConfirmationNeverFallsThroughOnSessionLoss) {
  for (bool sent : {true, false}) {
    for (auto symbol : {FcitxKey_Return, FcitxKey_KP_Enter, FcitxKey_F7,
                        FcitxKey_space, FcitxKey_Escape}) {
      SCOPED_TRACE(symbol);
      field->surroundingText().setText("前仮名後", 1, 3);
      Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
            false, true);
      EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
          .WillOnce([](auto&, auto&, Output* out) {
            out->set_consumed(true);
            out->mutable_callback()->mutable_session_command()->set_type(
                Cmd::CONVERT_REVERSE);
            return true;
          })
          .WillOnce([](auto&, auto&, Output* out) {
            Show(out, "カナ");
            return true;
          })
          .WillOnce([sent](auto&, auto&, Output* out) {
            // A lost conversion can leave a connected server. Even a
            // contradictory result may not edit the retained selection.
            out->set_consumed(false);
            out->mutable_result()->set_type(commands::Result::STRING);
            out->mutable_result()->set_value("誤");
            return sent;
          });
      EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
          .WillOnce([](const Cmd& command, auto&, Output* out) {
            EXPECT_TRUE(command.reconversion_source_retained());
            Show(out, "かな");
            return true;
          });
      ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Henkan)));
      ASSERT_TRUE(Press(fcitx::Key(FcitxKey_F7)));
      EXPECT_EQ(field->inputPanel().preedit().toString(), "カナ");
      EXPECT_TRUE(bridge->OwnsReconversionConfirmation());
      EXPECT_TRUE(Press(fcitx::Key(symbol)));
      EXPECT_FALSE(bridge->valid());
      EXPECT_TRUE(field->inputPanel().preedit().empty());
      EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
      EXPECT_TRUE(field->deleted.empty());
      EXPECT_TRUE(field->commits.empty());
      field->commits.clear();
    }
  }
}

TEST_F(BridgeTest, OrdinarySelectionPanelDoesNotClaimUnconsumedEnter) {
  field->surroundingText().setText("前仮名後", 1, 3);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, true,
        false, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Show(out, "かな");
        return true;
      })
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(false);
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_EQ(field->inputPanel().preedit().toString(), "かな");
  EXPECT_FALSE(bridge->OwnsReconversionConfirmation());
  EXPECT_FALSE(Press(fcitx::Key(FcitxKey_Return)));
  EXPECT_TRUE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, PanelReconversionDoesNotDeleteAndRetiresOnChange) {
  field->surroundingText().setText("前仮名後", 1, 3);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.local_lexicon_normal_input());
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        EXPECT_TRUE(ctx.suppress_selection_space_fallback());
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value(" ");
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& command, auto&, Output* out) {
        EXPECT_EQ(command.type(), Cmd::CONVERT_REVERSE);
        EXPECT_EQ(command.text(), "仮名");
        EXPECT_TRUE(command.reconversion_source_retained());
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_EQ(field->inputPanel().preedit().toString(), "かな");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  bridge->SetSurroundingAvailable(true);
  EXPECT_EQ(field->inputPanel().preedit().toString(), "かな");
  field->surroundingText().setText("前同長後", 1, 3);
  bridge->SetSurroundingAvailable(true);
  EXPECT_TRUE(field->inputPanel().preedit().empty());
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_TRUE(field->commits.empty());
}

TEST_F(BridgeTest, RetiredPanelConfirmsOnceOnlyForASelection) {
  for (bool selected : {true, false}) {
    SCOPED_TRACE(selected);
    field->surroundingText().setText("前東京後", 3, 1);
    Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
          false, true);
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          out->set_consumed(true);
          out->mutable_callback()->mutable_session_command()->set_type(
              Cmd::CONVERT_REVERSE);
          return true;
        });
    EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
        .WillOnce([](const Cmd& cmd, auto&, Output* out) {
          EXPECT_TRUE(cmd.reconversion_source_retained());
          Show(out, "かな");
          return true;
        });
    ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Henkan)));
    ASSERT_TRUE(bridge->OwnsReconversionConfirmation());
    field->surroundingText().setText("前仮名後", 3, selected ? 1 : 3);
    bridge->SetSurroundingAvailable(true);
    ASSERT_FALSE(bridge->valid());
    const bool restore = bridge->OwnsReconversionConfirmation();
    EXPECT_EQ(restore, selected);
    EXPECT_TRUE(field->inputPanel().preedit().empty());
    Start();
    if (restore) bridge->RestoreReconversionNotice();
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          out->set_consumed(false);
          return true;
        });
    if (selected) {
      EXPECT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
    }
    EXPECT_FALSE(Press(fcitx::Key(FcitxKey_Return)));
    EXPECT_TRUE(field->inputPanel().auxUp().empty());
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, RetiredPanelRejectsConfirmationBeforeServerCommit) {
  field->surroundingText().setText("前東京後", 1, 3);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_TRUE(cmd.reconversion_source_retained());
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Henkan)));
  field->surroundingText().setText("前東京末", 1, 3);  // No notification yet.
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
  EXPECT_FALSE(bridge->valid());
  EXPECT_FALSE(bridge->OwnsReconversionConfirmation());
  EXPECT_TRUE(field->inputPanel().preedit().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, RetiredPanelRefusalAllowsOrdinaryKeyImmediately) {
  field->surroundingText().setText("前東京後", 1, 3);
  Start();
  bridge->RestoreReconversionNotice();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const KeyEvent& key, auto&, Output* out) {
        EXPECT_EQ(key.key_code(), 'a');
        Show(out, "かな");
        return true;
      });
  EXPECT_TRUE(Press());
  EXPECT_FALSE(bridge->OwnsReconversionConfirmation());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

void BridgeTest::CheckRetainedSelectionResume(bool replaced) {
  field->surroundingText().setText("前仮名後", 1, 3);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_TRUE(cmd.reconversion_source_retained());
        EXPECT_EQ(cmd.text(), "仮名");
        Show(out, "かな");
        out->set_command_sequence_resume_generation(34);
        return true;
      });
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Henkan)));
  if (replaced) {
    field->surroundingText().setText("前東京後", 1, 3);
    EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  } else {
    EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
        .WillOnce([](const Cmd& cmd, const Context& ctx, Output* out) {
          EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
          EXPECT_EQ(cmd.command_sequence_generation(), 34);
          EXPECT_TRUE(ctx.suppress_selection_space_fallback());
          EXPECT_FALSE(ctx.has_preceding_text());
          EXPECT_FALSE(ctx.has_following_text());
          Show(out, "カナ");
          return true;
        });
  }
  Pump();
  EXPECT_EQ(field->inputPanel().preedit().toString(), replaced ? "" : "カナ");
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, RetainedSelectionResumesTheVerifiedRange) {
  CheckRetainedSelectionResume(/*replaced=*/false);
}

TEST_F(BridgeTest, RetainedSelectionRejectsTheReplacedRange) {
  CheckRetainedSelectionResume(/*replaced=*/true);
}

TEST_F(BridgeTest, TypingPanelCannotAuthorizeReconversion) {
  field->surroundingText().setText("前仮名後", 1, 3);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.local_lexicon_normal_input());
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        EXPECT_TRUE(ctx.suppress_selection_space_fallback());
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value(" ");
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_TRUE(field->inputPanel().preedit().empty());
  EXPECT_FALSE(field->inputPanel().auxUp().empty());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
  EXPECT_TRUE(field->inputPanel().auxUp().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, UnsafeReverseReplyPreservesOriginal) {
  field->surroundingText().setText("前仮名後", 1, 3);
  StartRetained();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.text(), "仮名");
        Show(out, "仮\uFFFC");
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, RefusalDoesNotRetireSessionOrConsumeSelection) {
  field->surroundingText().setText("前仮名後", 1, 3);
  StartRetained();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .Times(2)
      .WillRepeatedly([](auto&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.suppress_selection_space_fallback());
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& command, auto&, Output* out) {
        EXPECT_EQ(command.type(), Cmd::CONVERT_REVERSE);
        out->set_consumed(true);
        return true;
      })
      .WillOnce([](const Cmd& command, auto&, Output* out) {
        EXPECT_EQ(command.text(), "仮名");
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  ASSERT_TRUE(bridge->valid());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Escape)));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_EQ(field->inputPanel().preedit().toString(), "かな");
}

TEST_F(BridgeTest, NoPreeditNoSelectionDeletion) {
  field->surroundingText().setText("仮名", 2, 0);
  StartRetained();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).WillOnce(Return(true));
  ASSERT_TRUE(Press());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

void Offer(Output* out) {
  Show(out, "かな");
  out->set_live_conversion(true);
  auto* page = out->mutable_candidate_window();
  page->set_position(0);
  page->set_focused_index(0);
  page->set_size(1);
  page->set_pin_reading("かな");
  auto* word = page->add_candidate();
  word->set_index(0);
  word->set_id(42);
  word->set_value("仮名");
  word->set_pin_eligible(true);
  word->mutable_annotation()->set_display_value("表示");
  word->mutable_annotation()->set_deletable(true);
}

void OfferPassiveSuggestion(Output* out, uint64_t generation = 81) {
  Show(out, "かな");
  auto* window = out->mutable_candidate_window();
  window->set_category(commands::SUGGESTION);
  window->set_position(0);
  window->set_candidate_page_generation(generation);
  window->set_size(2);
  for (int i = 0; i < 2; ++i) {
    auto* item = window->add_candidate();
    item->set_index(i);
    item->set_id(42 + i);
    item->set_value(i ? "仮名遣い" : "仮名");
  }
}

// On old hosts exercise the local callbacks without claiming native
// cursor registration. On current hosts these are Fcitx's own accessors.
compat::List* Capabilities(const std::shared_ptr<fcitx::CandidateList>& list) {
  return dynamic_cast<compat::List*>(list.get());
}

int SubmitHandle(const std::shared_ptr<fcitx::CandidateList>& list, int row) {
  if (!list || !compat::ActionsFor(*list) || list->size() <= row) return 0;
  const auto& word = list->candidate(row);
  auto* actions = compat::ActionsFor(*list);
  for (const auto& action : actions->candidateActions(word)) {
    if (action.text() == (UseJapaneseMenu() ? "このサジェストを確定"
                                             : "Commit suggestion")) {
      EXPECT_TRUE(actions->hasAction(word));
      return action.id();
    }
  }
  return 0;
}

TEST_F(BridgeTest, CandidateDescriptionIsDisplayOnly) {
  field->surroundingText().setText("前後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferPassiveSuggestion(out, 81);
        out->mutable_candidate_window()->mutable_candidate(0)
            ->mutable_annotation()->set_description("説明");
        return true;
      });
  ASSERT_TRUE(Press());
  const auto list = field->inputPanel().candidateList();
  ASSERT_TRUE(list && list->size() == 2);
  const auto& word = list->candidate(0);
#if __has_include(<fcitx/candidateaction.h>)
  EXPECT_EQ(word.text().toString(), "仮名");
  EXPECT_EQ(word.comment().toString(), "説明");
  EXPECT_EQ(compat::ActionsFor(*list), list->toActionable());
#else
  EXPECT_EQ(word.text().toString(), "仮名  説明");
#endif
  EXPECT_GT(SubmitHandle(list, 0), 0);
}

TEST_F(BridgeTest, PassiveSuggestionNativeSubmitIsBoundToWordAndPage) {
  field->surroundingText().setText("前後", 1, 1);
  Start();
  uint64_t page = 81;
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillRepeatedly([&](auto&, auto&, Output* out) {
        OfferPassiveSuggestion(out, page++);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto old = panel.candidateList();
  const int previous = SubmitHandle(old, 1);
  ASSERT_GT(previous, 0);
  ASSERT_TRUE(Press());
  const auto list = panel.candidateList();
  const int id = SubmitHandle(list, 1);
  ASSERT_GT(id, 0);
  EXPECT_NE(previous, id);
  EXPECT_EQ(id, SubmitHandle(list, 1));
  const auto& word = list->candidate(1);
  auto* actions = compat::ActionsFor(*list);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  compat::ActionsFor(*old)->triggerAction(old->candidate(1), previous);
  actions->triggerAction(word, previous);
  actions->triggerAction(list->candidate(0), id);
  actions->triggerAction(word, Cmd::SUBMIT_CANDIDATE);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([&](const Cmd& cmd, const Context& ctx, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::SUBMIT_CANDIDATE);
        EXPECT_EQ(cmd.id(), 43);
        EXPECT_EQ(cmd.candidate_page_generation(), 82);
        EXPECT_FALSE(cmd.has_text());
        EXPECT_TRUE(ctx.has_revision());
        EXPECT_EQ(ctx.revision(), 42);
        EXPECT_TRUE(ctx.has_is_private_input());
        EXPECT_FALSE(ctx.is_private_input());
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        // A panel may be re-entered before the server replies.
        actions->triggerAction(word, id);
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("仮名遣い");
        return true;
      });
  actions->triggerAction(word, id);
  actions->triggerAction(word, id);
  EXPECT_EQ(field->commits, std::vector<std::string>({"仮名遣い"}));
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_TRUE(panel.clientPreedit().empty());
  EXPECT_FALSE(panel.candidateList());
}

TEST_F(BridgeTest, PassiveSuggestionPlainSelectDoesNotSubmit) {
  field->surroundingText().setText("前後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferPassiveSuggestion(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::SELECT_CANDIDATE);
        EXPECT_FALSE(cmd.has_candidate_page_generation());
        Show(out, "仮名");
        return true;
      });
  ASSERT_TRUE(Press());
  const auto list = field->inputPanel().candidateList();
  ASSERT_TRUE(list);
  list->candidate(0).select(field.get());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "仮名");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, PassiveSuggestionSubmitRequiresPublicBoundCaretAndPage) {
  const auto normal = field->capabilityFlags();
  enum Case { kNoEpoch, kFocused, kConversion, kSelection, kNoDocument,
              kNoGrant, kPrivate, kIncognito, kPresenting, kTyped, kNoPreedit };
  for (Case c : {kNoEpoch, kFocused, kConversion, kSelection, kNoDocument,
                 kNoGrant, kPrivate, kIncognito, kPresenting, kTyped,
                 kNoPreedit}) {
    SCOPED_TRACE(c);
    field->setCapabilityFlags(c == kPrivate ? normal | Flag::Sensitive
                              : c == kTyped ? normal | Flag::Name : normal);
    field->surroundingText().setText("前後", 1, c == kSelection ? 0 : 1);
    if (c == kNoDocument) field->surroundingText().invalidate();
    presenting = c == kPresenting;
    Start(true, c == kIncognito);
    if (c == kNoGrant) bridge->SetSurroundingAvailable(false);
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([&](auto&, auto&, Output* out) {
          OfferPassiveSuggestion(out, c == kNoEpoch ? 0 : 81);
          auto* window = out->mutable_candidate_window();
          if (c == kFocused) window->set_focused_index(0);
          if (c == kConversion) window->set_category(commands::CONVERSION);
          if (c == kNoPreedit) out->clear_preedit();
          return true;
        });
    ASSERT_TRUE(Press());
    const auto list = field->inputPanel().candidateList();
    ASSERT_TRUE(list);
    EXPECT_EQ(SubmitHandle(list, 0), 0);
    EXPECT_EQ(SubmitHandle(list, 1), 0);
  }
}

TEST_F(BridgeTest, PassiveSuggestionRejectKeepsPreeditWithoutRetry) {
  field->surroundingText().setText("前後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferPassiveSuggestion(out);
        return true;
      });
  ASSERT_TRUE(Press());
  const auto list = field->inputPanel().candidateList();
  const int id = SubmitHandle(list, 0);
  ASSERT_GT(id, 0);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(false);
        return true;
      });
  compat::ActionsFor(*list)->triggerAction(list->candidate(0), id);
  EXPECT_EQ(SubmitHandle(list, 0), 0);
  compat::ActionsFor(*list)->triggerAction(list->candidate(0), id);
  EXPECT_TRUE(bridge->valid());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
  EXPECT_FALSE(field->inputPanel().candidateList());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, PassiveSuggestionSubmitRechecksBeforeSending) {
  const auto normal = field->capabilityFlags();
  enum Case { kSelection, kRevoked, kNewText, kChangedPurpose, kSensitive };
  for (Case c : {kSelection, kRevoked, kNewText, kChangedPurpose, kSensitive}) {
    SCOPED_TRACE(c);
    field->setCapabilityFlags(normal);
    field->surroundingText().setText("前後", 1, 1);
    Start();
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          OfferPassiveSuggestion(out);
          return true;
        });
    ASSERT_TRUE(Press());
    const auto list = field->inputPanel().candidateList();
    const int id = SubmitHandle(list, 0);
    ASSERT_GT(id, 0);
    EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
    if (c == kSelection) field->surroundingText().setCursor(1, 0);
    if (c == kRevoked) bridge->SetSurroundingAvailable(false);
    if (c == kNewText) field->surroundingText().setText("別文", 1, 1);
    if (c == kChangedPurpose) field->setCapabilityFlags(normal | Flag::Name);
    if (c == kSensitive) field->setCapabilityFlags(normal | Flag::Sensitive);
    compat::ActionsFor(*list)->triggerAction(list->candidate(0), id);
    EXPECT_EQ(SubmitHandle(list, 0), 0);
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, PassiveSuggestionCommitRechecksTargetAndReply) {
  enum Case { kNewSelection, kChangedBack, kUnconsumed, kDelete, kCallback };
  for (Case c : {kNewSelection, kChangedBack, kUnconsumed, kDelete, kCallback}) {
    SCOPED_TRACE(c);
    field->surroundingText().setText("前後", 1, 1);
    Start();
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          OfferPassiveSuggestion(out);
          return true;
        });
    ASSERT_TRUE(Press());
    const auto list = field->inputPanel().candidateList();
    const int id = SubmitHandle(list, 0);
    ASSERT_GT(id, 0);
    EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
        .WillOnce([&](auto&, auto&, Output* out) {
          if (c == kNewSelection || c == kChangedBack) {
            field->surroundingText().setCursor(0, 1);
            if (c == kChangedBack) {
              bridge->SetSurroundingAvailable(true);
              field->surroundingText().setCursor(1, 1);
              bridge->SetSurroundingAvailable(true);
            }
          }
          out->set_consumed(c != kUnconsumed);
          out->mutable_result()->set_type(commands::Result::STRING);
          out->mutable_result()->set_value("仮名");
          if (c == kDelete) out->mutable_deletion_range()->set_length(1);
          if (c == kCallback) Delay(out);
          return true;
        });
    compat::ActionsFor(*list)->triggerAction(list->candidate(0), id);
    EXPECT_FALSE(bridge->valid());
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

void OfferWithUsage(Output* out, const std::string& text) {
  Offer(out);
  auto* window = out->mutable_candidate_window();
  window->set_size(2);
  window->mutable_footer()->set_index_visible(true);
  window->mutable_candidate(0)->set_information_id(7);
  auto* other = window->add_candidate();
  other->set_index(1);
  other->set_id(-1);
  other->set_value("カナ");
  auto* list = window->mutable_usages();
  list->set_delay(0);  // Exercise immediate display unless a test sets a delay.
  list->set_category(commands::USAGE);
  list->set_focused_index(0);
  auto* entry = list->add_information();
  entry->set_id(7);
  entry->add_candidate_id(42);
  entry->set_description(text);
}

void ShowReading(Output* out) {
  Show(out, "かな");
  auto* part = out->mutable_preedit()->mutable_segment(0);
  part->set_annotation(commands::Preedit::Segment::UNDERLINE);
  part->set_key(part->value());
}

class AdvisoryHintTest : public BridgeTest {
 protected:
  void CheckReading(Flag hint);
};

void AdvisoryHintTest::CheckReading(Flag hint) {
  const auto normal = field->capabilityFlags();
  const auto secret = normal | Flag::Sensitive | hint;
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        ShowReading(out);
        return true;
      });
  ASSERT_TRUE(Press());
  int replies = 0;
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .Times(2)
      .WillRepeatedly([&](const Cmd& cmd, const Context& ctx, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESTRICT_COMPOSITION);
        EXPECT_EQ(ctx.is_private_input(), ++replies == 1);
        EXPECT_FALSE(ctx.has_preceding_text() || ctx.has_following_text());
        ShowReading(out);
        return true;
      });
  field->setCapabilityFlags(secret);
  ASSERT_TRUE(bridge->RestrictComposition(normal));
  field->setCapabilityFlags(normal | Flag::WordCompletion);
  ASSERT_TRUE(bridge->RestrictComposition(secret));
  EXPECT_TRUE(bridge->restricted_composition());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
}

TEST_F(AdvisoryHintTest, SpellingHintsDoNotDiscardTypedPrivateReading) {
  CheckReading(Flag::NoSpellCheck);
}

TEST_F(AdvisoryHintTest, AutoCaseHintKeepsReadingAcrossPrivacyChange) {
  CheckReading(Flag::NoAutoUpperCase);
}

TEST_F(BridgeTest, NoAutoUpperCaseDoesNotAuthorizeSurrounding) {
  const fcitx::CapabilityFlags normal(Flag::Preedit);
  const auto changed = normal | Flag::NoAutoUpperCase;
  EXPECT_EQ(SurroundingAccess::ContextChanges(normal, changed),
            fcitx::CapabilityFlags());
  EXPECT_FALSE(SurroundingAccess::MayRead(changed));
  EXPECT_FALSE(SurroundingAccess::MayRead(
      changed | Flag::SurroundingText | Flag::Sensitive));
  EXPECT_EQ(SurroundingAccess::ContextChanges(normal, changed | Flag::Password),
            fcitx::CapabilityFlags(Flag::Password));
}

TEST_F(BridgeTest, FirstGrantWithKeyboardHintIsNotAFieldChange) {
  const fcitx::CapabilityFlags before(Flag::Preedit);
  const auto after = before | Flag::SurroundingText | Flag::NoOnScreenKeyboard;
  field->setCapabilityFlags(before);
  SurroundingAccess access;
  access.Update(*field, true);
  field->setCapabilityFlags(after);
  EXPECT_EQ(access.Capabilities(before, *field, true),
            SurroundingAccess::Change::kGrant);
  EXPECT_TRUE(access.Take());
  EXPECT_FALSE(access.Take());
  field->setCapabilityFlags(before);
  EXPECT_EQ(access.Capabilities(after, *field, true),
            SurroundingAccess::Change::kReset);
  field->setCapabilityFlags(after | Flag::Sensitive);
  EXPECT_EQ(access.Capabilities(before, *field, true),
            SurroundingAccess::Change::kReset);
  EXPECT_FALSE(access.Take());
}

TEST_F(BridgeTest, PrivacyTransitionRetainsReadingAndRevokesPreviousPage) {
  const auto normal = field->capabilityFlags();
  const auto sensitive = fcitx::CapabilityFlags(Flag::Preedit) | Flag::Sensitive;
  field->surroundingText().setText("前後", 1, 1);
  Start();
  bridge->SetVerticalWriting(true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.linux_session_feedback_eligible());
        OfferWithUsage(out, "用例");
        Output delayed;
        Delay(&delayed);
        *out->mutable_callback() = delayed.callback();
        return true;
      })
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.has_is_private_input());
        EXPECT_FALSE(ctx.is_private_input());
        EXPECT_TRUE(ctx.vertical_writing());
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        EXPECT_FALSE(ctx.local_lexicon_normal_input());
        EXPECT_EQ(ctx.mitsume_context_policy(), Context::MITSUME_BLOCKED);
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("かな");
        return true;
      })
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.is_private_input());
        EXPECT_TRUE(ctx.linux_session_feedback_eligible());
        EXPECT_EQ(ctx.preceding_text(), "新");
        Offer(out);
        return true;
      });
  bool entering = true;
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .Times(2)
      .WillRepeatedly([&](const Cmd& cmd, const Context& ctx, Output* out) {
        Cmd expected;
        expected.set_type(Cmd::RESTRICT_COMPOSITION);
        EXPECT_EQ(cmd.SerializeAsString(), expected.SerializeAsString());
        Context minimal;
        minimal.set_revision(42);
        minimal.set_input_field_type(Context::NORMAL);
        minimal.set_is_private_input(entering);
        EXPECT_EQ(ctx.SerializeAsString(), minimal.SerializeAsString());
        ShowReading(out);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  auto page = panel.candidateList();
  ASSERT_TRUE(page && compat::ActionsFor(*page));
  const auto offered =
      compat::ActionsFor(*page)->candidateActions(page->candidate(0));
  ASSERT_FALSE(offered.empty());
  field->setCapabilityFlags(sensitive);
  ASSERT_TRUE(bridge->RestrictComposition(normal));
  EXPECT_TRUE(bridge->restricted_composition());
  EXPECT_EQ(panel.clientPreedit().toString(), "かな");
  EXPECT_FALSE(panel.candidateList());
  EXPECT_TRUE(panel.auxUp().empty());
  EXPECT_TRUE(panel.auxDown().empty());
  entering = false;
  field->setCapabilityFlags(normal);
  ASSERT_TRUE(bridge->RestrictComposition(sensitive));
  EXPECT_TRUE(bridge->restricted_composition());
  bridge->SetSurroundingAvailable(true);
  for (const auto& action : offered) {
    compat::ActionsFor(*page)->triggerAction(page->candidate(0), action.id());
  }
  page->candidate(0).select(field.get());
  Pump();
  EXPECT_EQ(panel.clientPreedit().toString(), "かな");
  EXPECT_TRUE(field->commits.empty());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
  EXPECT_EQ(field->commits, std::vector<std::string>{"かな"});
  EXPECT_FALSE(bridge->restricted_composition());
  field->surroundingText().setText("新", 1, 1);
  bridge->SetSurroundingAvailable(true);
  ASSERT_TRUE(Press());
  ASSERT_TRUE(panel.candidateList());
  EXPECT_TRUE(compat::ActionsFor(*panel.candidateList()));
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, PrivatePanelReadingStaysRestrictedUntilCancelled) {
  const fcitx::CapabilityFlags normal(Flag::SurroundingText);
  const auto sensitive = normal | Flag::Sensitive;
  field->setCapabilityFlags(sensitive);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.is_private_input());
        ShowReading(out);
        return true;
      })
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.is_private_input());
        EXPECT_FALSE(ctx.has_preceding_text());
        OfferWithUsage(out, "用例");
        return true;
      })
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(true);
        return true;
      })
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.has_preceding_text());
        Offer(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const Context& ctx, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESTRICT_COMPOSITION);
        EXPECT_TRUE(ctx.has_is_private_input());
        EXPECT_FALSE(ctx.is_private_input());
        ShowReading(out);
        return true;
      });
  ASSERT_TRUE(Press());
  field->setCapabilityFlags(normal);
  ASSERT_TRUE(bridge->RestrictComposition(sensitive));
  auto& panel = field->inputPanel();
  EXPECT_EQ(panel.preedit().toString(), "かな");
  EXPECT_TRUE(panel.clientPreedit().empty());
  field->surroundingText().setText("旧", 1, 1);
  bridge->SetSurroundingAvailable(true);
  ASSERT_TRUE(Press());
  ASSERT_TRUE(panel.candidateList());
  EXPECT_FALSE(compat::ActionsFor(*panel.candidateList()));
  EXPECT_TRUE(panel.auxUp().empty());
  EXPECT_EQ(panel.auxDown().toString(), "1/2");
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Escape)));
  EXPECT_FALSE(bridge->restricted_composition());
  ASSERT_TRUE(Press());
  ASSERT_TRUE(panel.candidateList());
  EXPECT_TRUE(compat::ActionsFor(*panel.candidateList()));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, RestrictionCannotAdoptAnEditorSelection) {
  const auto normal = field->capabilityFlags();
  field->surroundingText().setText("前後", 2, 0);
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        ShowReading(out);
        return true;
      });
  ASSERT_TRUE(Press());
  field->setCapabilityFlags(normal | Flag::Sensitive);
  EXPECT_FALSE(bridge->RestrictComposition(normal));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, RestrictionRejectsForeignFieldsAndMissingPreedit) {
  const auto normal = field->capabilityFlags();
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  field->setCapabilityFlags(normal | Flag::Sensitive);
  EXPECT_FALSE(bridge->RestrictComposition(normal));
  field->setCapabilityFlags(normal);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press());
  for (Flag purpose : {Flag::Password, Flag::Disable, Flag::Email, Flag::Name,
                       Flag::Terminal, Flag::Number, Flag::Url}) {
    field->setCapabilityFlags(normal | Flag::Sensitive | purpose);
    EXPECT_FALSE(bridge->RestrictComposition(normal));
    EXPECT_FALSE(bridge->RestrictComposition(normal | purpose));
  }
  field->setCapabilityFlags(normal | Flag::Sensitive);
  field->focusOut();
  EXPECT_FALSE(bridge->RestrictComposition(normal));
}

TEST_F(BridgeTest, RestrictionRequiresPureAcknowledgedReading) {
  const auto normal = field->capabilityFlags();
  for (int scenario = 0; scenario < 7; ++scenario) {
    SCOPED_TRACE(scenario);
    field->setCapabilityFlags(normal);
    Start();
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          Show(out, "かな");
          return true;
        });
    EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
        .WillOnce([scenario](const Cmd& cmd, auto&, Output* out) {
          EXPECT_EQ(cmd.type(), Cmd::RESTRICT_COMPOSITION);
          if (scenario == 0) return false;
          if (scenario == 1) out->set_consumed(true);
          if (scenario == 2) Offer(out);
          if (scenario == 3) Delay(out);
          if (scenario == 2 || scenario == 3) {
            out->clear_preedit();
            ShowReading(out);
          }
          if (scenario == 4) {
            ShowReading(out);
            out->set_consumed(false);
          }
          if (scenario == 5) {
            ShowReading(out);
            out->mutable_result()->set_type(commands::Result::STRING);
            out->mutable_result()->set_value("かな");
          }
          if (scenario == 6) Show(out, "仮名");
          return true;
        });
    ASSERT_TRUE(Press());
    field->setCapabilityFlags(normal | Flag::Sensitive);
    EXPECT_FALSE(bridge->RestrictComposition(normal));
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, UnsafeRubyCannotReplacePanelStatus) {
  Start();
  Output reply;
  Show(&reply, "仮名");
  reply.set_live_conversion(true);
  reply.mutable_preedit()->mutable_segment(0)->set_key("か\u202eな");
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([&](auto&, auto&, Output* out) {
        *out = reply;
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_EQ(field->inputPanel().auxUp().toString(), "Mozc");
  EXPECT_TRUE(field->inputPanel().auxDown().empty());
}

TEST_F(BridgeTest, PanelShowsIdenticalLiveReadingOnlyOnceAndKeepsStatus) {
  field->setCapabilityFlags(Flag::SurroundingText);
  Start();
  Output reply;
  ShowReading(&reply);
  reply.set_live_conversion(true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillRepeatedly([&](auto&, auto&, Output* out) {
        *out = reply;
        return true;
      });
  auto& panel = field->inputPanel();
  ASSERT_TRUE(Press());
  EXPECT_EQ(panel.preedit().toString(), "かな");
  EXPECT_EQ(panel.auxUp().toString(), "Mozc");
  EXPECT_TRUE(panel.auxDown().empty());
  EXPECT_TRUE(panel.clientPreedit().empty());
  reply.mutable_preedit()->mutable_segment(0)->set_value("仮名");
  ASSERT_TRUE(Press());
  EXPECT_EQ(panel.preedit().toString(), "仮名");
  EXPECT_EQ(panel.auxUp().toString(), "かな");
  EXPECT_EQ(panel.auxDown().toString(), "Mozc");
  EXPECT_TRUE(panel.clientPreedit().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, DisplayStatusCoexistsWithRubyAndSuggestionOnly) {
  Start();
  Output reply;
  Show(&reply, "仮名");
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillRepeatedly([&](auto&, auto&, Output* out) {
        *out = reply;
        return true;
      });
  auto& panel = field->inputPanel();
  ASSERT_TRUE(Press());
  EXPECT_EQ(panel.auxUp().toString(), UseJapaneseMenu() ? "入力中" : "Composing");
  EXPECT_TRUE(panel.auxDown().empty());
  reply.set_live_conversion(true);
  reply.mutable_preedit()->mutable_segment(0)->set_key("かな");
  ASSERT_TRUE(Press());
  EXPECT_EQ(panel.auxUp().toString(), "かな");
  EXPECT_EQ(panel.auxDown().toString(), "Mozc");
  auto* window = reply.mutable_candidate_window();
  window->set_category(commands::SUGGESTION);
  window->set_size(1);
  auto* item = window->add_candidate();
  item->set_value("仮名遣い");
  item->set_index(0);
  item->set_id(41);
  window->mutable_footer()->set_label("Tab");
  reply.set_zenz_live_correction_pending(true);
  ASSERT_TRUE(Press());
  EXPECT_EQ(panel.auxDown().toString(), "AI…  Tab");
  reply.set_zenz_live_correction_pending(false);
  reply.set_zenz_live_correction_applied(true);
  ASSERT_TRUE(Press());
  EXPECT_EQ(panel.auxDown().toString(), "AI  Tab");
  window->set_focused_index(0);
  ASSERT_TRUE(Press());
  EXPECT_EQ(panel.auxUp().toString(), "かな");
  EXPECT_EQ(panel.auxDown().toString(), "Tab");
  EXPECT_EQ(panel.clientPreedit().toString(), "仮名");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  reply.Clear();
  reply.set_consumed(true);
  ASSERT_TRUE(Press());
  EXPECT_TRUE(panel.auxUp().empty());
  EXPECT_TRUE(panel.auxDown().empty());
}

TEST_F(BridgeTest, PrivateOrIncognitoHidesDisplayStatus) {
  for (bool sensitive : {false, true}) {
    if (sensitive) field->setCapabilityFlags(Flag::Sensitive);
    Start(true, !sensitive);
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          Show(out, "仮名");
          out->set_zenz_live_correction_pending(true);
          return true;
        });
    ASSERT_TRUE(Press());
    EXPECT_TRUE(field->inputPanel().auxUp().empty());
    EXPECT_TRUE(field->inputPanel().auxDown().empty());
  }
}

TEST_F(BridgeTest, StructuredFieldHidesOptionalConversionStatus) {
  for (auto flag : {Flag::Name, Flag::Email, Flag::Terminal, Flag::Digit}) {
    field->setCapabilityFlags(fcitx::CapabilityFlags(Flag::Preedit) | flag);
    Start();
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          Show(out, "仮名");
          out->set_zenz_live_correction_pending(true);
          return true;
        });
    ASSERT_TRUE(Press());
    EXPECT_TRUE(field->inputPanel().auxUp().empty());
    EXPECT_TRUE(field->inputPanel().auxDown().empty());
    EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "仮名");
  }
}

TEST_F(BridgeTest, AutomaticReadingKeepsOnDemandGlossAndRetiresWithPage) {
  field->surroundingText().setText("前", 1, 1);
  preview_reading = true;
  preview_usage = false;
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "用例");
        out->clear_live_conversion();
        auto* preedit = out->mutable_preedit();
        preedit->set_highlighted_position(0);
        preedit->mutable_segment(0)->set_key("かな");
        preedit->mutable_segment(0)->set_value("仮名");
        out->mutable_candidate_window()->set_category(commands::CONVERSION);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  EXPECT_EQ(panel.auxDown().toString(), "かな  1/2");
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_u)));
  EXPECT_TRUE(panel.auxDown().toString().ends_with(" 1/1  用例"));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Escape)));
  EXPECT_EQ(panel.auxDown().toString(), "かな  1/2");
  field->surroundingText().setText("別", 1, 1);
  bridge->SetSurroundingAvailable(true);
  EXPECT_TRUE(panel.auxDown().empty());
  EXPECT_EQ(panel.clientPreedit().toString(), "仮名");
}

TEST_F(BridgeTest, CharacterFormsChildExposesOnlyItsReading) {
  field->surroundingText().setText("前", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Offer(out);
        out->clear_live_conversion();
        auto* preedit = out->mutable_preedit();
        preedit->set_highlighted_position(0);
        preedit->mutable_segment(0)->set_key("かな");
        preedit->mutable_segment(0)->set_value("カナ");
        auto* page = out->mutable_candidate_window();
        page->set_category(commands::TRANSLITERATION);
        page->set_display_type(commands::MAIN);
        page->clear_pin_reading();
        auto* row = page->mutable_candidate(0);
        row->set_id(-2);
        row->set_value("カナ");
        row->clear_annotation();
        row->clear_pin_eligible();
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  auto list = panel.candidateList();
  ASSERT_TRUE(list);
  auto* actions = compat::ActionsFor(*list);
  ASSERT_TRUE(actions);
  const auto& word = list->candidate(0);
  auto choices = actions->candidateActions(word);
  ASSERT_EQ(choices.size(), 1);
  EXPECT_EQ(choices.front().text(), kOpenReading.Get());
  actions->triggerAction(word, choices.front().id());
  EXPECT_EQ(panel.auxDown().toString(), std::string(kReading.Get()) + "  かな");
  field->surroundingText().setText("別", 1, 1);
  bridge->SetSurroundingAvailable(true);
  EXPECT_TRUE(actions->candidateActions(word).empty());
  EXPECT_TRUE(panel.auxDown().empty());
}

TEST_F(BridgeTest, FocusedReadingWorksWithoutUsageAndFollowsTheTarget) {
  field->surroundingText().setText("前", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Offer(out);
        out->clear_live_conversion();
        auto* preedit = out->mutable_preedit();
        preedit->set_highlighted_position(0);
        preedit->mutable_segment(0)->set_key("かな");
        preedit->mutable_segment(0)->set_value("仮名");
        auto* page = out->mutable_candidate_window();
        page->set_category(commands::CONVERSION);
        page->clear_pin_reading();
        page->mutable_candidate(0)->clear_annotation();
        page->mutable_footer()->set_index_visible(true);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto list = panel.candidateList();
  ASSERT_TRUE(list);
  const auto& word = list->candidate(0);
  auto* actions = compat::ActionsFor(*list);
  ASSERT_TRUE(actions);
  auto choices = actions->candidateActions(word);
  ASSERT_EQ(choices.size(), 1);
  EXPECT_EQ(choices.front().text(), kOpenReading.Get());
  const auto show = choices.front().id();
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  EXPECT_EQ(panel.auxDown().toString(),
            std::string("Menu  R: ") + kOpenReading.Get());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_r)));
  EXPECT_EQ(panel.auxDown().toString(), std::string(kReading.Get()) + "  かな");
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Escape)));
  EXPECT_EQ(panel.auxDown().toString(), "1/1");
  actions->triggerAction(word, show);
  EXPECT_EQ(panel.auxDown().toString(), std::string(kReading.Get()) + "  かな");
  EXPECT_EQ(panel.candidateList(), list);
  field->surroundingText().setText("別", 1, 1);
  bridge->SetSurroundingAvailable(true);
  EXPECT_TRUE(actions->candidateActions(word).empty());
  actions->triggerAction(word, show);
  EXPECT_TRUE(panel.auxDown().empty());
  EXPECT_EQ(panel.clientPreedit().toString(), "仮名");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

void OfferReading(Output* out, const std::string& reading) {
  OfferWithUsage(out, "1. いち\n2. に");
  out->clear_live_conversion();
  auto* preedit = out->mutable_preedit();
  preedit->set_highlighted_position(0);
  preedit->mutable_segment(0)->set_key(reading);
  preedit->mutable_segment(0)->set_value("仮名");
  out->mutable_candidate_window()->set_category(commands::CONVERSION);
}

TEST_F(BridgeTest, UsageDelayHonorsDesktopDefaultWithoutDelayingReading) {
  preview_reading = true;
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferReading(out, "かな");
        auto* usage = out->mutable_candidate_window()->mutable_usages();
        usage->clear_delay();
        EXPECT_EQ(usage->delay(), 500);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  auto list = panel.candidateList();
  ASSERT_TRUE(list);
  EXPECT_EQ(panel.auxDown().toString(), "かな  1/2");
  Pump(550000);
  EXPECT_TRUE(panel.auxDown().toString().starts_with("かな  1/2  1. いち"));
  EXPECT_EQ(panel.candidateList(), list);
  EXPECT_EQ(panel.clientPreedit().toString(), "仮名");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, UsageDelayLetsExplicitDetailsOwnTheLine) {
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "即時");
        out->mutable_candidate_window()->mutable_usages()->set_delay(1);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  EXPECT_EQ(panel.auxDown().toString(), "1/2");
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_u)));
  const auto explicit_text = panel.auxDown().toString();
  ASSERT_TRUE(explicit_text.ends_with(" 1/1  即時"));
  Pump();
  EXPECT_EQ(panel.auxDown().toString(), explicit_text);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Escape)));
  EXPECT_EQ(panel.auxDown().toString(), "1/2  即時");
}

TEST_F(BridgeTest, UsageDelayNeverTakesAnotherOwnersStyledLine) {
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "秘密");
        out->mutable_candidate_window()->mutable_usages()->set_delay(1);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  EXPECT_EQ(panel.auxDown().toString(), "1/2");
  panel.setAuxDown(fcitx::Text("1/2", fcitx::TextFormatFlag::Bold));
  Pump();
  EXPECT_EQ(panel.auxDown().toString(), "1/2");
  ASSERT_EQ(panel.auxDown().size(), 1);
  EXPECT_TRUE(panel.auxDown().formatAt(0).test(fcitx::TextFormatFlag::Bold));
  panel.setAuxDown(fcitx::Text("1/2"));
  auto list = panel.candidateList();
  ASSERT_TRUE(list && compat::ActionsFor(*list));
  EXPECT_FALSE(compat::ActionsFor(*list)->hasAction(list->candidate(0)));
}

TEST_F(BridgeTest, UsageDelayRejectsUnannouncedTargetChange) {
  field->surroundingText().setText("前", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "秘密");
        out->mutable_candidate_window()->mutable_usages()->set_delay(1);
        return true;
      });
  ASSERT_TRUE(Press());
  field->surroundingText().setText("別", 1, 1);
  Pump();
  EXPECT_TRUE(field->inputPanel().auxDown().empty());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
}

TEST_F(BridgeTest, UsageDelayCannotFollowReadingIntoPrivateField) {
  const auto normal = field->capabilityFlags();
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "秘密");
        out->mutable_candidate_window()->mutable_usages()->set_delay(1);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const Context& ctx, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESTRICT_COMPOSITION);
        EXPECT_TRUE(ctx.is_private_input());
        ShowReading(out);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  auto retained = panel.candidateList();
  ASSERT_TRUE(retained);
  field->setCapabilityFlags(fcitx::CapabilityFlags(Flag::Preedit) |
                            Flag::Sensitive);
  ASSERT_TRUE(bridge->RestrictComposition(normal));
  Pump();
  EXPECT_TRUE(panel.auxDown().empty());
  EXPECT_FALSE(panel.candidateList());
  EXPECT_EQ(panel.clientPreedit().toString(), "かな");
  EXPECT_TRUE(field->commits.empty());
}

TEST_F(BridgeTest, UsageDelaySurvivesEchoAndCannotReplaceConversionTimer) {
  field->surroundingText().setText("前", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "古い");
        out->mutable_candidate_window()->mutable_usages()->set_delay(10);
        Output delayed;
        Delay(&delayed);
        *out->mutable_callback() = delayed.callback();
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::APPLY_LIVE_CONVERSION);
        OfferWithUsage(out, "新しい");
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_EQ(field->inputPanel().auxDown().toString(), "1/2");
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_EQ(field->inputPanel().auxDown().toString(), "1/2  新しい");
  EXPECT_TRUE(field->commits.empty());
}

TEST_F(BridgeTest, LongReadingKeepsClustersAndRestoresPreviewInVerticalMode) {
  field->surroundingText().setText("前", 1, 1);
  preview_reading = true;
  preview_usage = false;
  Start();
  bridge->SetVerticalWriting(true);
  const std::string first = std::string(31, 'a') + "か\u3099";
  const std::string second = std::string(31, 'b') + "👩‍💻";
  const std::string third = "　あ  ";
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([&](auto&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.vertical_writing());
        OfferReading(out, first + second + third);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto list = panel.candidateList();
  ASSERT_TRUE(list);
  const auto caption = std::string(kReading.Get());
  const auto preview = first + "…  1/2";
  auto line = [&] { return panel.auxDown().toString(); };
  EXPECT_EQ(line(), preview);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_r)));
  ASSERT_EQ(line(), caption + " 1/3  " + first);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Page_Up)));
  EXPECT_EQ(line(), caption + " 1/3  " + first);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Right)));
  EXPECT_EQ(line(), caption + " 2/3  " + second);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_End)));
  EXPECT_EQ(line(), caption + " 3/3  " + third);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Page_Down)));
  EXPECT_EQ(line(), caption + " 3/3  " + third);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Left)));
  EXPECT_EQ(line(), caption + " 2/3  " + second);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Home)));
  EXPECT_EQ(line(), caption + " 1/3  " + first);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  EXPECT_EQ(line(), preview);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_u)));
  EXPECT_TRUE(line().ends_with("  1. いち "));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Down)));
  EXPECT_TRUE(line().ends_with("  2. に"));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Escape)));
  EXPECT_EQ(line(), preview);
  EXPECT_EQ(panel.candidateList(), list);
  EXPECT_EQ(list->cursorIndex(), 0);
  EXPECT_EQ(panel.clientPreedit().toString(), "仮名");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ReadingActionsAreBoundToTheOriginalPageAndTarget) {
  field->surroundingText().setText("前", 1, 1);
  preview_usage = false;
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferReading(out, std::string(4096, 'z'));
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto list = panel.candidateList();
  ASSERT_TRUE(list);
  const auto& word = list->candidate(0);
  auto* actions = compat::ActionsFor(*list);
  ASSERT_TRUE(actions);
  auto id = [&](const MenuText& name) {
    for (const auto& choice : actions->candidateActions(word)) {
      if (choice.text() == name.Get()) return choice.id();
    }
    return -1;
  };
  const int show = id(kOpenReading);
  ASSERT_GT(show, 0);
  EXPECT_EQ(panel.auxDown().toString(), "1/2");
  actions->triggerAction(word, show);
  const int next = id(kNextReading);
  ASSERT_GT(next, 0);
  const int close = id(kCloseReading);
  ASSERT_GT(close, 0);
  EXPECT_LT(id(kPrevReading), 0);
  actions->triggerAction(list->candidate(1), next);
  const auto first = panel.auxDown().toString();
  EXPECT_TRUE(first.ends_with(" 1/128  " + std::string(32, 'z')));
  actions->triggerAction(word, next);
  actions->triggerAction(word, next);
  actions->triggerAction(word, close);
  EXPECT_TRUE(panel.auxDown().toString().ends_with(
      " 2/128  " + std::string(32, 'z')));
  const int prev = id(kPrevReading);
  ASSERT_GT(prev, 0);
  actions->triggerAction(word, prev);
  EXPECT_EQ(panel.auxDown().toString(), first);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_End)));
  EXPECT_LT(id(kNextReading), 0);
  EXPECT_TRUE(panel.auxDown().toString().ends_with(
      " 128/128  " + std::string(32, 'z')));
  field->surroundingText().setText("別", 1, 1);
  bridge->SetSurroundingAvailable(true);
  EXPECT_TRUE(actions->candidateActions(word).empty());
  actions->triggerAction(word, show);
  actions->triggerAction(word, prev);
  EXPECT_TRUE(panel.auxDown().empty());
  EXPECT_EQ(panel.clientPreedit().toString(), "仮名");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ReadingJumpsAreLocalAndSkipDuplicateNeighbors) {
  preview_usage = false;
  Start();
  bridge->SetVerticalWriting(true);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.vertical_writing());
        OfferReading(out, std::string(96, 'z') + "か\u3099");
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto list = panel.candidateList();
  ASSERT_TRUE(list);
  const auto& word = list->candidate(0);
  auto* actions = compat::ActionsFor(*list);
  ASSERT_TRUE(actions);
  auto id = [&](const MenuText& name) {
    for (const auto& item : actions->candidateActions(word)) {
      if (item.text() == name.Get()) return item.id();
    }
    return -1;
  };
  const auto preview = panel.auxDown().toString();
  actions->triggerAction(word, id(kOpenReading));
  const auto first = panel.auxDown().toString();
  EXPECT_TRUE(first.ends_with(" 1/4  " + std::string(32, 'z')));
  EXPECT_LT(id(kFirstReading), 0);
  const int last = id(kLastReading);
  ASSERT_GT(last, 0);
  actions->triggerAction(list->candidate(1), last);
  EXPECT_EQ(panel.auxDown().toString(), first);
  actions->triggerAction(word, last);
  EXPECT_TRUE(panel.auxDown().toString().ends_with(" 4/4  か\u3099"));
  EXPECT_LT(id(kLastReading), 0);
  const int start = id(kFirstReading);
  ASSERT_GT(start, 0);
  actions->triggerAction(word, id(kPrevReading));
  EXPECT_LT(id(kLastReading), 0);  // Page four is now Next.
  actions->triggerAction(word, start);  // Issued on a different page.
  EXPECT_TRUE(panel.auxDown().toString().ends_with(
      " 3/4  " + std::string(32, 'z')));
  actions->triggerAction(word, id(kFirstReading));
  EXPECT_EQ(panel.auxDown().toString(), first);
  actions->triggerAction(word, id(kNextReading));
  EXPECT_LT(id(kFirstReading), 0);  // Page one is now Previous.
  actions->triggerAction(word, id(kCloseReading));
  EXPECT_EQ(panel.auxDown().toString(), preview);
  EXPECT_EQ(panel.clientPreedit().toString(), "仮名");
  EXPECT_EQ(panel.candidateList(), list);
  EXPECT_EQ(list->cursorIndex(), 0);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, SingleReadingLeavesPageKeysAndOversizeKeepsUsage) {
  preview_usage = false;
  preview_reading = true;
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferReading(out, std::string(32, 'a'));
        return true;
      })
      .WillOnce([](const KeyEvent& key, auto&, Output* out) {
        EXPECT_EQ(key.special_key(), KeyEvent::PAGE_DOWN);
        OfferReading(out, std::string(4097, 'b'));
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  EXPECT_EQ(panel.auxDown().toString(), std::string(32, 'a') + "  1/2");
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_r)));
  EXPECT_EQ(panel.auxDown().toString(),
            std::string(kReading.Get()) + "  " + std::string(32, 'a'));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Page_Down)));
  EXPECT_EQ(panel.auxDown().toString(), "1/2");
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  EXPECT_EQ(panel.auxDown().toString().find(kOpenReading.Get()),
            std::string::npos);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_u)));
  EXPECT_TRUE(panel.auxDown().toString().ends_with("  1. いち "));
}

TEST_F(BridgeTest, PrivateTransitionRetiresNativeReadingWithoutAKeyboardMenu) {
  const auto normal = field->capabilityFlags();
  field->surroundingText().setText("前", 1, 1);
  Start(true, false, config::Config::NO_CANDIDATE_MENU_KEY);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferReading(out, std::string(65, 'y'));
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const Context& ctx, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESTRICT_COMPOSITION);
        EXPECT_TRUE(ctx.is_private_input());
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        ShowReading(out);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto list = panel.candidateList();
  ASSERT_TRUE(list && compat::ActionsFor(*list));
  auto* actions = compat::ActionsFor(*list);
  const auto& word = list->candidate(0);
  for (const auto& item : actions->candidateActions(word)) {
    if (item.text() == kOpenReading.Get()) actions->triggerAction(word, item.id());
  }
  const auto options = actions->candidateActions(word);
  for (const auto& item : options) {
    if (item.text() == kNextReading.Get()) actions->triggerAction(word, item.id());
  }
  ASSERT_TRUE(panel.auxDown().toString().ends_with(
      " 2/3  " + std::string(32, 'y')));
  const auto retained = actions->candidateActions(word);
  field->setCapabilityFlags(normal | Flag::Sensitive);
  ASSERT_TRUE(bridge->RestrictComposition(normal));
  EXPECT_TRUE(actions->candidateActions(word).empty());
  for (const auto& item : retained) actions->triggerAction(word, item.id());
  EXPECT_FALSE(panel.candidateList());
  EXPECT_TRUE(panel.auxUp().empty());
  EXPECT_TRUE(panel.auxDown().empty());
  EXPECT_EQ(panel.clientPreedit().toString(), "かな");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, StructuredCandidateListsOmitActionsButKeepOrdinaryRows) {
  const auto normal = fcitx::CapabilityFlags(Flag::Preedit) | Flag::SurroundingText;
  for (Flag purpose : {Flag::Terminal, Flag::Email, Flag::Url, Flag::Sensitive,
                       Flag::Digit, Flag::Number, Flag::Dialable, Flag::Alpha,
                       Flag::Name, Flag::Date, Flag::Time}) {
    SCOPED_TRACE(static_cast<uint64_t>(purpose));
    field->setCapabilityFlags(normal | purpose);
    Start();
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          OfferWithUsage(out, "用例本文");
          return true;
        });
    ASSERT_TRUE(Press());
    auto& panel = field->inputPanel();
    auto list = panel.candidateList();
    ASSERT_TRUE(list);
    ASSERT_EQ(list->size(), 2);
    EXPECT_EQ(list->candidate(1).text().toString(), "カナ");
    EXPECT_FALSE(compat::ActionsFor(*list));
    EXPECT_EQ(panel.auxDown().toString(), "1/2");
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
    bridge->Close();
    bridge.reset();
  }
}

TEST_F(BridgeTest, NativeActionRechecksFieldAtUse) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "用例本文");
        return true;
      });
  ASSERT_TRUE(Press());
  auto list = field->inputPanel().candidateList();
  ASSERT_TRUE(list && compat::ActionsFor(*list));
  auto* actions = compat::ActionsFor(*list);
  const auto& word = list->candidate(0);
  auto offered = actions->candidateActions(word);
  ASSERT_FALSE(offered.empty());
  // Simulate a retained native menu while the capability change is visible
  // but the engine has not yet handled its reset notification.
  field->setCapabilityFlags(field->capabilityFlags() | Flag::Name);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_FALSE(actions->hasAction(word));
  EXPECT_TRUE(actions->candidateActions(word).empty());
  for (const auto& item : offered) {
    actions->triggerAction(word, item.id());
  }
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ShiftF10OpensAndClosesWithoutTypingOrMoving) {
  Start(true, false, config::Config::MENU_KEY_OR_SHIFT_F10);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "例");
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto list = panel.candidateList();
  const auto preview = panel.auxDown().toString();
  using State = fcitx::KeyState;
  const auto mods = fcitx::KeyStates(State::Shift) | State::NumLock;
  auto toggle = [&] {
    EXPECT_FALSE(Press(fcitx::Key(FcitxKey_Shift_R)));
    EXPECT_TRUE(Press(fcitx::Key(FcitxKey_F10, mods)));
    EXPECT_TRUE(Press(fcitx::Key(FcitxKey_F10, mods | State::Repeat)));
    EXPECT_FALSE(Press(fcitx::Key(FcitxKey_F10, mods), true));
    EXPECT_FALSE(Press(fcitx::Key(FcitxKey_Shift_R, mods), true));
  };
  toggle();
  EXPECT_TRUE(panel.auxDown().toString().starts_with("Menu  U: "));
  toggle();
  EXPECT_EQ(panel.auxDown().toString(), preview);
  toggle();
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_u)));
  EXPECT_TRUE(panel.auxDown().toString().ends_with("例"));
  toggle();
  EXPECT_EQ(panel.auxDown().toString(), preview);
  EXPECT_EQ(panel.candidateList(), list);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, DisabledMenuLeavesNativeActionsAvailable) {
  Start(true, false, config::Config::NO_CANDIDATE_MENU_KEY);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Offer(out);
        return true;
      })
      .WillOnce([](auto& key, auto&, Output* out) {
        EXPECT_EQ(key.special_key(), commands::KeyEvent::F10);
        Offer(out);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto list = panel.candidateList();
  const auto preview = panel.auxDown().toString();
  EXPECT_FALSE(Press(fcitx::Key(FcitxKey_Menu)));
  EXPECT_EQ(panel.auxDown().toString(), preview);
  ASSERT_TRUE(list && compat::ActionsFor(*list));
  EXPECT_TRUE(compat::ActionsFor(*list)->hasAction(list->candidate(0)));
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_F10, fcitx::KeyState::Shift)));
  EXPECT_FALSE(panel.auxDown().toString().starts_with("Menu  "));
}

TEST_F(BridgeTest, CandidateKeyboardUsesCurrentNativeHandles) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, std::string(32, 'a') + "末");
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto list = panel.candidateList();
  const auto preview = panel.auxDown().toString();
  const auto key = [&](auto sym) {
    EXPECT_TRUE(Press(fcitx::Key(sym)));
    EXPECT_TRUE(Press(fcitx::Key(sym, fcitx::KeyState::Repeat)));
    EXPECT_FALSE(Press(fcitx::Key(sym), true));
  };
  key(FcitxKey_Menu);
  EXPECT_EQ(panel.auxDown().toString(),
            std::string("Menu  U: ") + kOpenUsage.Get() + "  P: " + kPin.Get() +
                "  D: " + kDeleteFromHistory.Get());
  key(FcitxKey_u);
  key(FcitxKey_Page_Down);
  key(FcitxKey_Right);
  EXPECT_TRUE(panel.auxDown().toString().ends_with(" 2/2  末"));
  key(FcitxKey_Left);
  key(FcitxKey_Page_Up);
  EXPECT_TRUE(panel.auxDown().toString().ends_with(" 1/2  " + std::string(32, 'a')));
  key(FcitxKey_Escape);
  EXPECT_EQ(panel.auxDown().toString(), preview);
  EXPECT_EQ(panel.candidateList(), list);

  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::PIN_CANDIDATE);
        EXPECT_EQ(cmd.text(), "仮名");
        EXPECT_EQ(cmd.pin_reading(), "かな");
        EXPECT_EQ(cmd.id(), 42);
        Offer(out);
        return true;
      })
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::DELETE_CANDIDATE_FROM_HISTORY);
        EXPECT_EQ(cmd.id(), 42);
        EXPECT_FALSE(cmd.has_text());
        return true;
      });
  key(FcitxKey_Menu);
  key(FcitxKey_p);
  EXPECT_NE(panel.candidateList(), list);
  key(FcitxKey_Menu);
  EXPECT_EQ(panel.auxDown().toString().find("U: "), std::string::npos);
  key(FcitxKey_d);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ReplacementAuxiliaryRevokesNativeDetailsAndEdits) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "1. 語義\n2. 用例");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto list = panel.candidateList();
  ASSERT_TRUE(list && compat::ActionsFor(*list));
  auto* actions = compat::ActionsFor(*list);
  const auto& word = list->candidate(0);
  const auto old = actions->candidateActions(word);
  ASSERT_GE(old.size(), 2);
  const auto original = panel.auxDown();
  panel.setAuxDown(fcitx::Text("other panel"));
  EXPECT_FALSE(actions->hasAction(word));
  EXPECT_TRUE(actions->candidateActions(word).empty());
  for (const auto& item : old) actions->triggerAction(word, item.id());
  EXPECT_EQ(panel.auxDown().toString(), "other panel");
  panel.setAuxDown(original);
  EXPECT_FALSE(actions->hasAction(word));
  EXPECT_EQ(panel.candidateList(), list);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, SameTextDifferentStyleCannotOwnUsage) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "用例");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_u)));
  auto& panel = field->inputPanel();
  const auto list = panel.candidateList();
  ASSERT_TRUE(list && compat::ActionsFor(*list));
  const auto& word = list->candidate(0);
  ASSERT_TRUE(compat::ActionsFor(*list)->hasAction(word));
  const auto original = panel.auxDown().toString();
  panel.setAuxDown(fcitx::Text(original));
  EXPECT_FALSE(compat::ActionsFor(*list)->hasAction(word));
  bridge->SetSurroundingAvailable(false);
  EXPECT_EQ(panel.auxDown().toString(), original);
}

TEST_F(BridgeTest, ReplacementAuxiliaryRevokesKeyboardChoice) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Offer(out);
        return true;
      })
      .WillOnce([](const KeyEvent& key, auto&, Output* out) {
        EXPECT_EQ(key.key_code(), 'p');
        Show(out, "ｐ");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  field->inputPanel().setAuxDown(fcitx::Text("other panel"));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_p)));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EndpointKeysRetainNormalBindingsOutsideUnmodifiedUsage) {
  Start();
  const std::string usage(96, 'a');
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([&](auto&, auto&, Output* out) {
        OfferWithUsage(out, usage);
        return true;
      })
      .WillOnce([&](const KeyEvent& key, auto&, Output* out) {
        EXPECT_EQ(key.special_key(), KeyEvent::HOME);
        OfferWithUsage(out, usage);
        return true;
      })
      .WillOnce([&](const KeyEvent& key, auto&, Output* out) {
        EXPECT_EQ(key.special_key(), KeyEvent::END);
        OfferWithUsage(out, usage);
        return true;
      });
  ASSERT_TRUE(Press());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Home)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_u)));
  EXPECT_NE(field->inputPanel().auxDown().toString().find(" 1/3 "),
            std::string::npos);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_End, fcitx::KeyState::Shift)));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, HeadingKeysPreserveKeymapWithoutNumberedUsageOrWithShift) {
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "1. 甲\n2. 乙");
        return true;
      })
      .WillOnce([](const KeyEvent& key, auto&, Output* out) {
        EXPECT_EQ(key.special_key(), KeyEvent::DOWN);
        OfferWithUsage(out, "本文中の 1. 甲 2. 乙");
        return true;
      })
      .WillOnce([](const KeyEvent& key, auto&, Output* out) {
        EXPECT_EQ(key.special_key(), KeyEvent::UP);
        OfferWithUsage(out, "1. 甲\n2. 乙");
        return true;
      })
      .WillOnce([](const KeyEvent& key, auto&, Output* out) {
        EXPECT_EQ(key.special_key(), KeyEvent::DOWN);
        OfferWithUsage(out, "末");
        return true;
      });
  ASSERT_TRUE(Press());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Down)));  // Preview only.
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_u)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Up)));  // Unnumbered.
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_u)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Down, fcitx::KeyState::Shift)));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, CircledSenseNavigationNeverEditsTheDocument) {
  Start(true, false, config::Config::MENU_KEY_OR_SHIFT_F10);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "①食器\n②数え方");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto preedit = panel.clientPreedit().toString();
  const auto list = panel.candidateList();
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_u)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Down)));
  EXPECT_NE(panel.auxDown().toString().find("②数え方"), std::string::npos);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Up)));
  EXPECT_NE(panel.auxDown().toString().find("①食器"), std::string::npos);
  EXPECT_EQ(panel.candidateList(), list);
  EXPECT_EQ(panel.clientPreedit().toString(), preedit);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

void NumberedUsage(Output* out) {
  std::string body;
  for (int i = 1; i <= 12; ++i) {
    if (i != 1) body += "\n";
    body += std::to_string(i) + ". 辞書本文";
  }
  OfferWithUsage(out, body);
}

TEST_F(BridgeTest, SenseIndexKeyboardKeepsCandidateAndPreview) {
  preview_usage = false;
  Start(true, false, config::Config::MENU_KEY_OR_SHIFT_F10);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        NumberedUsage(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto line = [&] { return panel.auxDown().toString(); };
  const auto list = panel.candidateList();
  ASSERT_TRUE(list);
  const auto initial = line();
  const auto preedit = panel.clientPreedit().toString();
  EXPECT_EQ(initial, "1/2");
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_F10, fcitx::KeyState::Shift)));
  EXPECT_NE(line().find(kOpenSenseIndex.Get()), std::string::npos);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_s)));
  const auto first = line();
  EXPECT_TRUE(first.ends_with(" 1 2 3 4 5 6 7 8 9"));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Page_Up)));
  EXPECT_EQ(line(), first);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_End)));
  const auto last = line();
  EXPECT_TRUE(last.ends_with(" 1→10 2→11 3→12"));
  for (auto sym : {FcitxKey_0, FcitxKey_4, FcitxKey_Right, FcitxKey_KP_9}) {
    EXPECT_TRUE(Press(fcitx::Key(sym)));
    EXPECT_EQ(line(), last);
  }
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Home)));
  EXPECT_EQ(line(), first);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Page_Down)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_KP_2, fcitx::KeyState::NumLock)));
  EXPECT_TRUE(line().starts_with(std::string(kSense.Get()) + " 11/12"));
  EXPECT_TRUE(line().ends_with(" 11/12  11. 辞書本文 "));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Down)));
  EXPECT_TRUE(line().ends_with(" 12/12  12. 辞書本文"));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Escape)));
  EXPECT_EQ(line(), initial);
  EXPECT_EQ(panel.candidateList(), list);
  EXPECT_EQ(list->cursorIndex(), 0);
  EXPECT_EQ(panel.clientPreedit().toString(), preedit);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, SenseIndexUsesOnlyOfferedLocalNativeHandles) {
  Start(true, false, config::Config::NO_CANDIDATE_MENU_KEY);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        NumberedUsage(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto line = [&] { return panel.auxDown().toString(); };
  const auto list = panel.candidateList();
  ASSERT_TRUE(list && compat::ActionsFor(*list));
  auto* actions = compat::ActionsFor(*list);
  const auto& word = list->candidate(0);
  auto find = [&](const std::string& label) {
    for (const auto& option : actions->candidateActions(word)) {
      EXPECT_EQ(option.text().find("辞書本文"), std::string::npos);
      if (option.text() == label) return option.id();
    }
    return -1;
  };
  const auto sense = std::string(kSense.Get());
  const auto preview = line();
  const int open = find(kOpenSenseIndex.Get());
  ASSERT_GT(open, 0);
  actions->triggerAction(list->candidate(1), open);
  EXPECT_EQ(line(), preview);
  actions->triggerAction(word, open);
  const int select = find(sense + " 1");
  ASSERT_GT(select, 0);
  EXPECT_EQ(find(sense + " 10"), -1);
  actions->triggerAction(word, find(kNextSenses.Get()));
  const auto later = line();
  EXPECT_NE(later.find("1→10"), std::string::npos);
  actions->triggerAction(word, select);
  EXPECT_EQ(line(), later);
  const int tenth = find(sense + " 10");
  ASSERT_GT(tenth, 0);
  actions->triggerAction(word, tenth);
  EXPECT_TRUE(line().starts_with(sense + " 10/12"));
  actions->triggerAction(word, find(kCloseUsage.Get()));
  EXPECT_EQ(line(), preview);
  actions->triggerAction(word, open);
  actions->triggerAction(word, find(kCloseSenseIndex.Get()));
  EXPECT_EQ(line(), preview);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, SenseIndexLeavesCandidateShortcutsOutsideThePicker) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        NumberedUsage(out);
        return true;
      })
      .WillOnce([](const KeyEvent& key, auto&, Output* out) {
        EXPECT_EQ(key.key_code(), '2');
        NumberedUsage(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_s)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_2)));
  EXPECT_TRUE(field->inputPanel().auxDown().toString().starts_with(
      std::string(kSense.Get()) + " 2/12"));
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_2, fcitx::KeyState::Repeat)));
  EXPECT_FALSE(Press(fcitx::Key(FcitxKey_2), true));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_2)));
}

TEST_F(BridgeTest, SenseIndexDoesNotInferNumbersFromAmbiguousText) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "1. 初め\n3. 飛び番号");
        return true;
      });
  ASSERT_TRUE(Press());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  EXPECT_EQ(field->inputPanel().auxDown().toString().find(kOpenSenseIndex.Get()),
            std::string::npos);
}

TEST_F(BridgeTest, SenseIndexRetiresWithItsSelection) {
  field->surroundingText().setText("前後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        NumberedUsage(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_s)));
  const auto old = panel.candidateList();
  ASSERT_TRUE(old && compat::ActionsFor(*old));
  const auto& word = old->candidate(0);
  auto* actions = compat::ActionsFor(*old);
  const auto options = actions->candidateActions(word);
  ASSERT_FALSE(options.empty());
  field->surroundingText().setCursor(2, 0);
  bridge->SetSurroundingAvailable(true);
  EXPECT_TRUE(panel.auxDown().empty());
  EXPECT_FALSE(actions->hasAction(word));
  for (const auto& item : options) actions->triggerAction(word, item.id());
  EXPECT_TRUE(panel.auxDown().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, SenseHeadingsStayLocalAndStaleActionsAreIgnored) {
  Start();
  const std::string first = "1. " + std::string(38, 'a');
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([&](auto&, auto&, Output* out) {
        OfferWithUsage(out, first + "\n2. 次\n3. 末");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto page = panel.candidateList();
  ASSERT_TRUE(page && compat::ActionsFor(*page));
  auto* actions = compat::ActionsFor(*page);
  const auto& word = page->candidate(0);
  auto find = [&](const MenuText& text) {
    for (const auto& action : actions->candidateActions(word)) {
      if (action.text() == text.Get()) return action.id();
    }
    return -1;
  };
  const auto footer = [&]() { return panel.auxDown().toString(); };
  const auto preview = footer();
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  EXPECT_NE(footer().find(kOpenNumberedUsage.Get()), std::string::npos);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_u)));
  const auto head = footer();
  const auto sense = std::string(kSense.Get());
  EXPECT_TRUE(head.starts_with(sense + " 1/3  "));
  ASSERT_EQ(panel.auxDown().size(), 2);
  EXPECT_TRUE(panel.auxDown().formatAt(0).test(fcitx::TextFormatFlag::Bold));
  EXPECT_FALSE(panel.auxDown().formatAt(1).test(fcitx::TextFormatFlag::Bold));
  EXPECT_TRUE(head.ends_with(" 1/4  " + first.substr(0, 32)));
  EXPECT_EQ(find(kPrevSense), -1);
  const int next = find(kNextSense);
  ASSERT_GE(next, 0);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Up)));
  EXPECT_EQ(footer(), head);
  actions->triggerAction(word, next);
  const auto middle = footer();
  EXPECT_TRUE(middle.starts_with(sense + " 2/3  "));
  EXPECT_TRUE(middle.ends_with(" 3/4  2. 次 "));
  actions->triggerAction(word, next);
  EXPECT_EQ(footer(), middle);
  ASSERT_GE(find(kPrevSense), 0);
  actions->triggerAction(word, find(kPrevSense));
  EXPECT_EQ(footer(), head);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Right)));
  EXPECT_TRUE(footer().starts_with(sense + " 1/3  "));
  EXPECT_TRUE(footer().ends_with(" 2/4  " + first.substr(32) + " "));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Up)));
  EXPECT_EQ(footer(), head);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Down)));
  EXPECT_EQ(footer(), middle);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Down)));
  EXPECT_EQ(find(kNextSense), -1);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Down)));
  EXPECT_TRUE(footer().ends_with(" 4/4  3. 末"));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Escape)));
  EXPECT_EQ(footer(), preview);
  EXPECT_EQ(panel.candidateList(), page);
  EXPECT_EQ(page->cursorIndex(), 0);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, UsagePagesNeverEditOrMoveCandidates) {
  Start();
  const std::string first(32, 'a'), second(32, 'b'), last = "末尾";
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([&](auto&, auto&, Output* out) {
        OfferWithUsage(out, first + second + last);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto page = panel.candidateList();
  ASSERT_TRUE(page && compat::ActionsFor(*page));
  const auto& word = page->candidate(0);
  const auto& other = page->candidate(1);
  auto* actions = compat::ActionsFor(*page);
  auto find = [&](const MenuText& text) {
    for (const auto& action : actions->candidateActions(word)) {
      if (action.text() == text.Get()) return action.id();
    }
    return -1;
  };
  auto footer = [&]() { return panel.auxDown().toString(); };
  const auto preview = footer();
  EXPECT_EQ(preview, "1/2  " + first + second.substr(0, 16) + "…");
  EXPECT_TRUE(actions->hasAction(word));
  EXPECT_FALSE(actions->hasAction(other));
  EXPECT_TRUE(actions->candidateActions(other).empty());
  ASSERT_EQ(actions->candidateActions(word).size(), 3);
  const int open = find(kOpenUsage);
  ASSERT_GE(open, 0);
  actions->triggerAction(other, open);
  EXPECT_EQ(footer(), preview);
  actions->triggerAction(word, open);
  EXPECT_EQ(footer(), std::string(kUsage.Get()) + " 1/3  " + first);
  EXPECT_EQ(find(kOpenUsage), -1);
  EXPECT_EQ(find(kPrevUsage), -1);
  EXPECT_EQ(find(kFirstUsage), -1);
  const int stale_last = find(kLastUsage);
  ASSERT_GE(stale_last, 0);
  const int next = find(kNextUsage);
  ASSERT_GE(next, 0);
  actions->triggerAction(word, next);
  actions->triggerAction(word, next);  // Stale menu from the previous page.
  actions->triggerAction(word, stale_last);
  EXPECT_EQ(footer(), std::string(kUsage.Get()) + " 2/3  " + second);
  EXPECT_EQ(find(kFirstUsage), -1);
  EXPECT_EQ(find(kLastUsage), -1);
  EXPECT_GT(find(kPin), Cmd::CommandType_MAX);
  EXPECT_GT(find(kDeleteFromHistory), Cmd::CommandType_MAX);
  EXPECT_NE(find(kPin), find(kDeleteFromHistory));
  actions->triggerAction(word, find(kNextUsage));
  EXPECT_EQ(footer(), std::string(kUsage.Get()) + " 3/3  " + last);
  EXPECT_EQ(find(kNextUsage), -1);
  EXPECT_EQ(find(kLastUsage), -1);
  ASSERT_GE(find(kFirstUsage), 0);
  actions->triggerAction(word, find(kFirstUsage));
  EXPECT_EQ(footer(), std::string(kUsage.Get()) + " 1/3  " + first);
  actions->triggerAction(word, find(kLastUsage));
  EXPECT_EQ(footer(), std::string(kUsage.Get()) + " 3/3  " + last);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_End)));
  EXPECT_EQ(footer(), std::string(kUsage.Get()) + " 3/3  " + last);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Home)));
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Home)));
  EXPECT_EQ(footer(), std::string(kUsage.Get()) + " 1/3  " + first);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_End)));
  EXPECT_EQ(footer(), std::string(kUsage.Get()) + " 3/3  " + last);
  actions->triggerAction(word, find(kPrevUsage));
  EXPECT_EQ(footer(), std::string(kUsage.Get()) + " 2/3  " + second);
  actions->triggerAction(word, find(kCloseUsage));
  EXPECT_EQ(footer(), preview);
  EXPECT_EQ(find(kOpenUsage), open);
  EXPECT_EQ(field->inputPanel().candidateList(), page);
  EXPECT_EQ(page->cursorIndex(), 0);
  EXPECT_EQ(panel.clientPreedit().toString(), "かな");
  EXPECT_EQ(panel.auxUp().toString(), "かな");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, UsageActionsRequireActiveListAndUnchangedTarget) {
  field->surroundingText().setText("前後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "最初");
        return true;
      })
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "次");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output*) {
        EXPECT_EQ(cmd.type(), Cmd::RESET_CONTEXT);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  auto old = panel.candidateList();
  ASSERT_TRUE(old && compat::ActionsFor(*old));
  const auto& word = old->candidate(0);
  const auto options = compat::ActionsFor(*old)->candidateActions(word);
  ASSERT_EQ(options.size(), 3);
  const int open = options.back().id();
  ASSERT_TRUE(Press());
  auto page = panel.candidateList();
  ASSERT_TRUE(page && page != old && compat::ActionsFor(*page));
  compat::ActionsFor(*old)->triggerAction(word, open);
  EXPECT_EQ(panel.auxDown().toString(), "1/2  次");
  const auto current = compat::ActionsFor(*page)->candidateActions(page->candidate(0));
  ASSERT_EQ(current.size(), 3);
  const int next_open = current.back().id();
  EXPECT_NE(next_open, open);
  compat::ActionsFor(*page)->triggerAction(page->candidate(0), open);
  EXPECT_EQ(panel.auxDown().toString(), "1/2  次");
  field->surroundingText().setCursor(0, 1);  // No notification yet.
  compat::ActionsFor(*page)->triggerAction(page->candidate(0), next_open);
  field->surroundingText().setCursor(1, 1);
  compat::ActionsFor(*page)->triggerAction(page->candidate(0), next_open);
  EXPECT_TRUE(panel.auxDown().empty());
  EXPECT_FALSE(compat::ActionsFor(*page)->hasAction(page->candidate(0)));
  bridge->Close();
  bridge.reset();
  compat::ActionsFor(*old)->triggerAction(word, open);
  EXPECT_TRUE(panel.auxDown().empty());
}

TEST_F(BridgeTest, RetiringUsageWithdrawsBothPagesAndMenu) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillRepeatedly([](auto&, auto&, Output* out) {
        OfferWithUsage(out, std::string(32, 'a') + "末尾");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  auto& panel = field->inputPanel();
  auto& text = field->surroundingText();
  auto retire = [&](auto change, bool replace = false) {
    text.setText("前後", 1, 1);
    bridge->SetSurroundingAvailable(true);
    ASSERT_TRUE(Press());
    auto page = panel.candidateList();
    ASSERT_TRUE(page && compat::ActionsFor(*page));
    const auto& word = page->candidate(0);
    auto* menu = compat::ActionsFor(*page);
    auto trigger = [&](const MenuText& label) {
      for (const auto& choice : menu->candidateActions(word)) {
        if (choice.text() != label.Get()) continue;
        menu->triggerAction(word, choice.id());
        return true;
      }
      return false;
    };
    ASSERT_TRUE(trigger(kOpenUsage));
    ASSERT_TRUE(trigger(kNextUsage));
    ASSERT_TRUE(panel.auxDown().toString().ends_with("2/2  末尾"));
    auto stale = menu->candidateActions(word);
    if (replace) panel.setAuxDown(fcitx::Text("別の欄"));
    change();
    text.setText("前後", 1, 1);
    bridge->SetSurroundingAvailable(true);
    EXPECT_FALSE(menu->hasAction(word));
    EXPECT_TRUE(menu->candidateActions(word).empty());
    for (const auto& action : stale) menu->triggerAction(word, action.id());
    EXPECT_EQ(panel.auxDown().toString(), replace ? "別の欄" : "");
    EXPECT_EQ(panel.auxUp().toString(), "かな");
    EXPECT_EQ(panel.clientPreedit().toString(), "かな");
    EXPECT_EQ(panel.candidateList(), page);
  };
  auto move = [&] {
    text.setCursor(0, 1);
    bridge->SetSurroundingAvailable(true);
  };
  retire(move);
  retire(move, true);
  retire([&] {
    text.setText("別文", 1, 1);
    bridge->SetSurroundingAvailable(true);
  });
  retire([&] { bridge->SetSurroundingAvailable(false); });
  retire([&] { bridge->ObserveCommit(); });
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ShowsUsageUntilHighlightMovesOneCandidateAcrossPages) {
  Start();
  Output reply;
  Offer(&reply);
  auto* window = reply.mutable_candidate_window();
  window->set_size(3);
  window->set_focused_index(1);
  window->mutable_candidate(0)->set_index(1);
  window->mutable_candidate(0)->set_pinned(true);
  auto* list = window->mutable_usages();
  list->set_delay(0);
  list->set_category(commands::USAGE);
  list->set_focused_index(0);
  auto* entry = list->add_information();
  entry->set_id(3);
  entry->set_description("用例");
  entry->add_candidate_id(42);
  window->mutable_candidate(0)->set_information_id(3);
  auto* all = reply.mutable_all_candidate_words();
  for (int id : {12, 42, -3}) all->add_candidates()->set_id(id);
  all->set_focused_index(1);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([&](auto&, auto&, Output* out) {
        *out = reply;
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::HIGHLIGHT_CANDIDATE);
        EXPECT_EQ(cmd.id(), -3);
        Show(out, "カナ");
        return true;
      });
  ASSERT_TRUE(Press());
  auto page = field->inputPanel().candidateList();
  ASSERT_TRUE(page && page->toCursorMovable());
  EXPECT_EQ(page->label(0).toString(), UseJapaneseMenu() ? "固 " : "Pin ");
  EXPECT_EQ(page->candidate(0).text().toString(), "表示");
  EXPECT_EQ(field->inputPanel().auxDown().toString(), "用例");
  page->toCursorMovable()->nextCandidate();
  EXPECT_TRUE(field->inputPanel().auxDown().empty());
  page->toCursorMovable()->prevCandidate();
}

// Keep IDs unrelated to the row, including zero and negative IDs.
Output FixedReply(int focus, int count = 5, int width = 2) {
  Output reply;
  Show(&reply, "かな");
  auto* window = reply.mutable_candidate_window();
  window->set_category(commands::CONVERSION);
  window->set_position(0);
  window->set_size(count);
  window->set_focused_index(focus);
  window->set_page_size(width);
  auto* footer = window->mutable_footer();
  footer->set_index_visible(true);
  footer->set_page_guide(std::to_string(1 + focus / width) + "/" +
                         std::to_string(1 + (count - 1) / width));
  auto* all = reply.mutable_all_candidate_words();
  all->set_category(commands::CONVERSION);
  all->set_focused_index(focus);
  for (int i = 0; i < count; ++i) {
    auto* word = all->add_candidates();
    word->set_index(i);
    word->set_id(i == 3 ? 0 : 17 - i * 9);
    word->set_value("候補" + std::to_string(i));
    if (i / width != focus / width) continue;
    auto* item = window->add_candidate();
    item->set_index(i);
    item->set_id(word->id());
    item->set_value(word->value());
  }
  return reply;
}

TEST_F(BridgeTest, PanelEpochRejectsStaleKeysBeforeSending) {
  for (bool selected : {false, true}) {
    for (auto symbol : {FcitxKey_Return, FcitxKey_KP_Enter, FcitxKey_Escape,
                        FcitxKey_space, FcitxKey_Henkan, FcitxKey_F7}) {
      SCOPED_TRACE(selected);
      SCOPED_TRACE(symbol);
      const int anchor = selected ? 3 : 1;
      field->surroundingText().setText("前東京後", 1, anchor);
      Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt,
            selected, !selected);
      int requests = 0;
      EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
          .WillRepeatedly([&](auto&, auto&, Output* out) {
            ++requests;
            Show(out, "かな");
            return true;
          });
      ASSERT_TRUE(Press());
      ASSERT_EQ(field->inputPanel().preedit().toString(), "かな");
      // Same endpoints, different document, no notification yet.
      field->surroundingText().setText("前東京末", 1, anchor);
      EXPECT_TRUE(Press(fcitx::Key(symbol)));
      EXPECT_EQ(requests, 1);
      EXPECT_FALSE(bridge->valid());
      EXPECT_TRUE(field->inputPanel().preedit().empty());
      EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
      EXPECT_TRUE(field->commits.empty());
      EXPECT_TRUE(field->deleted.empty());
    }
  }
}

TEST_F(BridgeTest, PanelEpochChecksCursorWithoutTextPermission) {
  field->surroundingText().setText("前後", 1, 1);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false, true);
  bridge->SetSurroundingAvailable(false);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& context, Output* out) {
        EXPECT_FALSE(context.has_preceding_text());
        EXPECT_FALSE(context.has_following_text());
        Offer(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  ASSERT_EQ(field->inputPanel().preedit().toString(), "かな");
  const auto page = field->inputPanel().candidateList();
  ASSERT_TRUE(page);
  field->surroundingText().setCursor(2, 2);
  page->candidate(0).select(field.get());
  EXPECT_FALSE(bridge->valid());
  EXPECT_FALSE(field->inputPanel().candidateList());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, PanelEpochReservesOneCommandPerDisplayedList) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        *out = FixedReply(0);
        return true;
      });
  ASSERT_TRUE(Press());
  const auto page = field->inputPanel().candidateList();
  ASSERT_TRUE(page && page->toPageable() && page->toPageable()->hasNext());
  int calls = 0;
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillRepeatedly([&](const Cmd& cmd, auto&, Output* out) {
        if (++calls == 1) {
          EXPECT_EQ(cmd.type(), Cmd::SELECT_CANDIDATE);
          page->toPageable()->next();  // Reentrant dispatch during IPC.
          *out = FixedReply(1);
        } else {
          EXPECT_EQ(cmd.type(), Cmd::CONVERT_NEXT_PAGE);
          *out = FixedReply(2);
        }
        return true;
      });
  page->candidate(1).select(field.get());
  ASSERT_EQ(calls, 1);
  const auto fresh = field->inputPanel().candidateList();
  ASSERT_TRUE(fresh && fresh != page && fresh->toPageable());
  page->toPageable()->next();
  EXPECT_EQ(calls, 1);
  fresh->toPageable()->next();
  EXPECT_EQ(calls, 2);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, PanelEpochPrivateObservationRevokesRetainedList) {
  const auto normal = field->capabilityFlags();
  for (bool native : {false, true}) {
    SCOPED_TRACE(native);
    Start();
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          OfferWithUsage(out, "語義本文");
          return true;
        });
    EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
    ASSERT_TRUE(Press());
    const auto page = field->inputPanel().candidateList();
    ASSERT_TRUE(page && compat::ActionsFor(*page));
    const auto& word = page->candidate(0);
    auto* actions = compat::ActionsFor(*page);
    const auto retained = actions->candidateActions(word);
    ASSERT_FALSE(retained.empty());
    field->setCapabilityFlags(normal | Flag::Sensitive);
    if (native) {
      EXPECT_TRUE(actions->candidateActions(word).empty());
    } else {
      word.select(field.get());
    }
    field->setCapabilityFlags(normal);
    EXPECT_TRUE(actions->candidateActions(word).empty());
    for (const auto& item : retained) actions->triggerAction(word, item.id());
    word.select(field.get());
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, PanelEpochNativeSenseEndpointsUseDistinctHandles) {
  Start(true, false, config::Config::NO_CANDIDATE_MENU_KEY);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        std::string body;
        for (int i = 1; i <= 28; ++i) {
          if (i > 1) body += "\n";
          body += std::to_string(i) + ". 語義本文";
        }
        OfferWithUsage(out, body);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto page = panel.candidateList();
  ASSERT_TRUE(page && compat::ActionsFor(*page));
  auto* actions = compat::ActionsFor(*page);
  const auto& word = page->candidate(0);
  const auto find = [&](const std::string& label) {
    for (const auto& option : actions->candidateActions(word)) {
      EXPECT_EQ(option.text().find("語義本文"), std::string::npos);
      if (option.text() == label) return option.id();
    }
    return -1;
  };
  const auto sense = std::string(kSense.Get());
  actions->triggerAction(word, find(kOpenSenseIndex.Get()));
  ASSERT_GT(find(sense + " 1"), 0);
  const int end = find(kLastSenses.Get());
  ASSERT_GT(end, 0);
  actions->triggerAction(word, end);
  ASSERT_GT(find(sense + " 28"), 0);
  EXPECT_EQ(find(kLastSenses.Get()), -1);
  const int home = find(kFirstSenses.Get());
  ASSERT_GT(home, 0);
  actions->triggerAction(word, find(kPrevSenses.Get()));
  ASSERT_GT(find(sense + " 19"), 0);
  EXPECT_EQ(find(kLastSenses.Get()), -1);  // Already reachable with Next.
  actions->triggerAction(word, home);  // Old page, same operation.
  ASSERT_GT(find(sense + " 19"), 0);
  actions->triggerAction(word, find(kFirstSenses.Get()));
  ASSERT_GT(find(sense + " 1"), 0);
  actions->triggerAction(word, find(kNextSenses.Get()));
  ASSERT_GT(find(sense + " 10"), 0);
  EXPECT_EQ(find(kFirstSenses.Get()), -1);
  actions->triggerAction(word, find(kLastSenses.Get()));
  actions->triggerAction(word, find(sense + " 28"));
  EXPECT_TRUE(panel.auxDown().toString().starts_with(sense + " 28/28"));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ChangedPanelDetectsSameLengthEditOutsideContextWindow) {
  const std::string prefix = "前日本語" + std::string(160, 'a');
  for (bool notify : {false, true}) {
    field->surroundingText().setText(prefix + "東", 4, 1);
    Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, true);
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          Offer(out);
          return true;
        });
    EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
    ASSERT_TRUE(Press());
    auto page = field->inputPanel().candidateList();
    ASSERT_TRUE(page);
    field->surroundingText().setText(prefix + "西", 4, 1);
    if (notify) {
      bridge->SetSurroundingAvailable(true);
    } else {
      EXPECT_TRUE(Press(fcitx::Key(FcitxKey_Return)));
    }
    EXPECT_FALSE(bridge->valid());
    page->candidate(0).select(field.get());
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, ChangedPanelNeverSendsOrdinaryOrShortcutKeys) {
  using State = fcitx::KeyState;
  using Key = fcitx::Key;
  for (bool selected : {true, false}) {
    for (const auto& raw : {Key(FcitxKey_a), Key(FcitxKey_1),
                            Key(FcitxKey_m, State::Ctrl),
                            Key(FcitxKey_Return, State::Ctrl),
                            Key(FcitxKey_Return, State::Shift),
                            Key(FcitxKey_a, State::Repeat),
                            Key(FcitxKey_Left)}) {
      SCOPED_TRACE(selected);
      SCOPED_TRACE(raw.sym());
      field->surroundingText().setText("前東京後", 1, 3);
      Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, true);
      EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
          .WillOnce([](auto&, auto&, Output* out) {
            Offer(out);
            return true;
          });
      EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
      ASSERT_TRUE(Press());
      field->surroundingText().setText("前大阪後", 1, selected ? 3 : 1);
      fcitx::KeyEvent event(field.get(), raw, false);
      std::optional<unsigned int> caret;
      EXPECT_TRUE(bridge->Key(event, &caret));
      const bool ordinary = raw.sym() == FcitxKey_a && !raw.states();
      EXPECT_EQ(caret.has_value(), !selected && ordinary);
      if (caret) {
        EXPECT_EQ(*caret, 1u);
      }
      EXPECT_FALSE(bridge->valid());
      EXPECT_TRUE(field->inputPanel().preedit().empty());
      EXPECT_TRUE(field->commits.empty());
      EXPECT_TRUE(field->deleted.empty());
    }
  }
}

TEST_F(BridgeTest, ChangedPanelNeverRestartsNestedOrAlreadySentInput) {
  for (bool success : {true, false}) {
    field->surroundingText().setText("前後", 1, 1);
    Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false, true);
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          Show(out, "かな");
          return true;
        })
        .WillOnce([&](auto&, auto&, Output* out) {
          field->surroundingText().setText("前末", 1, 1);
          fcitx::KeyEvent nested(field.get(), fcitx::Key(FcitxKey_a), false);
          std::optional<unsigned int> inside;
          EXPECT_TRUE(bridge->Key(nested, &inside));
          EXPECT_FALSE(inside);
          EXPECT_TRUE(bridge->valid());
          Show(out, "仮名");
          return success;
        });
    ASSERT_TRUE(Press());
    fcitx::KeyEvent event(field.get(), fcitx::Key(FcitxKey_b), false);
    std::optional<unsigned int> caret = 1;
    bridge->Key(event, &caret);
    EXPECT_FALSE(caret);
    EXPECT_FALSE(bridge->valid());
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, JumpsByValidatedServerIdAcrossFixedPages) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        *out = FixedReply(1);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::HIGHLIGHT_CANDIDATE);
        EXPECT_EQ(cmd.id(), -19);
        *out = FixedReply(4);
        return true;
      })
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::HIGHLIGHT_CANDIDATE);
        EXPECT_EQ(cmd.id(), -1);
        *out = FixedReply(2);
        return true;
      })
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::HIGHLIGHT_CANDIDATE);
        EXPECT_TRUE(cmd.has_id());
        EXPECT_EQ(cmd.id(), 0);
        *out = FixedReply(3);
        return true;
      });
  ASSERT_TRUE(Press());
  auto first = field->inputPanel().candidateList();
  ASSERT_TRUE(first && first->toPageable() && Capabilities(first)->toCursorModifiable());
  EXPECT_FALSE(first->toBulk());
  EXPECT_FALSE(Capabilities(first)->toBulkCursor());
  EXPECT_FALSE(first->toModifiable());
  EXPECT_EQ(first->toPageable()->totalPages(), 3);
  EXPECT_EQ(first->toPageable()->currentPage(), 0);
  for (int page : {-1, 0, 3, 100}) first->toPageable()->setPage(page);
  EXPECT_EQ(field->inputPanel().candidateList(), first);
  first->toPageable()->setPage(2);
  auto last = field->inputPanel().candidateList();
  ASSERT_TRUE(last && last->toPageable() && Capabilities(last)->toCursorModifiable());
  EXPECT_EQ(last->size(), 1);
  EXPECT_EQ(last->cursorIndex(), 0);
  EXPECT_TRUE(last->toPageable()->hasPrev());
  EXPECT_FALSE(last->toPageable()->hasNext());
  EXPECT_EQ(last->toPageable()->currentPage(), 2);
  EXPECT_EQ(last->toPageable()->totalPages(), 3);
  EXPECT_EQ(field->inputPanel().auxDown().toString(), "3/3");
  first->toPageable()->setPage(1);
  Capabilities(first)->toCursorModifiable()->setCursorIndex(0);
  for (int i : {-1, 0, 1, 100}) Capabilities(last)->toCursorModifiable()->setCursorIndex(i);
  EXPECT_EQ(field->inputPanel().candidateList(), last);
  last->toPageable()->setPage(1);
  auto middle = field->inputPanel().candidateList();
  ASSERT_TRUE(middle && middle->toPageable() && Capabilities(middle)->toCursorModifiable());
  EXPECT_EQ(middle->toPageable()->currentPage(), 1);
  EXPECT_EQ(middle->cursorIndex(), 0);
  Capabilities(middle)->toCursorModifiable()->setCursorIndex(1);
  EXPECT_EQ(middle->cursorIndex(), 0);  // immutable snapshot
  auto moved = field->inputPanel().candidateList();
  ASSERT_TRUE(moved);
  EXPECT_EQ(moved->cursorIndex(), 1);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, FixedPageCountUsesActualRowsAfterRewriting) {
  // "こう" can span 39 pages. The decoder's expansion budget is not a
  // protocol limit on the final candidate list.
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        *out = FixedReply(0, 346, 9);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::HIGHLIGHT_CANDIDATE);
        EXPECT_EQ(cmd.id(), 17 - 342 * 9);
        *out = FixedReply(342, 346, 9);
        return true;
      });
  ASSERT_TRUE(Press());
  auto first = field->inputPanel().candidateList();
  ASSERT_TRUE(first && first->toPageable());
  EXPECT_EQ(first->toPageable()->totalPages(), 39);
  first->toPageable()->setPage(38);
  auto last = field->inputPanel().candidateList();
  ASSERT_TRUE(last && last->toPageable());
  EXPECT_EQ(last->toPageable()->currentPage(), 38);
  EXPECT_EQ(last->size(), 4);
  EXPECT_EQ(last->cursorIndex(), 0);
  EXPECT_FALSE(last->toPageable()->hasNext());
  EXPECT_TRUE(field->commits.empty());
}

TEST_F(BridgeTest, SinglePageBulkCursorRoundTripsThroughTheServer) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        *out = FixedReply(0, 2);
        out->mutable_candidate_window()->clear_footer();
        out->clear_all_candidate_words();
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::HIGHLIGHT_CANDIDATE);
        EXPECT_EQ(cmd.id(), 8);
        *out = FixedReply(1, 2);
        return true;
      });
  ASSERT_TRUE(Press());
  auto page = field->inputPanel().candidateList();
  ASSERT_TRUE(page && page->toBulk() && Capabilities(page)->toBulkCursor());
  EXPECT_EQ(page->toBulk()->totalSize(), 2);
  EXPECT_EQ(&page->toBulk()->candidateFromAll(1), &page->candidate(1));
  EXPECT_EQ(Capabilities(page)->toBulkCursor()->globalCursorIndex(), 0);
  Capabilities(page)->toBulkCursor()->setGlobalCursorIndex(-1);
  Capabilities(page)->toBulkCursor()->setGlobalCursorIndex(2);
  Capabilities(page)->toBulkCursor()->setGlobalCursorIndex(1);
  auto moved = field->inputPanel().candidateList();
  ASSERT_TRUE(moved && Capabilities(moved)->toBulkCursor());
  EXPECT_EQ(Capabilities(moved)->toBulkCursor()->globalCursorIndex(), 1);
  EXPECT_EQ(page->cursorIndex(), 0);
  EXPECT_TRUE(field->commits.empty());
}

TEST_F(BridgeTest, SlidingAndAmbiguousSnapshotsNeverAdvertiseRandomAccess) {
  Start();
  Output reply;
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillRepeatedly([&](auto&, auto&, Output* out) {
        *out = reply;
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  auto check = [&](void (*change)(commands::CandidateWindow&,
                                 commands::CandidateList&)) {
    reply = FixedReply(2);
    change(*reply.mutable_candidate_window(), *reply.mutable_all_candidate_words());
    ASSERT_TRUE(Press());
    auto page = field->inputPanel().candidateList();
    ASSERT_TRUE(page && page->toPageable());
    EXPECT_EQ(page->toPageable()->totalPages(), -1);
    EXPECT_EQ(page->toPageable()->currentPage(), -1);
    EXPECT_TRUE(page->toPageable()->hasPrev());
    EXPECT_TRUE(page->toPageable()->hasNext());
    EXPECT_FALSE(page->toBulk());
    page->toPageable()->setPage(0);
  };
  check([](auto& w, auto&) { w.mutable_footer()->clear_page_guide(); });
  check([](auto& w, auto&) { w.mutable_footer()->set_page_guide("1/3"); });
  check([](auto& w, auto&) { w.set_page_size(0); });
  check([](auto& w, auto&) { w.set_size(6); });
  check([](auto& w, auto&) { w.set_size(UINT32_MAX); });
  check([](auto& w, auto&) { w.set_category(commands::PREDICTION); });
  check([](auto& w, auto&) { w.mutable_candidate(0)->set_value("別"); });
  check([](auto& w, auto&) { w.mutable_candidate(1)->set_id(99); });
  check([](auto&, auto& a) { a.set_focused_index(3); });
  check([](auto&, auto& a) { a.mutable_candidates(4)->set_index(3); });
  check([](auto&, auto& a) { a.mutable_candidates(0)->clear_id(); });
  check([](auto&, auto& a) { a.mutable_candidates(0)->set_id(-19); });
  check([](auto& w, auto&) { w.mutable_candidate(1)->clear_id(); });
  auto page = field->inputPanel().candidateList();
  ASSERT_TRUE(page && Capabilities(page)->toCursorModifiable());
  Capabilities(page)->toCursorModifiable()->setCursorIndex(1);
  EXPECT_EQ(page->cursorIndex(), 0);
}

TEST_F(BridgeTest, AmbiguousRowsKeepPreeditButNoCandidateActions) {
  Start();
  Output reply;
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillRepeatedly([&](auto&, auto&, Output* out) {
        *out = reply;
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  auto check = [&](auto change) {
    reply = FixedReply(2);
    change(*reply.mutable_candidate_window());
    ASSERT_TRUE(Press());
    EXPECT_FALSE(field->inputPanel().candidateList());
    EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
    EXPECT_TRUE(field->inputPanel().auxDown().empty());
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  };
  check([](auto& w) { w.mutable_candidate(1)->set_id(w.candidate(0).id()); });
  check([](auto& w) { w.mutable_candidate(1)->set_index(2); });
  check([](auto& w) { w.mutable_candidate(1)->set_index(4); });
  check([](auto& w) { w.mutable_candidate(1)->clear_index(); });
  check([](auto& w) { w.mutable_candidate(1)->clear_value(); });
  check([](auto& w) { w.set_focused_index(0); });
  check([](auto& w) { w.set_size(3); });
}

TEST_F(BridgeTest, ReplacedPanelRevokesOldListWithoutAnotherKey) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        OfferWithUsage(out, "元の用例");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  auto old = panel.candidateList();
  ASSERT_TRUE(old && compat::ActionsFor(*old) && Capabilities(old)->toCursorModifiable());
  const auto& word = old->candidate(0);
  auto replacement = std::make_unique<fcitx::CommonCandidateList>();
  panel.setCandidateList(std::move(replacement));
  panel.setAuxDown(fcitx::Text("別の表示"));
  word.select(field.get());
  Capabilities(old)->toCursorModifiable()->setCursorIndex(1);
  for (const auto& action : compat::ActionsFor(*old)->candidateActions(word)) {
    compat::ActionsFor(*old)->triggerAction(word, action.id());
  }
  EXPECT_EQ(panel.auxDown().toString(), "別の表示");
  EXPECT_EQ(panel.clientPreedit().toString(), "かな");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, HighlightReplyCannotEditTheDocument) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        *out = FixedReply(0);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::HIGHLIGHT_CANDIDATE);
        *out = FixedReply(1);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("確定不可");
        return true;
      });
  ASSERT_TRUE(Press());
  auto page = field->inputPanel().candidateList();
  ASSERT_TRUE(page && Capabilities(page)->toCursorModifiable());
  Capabilities(page)->toCursorModifiable()->setCursorIndex(1);
  EXPECT_FALSE(field->inputPanel().candidateList());
  EXPECT_FALSE(bridge->valid());
  EXPECT_EQ(page->cursorIndex(), 0);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, CandidateCannotRequestReconversionOfTheDocument) {
  field->surroundingText().setText("前東京後", 1, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Offer(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::SELECT_CANDIDATE);
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  ASSERT_TRUE(Press());
  auto page = field->inputPanel().candidateList();
  ASSERT_TRUE(page);
  page->candidate(0).select(field.get());
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, SelectionRoundTripRevokesAllCandidateActions) {
  field->surroundingText().setText("前𠮷田後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        *out = FixedReply(0);
        auto* window = out->mutable_candidate_window();
        window->set_pin_reading("かな");
        auto* item = window->mutable_candidate(0);
        item->set_pin_eligible(true);
        item->mutable_annotation()->set_deletable(true);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  auto page = field->inputPanel().candidateList();
  ASSERT_TRUE(page && compat::ActionsFor(*page) && page->toCursorMovable() &&
              Capabilities(page)->toCursorModifiable() && page->toPageable());
  const auto& word = page->candidate(0);
  const auto offered = compat::ActionsFor(*page)->candidateActions(word);
  ASSERT_EQ(offered.size(), 2);
  field->surroundingText().setCursor(3, 1);
  bridge->SetSurroundingAvailable(true);
  word.select(field.get());
  field->surroundingText().setCursor(1, 1);
  bridge->SetSurroundingAvailable(true);
  word.select(field.get());
  Capabilities(page)->toCursorModifiable()->setCursorIndex(1);
  page->toCursorMovable()->nextCandidate();
  page->toPageable()->next();
  page->toPageable()->setPage(2);
  for (const auto& action : offered) {
    compat::ActionsFor(*page)->triggerAction(word, action.id());
  }
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
}

TEST_F(BridgeTest, CandidateChecksLiveCursorAndBoundedText) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillRepeatedly([](auto&, auto&, Output* out) {
        Offer(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  auto& text = field->surroundingText();
  auto check = [&](auto change) {
    text.setText("前東京後", 1, 1);
    bridge->SetSurroundingAvailable(true);
    ASSERT_TRUE(Press());
    auto page = field->inputPanel().candidateList();
    ASSERT_TRUE(page && Capabilities(page)->toBulkCursor());
    change();
    page->candidate(0).select(field.get());
  };
  check([&] { text.setCursor(1, 3); });
  check([&] { text.setCursor(2, 2); });
  check([&] { text.setText("前大阪後", 1, 1); });
  check([&] { text.invalidate(); });
  check([&] { bridge->SetSurroundingAvailable(false); });
  check([&] {
    text.setText("前大阪後", 1, 1);
    bridge->SetSurroundingAvailable(true);
    text.setText("前東京後", 1, 1);
    bridge->SetSurroundingAvailable(true);
  });
  check([&] { bridge->ObserveCommit(); });
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, FirstUnselectedAndRepeatedReportsPreserveCandidate) {
  field->surroundingText().invalidate();
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillRepeatedly([](auto&, auto&, Output* out) {
        Offer(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([&](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::SELECT_CANDIDATE);
        bridge->SetSurroundingAvailable(true);
        Show(out, "仮名");
        return true;
      });
  ASSERT_TRUE(Press());
  auto page = field->inputPanel().candidateList();
  ASSERT_TRUE(page);
  for (int i = 0; i < 2; ++i) {
    field->surroundingText().setText("前東京後", 1, 1);
    bridge->SetSurroundingAvailable(true);
  }
  page->candidate(0).select(field.get());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "仮名");
  field->surroundingText().invalidate();
  bridge->SetSurroundingAvailable(true);
  ASSERT_TRUE(Press());
  page = field->inputPanel().candidateList();
  ASSERT_TRUE(page);
  field->surroundingText().setText("前東京後", 1, 3);
  bridge->SetSurroundingAvailable(true);
  page->candidate(0).select(field.get());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
}

TEST_F(BridgeTest, PostCommitPageWaitsForTheNewUnselectedCaret) {
  field->surroundingText().setText("前", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Offer(out);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("文");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::SELECT_CANDIDATE);
        Show(out, "仮名");
        return true;
      });
  ASSERT_TRUE(Press());
  auto page = field->inputPanel().candidateList();
  ASSERT_TRUE(page);
  bridge->ObserveCommit();
  field->surroundingText().setText("前文", 2, 2);
  bridge->SetSurroundingAvailable(true);
  page->candidate(0).select(field.get());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "仮名");
  EXPECT_EQ(field->commits, std::vector<std::string>({"文"}));
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, CandidateCommitRaceInvalidatesClientAndReplay) {
  for (bool notify : {true, false}) {
    field->surroundingText().setText("前東京後", 1, 1);
    Start();
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          Offer(out);
          return true;
        });
    EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
        .WillOnce([&](const Cmd& cmd, auto&, Output* out) {
          EXPECT_EQ(cmd.type(), Cmd::SELECT_CANDIDATE);
          field->surroundingText().setCursor(1, 3);
          if (notify) bridge->SetSurroundingAvailable(true);
          out->set_consumed(true);
          out->mutable_result()->set_type(commands::Result::STRING);
          out->mutable_result()->set_value("仮名");
          return true;
        });
    ASSERT_TRUE(Press());
    auto page = field->inputPanel().candidateList();
    ASSERT_TRUE(page);
    page->candidate(0).select(field.get());
    EXPECT_FALSE(bridge->valid());
    EXPECT_FALSE(field->inputPanel().candidateList());
    page->candidate(0).select(field.get());
    EXPECT_FALSE(Press(fcitx::Key(FcitxKey_Return)));
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, HideUsesCurrentWordWithNoHistoryFallback) {
  Start();
  const auto offer = [](Output* out, int generation) {
    Offer(out);
    out->clear_live_conversion();
    auto* window = out->mutable_candidate_window();
    window->set_candidate_page_generation(generation);
    auto* annotation = window->mutable_candidate(0)->mutable_annotation();
    annotation->clear_deletable();
    annotation->set_suppressible(true);
  };
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([&](auto&, auto&, Output* out) {
        offer(out, 15);
        return true;
      });
  int generation = 15;
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .Times(2)
      .WillRepeatedly([&](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::SUPPRESS_CANDIDATE);
        EXPECT_EQ(cmd.id(), 42);
        EXPECT_EQ(cmd.text(), "仮名");
        EXPECT_EQ(cmd.pin_reading(), "かな");
        EXPECT_EQ(cmd.candidate_page_generation(), generation);
        offer(out, ++generation);
        return true;
      });
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  auto list = panel.candidateList();
  ASSERT_TRUE(list && compat::ActionsFor(*list));
  const auto& word = list->candidate(0);
  auto* actions = compat::ActionsFor(*list);
  const auto offered = actions->candidateActions(word);
  ASSERT_EQ(offered.size(), 2);
  EXPECT_EQ(offered.back().text(), kHideCandidate.Get());
  EXPECT_GT(offered.back().id(), Cmd::CommandType_MAX);
  actions->triggerAction(word, Cmd::DELETE_CANDIDATE_FROM_HISTORY);
  actions->triggerAction(word, Cmd::SUPPRESS_CANDIDATE);
  EXPECT_EQ(generation, 15);
  actions->triggerAction(word, offered.back().id());
  EXPECT_EQ(generation, 16);
  actions->triggerAction(word, offered.back().id());
  auto next = panel.candidateList();
  ASSERT_TRUE(next && compat::ActionsFor(*next));
  compat::ActionsFor(*next)->triggerAction(next->candidate(0), offered.back().id());
  EXPECT_EQ(generation, 16);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_Menu)));
  EXPECT_EQ(panel.auxDown().toString(),
            std::string("Menu  P: ") + kPin.Get() + "  H: " + kHideCandidate.Get());
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_h)));
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_h, fcitx::KeyState::Repeat)));
  EXPECT_EQ(generation, 17);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, NativeHandlesStayWithTheIssuingWordAndList) {
  Start();
  int round = 0;
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillRepeatedly([&](auto&, auto&, Output* out) {
        Offer(out);
        auto* list = out->mutable_candidate_window();
        list->set_size(2);
        list->mutable_candidate(0)->set_value(++round == 1 ? "仮名" : "加奈");
        auto* second = list->add_candidate();
        *second = list->candidate(0);
        second->set_id(43);
        second->set_index(1);
        second->set_value("佳奈");
        return true;
      });
  // Different rows may offer identical labels. The converter may reuse ID
  // 42 on a replacement list even when the candidate value has changed.
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  auto& panel = field->inputPanel();
  const auto old = panel.candidateList();
  ASSERT_TRUE(old && compat::ActionsFor(*old));
  const auto offered = compat::ActionsFor(*old)->candidateActions(old->candidate(0));
  ASSERT_EQ(offered.size(), 2);
  ASSERT_TRUE(Press());
  const auto page = panel.candidateList();
  ASSERT_TRUE(page && page != old && compat::ActionsFor(*page));
  auto* actions = compat::ActionsFor(*page);
  const auto first = actions->candidateActions(page->candidate(0));
  const auto second = actions->candidateActions(page->candidate(1));
  ASSERT_EQ(first.size(), 2);
  ASSERT_EQ(second.size(), 2);
  for (int i : {0, 1}) {
    EXPECT_NE(offered[i].id(), first[i].id());
    EXPECT_NE(first[i].id(), second[i].id());
    actions->triggerAction(page->candidate(0), offered[i].id());
    actions->triggerAction(page->candidate(1), first[i].id());
  }
  EXPECT_EQ(page, panel.candidateList());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, NativeUnpinAndHistoryUseFreshHandles) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Offer(out);
        out->mutable_candidate_window()->mutable_candidate(0)->set_pinned(true);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::UNPIN_CANDIDATE);
        EXPECT_EQ(cmd.id(), 42);
        EXPECT_EQ(cmd.text(), "仮名");
        EXPECT_EQ(cmd.pin_reading(), "かな");
        Offer(out);
        return true;
      })
      .WillOnce([](const Cmd& cmd, auto&, Output*) {
        EXPECT_EQ(cmd.type(), Cmd::DELETE_CANDIDATE_FROM_HISTORY);
        EXPECT_EQ(cmd.id(), 42);
        EXPECT_FALSE(cmd.has_text());
        return true;
      });
  ASSERT_TRUE(Press());
  for (const auto& label : {kUnpin, kDeleteFromHistory}) {
    const auto page = field->inputPanel().candidateList();
    ASSERT_TRUE(page && compat::ActionsFor(*page));
    auto* actions = compat::ActionsFor(*page);
    const auto& word = page->candidate(0);
    const auto choices = actions->candidateActions(word);
    const auto found = std::find_if(choices.begin(), choices.end(),
                                    [&](const auto& item) {
                                      return item.text() == label.Get();
                                    });
    ASSERT_NE(found, choices.end());
    ASSERT_GT(found->id(), Cmd::CommandType_MAX);
    actions->triggerAction(word, found->id());
  }
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ActionsBindRawValueAndReadingToPage) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Offer(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::PIN_CANDIDATE);
        EXPECT_EQ(cmd.text(), "仮名");
        EXPECT_EQ(cmd.pin_reading(), "かな");
        EXPECT_EQ(cmd.id(), 42);
        Offer(out);
        return true;
      });
  ASSERT_TRUE(Press());
  auto page = field->inputPanel().candidateList();
  ASSERT_TRUE(page && compat::ActionsFor(*page));
  const auto& word = page->candidate(0);
  auto* actions = compat::ActionsFor(*page);
  const auto offered = actions->candidateActions(word);
  ASSERT_EQ(offered.size(), 2);
  ASSERT_EQ(offered.front().text(), kPin.Get());
  actions->triggerAction(word, Cmd::UNPIN_CANDIDATE);
  actions->triggerAction(word, Cmd::PIN_CANDIDATE);
  actions->triggerAction(word, Cmd::DELETE_CANDIDATE_FROM_HISTORY);
  ASSERT_EQ(page, field->inputPanel().candidateList());
  actions->triggerAction(word, offered.front().id());
  actions->triggerAction(word, offered.back().id());
  ASSERT_NE(page, field->inputPanel().candidateList());
  actions->triggerAction(field->inputPanel().candidateList()->candidate(0),
                         offered.front().id());
}

TEST_F(BridgeTest, IncognitoAndSensitiveDisableActions) {
  for (bool sensitive : {false, true}) {
    if (sensitive) field->setCapabilityFlags(Flag::Sensitive);
    Start(true, !sensitive);
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          OfferWithUsage(out, "用例");
          return true;
        });
    ASSERT_TRUE(Press());
    const auto page = field->inputPanel().candidateList();
    ASSERT_TRUE(page);
    EXPECT_FALSE(compat::ActionsFor(*page));
    EXPECT_EQ(field->inputPanel().auxDown().toString(), "1/2");
    EXPECT_EQ(field->inputPanel().auxUp().toString(), sensitive ? "" : "かな");
  }
}

TEST_F(BridgeTest, LostKeyReplyProtectsOnlyReportedSelection) {
  for (bool selected : {true, false}) {
    field->surroundingText().setText("前東京後", 1, selected ? 3 : 1);
    Start();
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(Return(false));
    EXPECT_EQ(Press(fcitx::Key(FcitxKey_space)), selected);
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, QuarantinedCollapseCannotRestoreDualPurposeSpace) {
  const auto normal = field->capabilityFlags();
  const auto restricted = normal | Flag::Sensitive;
  SurroundingAccess access;
  auto& cache = field->surroundingText();
  field->setCapabilityFlags(restricted);
  access.Capabilities(normal, *field, true);
  cache.setText("前大阪後", 1, 1);
  access.Update(*field, true);
  field->setCapabilityFlags(normal);
  access.Capabilities(restricted, *field, true);
  Start();
  const auto report = [&] {
    access.Update(*field, true);
    bridge->ReceiveSurrounding(access);
  };
  cache.setCursor(1, 3);
  report();
  cache.setCursor(1, 1);
  report();
  bool held = true;
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .Times(2)
      .WillRepeatedly([&](auto&, const Context& ctx, Output* out) {
        EXPECT_EQ(ctx.suppress_selection_space_fallback(), held);
        EXPECT_EQ(ctx.has_preceding_text(), !held);
        EXPECT_TRUE(ctx.preceding_text().empty());
        EXPECT_TRUE(ctx.following_text().empty());
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value(" ");
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  cache.setText("", 0, 0);
  report();
  held = false;
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_EQ(field->commits, std::vector<std::string>{" "});
}

TEST_F(BridgeTest, ReconnectedSelectionVetoNeedsNoReadableSnapshot) {
  field->surroundingText().setText("前𠮷田後", 3, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(Return(false));
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  Start();
  bridge->SetSurroundingAvailable(false);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .Times(2)
      .WillRepeatedly([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  field->surroundingText().setText("前𠮷田後", 3, 3);
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_EQ(field->commits, std::vector<std::string>{"　"});
}

TEST_F(BridgeTest, SelectedSpaceRespectsPassThroughAndExplicitInsertion) {
  field->surroundingText().setText("東京", 0, 2);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce(Return(true))
      .WillOnce([](const auto&, const auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        return true;
      });
  EXPECT_FALSE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_EQ(field->commits, std::vector<std::string>{"　"});
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, SelectionClearedDuringKeyRpcNeverReceivesFallback) {
  field->surroundingText().setText("前東京後", 3, 1);
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([this](auto&, auto&, Output* out) {
        field->surroundingText().setText("前東京後", 3, 3);
        bridge->SetSurroundingAvailable(true);
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value(" ");
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ExplicitReverseDoesNotTargetNewSelection) {
  field->surroundingText().setText("前東京後", 1, 3);
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([this](auto&, auto&, Output* out) {
        field->surroundingText().setText("前京都後", 1, 3);
        bridge->SetSurroundingAvailable(true);
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  EXPECT_TRUE(Press(
      fcitx::Key(FcitxKey_R, fcitx::KeyStates(fcitx::KeyState::Ctrl) | fcitx::KeyState::Shift)));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, FocusChangeDuringKeyRpcRejectsLateSpaceResult) {
  field->surroundingText().setText("前東京後", 3, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([this](auto&, auto&, Output* out) {
        field->focusOut();
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value(" ");
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, SelectionIsNeverOverwrittenByFallbackSpace) {
  for (const std::string& value :
       {std::string("仮名"), std::string(600, 'a'), std::string("\uFFFC")}) {
    StartRetained();
    field->surroundingText().setText(value, 0,
                                     value.size() == 600 ? 600
                                     : value == "仮名"   ? 2
                                                         : 1);
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          out->set_consumed(true);
          out->mutable_result()->set_type(commands::Result::STRING);
          out->mutable_result()->set_value(" ");
          out->mutable_callback()->mutable_session_command()->set_type(
              Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
          return true;
        });
    if (value == "仮名") {
      EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
          .WillOnce(Return(true));
    } else {
      EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
    }
    ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
    EXPECT_TRUE(field->commits.empty());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, OrdinarySpacePreservedAndSnapshotInvalidatedAfterCommit) {
  field->surroundingText().setText("前", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_EQ(ctx.preceding_text(), "前");
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      })
      .WillOnce([](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.local_lexicon_normal_input());
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        Show(out, "かな");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_space)));
  ASSERT_TRUE(Press());
  EXPECT_EQ(field->commits, std::vector<std::string>{"　"});
}

TEST_F(BridgeTest, UndoRequiresAnObservedEditBeforeRollingBackLearning) {
  struct Case {
    const char* before;
    uint32_t cursor;
    uint32_t anchor;
    const char* after;
    uint32_t caret;
    bool accepted;
  };
  constexpr Case kCases[] = {
      // The first post-commit report cannot identify an unknown edit.
      {nullptr, 0, 0, "前東京後", 3, false},
      // The application refused the replacement, then collapsed either
      // selection at the end of a different occurrence of the same word.
      {"前東京京都後", 3, 5, "前東京京都後", 3, false},
      {"前東京京都後", 5, 3, "前東京京都後", 3, false},
      // Matching the predicted caret alone is insufficient. A move over
      // existing text has the wrong length; reselecting identical text
      // and merely collapsing it is indistinguishable from a replacement.
      {"前東京後", 1, 1, "前東京後", 3, false},
      {"前東京後", 1, 3, "前東京後", 3, false},
      // Genuine replacements in both directions, including a length change.
      {"前東京京都後", 3, 5, "前東京東京後", 5, true},
      {"前東京京都後", 5, 3, "前東京東京後", 5, true},
      {"前大阪府後", 4, 1, "前東京後", 3, true},
  };
  for (const auto& test : kCases) {
    SCOPED_TRACE(&test - kCases);
    field->commits.clear();
    field->deleted.clear();
    if (test.before) {
      field->surroundingText().setText(test.before, test.cursor, test.anchor);
    } else {
      field->surroundingText().invalidate();
    }
    Start();
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](const auto&, const auto&, Output* out) {
          out->set_consumed(true);
          out->mutable_result()->set_type(commands::Result::STRING);
          out->mutable_result()->set_value("東京");
          return true;
        })
        .WillOnce([](const auto&, const auto&, Output* out) {
          out->set_consumed(true);
          out->mutable_callback()->mutable_session_command()->set_type(Cmd::UNDO);
          return true;
        });
    ASSERT_TRUE(Press());
    bridge->ObserveCommit();
    ASSERT_EQ(field->commits, std::vector<std::string>{"東京"});
    field->surroundingText().setText(test.after, test.caret, test.caret);
    bridge->SetSurroundingAvailable(true);
    if (test.accepted) {
      EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
          .WillOnce([](const Cmd& cmd, const Context&, Output* out) {
            EXPECT_EQ(cmd.type(), Cmd::UNDO);
            out->mutable_deletion_range()->set_offset(-2);
            out->mutable_deletion_range()->set_length(2);
            return true;
          });
    } else {
      EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
    }
    ASSERT_TRUE(Press(fcitx::Key(FcitxKey_BackSpace, fcitx::KeyState::Ctrl)));
    EXPECT_TRUE(bridge->valid());
    if (test.accepted) {
      ASSERT_EQ(field->deleted.size(), 1);
      EXPECT_EQ(field->deleted.front(), std::make_pair(-2, 2u));
    } else {
      EXPECT_TRUE(field->deleted.empty());
    }
  }
}

TEST_F(BridgeTest, UndoRequiresExactCommitBeforeAndAfterRpc) {
  for (int trial = 0; trial < 4; ++trial) {
    SCOPED_TRACE(trial);
    field->surroundingText().setText("", 0, 0);
    Start();
    field->deleted.clear();
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          out->set_consumed(true);
          out->mutable_result()->set_type(commands::Result::STRING);
          out->mutable_result()->set_value("日本語");
          return true;
        })
        .WillOnce([](auto&, auto&, Output* out) {
          out->set_consumed(true);
          out->mutable_callback()->mutable_session_command()->set_type(
              Cmd::UNDO);
          return true;
        });
    ASSERT_TRUE(Press());
    field->surroundingText().setText(trial == 0 ? "英会話" : "日本語", 3, 3);
    bridge->SetSurroundingAvailable(true);
    if (trial == 0) {
      EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
    } else {
      EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
          .WillOnce([this, trial](const Cmd& cmd, const Context&, Output* out) {
            EXPECT_EQ(cmd.type(), Cmd::UNDO);
            if (trial == 1) field->surroundingText().setText("英会話", 3, 3);
            out->mutable_deletion_range()->set_length(trial == 2 ? 2 : 3);
            out->mutable_deletion_range()->set_offset(trial == 2 ? -2 : -3);
            return true;
          });
    }
    ASSERT_TRUE(Press());
    EXPECT_EQ(field->deleted.size(), trial == 3 ? 1u : 0u);
    EXPECT_EQ(bridge->valid(), trial == 0 || trial == 3);
  }
}

void BridgeTest::CheckPhysicalUndo(bool moved, bool notify, bool selected_first) {
  field->surroundingText().setText("𠮷田と", 3, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const auto&, const auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("𠮷田");
        return true;
      })
      .WillOnce([](const auto&, const auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(Cmd::UNDO);
        return true;
      });
  ASSERT_TRUE(Press());
  bridge->ObserveCommit();
  field->surroundingText().setText("𠮷田と𠮷田", 5, selected_first ? 3 : 5);
  bridge->SetSurroundingAvailable(true);
  // Mouse movement before the next physical key, outside either RPC.
  if (moved) field->surroundingText().setCursor(2, 2);
  if (notify) bridge->SetSurroundingAvailable(true);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillRepeatedly([moved](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_FALSE(moved) << "Undo must not reach the server after a move";
        EXPECT_EQ(cmd.type(), Cmd::UNDO);
        out->mutable_deletion_range()->set_offset(-2);
        out->mutable_deletion_range()->set_length(2);
        return true;
      });
  ASSERT_TRUE(Press(fcitx::Key(FcitxKey_BackSpace, fcitx::KeyState::Ctrl)));
  EXPECT_EQ(field->commits, std::vector<std::string>{"𠮷田"});
  if (moved) {
    EXPECT_TRUE(field->deleted.empty());
  } else {
    ASSERT_EQ(field->deleted.size(), 1);
    EXPECT_EQ(field->deleted.front(), std::make_pair(-2, 2u));
  }
}

TEST_F(BridgeTest, FirstSelectionCannotAuthorizeAnotherOccurrence) {
  CheckPhysicalUndo(/*moved=*/true, /*notify=*/true, /*selected_first=*/true);
}

TEST_F(BridgeTest, PhysicalUndoRejectsMoveBeforeKey) {
  CheckPhysicalUndo(/*moved=*/true, /*notify=*/true);
}

TEST_F(BridgeTest, PhysicalUndoRejectsMoveBeforeKeyWithoutNotification) {
  CheckPhysicalUndo(/*moved=*/true, /*notify=*/false);
}

TEST_F(BridgeTest, PhysicalUndoAcceptsDuplicateNotification) {
  CheckPhysicalUndo(/*moved=*/false, /*notify=*/true);
}

void BridgeTest::CheckUndoAcrossCursorMove(bool notify) {
  for (const bool during_key : {true, false}) {
    SCOPED_TRACE(during_key);
    field->surroundingText().setText("𠮷田と", 3, 3);
    Start();
    field->commits.clear();
    field->deleted.clear();
    const auto move = [this, notify] {
      field->surroundingText().setCursor(2, 2);
      if (notify) bridge->SetSurroundingAvailable(true);
    };
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](const auto&, const auto&, Output* out) {
          out->set_consumed(true);
          out->mutable_result()->set_type(commands::Result::STRING);
          out->mutable_result()->set_value("𠮷田");
          return true;
        })
        .WillOnce([move, during_key](const auto&, const auto&, Output* out) {
          if (during_key) move();
          out->set_consumed(true);
          auto* action = out->mutable_callback()->mutable_session_command();
          action->set_type(Cmd::UNDO);
          return true;
        });
    ASSERT_TRUE(Press());
    field->surroundingText().setText("𠮷田と𠮷田", 5, 5);
    bridge->SetSurroundingAvailable(true);
    if (during_key) {
      EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
    } else {
      EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
          .WillOnce([move](const Cmd& cmd, const Context&, Output* out) {
            EXPECT_EQ(cmd.type(), Cmd::UNDO);
            move();
            out->mutable_deletion_range()->set_offset(-2);
            out->mutable_deletion_range()->set_length(2);
            return true;
          });
    }
    EXPECT_TRUE(Press(fcitx::Key(FcitxKey_BackSpace, fcitx::KeyState::Ctrl)));
    EXPECT_TRUE(field->deleted.empty());
    EXPECT_EQ(field->commits, std::vector<std::string>{"𠮷田"});
  }
}

TEST_F(BridgeTest, UndoCannotRetargetAnotherOccurrenceOfTheSameWord) {
  CheckUndoAcrossCursorMove(/*notify=*/true);
}

TEST_F(BridgeTest, PositionChangeBeforeNotificationVetoesUndoAtEitherRpc) {
  CheckUndoAcrossCursorMove(/*notify=*/false);
}

TEST_F(BridgeTest, RejectsUnboundedAndUnsupportedCursorDeletion) {
  for (int count : {2, 7}) {
    Start();
    field->surroundingText().setText("「」", 1, 1);
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([count](auto&, auto&, Output* out) {
          Show(out, "かな");
          out->mutable_deletion_range()->set_length(count);
          out->mutable_deletion_range()->set_offset(-1);
          return true;
        });
    ASSERT_TRUE(Press());
    EXPECT_FALSE(bridge->valid());
    EXPECT_TRUE(field->deleted.empty());
  }
}

TEST_F(BridgeTest, FocusProfileReplacementInvalidatesVisualPreference) {
  EXPECT_FALSE(ProfileRevision::Read(""));
  EXPECT_FALSE(ProfileRevision::Read("config1.db"));
  std::string dir = ::testing::TempDir() + "/focus-XXXXXX";
  ASSERT_NE(::mkdtemp(dir.data()), nullptr);
  EXPECT_FALSE(ProfileRevision::Read(dir));
  const std::string path = dir + "/config1.db";
  const std::string next = dir + "/replacement";
  EXPECT_FALSE(ProfileRevision::Read(path));
  for (const auto* file : {&path, &next}) {
    std::FILE* stream = std::fopen(file->c_str(), "wb");
    ASSERT_NE(stream, nullptr);
    ASSERT_EQ(std::fclose(stream), 0);
  }
  const auto first = ProfileRevision::Read(path);
  ASSERT_TRUE(first);
  EXPECT_EQ(first, ProfileRevision::Read(path));
  ASSERT_EQ(std::rename(next.c_str(), path.c_str()), 0);
  EXPECT_NE(first, ProfileRevision::Read(path));
  ASSERT_EQ(::unlink(path.c_str()), 0);
  EXPECT_FALSE(ProfileRevision::Read(path));
  EXPECT_EQ(::rmdir(dir.c_str()), 0);
}

TEST_F(BridgeTest, FocusLabelRequiresExplicitPublicPreference) {
  for (int policy = 0; policy < 6; ++policy) {
    mode_indicator = policy != 1;
    on_focus = policy != 0;
    presenting = policy == 2;
    Start(true, policy == 3, config::Config::MENU_KEY_ONLY, std::nullopt,
          false, false, false, false, policy != 4);
    EXPECT_EQ(bridge->announce_on_focus(), policy == 5);
    bridge->Close();
  }
}

TEST_F(BridgeTest, FocusLabelPreservesFirstReportWithoutSession) {
  SurroundingAccess access;
  ModeNotice notice;
  auto& panel = field->inputPanel();
  field->surroundingText().setText("前後", 1, 1);
  notice.ArmFocus();
  notice.Observe(*field, loop, commands::DIRECT, access, true);
  EXPECT_TRUE(panel.empty());
  access.Update(*field, true);
  notice.Observe(*field, loop, commands::HALF_KATAKANA, access, true);
  EXPECT_EQ(panel.auxUp().toString(),
            UseJapaneseMenu() ? "半角カタカナ" : "Half-width katakana");
  EXPECT_TRUE(panel.clientPreedit().empty());
  EXPECT_TRUE(access.Take());
  EXPECT_FALSE(access.Take());
  Pump(950000);
  EXPECT_TRUE(panel.empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, FocusLabelAcceptsLateGrantButNotStaleReport) {
  const fcitx::CapabilityFlags initial(Flag::Preedit);
  SurroundingAccess access;
  ModeNotice notice;
  field->setCapabilityFlags(initial);
  field->surroundingText().setText("仮名", 2, 2);
  access.Update(*field, true);
  notice.ArmFocus();
  notice.Observe(*field, loop, commands::DIRECT, access, true);
  EXPECT_TRUE(field->inputPanel().empty());
  field->setCapabilityFlags(initial | Flag::SurroundingText);
  access.Capabilities(initial, *field, true);
  notice.Observe(*field, loop, commands::DIRECT, access, true);
  EXPECT_EQ(field->inputPanel().auxUp().toString(),
            UseJapaneseMenu() ? "直接入力" : "Direct input");
  notice.Dismiss();
  notice.ArmFocus();
  Pump(950000);
  notice.Observe(*field, loop, commands::HIRAGANA, access, true);
  EXPECT_TRUE(field->inputPanel().empty());
}

TEST_F(BridgeTest, FocusLabelNeverResurfacesAfterBoundary) {
  SurroundingAccess access;
  ModeNotice notice;
  field->surroundingText().setText("仮名", 0, 0);
  for (int boundary = 0; boundary < 4; ++boundary) {
    notice.ArmFocus();
    access.Update(*field, true);
    if (boundary == 0) notice.Dismiss();  // keystroke, commit, reset
    if (boundary == 1) field->focusOut();
    if (boundary == 2) field->surroundingText().setCursor(2, 0);
    notice.Observe(*field, loop, commands::HIRAGANA, access, boundary != 3);
    EXPECT_TRUE(field->inputPanel().empty());
    if (boundary == 1) field->focusIn();
    field->surroundingText().setCursor(0, 0);
    access.Update(*field, true);
    notice.Observe(*field, loop, commands::HIRAGANA, access, true);
    EXPECT_TRUE(field->inputPanel().empty());
  }
}

TEST_F(BridgeTest, FocusLabelWithdrawnOnSelectionOrPrivacyTransition) {
  const auto initial = field->capabilityFlags();
  for (auto flag : {Flag::Password, Flag::Sensitive, Flag::Disable, Flag::Url,
                    Flag::Number, Flag::Email, Flag::Name, Flag::Date}) {
    SurroundingAccess access;
    ModeNotice notice;
    field->setCapabilityFlags(initial);
    field->surroundingText().setText("前後", 1, 1);
    access.Update(*field, true);
    notice.ArmFocus();
    notice.Observe(*field, loop, commands::HIRAGANA, access, true);
    ASSERT_FALSE(field->inputPanel().empty());
    field->setCapabilityFlags(initial | flag);
    notice.Observe(*field, loop, commands::HIRAGANA, access, true);
    EXPECT_TRUE(field->inputPanel().empty());
    notice.ArmFocus();
    notice.Observe(*field, loop, commands::HIRAGANA, access, true);
    EXPECT_TRUE(field->inputPanel().empty());
  }
  field->setCapabilityFlags(initial);
  SurroundingAccess access;
  access.Update(*field, true);
  ModeNotice notice;
  notice.ArmFocus();
  notice.Observe(*field, loop, commands::HIRAGANA, access, true);
  ASSERT_FALSE(field->inputPanel().empty());
  field->surroundingText().setCursor(2, 0);
  notice.Observe(*field, loop, commands::HIRAGANA, access, true);
  EXPECT_TRUE(field->inputPanel().empty());
}

TEST_F(BridgeTest, FocusLabelNeverClaimsOccupiedPanel) {
  SurroundingAccess access;
  ModeNotice notice;
  auto& panel = field->inputPanel();
  field->surroundingText().setText("前後", 1, 1);
  access.Update(*field, true);
  for (int owner = 0; owner < 4; ++owner) {
    if (owner == 0) panel.setClientPreedit(fcitx::Text("typing"));
    if (owner == 1) panel.setAuxDown(fcitx::Text("usage"));
    if (owner == 2) panel.setPreedit(fcitx::Text("typing"));
    if (owner == 3) panel.setAuxUp(fcitx::Text("reading"));
    notice.ArmFocus();
    notice.Observe(*field, loop, commands::HIRAGANA, access, true);
    notice.Dismiss();
    EXPECT_EQ(panel.auxUp().toString(), owner == 3 ? "reading" : "");
    panel.reset();
  }
  notice.ArmFocus();
  notice.Observe(*field, loop, commands::HIRAGANA, access, true);
  ASSERT_FALSE(panel.auxUp().empty());
  panel.setAuxUp(fcitx::Text("replaced"));
  notice.Dismiss();
  EXPECT_EQ(panel.auxUp().toString(), "replaced");
}

TEST_F(BridgeTest, FocusLabelDoesNotReopenQuarantinedField) {
  SurroundingAccess access;
  ModeNotice notice;
  const auto initial = field->capabilityFlags();
  field->setCapabilityFlags(initial | Flag::Sensitive);
  field->surroundingText().setText("非公開", 3, 3);
  access.Update(*field, true);
  field->setCapabilityFlags(initial);
  access.Update(*field, true);
  ASSERT_TRUE(access.quarantined());
  notice.ArmFocus();
  notice.Observe(*field, loop, commands::HIRAGANA, access, true);
  EXPECT_FALSE(notice.pending());
  EXPECT_TRUE(field->inputPanel().empty());
  EXPECT_FALSE(access.Take());
}

TEST_F(BridgeTest, ModeLabelExpiresWithoutPreeditOrCommit) {
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* output) {
        output->set_consumed(true);
        output->mutable_status()->set_mode(commands::FULL_KATAKANA);
        return true;
      });
  bridge->SwitchMode(commands::FULL_KATAKANA);
  EXPECT_EQ(field->inputPanel().auxUp().toString(),
            UseJapaneseMenu() ? "全角カタカナ" : "Katakana");
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  Pump(950000);
  EXPECT_TRUE(field->inputPanel().auxUp().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ModeExpiryDoesNotHideReplacement) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* output) {
        output->set_consumed(true);
        output->mutable_status()->set_mode(commands::HALF_ASCII);
        return true;
      });
  ASSERT_TRUE(Press());
  ASSERT_FALSE(field->inputPanel().auxUp().empty());
  field->inputPanel().setAuxUp(fcitx::Text("next"));
  Pump(950000);
  EXPECT_EQ(field->inputPanel().auxUp().toString(), "next");
}

TEST_F(BridgeTest, ModeDismissPreservesRestyledLabelAndCursor) {
  auto& panel = field->inputPanel();
  for (const bool cursor : {false, true}) {
    ModeNotice notice;
    notice.Show(*field, loop, commands::HALF_ASCII);
    const auto label = panel.auxUp().toString();
    ASSERT_FALSE(label.empty());
    fcitx::Text other(label, fcitx::TextFormatFlag::Bold);
    if (cursor) {
      other = fcitx::Text(label);
      other.setCursor(panel.auxUp().cursor() == 0 ? 1 : 0);
    }
    panel.setAuxUp(other);
    notice.Dismiss();
    ASSERT_EQ(panel.auxUp().toString(), label);
    EXPECT_EQ(panel.auxUp().cursor(), other.cursor());
    EXPECT_EQ(panel.auxUp().formatAt(0), other.formatAt(0));
    panel.reset();
  }
}

TEST_F(BridgeTest, ModeLabelRespectsPrivacyAndUserPreference) {
  for (int policy = 0; policy < 3; ++policy) {
    mode_indicator = policy != 0;
    if (policy == 2) field->setCapabilityFlags(Flag::Sensitive);
    Start(true, policy == 1);
    EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
        .WillOnce([](auto&, auto&, Output* out) {
          out->set_consumed(true);
          out->mutable_status()->set_mode(commands::FULL_KATAKANA);
          return true;
        });
    ASSERT_TRUE(Press());
    EXPECT_TRUE(field->inputPanel().auxUp().empty());
    bridge->Close();
  }
}

TEST_F(BridgeTest, StatusModeAndComebackAreDistinct) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Show(out, "a");
        auto* status = out->mutable_status();
        status->set_activated(true);
        status->set_mode(commands::HALF_ASCII);
        status->set_comeback_mode(commands::FULL_KATAKANA);
        return true;
      })
      .WillOnce([](const KeyEvent& key, auto&, Output* out) {
        EXPECT_EQ(key.mode(), commands::FULL_KATAKANA);
        Show(out, "ab");
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_EQ(bridge->mode(), commands::HALF_ASCII);
  ASSERT_TRUE(Press());
}

TEST_F(BridgeTest, ChoosingTemporaryModeUpdatesComebackOnlyAfterReply) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* output) {
        Show(output, "a");
        auto* status = output->mutable_status();
        status->set_activated(true);
        status->set_mode(commands::HALF_ASCII);
        status->set_comeback_mode(commands::FULL_KATAKANA);
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_EQ(bridge->persistent_mode(), commands::FULL_KATAKANA);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* output) {
        EXPECT_EQ(cmd.type(), Cmd::SWITCH_COMPOSITION_MODE);
        EXPECT_EQ(cmd.composition_mode(), commands::HALF_ASCII);
        output->set_consumed(true);
        output->mutable_status()->set_mode(commands::HALF_ASCII);
        return true;
      });
  bridge->SwitchMode(commands::HALF_ASCII);
  EXPECT_EQ(bridge->persistent_mode(), commands::HALF_ASCII);
  bridge->SwitchMode(commands::HALF_ASCII);  // Stable selection needs no RPC.
}

TEST_F(BridgeTest, FailedModeSwitchDiscardsTemporaryDisplay) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* output) {
        Show(output, "a");
        auto* status = output->mutable_status();
        status->set_mode(commands::HALF_ASCII);
        status->set_comeback_mode(commands::FULL_KATAKANA);
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).WillOnce(Return(false));
  bridge->SwitchMode(commands::HIRAGANA);
  EXPECT_FALSE(bridge->valid());
  EXPECT_EQ(bridge->mode(), commands::FULL_KATAKANA);
  EXPECT_EQ(bridge->persistent_mode(), commands::FULL_KATAKANA);
}

void PlainKana(Output* output) {
  Show(output, "あ𠮷い");
  auto* preedit = output->mutable_preedit();
  preedit->set_cursor(3);
  auto* segment = preedit->mutable_segment(0);
  segment->set_value_length(3);
  segment->set_key(segment->value());
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
}

TEST_F(BridgeTest, PreeditClickUsesCodePointsAndReturnsByteOffset) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* output) {
        PlainKana(output);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* output) {
        EXPECT_EQ(cmd.type(), Cmd::MOVE_CURSOR);
        EXPECT_EQ(cmd.cursor_position(), 2);
        PlainKana(output);
        output->mutable_preedit()->set_cursor(2);
        return true;
      });
  bridge->MoveCursor(0);
  ASSERT_TRUE(Press());
  bridge->MoveCursor(-1);
  bridge->MoveCursor(4);
  bridge->MoveCursor(10);
  bridge->MoveCursor(2);
  EXPECT_EQ(field->inputPanel().clientPreedit().cursor(), 7);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ClickCannotEditDocumentOrGuessPreviewReading) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* output) {
        PlainKana(output);
        output->mutable_preedit()->mutable_segment(0)->set_key("あよしい");
        return true;
      })
      .WillOnce([](auto&, auto&, Output* output) {
        PlainKana(output);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* output) {
        EXPECT_EQ(cmd.cursor_position(), 0);
        PlainKana(output);
        output->mutable_result()->set_value("unexpected");
        output->mutable_result()->set_type(commands::Result::STRING);
        return true;
      });
  ASSERT_TRUE(Press());
  bridge->MoveCursor(1);
  ASSERT_TRUE(Press());
  bridge->MoveCursor(0);
  EXPECT_EQ(field->inputPanel().clientPreedit().cursor(), 10);
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  field->focusOut();
  bridge->MoveCursor(3);
}

bool ResumeOnKey(const KeyEvent&, const Context&, Output* out) {
  out->set_consumed(true);
  auto* callback = out->mutable_callback();
  callback->set_delay_millisec(1);
  auto* action = callback->mutable_session_command();
  action->set_type(Cmd::RESUME_COMMAND_SEQUENCE);
  action->set_command_sequence_generation(47);
  return true;
}

bool CommitAndResume(const KeyEvent& key, const Context& ctx, Output* out) {
  out->mutable_result()->set_type(commands::Result::STRING);
  out->mutable_result()->set_value("𠮷田");
  return ResumeOnKey(key, ctx, out);
}

// A Delay in a custom command sequence leaves the application free to change
// the selection before RESUME_COMMAND_SEQUENCE fires, without a new IME key.
bool ResumeSpace(const Cmd& cmd, const Context& ctx, Output* out) {
  EXPECT_TRUE(ctx.suppress_selection_space_fallback());
  EXPECT_FALSE(ctx.has_preceding_text());
  EXPECT_FALSE(ctx.has_following_text());
  EXPECT_FALSE(ctx.has_linux_session_feedback_eligible());
  EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
  out->set_consumed(true);
  out->mutable_result()->set_type(commands::Result::STRING);
  out->mutable_result()->set_value("　");
  out->mutable_callback()->mutable_session_command()->set_type(
      Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
  return true;
}

bool DelayedExplicitSpace(const Cmd& cmd, const Context&, Output* out) {
  EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
  out->set_consumed(true);
  out->mutable_result()->set_type(commands::Result::STRING);
  out->mutable_result()->set_value("　");
  return true;
}

void EmitCommit(Output* out) {
  out->set_consumed(true);
  out->mutable_result()->set_type(commands::Result::STRING);
  out->mutable_result()->set_value("仮名");
}

// A public field may still have a quarantined surrounding buffer. Fcitx
// sends full and position-only updates through the same notification.
TEST_F(BridgeTest, QuarantinedSelectionRoundTripVetoesCommit) {
  field->surroundingText().setText("前東京後", 1, 1);
  Start();
  bridge->SetSurroundingAvailable(false);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([this](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        EXPECT_FALSE(ctx.local_lexicon_normal_input());
        EXPECT_FALSE(ctx.linux_session_feedback_eligible());
        EXPECT_EQ(ctx.mitsume_context_policy(), Context::MITSUME_BLOCKED);
        field->surroundingText().setCursor(1, 3);
        bridge->SetSurroundingAvailable(false);
        field->surroundingText().setCursor(1, 1);
        bridge->SetSurroundingAvailable(false);
        EmitCommit(out);
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, QuarantinedSelectionRoundTripVetoesDelay) {
  field->surroundingText().setText("前東京後", 3, 3);
  Start();
  bridge->SetSurroundingAvailable(false);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field->surroundingText().setCursor(3, 1);
  bridge->SetSurroundingAvailable(false);
  field->surroundingText().setCursor(3, 3);
  bridge->SetSurroundingAvailable(false);
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, QuarantinedCaretMotionPreservesOrdinaryCommit) {
  field->surroundingText().setText("前東京後", 1, 1);
  Start();
  bridge->SetSurroundingAvailable(false);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([this](auto&, const Context& ctx, Output* out) {
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        field->surroundingText().setCursor(3, 3);
        bridge->SetSurroundingAvailable(false);
        EmitCommit(out);
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_TRUE(bridge->valid());
  EXPECT_EQ(field->commits, std::vector<std::string>{"仮名"});
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EditTargetKeyCannotOverwriteNewSelection) {
  field->surroundingText().setText("前東京後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([this](auto&, auto&, Output* out) {
        field->surroundingText().setCursor(1, 3);  // Before notification.
        EmitCommit(out);
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EditTargetInlineCannotStartAfterSelectionRoundTrip) {
  field->surroundingText().setText("前東京後", 1, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([this](auto&, auto&, Output* out) {
        field->surroundingText().setCursor(3, 3);
        bridge->SetSurroundingAvailable(true);
        field->surroundingText().setCursor(1, 3);
        bridge->SetSurroundingAvailable(true);
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EditTargetSwitchRejectsReplacedTextAtSameEndpoints) {
  field->surroundingText().setText("前東京後", 3, 1);
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::TURN_OFF_IME);
        field->surroundingText().setText("前京都後", 3, 1);
        EmitCommit(out);
        return true;
      });
  bridge->SwitchMode(commands::DIRECT);
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, BoundSelectionRejectsNewSuffixBeforeNotification) {
  field->surroundingText().setText("前東京後", 3, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([this](auto&, auto&, Output* out) {
        field->surroundingText().setText("前東京末", 3, 1);
        EmitCommit(out);
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, BoundSelectionPrefixRoundTripCancelsResume) {
  field->surroundingText().setText("前東京後", 1, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field->surroundingText().setText("別東京後", 1, 3);
  bridge->SetSurroundingAvailable(true);
  field->surroundingText().setText("前東京後", 1, 3);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, BoundSelectionDistantByteChangeCancelsResume) {
  const std::string prefix = "前東京" + std::string(160, 'a');
  field->surroundingText().setText(prefix + "x", 3, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field->surroundingText().setText(prefix + "日", 3, 1);
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, BoundSelectionEqualBytesRetireRetainedPanel) {
  const std::string prefix = "前東京" + std::string(160, 'a');
  field->surroundingText().setText(prefix + "abc", 3, 1);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press());
  bridge->SetSurroundingAvailable(true);  // Identical report.
  ASSERT_TRUE(bridge->valid());
  ASSERT_EQ(field->inputPanel().preedit().toString(), "かな");
  field->surroundingText().setText(prefix + "日", 3, 1);
  bridge->SetSurroundingAvailable(true);
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->inputPanel().preedit().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, BoundSelectionEqualBytesRetireCaretCandidate) {
  const std::string prefix(170, 'a');
  field->surroundingText().setText(prefix + "abc", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Offer(out);
        return true;
      });
  ASSERT_TRUE(Press());
  const auto list = field->inputPanel().candidateList();
  ASSERT_TRUE(list);
  auto* actions = compat::ActionsFor(*list);
  ASSERT_TRUE(actions);
  const auto& word = list->candidate(0);
  ASSERT_TRUE(actions->hasAction(word));
  field->surroundingText().setText(prefix + "日", 1, 1);
  bridge->SetSurroundingAvailable(true);
  EXPECT_FALSE(actions->hasAction(word));
  word.select(field.get());
  EXPECT_TRUE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, BoundSelectionEqualBytesCannotDeleteDuringReverse) {
  const std::string prefix = "前東京" + std::string(160, 'a');
  field->surroundingText().setText(prefix + "abc", 3, 1);
  StartRetained();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([&](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::CONVERT_REVERSE);
        EXPECT_EQ(cmd.text(), "東京");
        field->surroundingText().setText(prefix + "日", 3, 1);
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EditTargetDuplicateReportStillCommitsOnce) {
  field->surroundingText().setText("前東京後", 3, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([this](auto&, auto&, Output* out) {
        bridge->SetSurroundingAvailable(true);
        EmitCommit(out);
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_TRUE(bridge->valid());
  EXPECT_EQ(field->commits, std::vector<std::string>{"仮名"});
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EditTargetExplicitSpaceCannotFollowLostSelection) {
  field->surroundingText().setText("前東京後", 1, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field->surroundingText().setCursor(3, 3);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EditTargetSecondDelayCannotForgetTransientSelection) {
  field->surroundingText().setText("前東京後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, const Context& ctx, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        EXPECT_FALSE(ctx.has_suppress_selection_space_fallback());
        field->surroundingText().setCursor(3, 1);
        bridge->SetSurroundingAvailable(true);
        field->surroundingText().setCursor(1, 1);
        bridge->SetSurroundingAvailable(true);
        return ResumeOnKey(KeyEvent(), ctx, out);
      });
  ASSERT_TRUE(Press());
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EditTargetDelayKeepsOrdinaryResultDespiteCaretMove) {
  field->surroundingText().setText("前東京後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce(DelayedExplicitSpace);
  ASSERT_TRUE(Press());
  field->surroundingText().setCursor(3, 3);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_EQ(field->commits, std::vector<std::string>{"　"});
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EditTargetIncognitoCannotConfirmTextByEndpoints) {
  field->surroundingText().setText("前東京後", 1, 3);
  Start(true, /*incognito=*/true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([this](auto&, const Context& ctx, Output* out) {
        EXPECT_TRUE(ctx.is_private_input());
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        field->surroundingText().setText("前京都後", 1, 3);
        bridge->SetSurroundingAvailable(true);
        EmitCommit(out);
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EditTargetCursorClickCannotReopenOverSelection) {
  field->surroundingText().setText("前東京後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        PlainKana(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::MOVE_CURSOR);
        field->surroundingText().setCursor(1, 3);
        PlainKana(out);
        return true;
      });
  ASSERT_TRUE(Press());
  bridge->MoveCursor(2);
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EditTargetCorrectionTimerCannotAdoptSelection) {
  field->surroundingText().setText("前東京後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Delay(out);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::APPLY_ZENZ_LIVE_CORRECTION);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::APPLY_ZENZ_LIVE_CORRECTION);
        Show(out, "仮名");
        return true;
      });
  ASSERT_TRUE(Press());
  field->surroundingText().setCursor(1, 3);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, EditTargetLiveRefreshSurvivesClientCollapse) {
  field->surroundingText().setText("前東京後", 1, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Delay(out);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::APPLY_LIVE_CONVERSION);
        Show(out, "仮名");
        return true;
      });
  ASSERT_TRUE(Press());
  field->surroundingText().setText("前後", 1, 1);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "仮名");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, NewSelectionBeforeTimerRejectsExplicitSpace) {
  field->surroundingText().setText("前東京後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field->surroundingText().setCursor(1, 3);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ResumeProtectsDedicatedSpaceWithoutGrant) {
  field->setCapabilityFlags(Flag::Sensitive);
  Start(true, false, config::Config::MENU_KEY_ONLY, std::nullopt, false,
        false, true, true);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).WillOnce(ResumeSpace);
  ASSERT_TRUE(Press());
  Pump();
  EXPECT_FALSE(field->inputPanel().auxUp().empty());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, StaleMacroKeepsExistingReadingWithoutResuming) {
  field->surroundingText().setText("前東京後", 1, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](const auto& key, const Context& ctx, Output* out) {
        Show(out, "かな");
        return ResumeOnKey(key, ctx, out);
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field->surroundingText().setCursor(3, 1);
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, SameSelectionBeforeTimerKeepsExplicitSpace) {
  field->surroundingText().setText("前東京後", 1, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce(DelayedExplicitSpace);
  ASSERT_TRUE(Press());
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_EQ(field->commits, std::vector<std::string>{"　"});
}

TEST_F(BridgeTest, FirstReportBeforeTimerCannotGrantNewSelection) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(CommitAndResume);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field->surroundingText().setText("前仮名後", 3, 1);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_EQ(field->commits, std::vector<std::string>{"𠮷田"});
}

TEST_F(BridgeTest, DelayRejectsSelectionChangedAndRestored) {
  field->surroundingText().setText("前東京後", 1, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field->surroundingText().setCursor(1, 1);
  bridge->SetSurroundingAvailable(true);
  field->surroundingText().setCursor(1, 3);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_TRUE(field->commits.empty());
}

TEST_F(BridgeTest, SelectionClearedBeforeTimerCannotInsertSpace) {
  field->surroundingText().setText("前東京後", 1, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field->surroundingText().setCursor(1, 1);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, SelectionMovedBeforeTimerWithoutNotificationCannotDelete) {
  field->surroundingText().setText("仮名と仮名", 0, 2);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field->surroundingText().setCursor(3, 5);
  Pump();
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, SelectionReplacedAtSamePositionBeforeTimerCannotDelete) {
  field->surroundingText().setText("前東京後", 3, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  ASSERT_TRUE(Press());
  field->surroundingText().setText("前仮名後", 3, 1);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, SecondDelayCannotAdoptSelectionFromFirstDelay) {
  field->surroundingText().setText("前仮名後", 3, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, const Context& ctx, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        EXPECT_FALSE(ctx.has_suppress_selection_space_fallback());
        field->surroundingText().setCursor(3, 1);
        bridge->SetSurroundingAvailable(true);
        return ResumeOnKey(KeyEvent(), ctx, out);
      });
  ASSERT_TRUE(Press());
  Pump();
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, DuplicateNotificationBeforeTimerPreservesReconversion) {
  field->surroundingText().setText("前仮名後", 3, 1);
  StartRetained();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce(ResumeSpace)
      .WillOnce([](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::CONVERT_REVERSE);
        EXPECT_EQ(cmd.text(), "仮名");
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press());
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_EQ(field->inputPanel().preedit().toString(), "かな");
}

TEST_F(BridgeTest, CursorMovementBeforeTimerPreservesOrdinaryPreedit) {
  field->surroundingText().setText("東京", 2, 2);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press());
  field->surroundingText().setCursor(1, 1);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "かな");
}

TEST_F(BridgeTest, MovementAfterCommitNotificationBeforeTimerVetoesUndo) {
  field->surroundingText().setText("𠮷田と", 3, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(CommitAndResume);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(Cmd::UNDO);
        return true;
      })
      .WillRepeatedly([](const Cmd& cmd, const Context&, Output* out) {
        ADD_FAILURE() << "A stale undo reached the server";
        EXPECT_EQ(cmd.type(), Cmd::UNDO);
        out->mutable_deletion_range()->set_offset(-2);
        out->mutable_deletion_range()->set_length(2);
        return true;
      });
  ASSERT_TRUE(Press());
  field->surroundingText().setText("𠮷田と𠮷田", 5, 5);
  bridge->SetSurroundingAvailable(true);
  field->surroundingText().setCursor(2, 2);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_EQ(field->commits, std::vector<std::string>{"𠮷田"});
}

TEST_F(BridgeTest, PositionChangeOfAnchorBeforeNotificationVetoesReverse) {
  field->surroundingText().setText("東京", 1, 0);
  Start();
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([this](auto&, auto&, Output* out) {
        field->surroundingText().setCursor(1, 2);
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, PositionChangeBeforeNotificationVetoesResumedReverse) {
  field->surroundingText().setText("東京", 0, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        field->surroundingText().setCursor(2, 1);
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  ASSERT_TRUE(Press());
  Pump();
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, PositionChangeWithIdenticalBoundedContextVetoesDeletion) {
  // Both positions have the same selection and 128 surrounding code points
  // on either side. Only the cursor and anchor reveal the retargeted edit.
  field->surroundingText().setText(std::string(300, 'a'), 150, 149);
  StartRetained();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::CONVERT_REVERSE);
        EXPECT_EQ(cmd.text(), "a");
        field->surroundingText().setCursor(151, 150);
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ResumeDoesNotInsertFallbackWhenSelectionDisappears) {
  field->surroundingText().setText("前東京後", 3, 1);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, const Context& ctx, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        EXPECT_EQ(cmd.command_sequence_generation(), 47);
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
        field->surroundingText().setCursor(3, 3);
        bridge->SetSurroundingAvailable(true);
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  ASSERT_TRUE(Press());
  Pump();
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_FALSE(bridge->valid());
}

TEST_F(BridgeTest, ResumeCannotReconvertANewSelection) {
  field->surroundingText().setText("東と西", 1, 0);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        field->surroundingText().setCursor(2, 3);
        bridge->SetSurroundingAvailable(true);
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  ASSERT_TRUE(Press());
  Pump();
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_FALSE(bridge->valid());
}

TEST_F(BridgeTest, ResumeCannotUndoAnotherOccurrenceOfTheSameWord) {
  field->surroundingText().setText("𠮷田と", 3, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(CommitAndResume);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        field->surroundingText().setCursor(2, 2);
        bridge->SetSurroundingAvailable(true);
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(Cmd::UNDO);
        return true;
      });
  ASSERT_TRUE(Press());
  field->surroundingText().setText("𠮷田と𠮷田", 5, 5);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_EQ(field->commits, std::vector<std::string>{"𠮷田"});
}

void BridgeTest::CheckResumeAfterFieldChange(bool change_focus, bool success) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([this, change_focus, success](const Cmd& cmd, const Context&,
                                              Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        if (change_focus) {
          field->focusOut();
        } else {
          field->setCapabilityFlags(fcitx::CapabilityFlags(Flag::Preedit) |
                                    Flag::Sensitive);
        }
        field->inputPanel().setClientPreedit(fcitx::Text("新規"));
        Show(out, "旧欄");
        return success;
      });
  ASSERT_TRUE(Press());
  Pump();
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "新規");
}

TEST_F(BridgeTest, ResumeFailureKeepsPrivatePanel) {
  CheckResumeAfterFieldChange(/*change_focus=*/false, /*success=*/false);
}

TEST_F(BridgeTest, ResumeSuccessKeepsPrivatePanel) {
  CheckResumeAfterFieldChange(/*change_focus=*/false, /*success=*/true);
}

TEST_F(BridgeTest, ResumeFailureAfterFocusLossKeepsPanel) {
  CheckResumeAfterFieldChange(/*change_focus=*/true, /*success=*/false);
}

TEST_F(BridgeTest, ResumeSuccessAfterFocusLossKeepsPanel) {
  CheckResumeAfterFieldChange(/*change_focus=*/true, /*success=*/true);
}

void BridgeTest::CheckResumeAfterNewKey(bool success) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce(ResumeOnKey)
      .WillOnce([](auto&, auto&, Output* out) {
        Show(out, "新規");
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([this, success](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        EXPECT_TRUE(Press());
        Show(out, "旧欄");
        return success;
      });
  ASSERT_TRUE(Press());
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_EQ(field->inputPanel().clientPreedit().toString(), "新規");
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, ResumeFailureKeepsNewComposition) {
  CheckResumeAfterNewKey(/*success=*/false);
}

TEST_F(BridgeTest, ResumeSuccessKeepsNewComposition) {
  CheckResumeAfterNewKey(/*success=*/true);
}

TEST_F(BridgeTest, ResumeConvertsUnchangedSelection) {
  field->surroundingText().setText("前仮名後", 3, 1);
  StartRetained();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      })
      .WillOnce([](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::CONVERT_REVERSE);
        EXPECT_EQ(cmd.text(), "仮名");
        Show(out, "かな");
        return true;
      });
  ASSERT_TRUE(Press());
  Pump();
  EXPECT_TRUE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
  EXPECT_TRUE(field->inputPanel().clientPreedit().empty());
  EXPECT_EQ(field->inputPanel().preedit().toString(), "かな");
}

TEST_F(BridgeTest, ResumeUndoesUnchangedCommitAfterDocumentNotification) {
  field->surroundingText().setText("𠮷田と", 3, 3);
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(CommitAndResume);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        out->set_consumed(true);
        out->mutable_callback()->mutable_session_command()->set_type(Cmd::UNDO);
        return true;
      })
      .WillOnce([](const Cmd& cmd, const Context&, Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::UNDO);
        out->mutable_deletion_range()->set_offset(-2);
        out->mutable_deletion_range()->set_length(2);
        return true;
      });
  ASSERT_TRUE(Press());
  field->surroundingText().setText("𠮷田と𠮷田", 5, 5);
  bridge->SetSurroundingAvailable(true);
  Pump();
  EXPECT_TRUE(bridge->valid());
  ASSERT_EQ(field->deleted.size(), 1);
  EXPECT_EQ(field->deleted.front(), std::make_pair(-2, 2u));
  EXPECT_EQ(field->commits, std::vector<std::string>{"𠮷田"});
}

TEST_F(BridgeTest, ResumeFailureOnCurrentFieldStillClosesSession) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(ResumeOnKey);
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _)).WillOnce(Return(false));
  ASSERT_TRUE(Press());
  Pump();
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
  EXPECT_TRUE(field->deleted.empty());
}

TEST_F(BridgeTest, CommandSequenceContinuationDoesNotRecurse) {
  bool dispatched = false;
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _))
      .WillOnce([](auto&, auto&, Output* out) {
        Show(out, "かな");
        auto* cmd = out->mutable_callback()->mutable_session_command();
        cmd->set_type(Cmd::RESUME_COMMAND_SEQUENCE);
        cmd->set_command_sequence_generation(18);
        return true;
      });
  EXPECT_CALL(*mock, SendCommandWithContext(_, _, _))
      .WillOnce([&](const Cmd& cmd, auto&, Output* out) {
        EXPECT_EQ(cmd.command_sequence_generation(), 18);
        dispatched = true;
        Show(out, "仮名");
        return true;
      });
  ASSERT_TRUE(Press());
  EXPECT_FALSE(dispatched);
  Pump();
  EXPECT_TRUE(dispatched);
}

TEST_F(BridgeTest, BrokenIpcDropsSessionAndPassesKeyThrough) {
  Start();
  EXPECT_CALL(*mock, SendKeyWithContext(_, _, _)).WillOnce(Return(false));
  EXPECT_FALSE(Press());
  EXPECT_FALSE(bridge->valid());
  EXPECT_TRUE(field->commits.empty());
}
}  // namespace
}  // namespace mozc::fcitx5

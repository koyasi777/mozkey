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

#import "mac/KeyCodeMap.h"

#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#import <IOKit/hidsystem/ev_keymap.h>

#include <cstdint>
#include <initializer_list>

#include "base/protobuf/text_format.h"
#include "composer/key_event_util.h"
#include "composer/key_parser.h"
#include "protocol/commands.pb.h"
#include "testing/gunit.h"

using mozc::commands::KeyEvent;

struct TestCase {
  absl::string_view title;
  const char *characters;
  const char *unmod_characters;
  int flags;
  uint16_t keyCode;
  absl::string_view expected;
};

class KeyCodeMapTest : public testing::Test {
 protected:
  void SetUp() override { keyCodeMap_ = [[KeyCodeMap alloc] init]; }

  void ResetModifiers() { [keyCodeMap_ resetModifierState]; }

  void SetCommandBindings(const mozc::commands::Output *output) {
    [keyCodeMap_ updateCommandBindings:output];
  }

  void KanaMode() { keyCodeMap_.inputMode = KANA; }

  bool CreateKeyEvent(const char *characters, const char *unmod_characters, int flags,
                      uint16_t keyCode, KeyEvent *mozcKeyEvent) {
    if (mozcKeyEvent == nullptr) {
      return false;
    }

    NSEventType type = NSKeyDown;
    // if the key event is just pressing modifiers, the type should be
    // NSFlagsChanged.
    if (characters == nullptr && unmod_characters == nullptr) {
      type = NSFlagsChanged;
    }

    if (characters == nullptr) {
      characters = "";
    }
    if (unmod_characters == nullptr) {
      unmod_characters = characters;
    }

    NSEvent *event = [NSEvent keyEventWithType:type
                                      location:NSZeroPoint
                                 modifierFlags:flags
                                     timestamp:0.0
                                  windowNumber:0
                                       context:nil
                                    characters:@(characters)
                   charactersIgnoringModifiers:@(unmod_characters)
                                     isARepeat:NO
                                       keyCode:keyCode];
    return [keyCodeMap_ getMozcKeyCodeFromKeyEvent:event toMozcKeyEvent:mozcKeyEvent];
  }

  bool CreateKeyEventFromTestCase(const TestCase &testCase, KeyEvent *mozcKeyEvent) {
    return CreateKeyEvent(testCase.characters, testCase.unmod_characters, testCase.flags,
                          testCase.keyCode, mozcKeyEvent);
  }

  std::string GetDebugString(const KeyEvent &event) {
    std::string output;
    mozc::protobuf::TextFormat::PrintToString(event, &output);
    return output;
  }

 private:
  KeyCodeMap *keyCodeMap_;
};

// Test for romaji typing
TEST_F(KeyCodeMapTest, NormaKeyEvent) {
  const TestCase test_cases[] = {
      {"normal a", "a", nullptr, 0, kVK_ANSI_A, "key_code: 97\n"},
      {"\\S-a", "A", "a", NSShiftKeyMask, kVK_ANSI_A, "key_code: 65\n"},
      {"\\C-a", "\x01", "a", NSControlKeyMask, kVK_ANSI_A,
       "key_code: 97\n"
       "modifier_keys: CTRL\n"},
      {"\\S-C-a", "a", nullptr, NSControlKeyMask | NSShiftKeyMask, kVK_ANSI_A,
       "key_code: 97\n"
       "modifier_keys: SHIFT\n"
       "modifier_keys: CTRL\n"},
      {"Tab key", "\x09", nullptr, 0, kVK_Tab, "special_key: TAB\n"},
      {"\\S-Tab", "\x09", nullptr, NSShiftKeyMask, kVK_Tab,
       "special_key: TAB\n"
       "modifier_keys: SHIFT\n"},
      {"function key", "\x10", nullptr, 0, kVK_F1, "special_key: F1\n"},
      {"tenkey", "0", nullptr, 0, kVK_ANSI_Keypad0, "special_key: NUMPAD0\n"}};

  KeyEvent event;
  for (const TestCase &test_case : test_cases) {
    event.Clear();
    EXPECT_TRUE(CreateKeyEventFromTestCase(test_case, &event));
    EXPECT_EQ(GetDebugString(event), test_case.expected) << test_case.title;
  }
}

// Test for kana typing
TEST_F(KeyCodeMapTest, KanaEvent) {
  const TestCase test_cases[] = {
      {"a -> ち", "a", nullptr, 0, kVK_ANSI_A,
       "key_code: 97\n"
       "key_string: \"\\343\\201\\241\"\n"},
      {"yen mark", "¥", nullptr, 0, kVK_JIS_Yen,
       "key_code: 92\n"
       "key_string: \"\\343\\203\\274\"\n"},
      {"\\S-2 -> ふ", "@", "2", NSShiftKeyMask, kVK_ANSI_2,
       "key_code: 64\n"
       "key_string: \"\\343\\201\\265\"\n"},
      {"\\C-a -> \\C-a", "\x01", "a", NSControlKeyMask, kVK_ANSI_A,
       "key_code: 97\n"
       "modifier_keys: CTRL\n"
       "key_string: \"\\343\\201\\241\"\n"},
      {"\\S-0 -> を", "0", nullptr, NSShiftKeyMask, kVK_ANSI_0,
       "key_code: 48\n"
       "key_string: \"\\343\\202\\222\"\n"},
      {"yen mark -> ー", "￥", nullptr, 0, kVK_JIS_Yen, "key_string: \"\\343\\203\\274\"\n"},
      {"underscore -> ろ", "_", nullptr, 0, kVK_JIS_Underscore,
       "key_code: 95\n"
       "key_string: \"\\343\\202\\215\"\n"},
      {"@ -> ゛ in JIS keyboard", "@", nullptr, 0, kVK_ANSI_LeftBracket,
       "key_code: 64\n"
       "key_string: \"\\343\\202\\233\"\n"},
      {"[ -> ゛ in US keyboard", "[", nullptr, 0, kVK_ANSI_LeftBracket,
       "key_code: 91\n"
       "key_string: \"\\343\\202\\233\"\n"},
  };

  KanaMode();
  KeyEvent event;
  for (const TestCase &test_case : test_cases) {
    event.Clear();
    EXPECT_TRUE(CreateKeyEventFromTestCase(test_case, &event));
    EXPECT_EQ(GetDebugString(event), test_case.expected) << test_case.title;
  }
}

TEST_F(KeyCodeMapTest, ShiftSnapshotAfterLetterDoesNotRearmTap) {
  KeyEvent event;
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSShiftKeyMask, kVK_Shift, &event));
  ASSERT_TRUE(CreateKeyEvent("M", "m", NSShiftKeyMask, kVK_ANSI_M, &event));
  EXPECT_EQ(event.key_code(), 'M');
  event.Clear();
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSShiftKeyMask, kVK_Shift, &event));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSShiftKeyMask, kVK_Shift, &event));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, 0, kVK_Shift, &event));
  EXPECT_EQ(event.modifier_keys_size(), 0);
  ASSERT_TRUE(CreateKeyEvent("i", "i", 0, kVK_ANSI_I, &event));
  EXPECT_EQ(event.key_code(), 'i');
}

TEST_F(KeyCodeMapTest, RightShiftUsedWithoutInitialFlagsThenFreshTap) {
  KeyEvent event;
  ASSERT_TRUE(CreateKeyEvent("M", "m", NSShiftKeyMask, kVK_ANSI_M, &event));
  event.Clear();
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSShiftKeyMask, kVK_RightShift, &event));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, 0, kVK_RightShift, &event));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSShiftKeyMask, kVK_RightShift, &event));
  ASSERT_TRUE(CreateKeyEvent(nullptr, nullptr, 0, kVK_RightShift, &event));
  ASSERT_EQ(event.modifier_keys_size(), 2);
  EXPECT_EQ(event.modifier_keys(0), KeyEvent::SHIFT);
  EXPECT_EQ(event.modifier_keys(1), KeyEvent::RIGHT_SHIFT);
}

TEST_F(KeyCodeMapTest, ResetDropsPendingTapAndUsedShift) {
  KeyEvent event;
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSShiftKeyMask, kVK_Shift, &event));
  ResetModifiers();
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, 0, kVK_Shift, &event));
  ASSERT_TRUE(CreateKeyEvent("M", "m", NSShiftKeyMask, kVK_ANSI_M, &event));
  ResetModifiers();
  event.Clear();
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSShiftKeyMask, kVK_Shift, &event));
  EXPECT_TRUE(CreateKeyEvent(nullptr, nullptr, 0, kVK_Shift, &event));
}

// Test for modifier key events
TEST_F(KeyCodeMapTest, Modifiers) {
  KeyEvent event;
  TestCase testCase;
  // Press shift key
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSShiftKeyMask, kVK_Shift, &event));

  // Release the shift key -> emit Shift-key event
  event.Clear();
  EXPECT_TRUE(CreateKeyEvent(nullptr, nullptr, 0, kVK_Shift, &event));
  EXPECT_EQ(GetDebugString(event), "modifier_keys: SHIFT\nmodifier_keys: LEFT_SHIFT\n");

  // Press shift key
  event.Clear();
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSShiftKeyMask, kVK_Shift, &event));

  // Press control key
  event.Clear();
  EXPECT_FALSE(
      CreateKeyEvent(nullptr, nullptr, NSShiftKeyMask | NSControlKeyMask, kVK_Control, &event));

  // Release shift key
  event.Clear();
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSControlKeyMask, kVK_Control, &event));

  // Release control key -> emit Control + Shift
  event.Clear();
  EXPECT_TRUE(CreateKeyEvent(nullptr, nullptr, 0, kVK_Control, &event));
  EXPECT_EQ(GetDebugString(event),
            "modifier_keys: SHIFT\nmodifier_keys: LEFT_SHIFT\nmodifier_keys: CTRL\n");

  // Press control key
  event.Clear();
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSControlKeyMask, kVK_Control, &event));

  // Press a -> emit \C-a
  event.Clear();
  EXPECT_TRUE(CreateKeyEvent("a", nullptr, NSControlKeyMask, kVK_ANSI_A, &event));
  EXPECT_EQ(GetDebugString(event), "key_code: 97\nmodifier_keys: CTRL\n");

  // Release control key -> Doesn't emit any key events
  event.Clear();
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, 0, kVK_Control, &event));
}

TEST_F(KeyCodeMapTest, ShiftSideForSpecialKeyAndReset) {
  KeyEvent key;
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSShiftKeyMask, kVK_RightShift, &key));
  ASSERT_TRUE(CreateKeyEvent(" ", " ", NSShiftKeyMask, kVK_Space, &key));
  EXPECT_EQ(key.special_key(), KeyEvent::SPACE);
  ASSERT_EQ(key.modifier_keys_size(), 2);
  EXPECT_EQ(key.modifier_keys(1), KeyEvent::RIGHT_SHIFT);
  key.Clear();
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, 0, kVK_RightShift, &key));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, NSShiftKeyMask, kVK_Shift, &key));
  ResetModifiers();
  ASSERT_TRUE(CreateKeyEvent(" ", " ", NSShiftKeyMask, kVK_Space, &key));
  ASSERT_EQ(key.modifier_keys_size(), 1);
  EXPECT_EQ(key.modifier_keys(0), KeyEvent::SHIFT);
}

TEST_F(KeyCodeMapTest, DeviceSidesWithoutPressAndTextPreservation) {
  KeyEvent key;
  const int left = NSShiftKeyMask | NX_DEVICELSHIFTKEYMASK;
  const int right = NSShiftKeyMask | NX_DEVICERSHIFTKEYMASK;
  ASSERT_TRUE(CreateKeyEvent("\t", "\t", left, kVK_Tab, &key));
  ASSERT_EQ(key.modifier_keys_size(), 2);
  EXPECT_EQ(key.modifier_keys(1), KeyEvent::LEFT_SHIFT);
  key.Clear();
  ASSERT_TRUE(CreateKeyEvent("a", "a", right | NSControlKeyMask, kVK_ANSI_A, &key));
  ASSERT_EQ(key.modifier_keys_size(), 3);
  EXPECT_EQ(key.modifier_keys(1), KeyEvent::RIGHT_SHIFT);
  EXPECT_EQ(key.modifier_keys(2), KeyEvent::CTRL);
  key.Clear();
  ASSERT_TRUE(CreateKeyEvent(" ", " ", left | right, kVK_Space, &key));
  ASSERT_EQ(key.modifier_keys_size(), 3);
  EXPECT_EQ(key.modifier_keys(1), KeyEvent::LEFT_SHIFT);
  EXPECT_EQ(key.modifier_keys(2), KeyEvent::RIGHT_SHIFT);
  key.Clear();
  ASSERT_TRUE(CreateKeyEvent("A", "a", left, kVK_ANSI_A, &key));
  EXPECT_EQ(key.key_code(), 'A');
  EXPECT_EQ(key.modifier_keys_size(), 0);
  KanaMode();
  key.Clear();
  ASSERT_TRUE(CreateKeyEvent("0", "0", right, kVK_ANSI_0, &key));
  EXPECT_EQ(key.key_string(), "を");
  EXPECT_EQ(key.modifier_keys_size(), 0);
}

TEST_F(KeyCodeMapTest, NoTapAfterCommandOrAmbiguousOverlap) {
  KeyEvent key;
  const int shift = NSShiftKeyMask;
  const int both = shift | NSEventModifierFlagCommand;
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, shift, kVK_Shift, &key));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, both, kVK_Command, &key));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, shift, kVK_Command, &key));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, 0, kVK_Shift, &key));
  EXPECT_FALSE(CreateKeyEvent("k", "k", both, kVK_ANSI_K, &key));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, shift, kVK_RightCommand, &key));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, 0, kVK_RightShift, &key));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, shift, kVK_Shift, &key));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, shift, kVK_RightShift, &key));
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, 0, kVK_RightShift, &key));
  EXPECT_EQ(key.modifier_keys_size(), 0);
  EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, shift, kVK_RightShift, &key));
  ASSERT_TRUE(CreateKeyEvent(nullptr, nullptr, 0, kVK_RightShift, &key));
  ASSERT_EQ(key.modifier_keys_size(), 2);
  EXPECT_EQ(key.modifier_keys(1), KeyEvent::RIGHT_SHIFT);
}

TEST_F(KeyCodeMapTest, MenuSwallowedKeyDoesNotLeaveShiftGesture) {
  for (int device : {0, 1}) {
    for (int shift : {kVK_Shift, kVK_RightShift}) {
      const int side = shift == kVK_Shift ? NX_DEVICELSHIFTKEYMASK : NX_DEVICERSHIFTKEYMASK;
      const int sf = NSShiftKeyMask | (device ? side : 0);
      const int cmd = NSEventModifierFlagCommand;
      for (int command : {kVK_Command, kVK_RightCommand}) {
        for (int first : {shift, command}) {
          for (int last : {shift, command}) {
            KeyEvent key;
            EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, first == shift ? sf : cmd, first, &key));
            EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, sf | cmd,
                                        first == shift ? command : shift, &key));
            // The application's menu handles K. IMK only sees flags.
            EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, last == shift ? sf : cmd,
                                        last == shift ? command : shift, &key));
            EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, 0, last, &key));
            EXPECT_EQ(key.modifier_keys_size(), 0);
            EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, sf, shift, &key));
            ASSERT_TRUE(CreateKeyEvent(nullptr, nullptr, 0, shift, &key));
            ASSERT_EQ(key.modifier_keys_size(), 2);
            EXPECT_EQ(key.modifier_keys(1),
                      shift == kVK_Shift ? KeyEvent::LEFT_SHIFT : KeyEvent::RIGHT_SHIFT);
          }
        }
      }
    }
  }
}

TEST_F(KeyCodeMapTest, MacCommandRequiresAdvertisedLetterAndSide) {
  const int cmd = NSEventModifierFlagCommand;
  const int left = cmd | NX_DEVICELCMDKEYMASK;
  const int right = cmd | NX_DEVICERCMDKEYMASK;
  KeyEvent event;
  EXPECT_FALSE(CreateKeyEvent("k", "k", right, kVK_ANSI_K, &event));
  mozc::commands::Output output;
  output.set_consumed(true);
  output.mutable_preedit()->add_segment()->set_value("か");
  for (const char *binding : {"RightCommand k", "Command j", "LeftCommand RightShift h"}) {
    KeyEvent key;
    mozc::KeyInformation info;
    ASSERT_TRUE(mozc::KeyParser::ParseKey(binding, &key));
    ASSERT_TRUE(mozc::KeyEventUtil::GetKeyInformation(key, &info));
    output.add_mac_command_binding(info);
  }
  SetCommandBindings(&output);
  EXPECT_FALSE(CreateKeyEvent("k", "k", cmd, kVK_ANSI_K, &event));
  EXPECT_FALSE(CreateKeyEvent("k", "k", left, kVK_ANSI_K, &event));
  EXPECT_FALSE(CreateKeyEvent("k", "k", right | left, kVK_ANSI_K, &event));
  EXPECT_FALSE(CreateKeyEvent("k", "k", right | NSControlKeyMask, kVK_ANSI_K, &event));
  EXPECT_FALSE(CreateKeyEvent("k", "k", right | NSEventModifierFlagOption, kVK_ANSI_K, &event));
  EXPECT_FALSE(CreateKeyEvent("c", "c", right, kVK_ANSI_C, &event));
  KanaMode();
  ASSERT_TRUE(CreateKeyEvent("K", "K", right | NSEventModifierFlagCapsLock, kVK_ANSI_K, &event));
  EXPECT_EQ(event.key_code(), 'k');
  EXPECT_FALSE(event.has_key_string());
  EXPECT_EQ(mozc::KeyEventUtil::GetModifiers(event),
            KeyEvent::MAC_COMMAND | KeyEvent::RIGHT_MAC_COMMAND);
  for (int flags : {left, right, cmd}) {
    event.Clear();
    EXPECT_TRUE(CreateKeyEvent("j", "j", flags, kVK_ANSI_J, &event));
  }
  event.Clear();
  EXPECT_FALSE(CreateKeyEvent("H", "H", left | NSShiftKeyMask | NX_DEVICELSHIFTKEYMASK,
                              kVK_ANSI_H, &event));
  EXPECT_TRUE(CreateKeyEvent("H", "H", left | NSShiftKeyMask | NX_DEVICERSHIFTKEYMASK,
                             kVK_ANSI_H, &event));
  SetCommandBindings(nullptr);
  EXPECT_FALSE(CreateKeyEvent("k", "k", right, kVK_ANSI_K, &event));
}

TEST_F(KeyCodeMapTest, FreshShiftAfterMissingCommandRelease) {
  const int cmd = NSEventModifierFlagCommand;
  for (int code : {kVK_Shift, kVK_RightShift}) {
    const int side = code == kVK_Shift ? NX_DEVICELSHIFTKEYMASK : NX_DEVICERSHIFTKEYMASK;
    const auto expected = code == kVK_Shift ? KeyEvent::LEFT_SHIFT : KeyEvent::RIGHT_SHIFT;
    for (int bits : {0, side}) {
      const int sf = NSShiftKeyMask | bits;
      for (int command : {kVK_Command, kVK_RightCommand}) {
        const int cf = cmd | (command == kVK_Command ? NX_DEVICELCMDKEYMASK : NX_DEVICERCMDKEYMASK);
        for (bool menu : {false, true}) {
          ResetModifiers();
          KeyEvent key;
          if (menu) {
            EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, cf, command, &key));
          } else {
            EXPECT_FALSE(CreateKeyEvent("k", "k", cf, kVK_ANSI_K, &key));
          }
          // Command up was not delivered. The following tap is independent.
          EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, sf, code, &key));
          ASSERT_TRUE(CreateKeyEvent(nullptr, nullptr, 0, code, &key));
          ASSERT_EQ(key.modifier_keys_size(), 2);
          EXPECT_EQ(key.modifier_keys(0), KeyEvent::SHIFT);
          EXPECT_EQ(key.modifier_keys(1), expected);
        }
        ResetModifiers();
        KeyEvent held;
        EXPECT_FALSE(CreateKeyEvent("K", "K", cf | sf, kVK_ANSI_K, &held));
        EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, sf, code, &held));
        EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, 0, code, &held));
        EXPECT_EQ(held.modifier_keys_size(), 0);
      }
    }
  }
}

TEST_F(KeyCodeMapTest, ImkCommandSideFromPressOnly) {
  mozc::commands::Output output;
  output.set_consumed(true);
  output.mutable_preedit()->add_segment()->set_value("か");
  for (const char *binding : {"RightCommand k", "RightCommand LeftShift h",
                              "RightCommand RightShift j", "LeftCommand l"}) {
    KeyEvent key;
    mozc::KeyInformation info;
    ASSERT_TRUE(mozc::KeyParser::ParseKey(binding, &key));
    ASSERT_TRUE(mozc::KeyEventUtil::GetKeyInformation(key, &info));
    output.add_mac_command_binding(info);
  }
  SetCommandBindings(&output);
  const int cmd = NSEventModifierFlagCommand;
  const int shift = NSEventModifierFlagShift;
  KeyEvent event;
  auto press = [&](int code, int flags) {
    event.Clear();
    EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, flags, code, &event));
  };
  press(kVK_RightCommand, cmd);
  EXPECT_TRUE(CreateKeyEvent("k", "k", cmd, kVK_ANSI_K, &event));
  EXPECT_EQ(mozc::KeyEventUtil::GetModifiers(event),
            KeyEvent::MAC_COMMAND | KeyEvent::RIGHT_MAC_COMMAND);
  press(kVK_RightCommand, 0);
  press(kVK_Command, cmd);
  EXPECT_TRUE(CreateKeyEvent("l", "l", cmd, kVK_ANSI_L, &event));
  press(kVK_Command, 0);
  press(kVK_Shift, shift);
  press(kVK_RightCommand, cmd | shift);
  EXPECT_TRUE(CreateKeyEvent("H", "H", cmd | shift, kVK_ANSI_H, &event));
  press(kVK_RightCommand, 0);
  press(kVK_RightCommand, cmd);
  press(kVK_RightShift, cmd | shift);
  EXPECT_TRUE(CreateKeyEvent("J", "J", cmd | shift, kVK_ANSI_J, &event));
}

TEST_F(KeyCodeMapTest, DuplicateFlagsPreserveOnlyTheReportedSide) {
  mozc::commands::Output output;
  output.set_consumed(true);
  output.mutable_preedit()->add_segment()->set_value("か");
  for (const char *binding : {"RightCommand k", "LeftCommand l",
                              "RightCommand LeftShift h"}) {
    KeyEvent key;
    mozc::KeyInformation info;
    ASSERT_TRUE(mozc::KeyParser::ParseKey(binding, &key));
    ASSERT_TRUE(mozc::KeyEventUtil::GetKeyInformation(key, &info));
    output.add_mac_command_binding(info);
  }
  SetCommandBindings(&output);
  const int cmd = NSEventModifierFlagCommand;
  const int shift = NSEventModifierFlagShift;
  KeyEvent event;
  auto change = [&](int code, int flags) {
    event.Clear();
    EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, flags, code, &event));
  };

  for (int copies : {1, 2, 3}) {
    for (int i = 0; i < copies; ++i) change(kVK_RightCommand, cmd);
    ASSERT_TRUE(CreateKeyEvent("k", "k", cmd, kVK_ANSI_K, &event));
    EXPECT_EQ(mozc::KeyEventUtil::GetModifiers(event),
              KeyEvent::MAC_COMMAND | KeyEvent::RIGHT_MAC_COMMAND);
    event.Clear();
    EXPECT_FALSE(CreateKeyEvent("k", "k", cmd, kVK_ANSI_K, &event));
    for (int i = 0; i < copies; ++i) change(kVK_RightCommand, 0);

    for (int i = 0; i < copies; ++i) change(kVK_Command, cmd);
    EXPECT_FALSE(CreateKeyEvent("k", "k", cmd, kVK_ANSI_K, &event));
    change(kVK_Command, 0);
    for (int i = 0; i < copies; ++i) change(kVK_Command, cmd);
    ASSERT_TRUE(CreateKeyEvent("l", "l", cmd, kVK_ANSI_L, &event));
    EXPECT_EQ(mozc::KeyEventUtil::GetModifiers(event),
              KeyEvent::MAC_COMMAND | KeyEvent::LEFT_MAC_COMMAND);
    change(kVK_Command, 0);
  }
  for (bool shift_first : {true, false}) {
    for (int i = 0; i < 2; ++i) {
      change(shift_first ? kVK_Shift : kVK_RightCommand, shift_first ? shift : cmd);
    }
    for (int i = 0; i < 2; ++i) {
      change(shift_first ? kVK_RightCommand : kVK_Shift, shift | cmd);
    }
    ASSERT_TRUE(CreateKeyEvent("H", "H", shift | cmd, kVK_ANSI_H, &event));
    change(kVK_Shift, cmd);
    change(kVK_RightCommand, 0);
  }
}

TEST_F(KeyCodeMapTest, DuplicateFlagsCannotRecoverAnAmbiguousChord) {
  mozc::commands::Output output;
  output.set_consumed(true);
  output.mutable_preedit()->add_segment()->set_value("か");
  KeyEvent key;
  mozc::KeyInformation info;
  ASSERT_TRUE(mozc::KeyParser::ParseKey("RightCommand k", &key));
  ASSERT_TRUE(mozc::KeyEventUtil::GetKeyInformation(key, &info));
  output.add_mac_command_binding(info);
  SetCommandBindings(&output);
  const int cmd = NSEventModifierFlagCommand;
  KeyEvent event;
  auto change = [&](int code, int flags) {
    event.Clear();
    EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, flags, code, &event));
  };
  auto reject = [&]() {
    event.Clear();
    EXPECT_FALSE(CreateKeyEvent("k", "k", cmd, kVK_ANSI_K, &event));
    change(kVK_RightCommand, 0);
  };
  change(kVK_RightCommand, cmd);
  change(kVK_RightCommand, cmd);
  change(kVK_Command, cmd);
  change(kVK_RightCommand, cmd);
  change(kVK_RightCommand, cmd);
  reject();
  for (int bad : {int(NX_DEVICELCMDKEYMASK),
                  int(NX_DEVICELCMDKEYMASK | NX_DEVICERCMDKEYMASK),
                  int(NSEventModifierFlagControl), int(NSEventModifierFlagOption),
                  int(NSEventModifierFlagShift)}) {
    change(kVK_RightCommand, cmd);
    change(kVK_RightCommand, cmd | bad);
    change(kVK_RightCommand, cmd);
    reject();
  }
  change(kVK_RightCommand, cmd);
  change(kVK_RightCommand, cmd);
  change(kVK_RightCommand, 0);
  change(kVK_RightCommand, 0);
  reject();
  change(kVK_RightCommand, cmd);
  change(kVK_RightCommand, cmd);
  ResetModifiers();
  reject();
  change(kVK_RightCommand, cmd);
  change(kVK_RightCommand, cmd);
  SetCommandBindings(&output);
  reject();
}

TEST_F(KeyCodeMapTest, ImkCommandSideRejectsAmbiguity) {
  mozc::commands::Output output;
  output.set_consumed(true);
  output.mutable_preedit()->add_segment()->set_value("か");
  KeyEvent key;
  mozc::KeyInformation info;
  ASSERT_TRUE(mozc::KeyParser::ParseKey("RightCommand k", &key));
  ASSERT_TRUE(mozc::KeyEventUtil::GetKeyInformation(key, &info));
  output.add_mac_command_binding(info);
  SetCommandBindings(&output);
  const int cmd = NSEventModifierFlagCommand;
  KeyEvent event;
  auto press = [&](int code, int flags) {
    event.Clear();
    EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, flags, code, &event));
  };
  auto reject = [&]() {
    event.Clear();
    EXPECT_FALSE(CreateKeyEvent("k", "k", cmd, kVK_ANSI_K, &event));
  };
  reject();
  press(kVK_Command, cmd);
  reject();
  press(kVK_Command, 0);
  press(kVK_RightCommand, cmd);
  press(kVK_Command, cmd);
  press(kVK_RightCommand, cmd);
  reject();
  press(kVK_RightCommand, 0);
  press(kVK_RightCommand, cmd);
  press(kVK_RightCommand, 0);  // A menu consumed K.
  reject();
  press(kVK_Command, 0);
  press(kVK_RightCommand, cmd);
  ResetModifiers();
  reject();
  press(kVK_Command, 0);
  press(kVK_RightCommand, cmd);
  SetCommandBindings(nullptr);
  SetCommandBindings(&output);
  reject();
  press(kVK_Command, 0);
  press(kVK_RightCommand, cmd);
  EXPECT_FALSE(CreateKeyEvent("c", "c", cmd, kVK_ANSI_C, &event));
  reject();
  press(kVK_Command, 0);
  press(kVK_RightCommand, cmd);
  EXPECT_FALSE(CreateKeyEvent("k", "k", cmd | NX_DEVICELCMDKEYMASK, kVK_ANSI_K, &event));
}

TEST_F(KeyCodeMapTest, ImkSideDoesNotLeakAcrossMissingReleases) {
  mozc::commands::Output output;
  output.set_consumed(true);
  output.mutable_preedit()->add_segment()->set_value("か");
  for (const char *binding : {"RightCommand k", "RightCommand LeftShift h"}) {
    KeyEvent key;
    mozc::KeyInformation info;
    ASSERT_TRUE(mozc::KeyParser::ParseKey(binding, &key));
    ASSERT_TRUE(mozc::KeyEventUtil::GetKeyInformation(key, &info));
    output.add_mac_command_binding(info);
  }
  SetCommandBindings(&output);
  const int cmd = NSEventModifierFlagCommand;
  const int shift = NSEventModifierFlagShift;
  KeyEvent event;
  auto flags = [&](int code, int mask) {
    event.Clear();
    EXPECT_FALSE(CreateKeyEvent(nullptr, nullptr, mask, code, &event));
  };
  flags(kVK_Shift, shift);
  flags(kVK_RightCommand, shift | cmd);
  ASSERT_TRUE(CreateKeyEvent("H", "H", shift | cmd, kVK_ANSI_H, &event));
  // Neither release was observed. Do not reuse either side on another key.
  event.Clear();
  EXPECT_FALSE(CreateKeyEvent("H", "H", shift | cmd, kVK_ANSI_H, &event));
  event.Clear();
  EXPECT_FALSE(CreateKeyEvent("k", "k", cmd, kVK_ANSI_K, &event));
  flags(kVK_RightCommand, 0);
  flags(kVK_RightCommand, cmd);
  ASSERT_TRUE(CreateKeyEvent("k", "k", cmd, kVK_ANSI_K, &event));
  SetCommandBindings(&output);
  event.Clear();
  EXPECT_FALSE(CreateKeyEvent("k", "k", cmd, kVK_ANSI_K, &event));
  flags(kVK_Command, 0);
  flags(kVK_Command, cmd);
  EXPECT_FALSE(CreateKeyEvent("k", "k", cmd, kVK_ANSI_K, &event));
}

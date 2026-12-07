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

#include "session/key_event_transformer.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "testing/gunit.h"

namespace mozc {
namespace session {
namespace {

::testing::AssertionResult IsKeyEventTransformerEq(
    const KeyEventTransformer& x, const KeyEventTransformer& y) {
  if (x.table().size() != y.table().size()) {
    return ::testing::AssertionFailure() << "Table size differs";
  }

  for (const auto& [key, event] : x.table()) {
    const auto iter = y.table().find(key);
    if (iter == y.table().end()) {
      return ::testing::AssertionFailure()
             << "Key doesn't exist in RHS: key = " << key;
    }
    if (absl::StrCat(event) != absl::StrCat(iter->second)) {
      return ::testing::AssertionFailure()
             << "Value mismatch for key = " << key;
    }
  }

  if (x.numpad_character_form() != y.numpad_character_form()) {
    return ::testing::AssertionFailure()
           << "numpad_character_form is different: "
           << x.numpad_character_form() << " vs " << y.numpad_character_form();
  }

  return ::testing::AssertionSuccess();
}

void TestNumpadTransformation(KeyEventTransformer* table,
                              commands::KeyEvent::SpecialKey input,
                              uint32_t expected_key_code,
                              const std::string& expected_key_string,
                              commands::KeyEvent::InputStyle expected_style) {
  commands::KeyEvent key_event;
  key_event.set_special_key(input);
  EXPECT_TRUE(table->TransformKeyEvent(&key_event));

  ASSERT_TRUE(key_event.has_key_code());
  ASSERT_TRUE(key_event.has_key_string());
  ASSERT_FALSE(key_event.has_special_key());
  EXPECT_EQ(key_event.key_code(), expected_key_code);
  EXPECT_EQ(key_event.key_string(), expected_key_string);
  EXPECT_EQ(key_event.input_style(), expected_style);
}

void TestKanaTransformation(KeyEventTransformer* table,
                            const std::string& key_string,
                            uint32_t expected_key_code,
                            const std::string& expected_key_string) {
  commands::KeyEvent key_event;
  key_event.set_key_string(key_string);

  if (key_string == expected_key_string) {
    // Should not transform key_event.
    ASSERT_FALSE(table->TransformKeyEvent(&key_event));
    return;
  }

  ASSERT_TRUE(table->TransformKeyEvent(&key_event));

  ASSERT_TRUE(key_event.has_key_string()) << key_string;
  ASSERT_FALSE(key_event.has_special_key()) << key_string;
  EXPECT_EQ(key_event.key_string(), expected_key_string) << key_string;
  EXPECT_EQ(key_event.key_code(), expected_key_code) << key_string;
}

}  // namespace

TEST(KeyEventTransformerTest, SimpleLogicalLayout) {
  config::Config config;
  auto* entry = config.add_simple_logical_layout();
  entry->set_source('w');
  entry->set_target('l');
  entry = config.add_simple_logical_layout();
  entry->set_source('r');
  entry->set_target(',');
  entry = config.add_simple_logical_layout();
  entry->set_source(',');
  entry->set_target('r');

  KeyEventTransformer transformer;
  commands::KeyEvent key;
  key.set_key_code('w');
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');

  config.set_enable_simple_logical_layout(true);
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'l');
  // Existing keymap-facing transformer stays unchanged.
  EXPECT_FALSE(transformer.TransformKeyEvent(&key));
  EXPECT_EQ(key.key_code(), 'w');
  key.set_key_code('W');
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'L');
  key.add_modifier_keys(commands::KeyEvent::CAPS);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'L');
  key.clear_modifier_keys();
  key.set_key_code('r');
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), ',');
  key.set_key_code('R');
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'R');
  key.set_key_code(',');
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'r');
  key.set_key_code('7');
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), '7');

  key.set_key_code('w');
  for (auto modifier : {commands::KeyEvent::CTRL, commands::KeyEvent::ALT,
                        commands::KeyEvent::SHIFT, commands::KeyEvent::KEY_UP}) {
    key.add_modifier_keys(modifier);
    EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');
    key.clear_modifier_keys();
  }
  key.set_key_string("w");
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');
  key.clear_key_string();
  key.set_input_style(commands::KeyEvent::AS_IS);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');
  key.clear_input_style();
  key.add_probable_key_event()->set_key_code('w');
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');
  key.clear_probable_key_event();
  key.set_special_key(commands::KeyEvent::NUMPAD0);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');
  key.clear_special_key();

  config.set_preedit_method(config::Config::KANA);
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');
  config.set_preedit_method(config::Config::ROMAN);
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'l');
  config.set_enable_simple_logical_layout(false);
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');
}

TEST(KeyEventTransformerTest, InvalidSimpleLogicalLayoutFailsClosed) {
  config::Config config;
  config.set_enable_simple_logical_layout(true);
  auto* entry = config.add_simple_logical_layout();
  entry->set_source('w');
  entry->set_target('l');
  KeyEventTransformer transformer;
  commands::KeyEvent key;
  key.set_key_code('w');
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'l');

  entry = config.add_simple_logical_layout();
  entry->set_source('w');
  entry->set_target('k');
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');

  entry->set_source(0x10000);
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');

  entry->set_source('e');
  entry->set_target(' ');
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');
  entry->clear_target();
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');
}

TEST(KeyEventTransformerTest, SimpleLogicalLayoutBuiltInPresets) {
  config::Config config;
  config.set_enable_simple_logical_layout(true);
  KeyEventTransformer transformer;
  commands::KeyEvent key;
  // Independent golden rows; exercise each character, including symbols.
  const auto check = [&](const char* id, std::string_view source,
                         std::string_view target) {
    SCOPED_TRACE(id);
    ASSERT_EQ(source.size(), target.size());
    config.set_simple_logical_layout_preset_id(id);
    transformer.ReloadConfig(config);
    for (std::size_t i = 0; i < source.size(); ++i) {
      key.set_key_code(source[i]);
      EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), target[i])
          << "source=" << source[i];
    }
  };
  check("onishi", "qwertyuiop", "qlu,.fwryp");
  check("onishi", "asdfghjkl;", "eiao-ktnsh");
  check("onishi", "zxcvbnm,./-", "zxcv;gdmjb/");
  check("yamato", "qwertyuiop", "myrwpxlqc'");
  check("yamato", "asdfghjkl;':", "kstnhfaoie//");
  check("yamato", "zxcvbnm,./", "zdbgjvu-,.");
  check("natsume", "qwertyuiop", "qwu.lpbyhj");
  check("natsume", "asdfghjkl;", "eiao,rtnks");
  check("natsume", "zxcvbnm,./", "xcv-/fdmgz");
  check("colemak", "qwertyuiop", "qwfpgjluy;");
  check("colemak", "asdfghjkl;", "arstdhneio");
  check("colemak", "zxcvbnm,./", "zxcvbkm,./");
  check("dvorak", "qwertyuiop[]", "',.pyfgcrl/=");
  check("dvorak", "asdfghjkl;'", "aoeuidhtns-");
  check("dvorak", "zxcvbnm,./-=", ";qjkxbmwvz[]");
  // Previously saved IDs are kept for compatibility, not offered in the UI.
  check("seoto", "qwertyuiop", "pzhftyqowx");
  check("seoto", "asdfghjkl;", "dsntglaiue");
  check("seoto", "zxcvbnm,./-", "brmcky,j.v-");
  check("seoto_lite", "qwertyuiop", "pzhftyyowv");
  check("seoto_lite", "asdfghjkl;", "dsntglaiue");
  check("seoto_lite", "zxcvbnm,./-", "brmkjx,c.q-");
}

TEST(KeyEventTransformerTest, SimpleLogicalLayoutPresetPreservesCustom) {
  config::Config config;
  config.set_enable_simple_logical_layout(true);
  auto* entry = config.add_simple_logical_layout();
  entry->set_source('w');
  entry->set_target('k');
  KeyEventTransformer transformer;
  commands::KeyEvent key;
  key.set_key_code('w');
  config.set_simple_logical_layout_preset_id("onishi");
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'l');
  config.set_enable_simple_logical_layout(false);
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');
  config.set_enable_simple_logical_layout(true);
  config.set_simple_logical_layout_preset_id("unknown");
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'w');
  config.clear_simple_logical_layout_preset_id();
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'k');
  ASSERT_EQ(config.simple_logical_layout_size(), 1);
  EXPECT_EQ(config.simple_logical_layout(0).target(), 'k');
}

TEST(KeyEventTransformerTest, RetiredAsciiLayoutSettingsAreInert) {
  using Config = config::Config;
  // Old independent ASCII layout: a -> e, with a saved preset ID. These
  // fields must remain unknown and must survive a binary round trip.
  const std::string legacy = "\x80\x58\x02\x8a\x58\x04\x08" "a"
                             "\x10" "e" "\x92\x58\x06" "dvorak";
  Config config;
  ASSERT_TRUE(config.ParseFromString(legacy));
  EXPECT_EQ(config.SerializeAsString(), legacy);
  config.set_preedit_method(Config::ROMAN);
  KeyEventTransformer transformer;
  commands::KeyEvent key;
  key.set_key_code('a');
  transformer.ReloadConfig(config);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'a');

  config.set_enable_simple_logical_layout(true);
  auto* entry = config.add_simple_logical_layout();
  entry->set_source('a');
  entry->set_target('i');
  Config restored;
  ASSERT_TRUE(restored.ParseFromString(config.SerializeAsString()));
  transformer.ReloadConfig(restored);
  EXPECT_EQ(transformer.MapSimpleLogicalLayoutKeyCode(key), 'i');
  restored.clear_preedit_method();
  restored.clear_enable_simple_logical_layout();
  restored.clear_simple_logical_layout();
  EXPECT_EQ(restored.SerializeAsString(), legacy);
}

TEST(KeyEventTransformerTest, Numpad) {
  KeyEventTransformer table;

  {  // "Separator to Enter"
    commands::KeyEvent key_event;
    key_event.set_special_key(commands::KeyEvent::SEPARATOR);
    EXPECT_TRUE(table.TransformKeyEvent(&key_event));

    ASSERT_TRUE(key_event.has_special_key());
    ASSERT_FALSE(key_event.has_key_code());
    EXPECT_EQ(key_event.special_key(), commands::KeyEvent::ENTER);
  }

  {  // NUMPAD_INPUT_MODE
    config::Config config;
    config.set_numpad_character_form(config::Config::NUMPAD_INPUT_MODE);
    table.ReloadConfig(config);
    {
      SCOPED_TRACE("NUMPAD_INPUT_MODE: input: 0");
      TestNumpadTransformation(&table, commands::KeyEvent::NUMPAD0, '0', "０",
                               commands::KeyEvent::FOLLOW_MODE);
    }
    {
      SCOPED_TRACE("NUMPAD_INPUT_MODE: input: =");
      TestNumpadTransformation(&table, commands::KeyEvent::EQUALS, '=', "＝",
                               commands::KeyEvent::FOLLOW_MODE);
    }
  }

  {  // NUMPAD_FULL_WIDTH
    config::Config config;
    config.set_numpad_character_form(config::Config::NUMPAD_FULL_WIDTH);
    table.ReloadConfig(config);
    {
      SCOPED_TRACE("NUMPAD_FULL_WIDTH: input: 0");
      TestNumpadTransformation(&table, commands::KeyEvent::NUMPAD0, '0', "０",
                               commands::KeyEvent::AS_IS);
    }
    {
      SCOPED_TRACE("NUMPAD_FULL_WIDTH: input: =");
      TestNumpadTransformation(&table, commands::KeyEvent::EQUALS, '=', "＝",
                               commands::KeyEvent::AS_IS);
    }
  }

  {  // NUMPAD_HALF_WIDTH
    config::Config config;
    config.set_numpad_character_form(config::Config::NUMPAD_HALF_WIDTH);
    table.ReloadConfig(config);
    {
      SCOPED_TRACE("NUMPAD_HALF_WIDTH: input: 0");
      TestNumpadTransformation(&table, commands::KeyEvent::NUMPAD0, '0', "0",
                               commands::KeyEvent::AS_IS);
    }
    {
      SCOPED_TRACE("NUMPAD_HALF_WIDTH: input: =");
      TestNumpadTransformation(&table, commands::KeyEvent::EQUALS, '=', "=",
                               commands::KeyEvent::AS_IS);
    }
  }

  {  // NUMPAD_DIRECT_INPUT
    config::Config config;
    config.set_numpad_character_form(config::Config::NUMPAD_DIRECT_INPUT);
    table.ReloadConfig(config);
    {
      SCOPED_TRACE("NUMPAD_DIRECT_INPUT: input: 0");
      TestNumpadTransformation(&table, commands::KeyEvent::NUMPAD0, '0', "0",
                               commands::KeyEvent::DIRECT_INPUT);
    }
    {
      SCOPED_TRACE("NUMPAD_DIRECT_INPUT: input: =");
      TestNumpadTransformation(&table, commands::KeyEvent::EQUALS, '=', "=",
                               commands::KeyEvent::DIRECT_INPUT);
    }
  }
}

TEST(KeyEventTransformerTest, Kana) {
  KeyEventTransformer table;

  {  // Punctuation
    const char* kFullKuten = "、";
    const char* kFullTouten = "。";
    const char* kFullComma = "，";
    const char* kFullPeriod = "．";

    {
      SCOPED_TRACE("TOUTEN_KUTEN");
      config::Config config;
      config.set_punctuation_method(config::Config::TOUTEN_KUTEN);
      table.ReloadConfig(config);

      TestKanaTransformation(&table, kFullKuten, ',', kFullKuten);
      TestKanaTransformation(&table, kFullTouten, '.', kFullTouten);
    }
    {
      SCOPED_TRACE("COMMA_PERIOD");
      config::Config config;
      config.set_punctuation_method(config::Config::COMMA_PERIOD);
      table.ReloadConfig(config);

      TestKanaTransformation(&table, kFullKuten, ',', kFullComma);
      TestKanaTransformation(&table, kFullTouten, '.', kFullPeriod);
    }
    {
      SCOPED_TRACE("TOUTEN_PERIOD");
      config::Config config;
      config.set_punctuation_method(config::Config::TOUTEN_PERIOD);
      table.ReloadConfig(config);

      TestKanaTransformation(&table, kFullKuten, ',', kFullKuten);
      TestKanaTransformation(&table, kFullTouten, '.', kFullPeriod);
    }
    {
      SCOPED_TRACE("COMMA_KUTEN");
      config::Config config;
      config.set_punctuation_method(config::Config::COMMA_KUTEN);
      table.ReloadConfig(config);

      TestKanaTransformation(&table, kFullKuten, ',', kFullComma);
      TestKanaTransformation(&table, kFullTouten, '.', kFullTouten);
    }
  }

  {  // Symbol
    const char* kFullLeftSquareBracket = "［";
    const char* kFullRightSquareBracket = "］";
    const char* kFullLeftCornerBracket = "「";
    const char* kFullRightCornerBracket = "」";
    const char* kFullSlash = "／";
    const char* kFullMiddleDot = "・";

    {
      SCOPED_TRACE("CORNER_BRACKET_MIDDLE_DOT");
      config::Config config;
      config.set_symbol_method(config::Config::CORNER_BRACKET_MIDDLE_DOT);
      table.ReloadConfig(config);

      TestKanaTransformation(&table, kFullLeftCornerBracket, '[',
                             kFullLeftCornerBracket);
      TestKanaTransformation(&table, kFullRightCornerBracket, ']',
                             kFullRightCornerBracket);
      TestKanaTransformation(&table, kFullMiddleDot, '/', kFullMiddleDot);
    }
    {
      SCOPED_TRACE("SQUARE_BRACKET_SLASH");
      config::Config config;
      config.set_symbol_method(config::Config::SQUARE_BRACKET_SLASH);
      table.ReloadConfig(config);

      TestKanaTransformation(&table, kFullLeftCornerBracket, '[',
                             kFullLeftSquareBracket);
      TestKanaTransformation(&table, kFullRightCornerBracket, ']',
                             kFullRightSquareBracket);
      TestKanaTransformation(&table, kFullMiddleDot, '/', kFullSlash);
    }
    {
      SCOPED_TRACE("CORNER_BRACKET_SLASH");
      config::Config config;
      config.set_symbol_method(config::Config::CORNER_BRACKET_SLASH);
      table.ReloadConfig(config);

      TestKanaTransformation(&table, kFullLeftCornerBracket, '[',
                             kFullLeftCornerBracket);
      TestKanaTransformation(&table, kFullRightCornerBracket, ']',
                             kFullRightCornerBracket);
      TestKanaTransformation(&table, kFullMiddleDot, '/', kFullSlash);
    }
    {
      SCOPED_TRACE("SQUARE_BRACKET_MIDDLE_DOT");
      config::Config config;
      config.set_symbol_method(config::Config::SQUARE_BRACKET_MIDDLE_DOT);
      table.ReloadConfig(config);

      TestKanaTransformation(&table, kFullLeftCornerBracket, '[',
                             kFullLeftSquareBracket);
      TestKanaTransformation(&table, kFullRightCornerBracket, ']',
                             kFullRightSquareBracket);
      TestKanaTransformation(&table, kFullMiddleDot, '/', kFullMiddleDot);
    }
  }
}

TEST(KeyEventTransformerTest, Copy) {
  KeyEventTransformer x;

  config::Config config;
  config.set_punctuation_method(config::Config::COMMA_PERIOD);
  x.ReloadConfig(config);

  const KeyEventTransformer y(x);
  EXPECT_TRUE(IsKeyEventTransformerEq(x, y));

  KeyEventTransformer z;
  EXPECT_FALSE(IsKeyEventTransformerEq(x, z));
  z = x;
  EXPECT_TRUE(IsKeyEventTransformerEq(x, y));
}

}  // namespace session
}  // namespace mozc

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

#include "unix/ibus/key_translator.h"

#include <memory>
#include <set>

#include "base/protobuf/protobuf.h"
#include "protocol/commands.pb.h"
#include "testing/gunit.h"

namespace mozc {
namespace ibus {

struct {
  uint ibus_key;
  commands::KeyEvent::SpecialKey mozc_key;
} kSpecialKeys[] = {
    {IBUS_space, commands::KeyEvent::SPACE},
    {IBUS_Return, commands::KeyEvent::ENTER},
    {IBUS_Left, commands::KeyEvent::LEFT},
    {IBUS_Right, commands::KeyEvent::RIGHT},
    {IBUS_Up, commands::KeyEvent::UP},
    {IBUS_Down, commands::KeyEvent::DOWN},
    {IBUS_Escape, commands::KeyEvent::ESCAPE},
    {IBUS_Delete, commands::KeyEvent::DEL},
    {IBUS_BackSpace, commands::KeyEvent::BACKSPACE},
    {IBUS_Insert, commands::KeyEvent::INSERT},
    {IBUS_Kanji, commands::KeyEvent::KANJI},
    {IBUS_Henkan, commands::KeyEvent::HENKAN},
    {IBUS_Muhenkan, commands::KeyEvent::MUHENKAN},
    {IBUS_Hiragana, commands::KeyEvent::KANA},
    {IBUS_Katakana, commands::KeyEvent::KATAKANA},
    {IBUS_Hiragana_Katakana, commands::KeyEvent::KANA},
    {IBUS_Eisu_toggle, commands::KeyEvent::EISU},
    {IBUS_Home, commands::KeyEvent::HOME},
    {IBUS_End, commands::KeyEvent::END},
    {IBUS_Tab, commands::KeyEvent::TAB},
    {IBUS_F1, commands::KeyEvent::F1},
    {IBUS_F2, commands::KeyEvent::F2},
    {IBUS_F3, commands::KeyEvent::F3},
    {IBUS_F4, commands::KeyEvent::F4},
    {IBUS_F5, commands::KeyEvent::F5},
    {IBUS_F6, commands::KeyEvent::F6},
    {IBUS_F7, commands::KeyEvent::F7},
    {IBUS_F8, commands::KeyEvent::F8},
    {IBUS_F9, commands::KeyEvent::F9},
    {IBUS_F10, commands::KeyEvent::F10},
    {IBUS_F11, commands::KeyEvent::F11},
    {IBUS_F12, commands::KeyEvent::F12},
    {IBUS_F13, commands::KeyEvent::F13},
    {IBUS_F14, commands::KeyEvent::F14},
    {IBUS_F15, commands::KeyEvent::F15},
    {IBUS_F16, commands::KeyEvent::F16},
    {IBUS_F17, commands::KeyEvent::F17},
    {IBUS_F18, commands::KeyEvent::F18},
    {IBUS_F19, commands::KeyEvent::F19},
    {IBUS_F20, commands::KeyEvent::F20},
    {IBUS_F21, commands::KeyEvent::F21},
    {IBUS_F22, commands::KeyEvent::F22},
    {IBUS_F23, commands::KeyEvent::F23},
    {IBUS_F24, commands::KeyEvent::F24},
    {IBUS_Page_Up, commands::KeyEvent::PAGE_UP},
    {IBUS_Page_Down, commands::KeyEvent::PAGE_DOWN},
    {IBUS_KP_0, commands::KeyEvent::NUMPAD0},
    {IBUS_KP_1, commands::KeyEvent::NUMPAD1},
    {IBUS_KP_2, commands::KeyEvent::NUMPAD2},
    {IBUS_KP_3, commands::KeyEvent::NUMPAD3},
    {IBUS_KP_4, commands::KeyEvent::NUMPAD4},
    {IBUS_KP_5, commands::KeyEvent::NUMPAD5},
    {IBUS_KP_6, commands::KeyEvent::NUMPAD6},
    {IBUS_KP_7, commands::KeyEvent::NUMPAD7},
    {IBUS_KP_8, commands::KeyEvent::NUMPAD8},
    {IBUS_KP_9, commands::KeyEvent::NUMPAD9},
    {IBUS_KP_Equal, commands::KeyEvent::EQUALS},
    {IBUS_KP_Multiply, commands::KeyEvent::MULTIPLY},
    {IBUS_KP_Add, commands::KeyEvent::ADD},
    {IBUS_KP_Separator, commands::KeyEvent::COMMA},
    {IBUS_KP_Begin, commands::KeyEvent::CLEAR},
    {IBUS_KP_Subtract, commands::KeyEvent::SUBTRACT},
    {IBUS_KP_Decimal, commands::KeyEvent::DECIMAL},
    {IBUS_KP_Divide, commands::KeyEvent::DIVIDE},
    {IBUS_KP_Space, commands::KeyEvent::SPACE},
    {IBUS_KP_Tab, commands::KeyEvent::TAB},
    {IBUS_KP_Enter, commands::KeyEvent::ENTER},
    {IBUS_ISO_Enter, commands::KeyEvent::ENTER},
    {IBUS_KP_F1, commands::KeyEvent::F1},
    {IBUS_KP_F2, commands::KeyEvent::F2},
    {IBUS_KP_F3, commands::KeyEvent::F3},
    {IBUS_KP_F4, commands::KeyEvent::F4},
    {IBUS_KP_Home, commands::KeyEvent::HOME},
    {IBUS_KP_Left, commands::KeyEvent::LEFT},
    {IBUS_KP_Up, commands::KeyEvent::UP},
    {IBUS_KP_Right, commands::KeyEvent::RIGHT},
    {IBUS_KP_Down, commands::KeyEvent::DOWN},
    {IBUS_KP_Page_Up, commands::KeyEvent::PAGE_UP},
    {IBUS_KP_Page_Down, commands::KeyEvent::PAGE_DOWN},
    {IBUS_KP_End, commands::KeyEvent::END},
    {IBUS_KP_Delete, commands::KeyEvent::DEL},
    {IBUS_KP_Insert, commands::KeyEvent::INSERT},
    {IBUS_Caps_Lock, commands::KeyEvent::CAPS_LOCK},
};

// Checks "container" contains "key" value or not
bool IsContained(commands::KeyEvent_ModifierKey key,
                 const ::mozc::protobuf::RepeatedField<int>& container) {
  for (int i = 0; i < container.size(); ++i) {
    if (container.Get(i) == key) {
      return true;
    }
  }
  return false;
}

class KeyTranslatorTest : public testing::Test {
 protected:
  KeyTranslatorTest() {}
  ~KeyTranslatorTest() {}

  virtual void SetUp() { translator_.reset(new KeyTranslator); }

  std::unique_ptr<KeyTranslator> translator_;
};

TEST_F(KeyTranslatorTest, KanaPositionRowsAndShiftLevels) {
  commands::KeyEvent out;
  const auto check = [&](bool jp, uint start, const char* symbols) {
    for (uint i = 0; symbols[i]; ++i) {
      for (uint mods : {0u, static_cast<uint>(IBUS_SHIFT_MASK)}) {
        commands::KeyEvent expected;
        ASSERT_TRUE(translator_->Translate(symbols[i], 0, mods,
                                           config::Config::KANA, jp, &expected));
        ASSERT_TRUE(expected.has_key_string());
        ASSERT_TRUE(translator_->Translate('x', start + i, mods,
                                           config::Config::KANA, jp, &out, true));
        EXPECT_EQ(out.key_string(), expected.key_string()) << start + i;
        EXPECT_EQ(out.key_code(), 'x');
      }
    }
  };
  for (bool jp : {true, false}) {
    check(jp, 2, jp ? "1234567890-^" : "1234567890-=");
    check(jp, 16, jp ? "qwertyuiop@[" : "qwertyuiop[]");
    check(jp, 30, jp ? "asdfghjkl;:" : "asdfghjkl;'");
    check(jp, 43, jp ? "]" : "\\");
    check(jp, 44, "zxcvbnm,./");
  }
  check(false, 41, "`");
  check(true, 89, "\\");
  ASSERT_TRUE(translator_->Translate('x', 124, 0, config::Config::KANA, true,
                                     &out, true));
  EXPECT_EQ(out.key_string(), "ー");
}

TEST_F(KeyTranslatorTest, LegacyLatinUsesLayoutTableOnlyForPositionalKana) {
  KeyTranslator translator(ibus_keyval_to_unicode);
  commands::KeyEvent out;
  for (uint sym : {IBUS_KEY_Lstroke, IBUS_KEY_scaron, IBUS_KEY_ccaron}) {
    ASSERT_TRUE(translator.Translate(sym, 3, 0, config::Config::KANA, true,
                                     &out, true));
    EXPECT_EQ(out.key_code(), ibus_keyval_to_unicode(sym));
    EXPECT_NE(out.key_code(), sym);
    EXPECT_EQ(out.key_string(), "ふ");
    EXPECT_FALSE(translator.Translate(sym, 3, IBUS_MOD5_MASK,
                                      config::Config::KANA, true, &out, true));
    EXPECT_FALSE(translator.Translate(sym, 3, 0, config::Config::KANA, true,
                                      &out, false));
    EXPECT_FALSE(translator.Translate(sym, 3, 0, config::Config::ROMAN, true,
                                      &out, true));
  }
  for (uint sym : {0x14bu, 0x6c1u, 0xfe51u}) {
    EXPECT_FALSE(translator.Translate(sym, 3, 0, config::Config::KANA, true,
                                      &out, true));
  }
}

TEST_F(KeyTranslatorTest, PositionKanaUsesPrintableLatinLevelsOnly) {
  commands::KeyEvent out;
  for (uint sym : {0xe9u, 0xfcu, 0x0100014bu, 0x01001ea1u, 0x01001ebfu}) {
    ASSERT_TRUE(translator_->Translate(sym, 3, 0, config::Config::KANA, true,
                                       &out, true));
    EXPECT_EQ(out.key_code(), sym & 0xffffffu);
    EXPECT_EQ(out.key_string(), "ふ");
    ASSERT_TRUE(translator_->Translate(sym, 4, IBUS_SHIFT_MASK,
                                       config::Config::KANA, false, &out, true));
    EXPECT_EQ(out.key_string(), "ぁ");
    EXPECT_EQ(out.modifier_keys_size(), 0);
    for (uint mask : {IBUS_CONTROL_MASK, IBUS_MOD1_MASK, IBUS_MOD3_MASK,
                      IBUS_MOD4_MASK, IBUS_MOD5_MASK, IBUS_SUPER_MASK}) {
      EXPECT_FALSE(translator_->Translate(sym, 3, mask, config::Config::KANA,
                                           true, &out, true));
    }
    EXPECT_FALSE(translator_->Translate(sym, 3, 0, config::Config::ROMAN, true,
                                         &out, true));
    EXPECT_FALSE(translator_->Translate(sym, 3, 0, config::Config::KANA, true,
                                         &out, false));
    EXPECT_FALSE(translator_->Translate(sym, 0, 0, config::Config::KANA, true,
                                         &out, true));
  }
  for (uint sym : {0xa0u, 0xadu, 0xfe51u, 0xfe03u, 0x0100200bu, 0x14bu,
                   0x01000301u, 0x01001f00u, 0x02001ea1u}) {
    EXPECT_FALSE(translator_->Translate(sym, 3, 0, config::Config::KANA, true,
                                         &out, true));
  }
}

TEST_F(KeyTranslatorTest, KanaPositionNeverOverridesNativeLevelsOrShortcuts) {
  commands::KeyEvent out;
  for (uint code : {0u, 1u, 28u, 200u}) {
    ASSERT_TRUE(translator_->Translate('[', code, 0, config::Config::KANA, true,
                                       &out, true));
    EXPECT_EQ(out.key_string(), "゜");
  }
  for (uint mods : {IBUS_MOD3_MASK, IBUS_MOD5_MASK}) {
    ASSERT_TRUE(translator_->Translate('[', 26, mods, config::Config::KANA,
                                       true, &out, true));
    EXPECT_EQ(out.key_string(), "゜");
  }
  for (uint mods : {IBUS_CONTROL_MASK, IBUS_MOD1_MASK}) {
    ASSERT_TRUE(translator_->Translate('x', 26, mods, config::Config::KANA,
                                       true, &out, true));
    EXPECT_FALSE(out.has_key_string());
    EXPECT_EQ(out.key_code(), 'x');
  }
  ASSERT_TRUE(translator_->Translate(IBUS_kana_A, 26, 0, config::Config::KANA,
                                     true, &out, true));
  EXPECT_EQ(out.key_string(), "あ");
  ASSERT_TRUE(translator_->Translate('x', 26, 0, config::Config::ROMAN, true,
                                     &out, true));
  EXPECT_FALSE(out.has_key_string());
}

TEST_F(KeyTranslatorTest, NativeKanaAlreadyEncodesShiftLevel) {
  commands::KeyEvent out;
  for (bool jp : {false, true}) {
    for (uint mask : {0u, static_cast<uint>(IBUS_SHIFT_MASK)}) {
      for (uint k = IBUS_kana_fullstop; k <= IBUS_semivoicedsound; ++k) {
        ASSERT_TRUE(translator_->Translate(k, 0, mask, config::Config::KANA,
                                          jp, &out)) << k;
        EXPECT_TRUE(out.has_key_code());
        EXPECT_GE(out.key_code(), 0x3000u);
        EXPECT_EQ(out.key_string().size(), 3);
        EXPECT_EQ(out.modifier_keys_size(), 0);
        EXPECT_FALSE(out.has_special_key());
      }
    }
  }
  const auto check = [&](uint sym, char32_t cp, const char* expected) {
    ASSERT_TRUE(translator_->Translate(sym, 0, IBUS_SHIFT_MASK,
                                       config::Config::KANA, true, &out));
    EXPECT_EQ(out.key_code(), cp);
    EXPECT_EQ(out.key_string(), expected);
  };
  check(IBUS_kana_fullstop, U'。', "。");
  check(IBUS_kana_A, U'あ', "あ");
  check(IBUS_kana_a, U'ぁ', "ぁ");
  check(IBUS_kana_tsu, U'っ', "っ");
  check(IBUS_kana_WO, U'を', "を");
  check(IBUS_prolongedsound, U'ー', "ー");
  check(IBUS_kana_N, U'ん', "ん");
  check(IBUS_voicedsound, U'゛', "゛");
  check(IBUS_semivoicedsound, U'゜', "゜");
}

TEST_F(KeyTranslatorTest, NativeKanaRespectsMethodAndShortcuts) {
  commands::KeyEvent out;
  EXPECT_FALSE(translator_->Translate(IBUS_kana_A, 0, 0,
                                       config::Config::ROMAN, true, &out));
  for (auto mask : {IBUS_CONTROL_MASK, IBUS_MOD1_MASK}) {
    EXPECT_FALSE(translator_->Translate(IBUS_kana_A, 0, mask,
                                         config::Config::KANA, true, &out));
  }
  for (uint k : {IBUS_kana_fullstop - 1, IBUS_semivoicedsound + 1}) {
    EXPECT_FALSE(translator_->Translate(k, 0, 0, config::Config::KANA, true,
                                         &out));
  }
}

TEST_F(KeyTranslatorTest, JapanesePositionsDisambiguateSharedSymbols) {
  const auto check = [&](uint sym, uint code, uint mods, bool jp,
                         const char* expected) {
    commands::KeyEvent key;
    ASSERT_TRUE(translator_->Translate(sym, code, mods, config::Config::KANA,
                                       jp, &key));
    EXPECT_EQ(key.key_code(), sym);
    EXPECT_EQ(key.key_string(), expected);
    EXPECT_EQ(key.modifier_keys_size(), 0);
  };
  for (uint mods : {0u, static_cast<uint>(IBUS_SHIFT_MASK)}) {
    check('~', 11, mods, true, "を");
    check('~', 13, mods, true, "へ");
    check('~', 13, mods, false, "ろ");
  }
  check('0', 11, IBUS_SHIFT_MASK, true, "を");
  check('^', 13, IBUS_SHIFT_MASK, true, "へ");
  check('~', 0, IBUS_SHIFT_MASK, true, "を");
  check('\\', 124, 0, true, "ー");
  check('\\', 89, 0, true, "ろ");
  check('\\', 124, 0, false, "む");
  commands::KeyEvent key;
  ASSERT_TRUE(translator_->Translate('~', 13, IBUS_SHIFT_MASK,
                                     config::Config::ROMAN, true, &key));
  EXPECT_EQ(key.key_code(), '~');
  EXPECT_FALSE(key.has_key_string());
}

TEST_F(KeyTranslatorTest, UnicodeKanaKeysymsMatchTheNativeRepertoire) {
  constexpr uint kUnicode = 0x01000000;
  commands::KeyEvent native;
  commands::KeyEvent key;
  for (uint sym = IBUS_kana_fullstop; sym <= IBUS_semivoicedsound; ++sym) {
    ASSERT_TRUE(translator_->Translate(sym, 0, 0, config::Config::KANA, true,
                                       &native));
    const uint half = U'｡' + sym - IBUS_kana_fullstop;
    for (uint cp : {half, native.key_code()}) {
      ASSERT_TRUE(translator_->Translate(kUnicode + cp, 0, IBUS_SHIFT_MASK,
                                         config::Config::KANA, false, &key));
      EXPECT_EQ(key.key_code(), native.key_code());
      EXPECT_EQ(key.key_string(), native.key_string());
      EXPECT_EQ(key.modifier_keys_size(), 0);
    }
  }
  ASSERT_TRUE(translator_->Translate(kUnicode + U'ョ', 0, 0,
                                     config::Config::KANA, false, &key));
  EXPECT_EQ(key.key_string(), "ょ");
  EXPECT_FALSE(translator_->Translate(kUnicode + U'ョ', 0, 0,
                                      config::Config::ROMAN, true, &key));
  for (uint sym : {0x30e7u, 0x01003000u, 0x01003099u, 0x0100ffa0u,
                   0x020030e7u}) {
    EXPECT_FALSE(translator_->Translate(sym, 0, 0, config::Config::KANA,
                                        true, &key));
    EXPECT_FALSE(key.has_key_string());
  }
}

TEST_F(KeyTranslatorTest, UnicodeKanaLettersUseSingleHiraganaKeys) {
  commands::KeyEvent key;
  constexpr uint kUnicode = 0x01000000;
  for (char32_t cp = U'ぁ'; cp <= U'ゖ'; ++cp) {
    for (const uint sym : {kUnicode + cp, kUnicode + cp + 0x60u}) {
      for (bool jp : {false, true}) {
        ASSERT_TRUE(translator_->Translate(sym, 0, IBUS_SHIFT_MASK,
                                           config::Config::KANA, jp, &key));
        EXPECT_EQ(key.key_code(), cp);
        EXPECT_EQ(key.key_string().size(), 3);
        EXPECT_EQ(key.modifier_keys_size(), 0);
        EXPECT_FALSE(translator_->Translate(sym, 0, IBUS_CONTROL_MASK,
                                            config::Config::KANA, jp, &key));
        EXPECT_FALSE(translator_->Translate(sym, 0, 0,
                                            config::Config::ROMAN, jp, &key));
      }
    }
  }
  for (uint cp : {0x3099u, 0x309au, 0x309eu, 0x30f7u, 0x30fau}) {
    EXPECT_FALSE(translator_->Translate(kUnicode + cp, 0, 0,
                                        config::Config::KANA, true, &key));
  }
}

TEST_F(KeyTranslatorTest, TranslateAscii) {
  commands::KeyEvent out;
  // ' ' (0x20) is treated as a special key by Mozc.
  EXPECT_TRUE(
      translator_->Translate(0x20, 0, 0, config::Config::ROMAN, true, &out));
  EXPECT_FALSE(out.has_key_code());
  EXPECT_TRUE(out.has_special_key());
  EXPECT_EQ(out.modifier_keys_size(), 0);

  for (char c = 0x21; c < 0x7f; ++c) {
    EXPECT_TRUE(
        translator_->Translate(c, 0, 0, config::Config::ROMAN, true, &out));
    EXPECT_TRUE(out.has_key_code());
    EXPECT_FALSE(out.has_special_key());
    EXPECT_EQ(out.key_code(), c);
    EXPECT_EQ(out.modifier_keys_size(), 0);
  }
}

TEST_F(KeyTranslatorTest, TranslateSpecial) {
  commands::KeyEvent out;
  for (int i = 0; i < std::size(kSpecialKeys); ++i) {
    EXPECT_TRUE(translator_->Translate(kSpecialKeys[i].ibus_key, 0, 0,
                                       config::Config::ROMAN, true, &out));
    EXPECT_FALSE(out.has_key_code());
    EXPECT_TRUE(out.has_special_key());
    EXPECT_EQ(out.special_key(), kSpecialKeys[i].mozc_key);
    EXPECT_EQ(out.modifier_keys_size(), 0);
  }

  // Check Hiragana_Katakana local hack. The detail is described in
  // key_translator.cc file.
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana_Katakana, 0, 0,
                                     config::Config::ROMAN, true, &out));
  EXPECT_FALSE(out.has_key_code());
  ASSERT_TRUE(out.has_special_key());
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KANA);
  EXPECT_EQ(out.modifier_keys_size(), 0);
}

TEST_F(KeyTranslatorTest, BackTabKeepsDirectionAfterConsumedShift) {
  using Key = commands::KeyEvent;
  Key out;
  for (auto method : {config::Config::KANA, config::Config::ROMAN}) {
    for (uint mods : {0u, static_cast<uint>(IBUS_SHIFT_MASK),
                      static_cast<uint>(IBUS_CONTROL_MASK)}) {
      ASSERT_TRUE(translator_->Translate(IBUS_ISO_Left_Tab, 0, mods, method,
                                         true, &out));
      EXPECT_EQ(out.special_key(), Key::TAB);
      EXPECT_TRUE(IsContained(Key::SHIFT, out.modifier_keys()));
      const bool ctrl = mods & IBUS_CONTROL_MASK;
      EXPECT_EQ(IsContained(Key::CTRL, out.modifier_keys()), ctrl);
      EXPECT_EQ(out.modifier_keys_size(), ctrl ? 2 : 1);
    }
    for (uint tab : {IBUS_Tab, IBUS_KP_Tab}) {
      ASSERT_TRUE(translator_->Translate(tab, 0, 0, method, true, &out));
      EXPECT_EQ(out.special_key(), Key::TAB);
      EXPECT_EQ(out.modifier_keys_size(), 0);
    }
  }
}

TEST_F(KeyTranslatorTest, TranslateSingleModifierMasks) {
  commands::KeyEvent out;

  // CTRL modifier
  // C-F1
  EXPECT_TRUE(translator_->Translate(IBUS_F1, 0, IBUS_CONTROL_MASK,
                                     config::Config::ROMAN, true, &out));
  ASSERT_EQ(out.modifier_keys_size(), 1);

  // C-a
  EXPECT_TRUE(translator_->Translate(IBUS_A, 'a', IBUS_CONTROL_MASK,
                                     config::Config::ROMAN, true, &out));
  ASSERT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::CTRL);

  // SHIFT modifier
  // S-F1
  EXPECT_TRUE(translator_->Translate(IBUS_F1, 0, IBUS_SHIFT_MASK,
                                     config::Config::ROMAN, true, &out));
  ASSERT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::SHIFT);

  // S-a
  EXPECT_TRUE(translator_->Translate(IBUS_A, 'a', IBUS_SHIFT_MASK,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 0);

  // S-0
  // TODO(nona): Resolve Shift-0 problem (b/4338394)
  // We have to check the behavior of Shift-0, because most of japanese
  // keyboard are not assigned Shift-0 character. So that, we expect the client
  // send keycode='0'(\x30) with shift modifier, but currently only send
  // keycode='0'. There are few difficulties because the mapping of Shift-0 are
  // controlled xkb in X11, but the way to get the mapping is unclear.

  // ALT modifier
  // M-F1
  EXPECT_TRUE(translator_->Translate(IBUS_F1, 0, IBUS_MOD1_MASK,
                                     config::Config::ROMAN, true, &out));
  ASSERT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::ALT);

  // M-a
  EXPECT_TRUE(translator_->Translate(IBUS_A, 'a', IBUS_MOD1_MASK,
                                     config::Config::ROMAN, true, &out));
  ASSERT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::ALT);
}

TEST_F(KeyTranslatorTest, TranslateMultipleModifierMasks) {
  commands::KeyEvent out;
  uint modifier;

  // CTRL + SHIFT modifier
  // C-S-F1 (CTRL + SHIFT + SpecialKey)
  modifier = IBUS_CONTROL_MASK | IBUS_SHIFT_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_F1, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::SHIFT, out.modifier_keys());
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());

  // C-S-a (CTRL + SHIFT + OtherKey)
  modifier = IBUS_CONTROL_MASK | IBUS_SHIFT_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_A, 'a', modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::SHIFT, out.modifier_keys());
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());

  // CTRL + ALT modifier
  // C-M-F1 (CTRL + ALT + SpecialKey)
  modifier = IBUS_CONTROL_MASK | IBUS_MOD1_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_F1, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());

  // C-M-a (CTRL + ALT + OtherKey)
  modifier = IBUS_CONTROL_MASK | IBUS_MOD1_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_A, 'a', modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());

  // SHIFT + ALT modifier
  // S-M-F1 (CTRL + ALT + SpecialKey)
  modifier = IBUS_SHIFT_MASK | IBUS_MOD1_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_F1, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());

  // S-M-a (CTRL + ALT + OtherKey)
  modifier = IBUS_SHIFT_MASK | IBUS_MOD1_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_A, 'a', modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());

  // CTRL + SHIFT + ALT modifier
  // C-S-M-F1 (CTRL + SHIFT + ALT + SpecialKey)
  modifier = IBUS_SHIFT_MASK | IBUS_MOD1_MASK | IBUS_CONTROL_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_F1, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 3);
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());
  IsContained(commands::KeyEvent::SHIFT, out.modifier_keys());

  // C-S-M-a (CTRL + SHFIT + ALT + OtherKey)
  modifier = IBUS_SHIFT_MASK | IBUS_MOD1_MASK | IBUS_CONTROL_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_A, 'a', modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 3);
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());
  IsContained(commands::KeyEvent::SHIFT, out.modifier_keys());
}

TEST_F(KeyTranslatorTest, HiraganaKatakanaHandlingWithSingleModifierTest) {
  // Check Hiragana_Katakana local hack. The detail is described in
  // key_translator.cc file.
  commands::KeyEvent out;

  // S-Hiragana_Katakana
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana_Katakana, 0, IBUS_SHIFT_MASK,
                                     config::Config::ROMAN, true, &out));
  EXPECT_FALSE(out.has_key_code());
  ASSERT_TRUE(out.has_special_key());
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KATAKANA);
  EXPECT_EQ(out.modifier_keys_size(), 0);

  // C-Hiragana_Katakana
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana_Katakana, 0,
                                     IBUS_CONTROL_MASK, config::Config::ROMAN,
                                     true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KANA);
  ASSERT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::CTRL);

  // M-Hiragana_Katakana
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana_Katakana, 0, IBUS_MOD1_MASK,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KANA);
  ASSERT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::ALT);

  // Hiragana_Katakana handling should have no effect into Hiragana key or
  // Katakana key.
  // S-Hiragana
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana, 0, IBUS_SHIFT_MASK,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KANA);
  EXPECT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::SHIFT);

  // C-Hiragana
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana, 0, IBUS_CONTROL_MASK,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KANA);
  ASSERT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::CTRL);

  // M-Hiragana
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana, 0, IBUS_MOD1_MASK,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KANA);
  ASSERT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::ALT);

  // S-Katakana
  EXPECT_TRUE(translator_->Translate(IBUS_Katakana, 0, IBUS_SHIFT_MASK,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KATAKANA);
  EXPECT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::SHIFT);

  // C-Katakana
  EXPECT_TRUE(translator_->Translate(IBUS_Katakana, 0, IBUS_CONTROL_MASK,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KATAKANA);
  ASSERT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::CTRL);

  // M-Katakana
  EXPECT_TRUE(translator_->Translate(IBUS_Katakana, 0, IBUS_MOD1_MASK,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KATAKANA);
  ASSERT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::ALT);
}

TEST_F(KeyTranslatorTest, HiraganaKatakanaHandlingWithMultipleModifiersTest) {
  // Check Hiragana_Katakana local hack. The detail is described in
  // key_translator.cc file.
  commands::KeyEvent out;
  uint modifier;

  // C-S-Hiragana_Katakana
  modifier = IBUS_SHIFT_MASK | IBUS_CONTROL_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana_Katakana, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KATAKANA);
  ASSERT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::CTRL);

  // M-S-Hiragana_Katakana
  modifier = IBUS_SHIFT_MASK | IBUS_MOD1_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana_Katakana, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KATAKANA);
  ASSERT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::ALT);

  // C-M-Hiragana_Katakana
  modifier = IBUS_MOD1_MASK | IBUS_CONTROL_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana_Katakana, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KANA);
  ASSERT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());

  // C-S-M-Hiragana_Katakana
  modifier = IBUS_SHIFT_MASK | IBUS_MOD1_MASK | IBUS_CONTROL_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana_Katakana, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KATAKANA);
  EXPECT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());

  // Hiragana_Katakana handling should have no effect into Hiragana key or
  // Katakana key.
  // C-S-Hiragana
  modifier = IBUS_SHIFT_MASK | IBUS_CONTROL_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KANA);
  ASSERT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());
  IsContained(commands::KeyEvent::SHIFT, out.modifier_keys());

  // M-S-Hiragana
  modifier = IBUS_SHIFT_MASK | IBUS_MOD1_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KANA);
  ASSERT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());
  IsContained(commands::KeyEvent::SHIFT, out.modifier_keys());

  // C-M-Hiragana
  modifier = IBUS_MOD1_MASK | IBUS_CONTROL_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KANA);
  ASSERT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());

  // C-S-M-Hiragana
  modifier = IBUS_SHIFT_MASK | IBUS_MOD1_MASK | IBUS_CONTROL_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_Hiragana, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KANA);
  EXPECT_EQ(out.modifier_keys_size(), 3);
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());
  IsContained(commands::KeyEvent::SHIFT, out.modifier_keys());

  // C-S-Katakana
  modifier = IBUS_SHIFT_MASK | IBUS_CONTROL_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_Katakana, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KATAKANA);
  ASSERT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());
  IsContained(commands::KeyEvent::SHIFT, out.modifier_keys());

  // M-S-Katakana
  modifier = IBUS_SHIFT_MASK | IBUS_MOD1_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_Katakana, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KATAKANA);
  ASSERT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::SHIFT, out.modifier_keys());
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());

  // C-M-Katakana
  modifier = IBUS_MOD1_MASK | IBUS_CONTROL_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_Katakana, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KATAKANA);
  ASSERT_EQ(out.modifier_keys_size(), 2);
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());

  // C-S-M-Katakana
  modifier = IBUS_SHIFT_MASK | IBUS_MOD1_MASK | IBUS_CONTROL_MASK;
  EXPECT_TRUE(translator_->Translate(IBUS_Katakana, 0, modifier,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.special_key(), commands::KeyEvent::KATAKANA);
  EXPECT_EQ(out.modifier_keys_size(), 3);
  IsContained(commands::KeyEvent::CTRL, out.modifier_keys());
  IsContained(commands::KeyEvent::SHIFT, out.modifier_keys());
  IsContained(commands::KeyEvent::ALT, out.modifier_keys());
}

TEST_F(KeyTranslatorTest, MultipleShiftKeysTest) {
  commands::KeyEvent out;

  // Hit Shift_L with shift modifier (typically Shift_R).
  EXPECT_TRUE(translator_->Translate(IBUS_Shift_L, 0, IBUS_SHIFT_MASK,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 1);
  IsContained(commands::KeyEvent::SHIFT, out.modifier_keys());
}

TEST_F(KeyTranslatorTest, TranslateUnknown) {
  commands::KeyEvent out;
  EXPECT_FALSE(translator_->Translate(IBUS_VoidSymbol, 0, 0,
                                      config::Config::ROMAN, true, &out));

  // Mozc does not support F25 - F35.
  EXPECT_FALSE(translator_->Translate(IBUS_F25, 0, 0, config::Config::ROMAN,
                                      true, &out));
  EXPECT_FALSE(translator_->Translate(IBUS_F26, 0, 0, config::Config::ROMAN,
                                      true, &out));
  EXPECT_FALSE(translator_->Translate(IBUS_F27, 0, 0, config::Config::ROMAN,
                                      true, &out));
  EXPECT_FALSE(translator_->Translate(IBUS_F28, 0, 0, config::Config::ROMAN,
                                      true, &out));
  EXPECT_FALSE(translator_->Translate(IBUS_F29, 0, 0, config::Config::ROMAN,
                                      true, &out));
  EXPECT_FALSE(translator_->Translate(IBUS_F30, 0, 0, config::Config::ROMAN,
                                      true, &out));
  EXPECT_FALSE(translator_->Translate(IBUS_F31, 0, 0, config::Config::ROMAN,
                                      true, &out));
  EXPECT_FALSE(translator_->Translate(IBUS_F32, 0, 0, config::Config::ROMAN,
                                      true, &out));
  EXPECT_FALSE(translator_->Translate(IBUS_F33, 0, 0, config::Config::ROMAN,
                                      true, &out));
  EXPECT_FALSE(translator_->Translate(IBUS_F34, 0, 0, config::Config::ROMAN,
                                      true, &out));
  EXPECT_FALSE(translator_->Translate(IBUS_F35, 0, 0, config::Config::ROMAN,
                                      true, &out));
}

TEST_F(KeyTranslatorTest, TranslateModiferOnly) {
  commands::KeyEvent out;

  // Just tap left_shift key
  EXPECT_TRUE(translator_->Translate(IBUS_Shift_L, 0, 0, config::Config::ROMAN,
                                     true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::SHIFT);

  // Just tap right_shift key
  out.Clear();
  EXPECT_TRUE(translator_->Translate(IBUS_Shift_R, 0, 0, config::Config::ROMAN,
                                     true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::SHIFT);

  // Just tap left_ctrl key
  out.Clear();
  EXPECT_TRUE(translator_->Translate(IBUS_Control_L, 0, 0,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::CTRL);

  // Just tap right_ctrl key
  out.Clear();
  EXPECT_TRUE(translator_->Translate(IBUS_Control_R, 0, 0,
                                     config::Config::ROMAN, true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::CTRL);

  // Just tap left_alt key
  out.Clear();
  EXPECT_TRUE(translator_->Translate(IBUS_Alt_L, 0, 0, config::Config::ROMAN,
                                     true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::ALT);

  // Just tap right_alt key
  out.Clear();
  EXPECT_TRUE(translator_->Translate(IBUS_Alt_R, 0, 0, config::Config::ROMAN,
                                     true, &out));
  EXPECT_EQ(out.modifier_keys_size(), 1);
  EXPECT_EQ(out.modifier_keys(0), commands::KeyEvent::ALT);
}

}  // namespace ibus
}  // namespace mozc

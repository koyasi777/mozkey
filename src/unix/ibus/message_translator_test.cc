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

#include "unix/ibus/message_translator.h"

#include "testing/gunit.h"

namespace mozc {
namespace ibus {

TEST(NullMessageTranslatorTest, BasicTest) {
  NullMessageTranslator translator;

  // NullMessageTranslator always returns the given message.
  EXPECT_EQ(translator.MaybeTranslate("foobar"), "foobar");
}

TEST(LocaleBasedMessageTranslatorTest, UnknownLocaleName) {
  // Note: any other locale name is not supported yet.
  LocaleBasedMessageTranslator translator("ja_JP");

  // For unknown key.
  EXPECT_EQ(translator.MaybeTranslate("foobar"), "foobar");

  // For known key.
  EXPECT_EQ(translator.MaybeTranslate("Properties"), "Properties");
}

TEST(LocaleBasedMessageTranslatorTest, KnownJapaneseLocaleName) {
  {
    LocaleBasedMessageTranslator translator("ja_JP.UTF-8");
    // For unknown key.
    EXPECT_EQ(translator.MaybeTranslate("foobar"), "foobar");

    // For known key.
    EXPECT_EQ(translator.MaybeTranslate("Properties"), "プロパティ");
  }

  {
    LocaleBasedMessageTranslator translator("ja_JP.utf8");
    // For unknown key.
    EXPECT_EQ(translator.MaybeTranslate("foobar"), "foobar");

    // For known key.
    EXPECT_EQ(translator.MaybeTranslate("Properties"), "プロパティ");
  }

  {
    LocaleBasedMessageTranslator translator("ja_JP.uTf-8");
    // For unknown key.
    EXPECT_EQ(translator.MaybeTranslate("foobar"), "foobar");

    // For known key.
    EXPECT_EQ(translator.MaybeTranslate("Properties"), "プロパティ");
  }
}

TEST(LocaleBasedMessageTranslatorTest, DictionaryTools) {
  LocaleBasedMessageTranslator ja("ja_JP.UTF-8");
  LocaleBasedMessageTranslator en("en_US.UTF-8");
  EXPECT_EQ(ja.MaybeTranslate("Dictionary Cost Inspector"), "辞書コスト調査");
  EXPECT_EQ(ja.MaybeTranslate("English Spelling Dictionary"), "英字表記辞書");
  EXPECT_EQ(en.MaybeTranslate("Dictionary Cost Inspector"),
            "Dictionary Cost Inspector");
  EXPECT_EQ(en.MaybeTranslate("English Spelling Dictionary"),
            "English Spelling Dictionary");
}

TEST(LocaleBasedMessageTranslatorTest, ReadingAndWritingLabels) {
  LocaleBasedMessageTranslator ja("ja_JP.UTF-8");
  LocaleBasedMessageTranslator en("en_US.UTF-8");
  EXPECT_EQ(ja.MaybeTranslate("Force vertical writing"), "縦書き入力を指定");
  EXPECT_EQ(ja.MaybeTranslate("Reading"), "読み");
  EXPECT_EQ(ja.MaybeTranslate("Show reading"), "読みを表示");
  EXPECT_EQ(ja.MaybeTranslate("Close reading"), "読みを閉じる");
  EXPECT_EQ(ja.MaybeTranslate("Previous reading page"), "読みの前ページ");
  EXPECT_EQ(ja.MaybeTranslate("Next reading page"), "読みの次ページ");
  EXPECT_EQ(ja.MaybeTranslate("First reading page"), "読みの先頭ページ");
  EXPECT_EQ(ja.MaybeTranslate("Last reading page"), "読みの最終ページ");
  EXPECT_EQ(ja.MaybeTranslate("Go to sense"), "語義番号で移動");
  EXPECT_EQ(ja.MaybeTranslate("Previous sense numbers"), "前の語義番号");
  EXPECT_EQ(ja.MaybeTranslate("Next sense numbers"), "次の語義番号");
  EXPECT_EQ(ja.MaybeTranslate("First page of sense numbers"), "語義番号の先頭ページ");
  EXPECT_EQ(ja.MaybeTranslate("Last page of sense numbers"), "語義番号の最終ページ");
  EXPECT_EQ(ja.MaybeTranslate("Sense"), "語義");
  EXPECT_EQ(ja.MaybeTranslate("Close sense numbers"), "語義番号を閉じる");
  EXPECT_EQ(en.MaybeTranslate("Force vertical writing"), "Force vertical writing");
  EXPECT_EQ(en.MaybeTranslate("Show reading"), "Show reading");
}

TEST(LocaleBasedMessageTranslatorTest, UsagePageLabels) {
  LocaleBasedMessageTranslator japanese("ja_JP.UTF-8");
  LocaleBasedMessageTranslator english("en_US.UTF-8");
  EXPECT_TRUE(japanese.IsJapanese());
  EXPECT_FALSE(english.IsJapanese());
  EXPECT_EQ(japanese.MaybeTranslate("Show usage"), "用例を表示");
  EXPECT_EQ(japanese.MaybeTranslate("Show usage (↑↓ for senses)"),
            "用例を表示 (↑↓で語義移動)");
  EXPECT_EQ(japanese.MaybeTranslate("Previous usage page"), "用例の前ページ");
  EXPECT_EQ(japanese.MaybeTranslate("Next usage page"), "用例の次ページ");
  EXPECT_EQ(japanese.MaybeTranslate("First usage page"), "用例の先頭ページ");
  EXPECT_EQ(japanese.MaybeTranslate("Last usage page"), "用例の最終ページ");
  EXPECT_EQ(japanese.MaybeTranslate("Previous sense heading (↑)"),
            "前の語義見出し (↑)");
  EXPECT_EQ(japanese.MaybeTranslate("Next sense heading (↓)"),
            "次の語義見出し (↓)");
  EXPECT_EQ(japanese.MaybeTranslate("Close usage"), "用例を閉じる");
  EXPECT_EQ(english.MaybeTranslate("Next usage page"), "Next usage page");
}

TEST(LocaleBasedMessageTranslatorTest, AboutMenuBranding) {
  LocaleBasedMessageTranslator japanese("ja_JP.UTF-8");
  LocaleBasedMessageTranslator english("en_US.UTF-8");
#ifdef GOOGLE_JAPANESE_INPUT_BUILD
  EXPECT_EQ(japanese.MaybeTranslate("About Mozc"),
            "Google 日本語入力について");
  EXPECT_EQ(english.MaybeTranslate("About Mozc"), "About Mozc");
#else  // GOOGLE_JAPANESE_INPUT_BUILD
  EXPECT_EQ(japanese.MaybeTranslate("About Mozkey"), "Mozkey について");
  EXPECT_EQ(english.MaybeTranslate("About Mozkey"), "About Mozkey");
#endif  // GOOGLE_JAPANESE_INPUT_BUILD
}

}  // namespace ibus
}  // namespace mozc

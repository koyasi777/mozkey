// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_FCITX5_MENU_H_
#define MOZC_UNIX_FCITX5_MENU_H_

#include <fcitx-utils/i18nstring.h>

#include <string>

#include "protocol/commands.pb.h"

namespace mozc::fcitx5 {

// Follow the same locale matching as the addon's Name[ja]. The host owns the
// process locale. Never change it or infer the UI language from the keymap.
inline bool IsJapaneseMenu(const std::string& locale) {
  fcitx::I18NString language;
  language.set("en");
  language.set("ja", "ja");
  return language.match(locale) == "ja";
}

inline bool UseJapaneseMenu() {
  static const bool japanese = IsJapaneseMenu("system");
  return japanese;
}

struct MenuText {
  const char* english;
  const char* japanese;

  const char* Get(bool use_japanese) const {
    return use_japanese ? japanese : english;
  }
  const char* Get() const { return Get(UseJapaneseMenu()); }
};

// Action names and targets remain stable across translations. Both the status
// label and the checked action are derived from the same displayed mode.
struct ModeItem {
  const char* name;
  commands::CompositionMode mode;
  const char* label;
  MenuText text;
};

inline constexpr MenuText kManualConversion = {
    "Pause live conversion for new readings", "次の入力からライブ変換を一時停止"};
inline constexpr MenuText kVerticalWriting = {"Vertical writing", "縦書き入力"};

inline constexpr ModeItem kModeItems[] = {
    {"mozkey-hiragana", commands::HIRAGANA, "あ", {"Hiragana", "ひらがな"}},
    {"mozkey-katakana", commands::FULL_KATAKANA, "ア",
     {"Katakana", "全角カタカナ"}},
    {"mozkey-full-ascii", commands::FULL_ASCII, "Ａ", {"Wide Latin", "全角英数"}},
    {"mozkey-half-katakana", commands::HALF_KATAKANA, "ｱ",
     {"Half width katakana", "半角カタカナ"}},
    {"mozkey-half-ascii", commands::HALF_ASCII, "A", {"Latin", "半角英数"}},
    {"mozkey-direct", commands::DIRECT, "A", {"Direct input", "直接入力"}},
};

inline const ModeItem* FindMode(commands::CompositionMode mode) {
  for (const auto& item : kModeItems) {
    if (item.mode == mode) return &item;
  }
  return nullptr;
}

struct ToolItem {
  const char* name;
  const char* mode;
  MenuText text;
};

inline constexpr ToolItem kToolItems[] = {
    {"mozkey-config", "config_dialog", {"Settings", "設定"}},
    {"mozkey-dictionary", "dictionary_tool",
     {"Dictionary Tool", "辞書ツール"}},
    {"mozkey-register", "word_register_dialog",
     {"Add Word", "単語登録"}},
    {"mozkey-cost", "dictionary_cost_inspector",
     {"Dictionary Cost Inspector", "辞書コスト調査"}},
    {"mozkey-english", "english_spelling_dictionary",
     {"English Spelling Dictionary", "英字表記辞書"}},
};

inline constexpr MenuText kSubmitSuggestion = {"Commit suggestion",
                                               "このサジェストを確定"};
inline constexpr MenuText kPin = {"Pin candidate", "候補を固定"};
inline constexpr MenuText kUnpin = {"Unpin candidate", "固定を解除"};
inline constexpr MenuText kDeleteFromHistory = {
    "Delete this candidate from history", "この候補を履歴から削除"};
inline constexpr MenuText kHideCandidate = {
    "Hide this candidate", "この候補を非表示"};

inline constexpr MenuText kReading = {"Reading", "読み"};
inline constexpr MenuText kOpenReading = {"Show reading", "読みを表示"};
inline constexpr MenuText kNextReading = {"Next reading page", "読みの次ページ"};
inline constexpr MenuText kPrevReading = {"Previous reading page", "読みの前ページ"};
inline constexpr MenuText kFirstReading = {"First reading page", "読みの先頭ページ"};
inline constexpr MenuText kLastReading = {"Last reading page", "読みの最終ページ"};
inline constexpr MenuText kCloseReading = {"Close reading", "読みを閉じる"};

inline constexpr MenuText kOpenSenseIndex = {"Go to sense", "語義番号で移動"};
inline constexpr MenuText kNextSenses = {"Next sense numbers", "次の語義番号"};
inline constexpr MenuText kPrevSenses = {"Previous sense numbers", "前の語義番号"};
inline constexpr MenuText kFirstSenses = {"First page of sense numbers",
                                          "語義番号の先頭ページ"};
inline constexpr MenuText kLastSenses = {"Last page of sense numbers",
                                         "語義番号の最終ページ"};
inline constexpr MenuText kCloseSenseIndex = {"Close sense numbers", "語義番号を閉じる"};
inline constexpr MenuText kSense = {"Sense", "語義"};
inline constexpr MenuText kUsage = {"Usage", "用例"};
inline constexpr MenuText kOpenUsage = {"Show usage", "用例を表示"};
inline constexpr MenuText kOpenNumberedUsage = {"Show usage (↑↓ for senses)",
                                                "用例を表示 (↑↓で語義移動)"};
inline constexpr MenuText kNextUsage = {"Next usage page", "用例の次ページ"};
inline constexpr MenuText kPrevUsage = {"Previous usage page", "用例の前ページ"};
inline constexpr MenuText kFirstUsage = {"First usage page", "用例の先頭ページ"};
inline constexpr MenuText kLastUsage = {"Last usage page", "用例の最終ページ"};
inline constexpr MenuText kPrevSense = {"Previous sense heading (↑)",
                                        "前の語義見出し (↑)"};
inline constexpr MenuText kNextSense = {"Next sense heading (↓)",
                                        "次の語義見出し (↓)"};
inline constexpr MenuText kCloseUsage = {"Close usage", "用例を閉じる"};

}  // namespace mozc::fcitx5

#endif  // MOZC_UNIX_FCITX5_MENU_H_

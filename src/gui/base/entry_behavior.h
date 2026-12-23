// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_GUI_BASE_ENTRY_BEHAVIOR_H_
#define MOZC_GUI_BASE_ENTRY_BEHAVIOR_H_

#include <algorithm>
#include <string>
#include <vector>

#include <QLocale>
#include <QMessageBox>
#include <QString>
#include <QStringList>
#include <QWidget>

#include "client/client_interface.h"
#include "config/local_lexicon_config.h"
#include "dictionary/user_dictionary_util.h"
#include "dictionary/user_pos.h"
#include "protocol/config.pb.h"

namespace mozc::gui::entry_behavior {
using user_dictionary::EntryPolicy;

inline QString Label(const char* en, const char* ja) {
  return QString::fromUtf8(QLocale::system().language() == QLocale::Japanese
                               ? ja : en);
}

inline bool ReservedName(QWidget* owner, const QString& name) {
  if (name.toStdString() != user_dictionary::kHiddenCandidateDictionaryName) return false;
  QMessageBox::warning(owner, Label("Dictionary", "辞書"),
      Label("This name is reserved for hidden candidates.",
            "「非表示候補」は候補の抑制に使う予約名です。別の辞書名を指定してください。"));
  return true;
}

inline EntryPolicy FilePolicy(int index) {
  if (index == 0) return EntryPolicy::kContext;
  if (index == 1) return EntryPolicy::kPersonal;
  return static_cast<EntryPolicy>(index);
}

inline QStringList LexiconPolicyLabels() {
  return {Label("Normal", "通常"), Label("Prefer", "優先"),
          Label("Pin first", "先頭に固定"), Label("Suggestions only", "サジェストのみ"),
          Label("Expand abbreviation", "短縮入力"), Label("Suppress candidate", "候補を抑制")};
}

inline QString LocalLexiconPauseReason(const config::Config& cfg) {
  if (!config::LocalLexiconsPaused(cfg)) return {};
  return cfg.incognito_mode()
      ? Label("Paused in incognito mode.", "シークレットモードのため休止中です。")
      : Label("Paused in presentation mode.", "プレゼンテーションモードのため休止中です。");
}

inline const QStringList& Policies() {
  static const auto labels = [] {
    const auto file = LexiconPolicyLabels();
    auto list = file;
    for (int i = 0; i < file.size(); ++i)
      list[static_cast<int>(FilePolicy(i))] = file.at(i);
    return list;
  }();
  return labels;
}

inline QString Description(EntryPolicy policy) {
  switch (policy) {
    case EntryPolicy::kPersonal:
      return Label("Prefer this word without guaranteeing first place.",
                   "上位に出やすくします。文脈や履歴によって順位は変わります。");
    case EntryPolicy::kContext:
      return Label("Use as ordinary vocabulary, according to context.",
                   "文脈に応じて選ぶ一般の語彙として使います。");
    case EntryPolicy::kPin:
      return Label("Place first on a matching single segment.",
                   "読みが一致する単一文節で先頭に固定します。");
    case EntryPolicy::kSuggest:
      return Label("Show only in suggestions.", "入力中のサジェストにだけ表示します。");
    case EntryPolicy::kExpand:
      return Label("Expand a short reading.", "短い読みから登録した文字列を展開します。");
    case EntryPolicy::kSuppress:
      return Label("Hide this candidate.", "この読みと表記の組み合わせを候補から除外します。");
  }
  return {};
}

inline std::string PinReading(const QString& reading) {
  return user_dictionary::NormalizeReading(reading.toStdString());
}

inline std::vector<std::string> GrammarChoices(std::vector<std::string> names) {
  names.erase(std::remove_if(names.begin(), names.end(), [](const auto& name) {
    return user_dictionary::SpecialPos(dictionary::UserPos::ToPosType(name));
  }), names.end());
  return names;
}

inline bool CanUsePin(EntryPolicy policy) {
  return policy == EntryPolicy::kPersonal || policy == EntryPolicy::kContext;
}

inline bool ConfirmPin(QWidget* parent, bool pin) {
  const QString prompt = pin
      ? Label("Save edits and pin this word across dictionaries? This replaces any pin for this reading. Only matching single-segment candidates qualify. Removing the pin restores the underlying entry policy.",
              "編集中の辞書を保存し、この読みの固定を置き換えますか？ 全辞書共通で、該当する単一文節の候補に適用します。固定を解除すると、元の扱いに戻ります。新規登録の場合は個人優先です。")
      : Label("Save edits and remove the shared pin for this reading?",
              "編集中の辞書を保存し、この読みの固定を全辞書共通で解除しますか？");
  return QMessageBox::question(parent, parent->windowTitle(), prompt,
          QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
}

inline void ExplainPause(QWidget* parent, client::ClientInterface& client) {
  config::Config active;
  if (!client.GetConfig(&active)) {
    QMessageBox::warning(parent, parent->windowTitle(), Label(
        "Current conversion status could not be checked.",
        "現在の通常登録語の利用状態を確認できません。"));
  } else if (const QString reason = LocalLexiconPauseReason(active);
             !reason.isEmpty()) {
    QMessageBox::information(parent, parent->windowTitle(), Label(
        "Contextual entries are paused. You can still save this choice.\n",
        "「通常」は休止中です。設定は保存できます。\n") + reason);
  }
}

}  // namespace mozc::gui::entry_behavior
#endif  // MOZC_GUI_BASE_ENTRY_BEHAVIOR_H_

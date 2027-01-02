// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "gui/dictionary_tool/dictionary_tool.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QTableWidget>
#include <QUuid>
#include <QVBoxLayout>

#ifdef _WIN32
#include "base/run_level.h"
#endif
#include "base/system_util.h"
#include "dictionary/lexicon_tsv.h"
#include "config/local_lexicon_config.h"
#include "config/local_lexicon_id.h"
#include "dictionary/dictionary_text.h"
#include "dictionary/local_lexicon_file.h"
#include "dictionary/user_dictionary_util.h"
#include "dictionary/user_pos.h"
#include "engine/pinned_candidate_store.h"
#include "gui/base/entry_behavior.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"

namespace mozc::gui {
namespace {
using entry_behavior::Label;
using entry_behavior::LexiconPolicyLabels;
using Text = dictionary::DictionaryText;
using File = dictionary::LocalLexiconFile;
using Pins = engine::PinnedCandidateStore;

QString ErrorText(const Text& data) {
  switch (data.error) {
    case Text::kAmbiguous:
      return Label("Column 4 is ambiguous. Choose Mozc for comments or Legacy TSV for rules.",
                   "4列目が曖昧です。コメントは Mozc、扱い指定は 従来の外部TSV を選んでください。");
    case Text::kLimit:
      return Label("File or row limit exceeded.", "上限を超えています。Mozkey v1 の復元は64 MiB・100万行、その他は8 MiB・10万行までです。行長も確認してください。");
    case Text::kEncoding:
      return Label("Check the character encoding.", "文字コードまたは不正な文字を確認してください。");
    case Text::kEmpty:
      return Label("No valid words.", "有効な単語がありません。");
    default:
      return Label("Check the format and header.", "形式とヘッダーを確認してください。");
  }
}
}  // namespace

void DictionaryTool::OpenDictionaryFile(FileUse use) {
  const bool link = use == FileUse::kLink;
  const auto file_use = link ? dictionary::DictionaryFileUse::kLink
                             : dictionary::DictionaryFileUse::kImport;
  const bool append = use == FileUse::kAppend;
  const auto current = current_dictionary();
  if (append && !current.item) return;
  dic_menu_button_->setFocus();
  SyncToStorage();
  const QScopedValueRollback<bool> busy(editing_policy_, true);
  auto* target = append ? storage_->GetUserDictionary(current.id) : nullptr;
  if (append && !target) return;

  QDialog dialog(this);
  dialog.setWindowTitle(link ? Label("Link a file", "外部ファイルを追加") :
                        append ? Label("Append words", "選択中の辞書にインポート") :
                                 Label("Import dictionary", "新しい辞書にインポート"));
  auto* layout = new QVBoxLayout(&dialog);
  auto* form = new QFormLayout;
  layout->addLayout(form);
  auto* path_row = new QHBoxLayout;
  auto* path = new QLineEdit(&dialog);
  auto* choose = new QPushButton(Label("Browse…", "選択…"), &dialog);
  path_row->addWidget(path);
  path_row->addWidget(choose);
  form->addRow(Label("Local file", "ローカルファイル"), path_row);
  auto* name = new QLineEdit(&dialog);
  if (append) {
    name->setText(current.item->text());
    name->setReadOnly(true);
  }
  form->addRow(Label("Dictionary", "辞書名"), name);
  auto* format = new QComboBox(&dialog);
  format->addItem(Label("Detect", "自動判定"), QString());
  format->addItem(Label("Mozkey TSV v1 (comment, behavior)", "Mozkey 拡張TSV v1（コメント・扱い）"), QStringLiteral("mozkey"));
  format->setToolTip(Label(
      "Mozkey v1 requires the header # Mozkey User Dictionary v1. Columns are reading, word, POS, comment and behavior.",
      "拡張TSVの先頭行は # Mozkey User Dictionary v1 です。よみ・単語・品詞・コメント・扱いをタブで区切ります。"));
  format->addItem(Label("Legacy TSV (column 4 = behavior)", "従来の外部TSV（4列目は扱い）"), QStringLiteral("legacy"));
  format->addItem(Label("Mozc / TSV (optional POS)", "Mozc / TSV（品詞省略可・4列目はコメント）"), QStringLiteral("mozc"));
  format->addItem(QStringLiteral("Microsoft IME"), QStringLiteral("msime"));
  format->addItem(QStringLiteral("ATOK"), QStringLiteral("atok"));
  format->addItem(Label("Kotoeri", "ことえり"), QStringLiteral("kotoeri"));
  form->addRow(Label("Format", "辞書形式"), format);
  auto* code = new QComboBox(&dialog);
  code->addItem(Label("Detect", "自動判定"), QString());
  code->addItem(QStringLiteral("UTF-8"), QStringLiteral("utf8"));
  code->addItem(QStringLiteral("UTF-16"), QStringLiteral("utf16"));
  code->addItem(QStringLiteral("Shift_JIS"), QStringLiteral("sjis"));
  form->addRow(Label("Encoding", "文字コード"), code);
  auto* missing = new QComboBox(&dialog);
  const auto no_pos = QStringLiteral("品詞なし");
  missing->addItem(no_pos);
  for (const auto& grammar : entry_behavior::GrammarChoices(pos_list_provider_.GetPosList())) {
    const auto text = QString::fromStdString(grammar);
    if (!text.isEmpty() && text != no_pos) missing->addItem(text);
  }
  missing->setToolTip(Label("Only missing or blank POS in Mozc TSV. Explicit tags win.",
      "よみ・単語の2列TSVと、品詞が空欄の行に適用します。記載済みの品詞は変更しません。"));
  form->addRow(Label("If POS is omitted", "品詞が未指定の場合"), missing);
  auto* mode = new QComboBox(&dialog);
  mode->addItems(LexiconPolicyLabels());
  for (int i = 0; i < mode->count(); ++i) {
    const auto policy = entry_behavior::FilePolicy(i);
    mode->setItemData(i, entry_behavior::Description(policy), Qt::ToolTipRole);
  }
  mode->setToolTip(mode->itemData(0, Qt::ToolTipRole).toString());
  connect(mode, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [mode](int i) {
    mode->setToolTip(mode->itemData(i, Qt::ToolTipRole).toString());
  });
  form->addRow(Label("Default behavior", "指定のない行の扱い"), mode);
  auto* hint = new QLabel(link
      ? Label("Read-only. Registration enables automatic updates. Explicit row settings take precedence.",
              "原本を読み取り専用で参照し、変更を自動で反映します。登録すると有効になります。行別の指定が優先されます。")
      : Label("Import an editable copy. Changes to the file are not reflected. Explicit settings take precedence.",
              "編集可能なコピーを取り込みます。原本の変更は反映されません。行別の指定と特殊な品詞は引き継ぎます。"), &dialog);
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
  hint->setText(hint->text() + Label(
      " Choose a local file you own in a folder you own. Neither may be writable by others. Links are not supported.",
      " ご自身が所有するローカルのフォルダーとファイルを選択してください。グループや他のユーザーが書き込めるもの、リンクは使えません。"));
#endif
  hint->setWordWrap(true);
  layout->addWidget(hint);
  auto* preview = new QPushButton(Label("Preview file", "ファイルを確認・プレビュー"), &dialog);
  layout->addWidget(preview);
  auto* info = new QLabel(&dialog);
  info->setTextFormat(Qt::PlainText);
  info->setWordWrap(true);
  layout->addWidget(info);
  auto* table = new QTableWidget(0, 5, &dialog);
  table->setHorizontalHeaderLabels({Label("Reading", "よみ"), Label("Word", "単語"),
      Label("POS", "品詞"), Label("Behavior", "変換時の扱い"), Label("Comment", "コメント")});
  table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
  layout->addWidget(table, 1);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
  auto* ok = buttons->button(QDialogButtonBox::Ok);
  ok->setText(link ? Label("Register", "登録") : Label("Import", "取り込む"));
  ok->setEnabled(false);
  layout->addWidget(buttons);
  Text data;
  File::Stamp verified{};
  std::vector<size_t> fresh;
  Pins::Entries pins;
  const auto reset = [&] {
    data = {};
    pins.clear();
    fresh.clear();
    info->clear();
    table->setRowCount(0);
    ok->setEnabled(false);
  };
  const auto file_path = [path] { return QDir::toNativeSeparators(path->text()).toStdString(); };
  const auto default_mode = [mode] { return config::kLexiconModes[mode->currentIndex()]; };
  connect(format, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [=](int) {
    const QString type = format->currentData().toString();
    missing->setEnabled(type.isEmpty() || type == QStringLiteral("mozc"));
  });
  for (auto* box : {format, code, mode, missing})
    connect(box, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, reset);
  connect(path, &QLineEdit::textChanged, &dialog, reset);
  connect(choose, &QPushButton::clicked, &dialog, [&] {
    const auto file = QFileDialog::getOpenFileName(&dialog, dialog.windowTitle(), QDir::homePath(),
        Label("Dictionaries (*.txt *.tsv *.csv *.dic);;All (*)", "辞書 (*.txt *.tsv *.csv *.dic);;すべて (*)"),
        nullptr, QFileDialog::DontResolveSymlinks);
    if (file.isEmpty()) return;
    path->setText(QDir::toNativeSeparators(file));
    if (!append) name->setText(QFileInfo(file).completeBaseName());
  });
  connect(preview, &QPushButton::clicked, &dialog, [&] {
    reset();
    const auto file = dictionary::ReadDictionaryFile(file_path(), nullptr, file_use);
    if (file.state != File::kRead) {
      info->setText(file.state == File::kTooLarge ? (link ? Label("File exceeds 8 MiB", "8 MiB を超えています。") : Label("File exceeds 64 MiB", "64 MiB を超えています。"))
          : Label("Cannot safely read this file.", "通常のローカルファイルを指定してください。リンクや使用中のファイルは読み込めません。"));
      return;
    }
    verified = file.stamp;
    if (!append && name->text().isEmpty()) name->setText(QFileInfo(path->text()).completeBaseName());
    data = dictionary::ParseDictionaryText(file.bytes, format->currentData().toString().toStdString(),
        code->currentData().toString().toStdString(), default_mode(), {},
        missing->currentText().toStdString(), !link);
    if (data.error != Text::kNone) {
      info->setText(ErrorText(data) + (data.first_bad_line ?
          Label(" Line %1", " 該当行 %1").arg(static_cast<qulonglong>(data.first_bad_line)) : QString()));
      return;
    }
    fresh = dictionary::SelectImportRows(data, target);
    std::array<int, 6> counts{};
    bool conflict = false;
    bool unsupported = false;
    const auto labels = LexiconPolicyLabels();
    for (size_t i = 0; i < data.words.size(); ++i) {
      const auto& word = data.words[i];
      const auto& e = word.entry;

      if (e.key().size() > 255 || e.value().size() > 255) unsupported = true;
      if (!link && word.pin) {
        const bool inserted = std::binary_search(fresh.begin(), fresh.end(), i);
        // Never grant a duplicate or skipped row a side effect.
        if (!inserted || pins.emplace(e.key(), e.value()).first->second != e.value())
          conflict = true;
      }
      const auto& modes = config::kLexiconModes;
      const int m = static_cast<int>(std::find(modes.begin(), modes.end(), word.mode()) - modes.begin());
      if (m >= mode->count()) return;
      ++counts[m];
      if (i >= 30) continue;
      const int r = static_cast<int>(i);
      table->insertRow(r);
      table->setVerticalHeaderItem(r, new QTableWidgetItem(QString::number(static_cast<qulonglong>(word.line))));
      const auto pos = dictionary::UserPos::GetStringPosType(user_dictionary::GrammarOf(e));
      const QStringList cells = {QString::fromStdString(e.key()), QString::fromStdString(e.value()),
          QString::fromUtf8(pos.data(), static_cast<int>(pos.size())), labels.at(m), QString::fromStdString(e.comment())};
      for (int col = 0; col < 5; ++col) table->setItem(r, col, new QTableWidgetItem(cells.at(col)));
    }
    QStringList summary;
    if (data.supplied_pos) {
      summary << Label("Supplied %1 for %2 rows", "品詞を補完  %1（%2 行）")
          .arg(missing->currentText()).arg(static_cast<qulonglong>(data.supplied_pos));
    }
    if (data.words.size() > 30)
      summary << Label("Previewing first 30 valid rows", "先頭の有効な30行を表示中");
    summary << QString::fromStdString(data.format + " / " + data.charset)
            << Label("Valid %1", "有効 %1 行").arg(static_cast<qulonglong>(data.words.size()))
            << Label("Duplicates %1", "重複 %1").arg(static_cast<qulonglong>(data.words.size() - fresh.size()));
    for (int i = 0; i < 6; ++i)
      if (counts[i]) summary << labels.at(i) + QStringLiteral(" %1").arg(counts[i]);
    if (link && (counts[2] || counts[5])) {
      summary << Label("Pins and suppressions can affect other dictionaries. Only register trusted files.",
                       "固定・抑制は他の辞書の候補にも影響します。信頼できるファイルだけを登録してください。");
    }
    if (data.skipped) summary << Label("Invalid %1 (first at line %2)", "不正・未対応 %1 行（最初は %2 行目）")
        .arg(static_cast<qulonglong>(data.skipped)).arg(static_cast<qulonglong>(data.first_bad_line));
    bool valid = true;
    if (link && (unsupported || !data.complete())) {
      summary << Label("Cannot link. Check rows and field lengths.", "参照できません。エラー行とよみ・単語の255バイト制限を確認してください。");
      valid = false;
    }
    if (!link && (conflict || pins.size() > 4096 || fresh.empty() ||
        fresh.size() + (target ? target->entries_size() : 0) > UserDictionaryStorage::max_entry_size())) {
      summary << Label("No new entries, conflicting pins or too many entries.", "新規行なし・固定の競合・登録上限のいずれかを確認してください。");
      valid = false;
    }
    if (!link) summary << Label("To import %1", "取り込み対象 %1 行").arg(static_cast<qulonglong>(fresh.size()));
    info->setText(summary.join(QStringLiteral(" ／ ")));
    ok->setEnabled(valid);
  });
  connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
    if (!ok->isEnabled() || name->text().trimmed().isEmpty()) {
      info->setText(Label("Check file and dictionary name.", "辞書名とプレビューを確認してください。"));
      return;
    }
    if (dictionary::ReadDictionaryFile(file_path(), &verified, file_use).state != File::kUnchanged) {
      reset();
      info->setText(Label("File changed. Preview again.", "ファイルが更新されました。再確認してください。"));
      return;
    }
    dialog.accept();
  });
  dialog.resize(820, 590);
  if (dialog.exec() != QDialog::Accepted) return;

  const auto title = name->text().trimmed().toStdString();
  if (link) {
    config::Config cfg;
    if (!client_->CheckVersionOrRestartServer() || !client_->GetConfig(&cfg) ||
        !config::ValidLocalLexicons(cfg)) {
      QMessageBox::warning(this, window_title_, Label("Check configuration.", "設定の読み込みに失敗しました。"));
      return;
    }
    auto draft = cfg;
    const auto selected_path = QDir::fromNativeSeparators(path->text());
    const QDir profile(QString::fromStdString(SystemUtil::GetUserProfileDirectory()));
    for (const auto* ids : {&cfg.local_lexicon_ids(), &cfg.disabled_local_lexicon_ids()}) {
      for (const auto& existing : *ids) {
        const auto* rule = config::LexiconRule(cfg, existing);
        const auto location = rule && !rule->file_path().empty()
            ? QDir::fromNativeSeparators(QString::fromStdString(rule->file_path()))
            : profile.filePath(QString::fromStdString("lexicon-" + existing + ".tsv"));
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
        // Paths that differ only by case can name distinct Linux dictionaries.
        if (location == selected_path) {
#else
        if (location.compare(selected_path, Qt::CaseInsensitive) == 0) {
#endif
          QMessageBox::information(this, window_title_,
              Label("File already registered.", "登録済みの外部ファイルを表示します。"));
          SelectLinkedFile(existing);
          return;
        }
      }
    }
    // Row totals from the same config are a lower bound. The worker still
    // enforces byte and inflection limits against the actual file contents.
    config::Config snapshot;
    commands::LocalLexiconReport active;
    if (client_->GetLocalLexiconReport(&snapshot, &active) &&
        snapshot.SerializeAsString() == cfg.SerializeAsString()) {
      size_t total = data.accepted;
      for (const auto& row : active.entries()) total += row.loaded_rows();
      if (total > dictionary::LexiconTsv::kMaxRows) {
        QMessageBox::warning(this, window_title_,
            Label("Over 100,000 active rows. Disable a file before adding this one.",
                  "有効な外部ファイルが合計10万行を超えます。先にほかのファイルを無効にしてください。"));
        return;
      }
    }
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    config::Config::LocalLexiconDefault registration;
    auto* rule = &registration;
    rule->set_id(id);
    rule->set_mode(std::string(default_mode()));
    rule->set_file_path(file_path());
    rule->set_text_format(data.format);
    rule->set_charset(data.charset);
    rule->set_display_name(title);
    // Never allow later truncation of a three-column file to silently
    // change its grammar. Only retain a fallback seen in this preview.
    if (data.supplied_pos) rule->set_missing_pos(missing->currentText().toStdString());
    config::Config committed;
    if (!config::RegisterLinkedLexicon(&draft, std::move(registration)) ||
        client_->CompareAndSetConfig(cfg, draft, &committed) != commands::Output::CONFIG_UPDATE_SUCCESS) {
      QMessageBox::warning(this, window_title_, Label("Check registration limit or open settings.",
          "登録できませんでした。16件の上限、辞書名、ほかの画面での設定変更を確認してください。"));
      return;
    }
    SelectLinkedFile(id);
    return;
  }

  if (!append && entry_behavior::ReservedName(this, name->text().trimmed())) return;
#ifdef _WIN32
  if (!pins.empty() && RunLevel::IsElevatedByUAC()) {
    QMessageBox::warning(this, window_title_,
        Label("Reopen without administrator privileges.", "管理者権限を使わずに開き直してください。"));
    return;
  }
#endif
  auto& store = Pins::Instance();
  std::optional<Pins::Entries> expected;
  if (!pins.empty()) {
    expected = store.Snapshot();
    if (!expected) {
      QMessageBox::warning(this, window_title_, Label("Cannot read pins.", "固定情報を読み込めません。"));
      return;
    }
    auto combined = *expected;
    for (const auto& [reading, value] : pins) combined[reading] = value;
    if (combined.size() > 4096) {
      QMessageBox::warning(this, window_title_, Label("Too many pins.", "固定の上限を超えます。"));
      return;
    }
  }
  if ((!pins.empty() || data.skipped ||
       std::any_of(data.words.begin(), data.words.end(), [](const auto& w) { return w.mode() == "suppress"; })) &&
      QMessageBox::question(this, window_title_, Label(
          "Import valid rows only? %1 invalid rows will be skipped. Suppressions take effect and %2 shared pins will be set or replaced. Pins survive disabling a dictionary.",
          "有効な行だけ取り込みますか？ 不正な %1 行は除外されます。抑制指定を反映し、全辞書共通の固定を %2 件設定・置換します。固定は辞書を無効にしても残ります。")
          .arg(static_cast<qulonglong>(data.skipped)).arg(static_cast<qulonglong>(pins.size())),
          QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
  if (!target) {
    auto id = storage_->CreateDictionary(title);
    if (!id.ok()) {
      ReportError(id.status());
      return;
    }
    target = storage_->GetUserDictionary(*id);
  }
  if (!target) return;
  const uint64_t target_id = target->id();
  const int original_size = target->entries_size();
  for (auto i : fresh) *target->add_entries() = std::move(data.words[i].entry);
  const auto status = SaveAndReloadServer();
  if (!status.ok() && !absl::IsResourceExhausted(status)) {
    if (!append) storage_->DeleteDictionary(target_id).IgnoreError();
    else target->mutable_entries()->DeleteSubrange(original_size, target->entries_size() - original_size);
    ReportError(status);
    return;
  }
  if (!status.ok()) ReportError(status);
  if (expected && !store.PinBatchIfUnchanged(pins, *expected)) {
    QMessageBox::warning(this, window_title_, Label("Words saved. Shared pins unchanged.",
        "単語を保存しました。競合またはエラーのため共有の固定は変更していません。"));
  } else if (expected) {
    if (!client_->Reload())
      QMessageBox::warning(this, window_title_, Label("Check pin status.", "固定の再読み込みを確認できません。"));
  }
  InitDictionaryList();
  dic_list_->setCurrentRow(storage_->GetUserDictionaryIndex(target_id));
  UpdateUIStatus();
}
}  // namespace mozc::gui

// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "gui/config_dialog/english_dictionary_sources.h"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QFile>
#include <QFileDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLocale>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <cstdlib>
#include <source_location>

namespace mozc::gui::english_dictionary {
namespace {

void Require(bool ok,
             std::source_location where = std::source_location::current()) {
  if (ok) return;
  std::fprintf(stderr, "English sources UI check failed at line %u\n",
               static_cast<unsigned>(where.line()));
  std::exit(EXIT_FAILURE);
}

QDialog* Active() {
  auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
  Require(dialog != nullptr);
  return dialog;
}

QPushButton* Button(const QString& text) {
  for (auto* button : Active()->findChildren<QPushButton*>()) {
    if (button->text() == text) return button;
  }
  Require(false);
  return nullptr;
}

void Write(const QString& path, const QByteArray& bytes) {
  QFile file(path);
  Require(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  Require(file.write(bytes) == bytes.size());
  Require(file.setPermissions(QFile::ReadOwner | QFile::WriteOwner));
}

void CheckPreview() {
  auto* table = Active()->findChild<QTableWidget*>();
  Require(table && table->rowCount() == 2);
  const bool japanese = QLocale().language() == QLocale::Japanese;
  Require(table->horizontalHeaderItem(1)->text() ==
          (japanese ? QStringLiteral("優先表記") : QStringLiteral("Preferred spelling")));
  Require(table->editTriggers() == QAbstractItemView::NoEditTriggers);
  Require(table->item(0, 1)->text() == QStringLiteral("Product"));
  Require(table->item(0, 4)->text() == UiText("上位のファイルを優先", "Earlier file wins"));
  Require(table->item(0, 5)->text().contains(QStringLiteral("first.tsv")));
  Require(table->item(1, 4)->text() == UiText("無効指定を採用", "Disabled by this rule"));
  auto* conflicts = Active()->findChild<QCheckBox*>();
  Require(conflicts != nullptr);
  conflicts->setChecked(true);
  Require(!table->isRowHidden(0) && table->isRowHidden(1));
  conflicts->setChecked(false);
  for (auto* search : Active()->findChildren<QLineEdit*>()) {
    if (!search->isReadOnly()) search->setText(QStringLiteral("unique"));
  }
  Require(table->isRowHidden(0) && !table->isRowHidden(1));
}

void Run() {
  QTemporaryDir dir;
  Require(dir.isValid());
  const QString first = dir.filePath(QStringLiteral("first.tsv"));
  const QString second = dir.filePath(QStringLiteral("second.json"));
  const QString broken = dir.filePath(QStringLiteral("broken.tsv"));
  Write(broken, "input\tpreferred\tmode\tenabled\n"
                "broken\tBad\tunknown\ttrue\n");
  const QByteArray first_contents =
      "input\tpreferred\tmode\tenabled\n"
      "product\tPRODUCT\tauto\ttrue\n";
  Write(first, first_contents);
  Write(second, R"({"schema_version":1,"rules":[
    {"input":"product","preferred":"Product","mode":"candidate","enabled":true},
    {"input":"unique","preferred":"Unique","mode":"auto","enabled":false}
  ]})");

  Config initial;
  initial.set_enable_english_input_exceptions(true);
  initial.add_english_dictionary_sources()->set_path(first.toStdString());
  DictionaryChanges changes(initial);
  bool error = false;
  const auto fetch = [&](Config* saved, commands::LocalLexiconReport* report) {
    using Row = commands::LocalLexiconReport::EnglishSource;
    *saved = initial;
    auto* row = report->add_english_sources();
    row->set_state(error ? Row::READ_ERROR : Row::LOADING);
    row->set_problem("format");
    row->set_stale(true);
    row->set_line(5);
    row->set_last_success_unix_seconds(1700000000);
    row->set_count(1);
    row->set_conflicts(0);
    return true;
  };

  QTimer::singleShot(0, [&]() {
    auto* table = Active()->findChild<QTableWidget*>();
    Require(table && table->rowCount() == 1);
    Require(
        table->item(0, 4)->text().contains(UiText("前回分を使用中",
            "using previous version")));
    Require(table->item(0, 5)->text().startsWith(QStringLiteral("2023-")));
    error = true;
    Button(UiText("状態を更新", "Refresh status"))->click();
    Require(table->item(0, 4)->text().contains(UiText("5行目", "line 5")));
    Require(
        table->item(0, 4)->text().contains(UiText("前回分を使用中",
            "using previous version")));
    QTimer::singleShot(0, [&]() {
      auto* choose = qobject_cast<QFileDialog*>(Active());
      Require(choose != nullptr);
      choose->selectFile(broken);
      QTimer::singleShot(0, []() {
        auto* warning = qobject_cast<QMessageBox*>(Active());
        Require(warning && warning->textFormat() == Qt::PlainText);
        Require(warning->text().contains(UiText("2行目", "line 2")));
        warning->accept();
      });
      static_cast<QDialog*>(choose)->accept();
    });
    Button(UiText("追加…", "Add…"))->click();
    Require(table->rowCount() == 1);
    QTimer::singleShot(0, [&]() {
      auto* choose = qobject_cast<QFileDialog*>(Active());
      Require(choose != nullptr);
      choose->selectFile(second);
      QTimer::singleShot(0, []() {
        CheckPreview();
        Button(UiText("外部ファイルとして追加", "Link this file"))->click();
      });
      static_cast<QDialog*>(choose)->accept();
    });
    Button(UiText("追加…", "Add…"))->click();
    Require(table->rowCount() == 2 && table->currentRow() == 1);
    Button(UiText("上へ", "Move up"))->click();
    Require(table->currentRow() == 0);
    Require(table->item(0, 1)->text() == QStringLiteral("second.json"));
    table->setCurrentCell(0, 0);
    QKeyEvent space(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
    QApplication::sendEvent(table, &space);
    Require(table->item(0, 0)->checkState() == Qt::Unchecked);
    Require(table->item(0, 4)->text() == UiText("保存後に反映", "Applies after saving"));
    Button(UiText("決定", "Done"))->click();
  });
  EditSources(nullptr, fetch, initial, &changes);
  Require(changes.sources.size() == 2 && !changes.sources[0].enabled());
  Require(changes.sources[0].path() == second.toStdString());
  Require(IsExportTargetProtected(first, initial, changes, initial));
  Require(IsExportTargetProtected(second, initial, changes, initial));
  Config latest = initial;
  latest.add_english_dictionary_sources()->set_path(broken.toStdString());
  Require(IsExportTargetProtected(broken, initial, changes, latest));
  DictionaryChanges removed(initial);
  removed.sources.clear();
  Require(IsExportTargetProtected(first, initial, removed, Config()));
  Require(!IsExportTargetProtected(dir.filePath(QStringLiteral("new.tsv")),
                                   initial, changes, initial));

  QTimer::singleShot(0, []() {
    auto* table = Active()->findChild<QTableWidget*>();
    Require(table && table->rowCount() == 2);
    Button(UiText("下へ", "Move down"))->click();
    table->item(1, 0)->setCheckState(Qt::Checked);
    QTimer::singleShot(0, []() {
      CheckPreview();
      Active()->reject();
    });
    Button(UiText("内容・競合…", "Preview and conflicts…"))->click();
    Button(UiText("登録解除", "Unlink"))->click();
    Require(table->rowCount() == 1);
    Active()->reject();
  });
  EditSources(nullptr, fetch, initial, &changes);
  Require(changes.sources.size() == 2 && !changes.sources[0].enabled());
  Require(changes.sources[0].path() == second.toStdString());
  QFile original(first);
  Require(original.open(QIODevice::ReadOnly) &&
          original.readAll() == first_contents);

  initial.add_suppressed_english_inputs("old");
  initial.add_suppressed_english_preset_ids("other");
  QTimer::singleShot(0, []() {
    auto* list = Active()->findChild<QListWidget*>();
    auto* query = Active()->findChild<QLineEdit*>();
    Require(list && query && list->count() == 2);
    list->selectAll();
    query->setText(QStringLiteral("old"));
    Require(!list->item(0)->isHidden() && list->item(1)->isHidden());
    list->item(0)->setSelected(true);
    Button(UiText("選択した除外を解除",
        "Restore selected inputs"))->click();
  });
  RestoreSuppressed(nullptr, initial, &changes);
  Require(changes.restored_inputs.size() == 1 &&
          changes.restored_inputs.contains("old"));
}

}  // namespace
}  // namespace mozc::gui::english_dictionary

int main(int argc, char** argv) {
  QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
  QApplication app(argc, argv);
  app.setQuitOnLastWindowClosed(false);
  QTimer::singleShot(15000, []() { std::exit(EXIT_FAILURE); });
  for (const auto& locale : {QLocale(QLocale::Japanese), QLocale(QLocale::English)}) {
    QLocale::setDefault(locale);
    mozc::gui::english_dictionary::Run();
    std::puts(locale.language() == QLocale::Japanese ? "UI_CHECK=ja" : "UI_CHECK=en");
  }
  std::puts("English external dictionary Qt UI checks passed.");
  return 0;
}

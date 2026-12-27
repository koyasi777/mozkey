// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <QApplication>
#include <QComboBox>
#include <QEvent>
#include <QResource>
#include <QTemporaryDir>
#include <QTranslator>
#include <iostream>

#include "base/system_util.h"
#include "config/config_handler.h"
#include "gui/config_dialog/character_form_editor.h"
#include "protocol/config.pb.h"

namespace mozc::gui {
namespace {
using config::Config;

// Exercise the transient delegate, including its commitData/closeEditor path.
bool Select(CharacterFormEditor& table, int row, int column, int choice) {
  table.editItem(table.item(row, column));
  auto* combo = table.findChild<QComboBox*>();
  if (!combo || combo->count() != 3) return false;
  combo->setCurrentIndex(choice);
  combo->textActivated(combo->currentText());
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  return true;
}

bool RoundTrip() {
  const Config& defaults = config::ConfigHandler::DefaultConfig();
  int row = 0;
  while (row < defaults.character_form_rules_size() &&
         defaults.character_form_rules(row).group() != "0") {
    ++row;
  }
  if (row == defaults.character_form_rules_size()) return false;

  CharacterFormEditor table;
  Config draft = defaults;
  int edits = 0;
  QObject::connect(&table, &QTableWidget::itemChanged, &table, [&] {
    ++edits;
    table.Save(&draft);
  });
  table.Load(Config{});
  if (edits || table.rowCount() != defaults.character_form_rules_size()) {
    return false;
  }
  // Reverting to Remember should clear the Apply state.
  if (!Select(table, row, 1, 1) || edits != 1 ||
      draft.character_form_rules(row).preedit_character_form() !=
          Config::HALF_WIDTH ||
      !Select(table, row, 1, 2) || edits != 2 ||
      draft.SerializeAsString() != defaults.SerializeAsString()) {
    return false;
  }
  if (!Select(table, row, 1, 0) || !Select(table, row, 2, 1) || edits != 4) {
    return false;
  }
  Config expected = defaults;
  auto* rule = expected.mutable_character_form_rules(row);
  rule->set_preedit_character_form(Config::FULL_WIDTH);
  rule->set_conversion_character_form(Config::HALF_WIDTH);
  if (draft.SerializeAsString() != expected.SerializeAsString()) return false;
  table.Load(draft);
  Config reopened = defaults;
  table.Save(&reopened);
  return edits == 4 &&
         reopened.SerializeAsString() == expected.SerializeAsString();
}
}  // namespace
}  // namespace mozc::gui

int main(int argc, char** argv) {
  QTemporaryDir profile;
  if (!profile.isValid()) return 2;
  mozc::SystemUtil::SetUserProfileDirectory(profile.path().toStdString());
  QApplication app(argc, argv);
  Q_INIT_RESOURCE(qrc_config_dialog);
  for (const auto& path : {QStringLiteral(":/config_dialog_en.qm"),
                           QStringLiteral(":/config_dialog_ja.qm")}) {
    QTranslator translator;
    if (!translator.load(path) || !app.installTranslator(&translator)) return 2;
    const bool ok = mozc::gui::RoundTrip();
    app.removeTranslator(&translator);
    std::cout << path.toStdString() << (ok ? " PASS" : " FAIL") << std::endl;
    if (!ok) return 1;
  }
  return 0;
}

// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <QApplication>
#include <QComboBox>
#include <QLineEdit>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QStyleOptionViewItem>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QTranslator>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "base/config_file_stream.h"
#include "base/system_util.h"
#include "composer/key_parser.h"
#include "gui/config_dialog/command_sequence_editor_dialog.h"
#include "gui/config_dialog/keybinding_editor.h"
#include "gui/config_dialog/keymap_editor.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "session/keymap.h"

namespace mozc::gui {
namespace {

class Editor : public KeyMapEditorDialog {
 public:
  Editor() : KeyMapEditorDialog(nullptr) {}
  using GenericTableEditorDialog::InsertEmptyItem;
  using GenericTableEditorDialog::mutable_table_widget;
  using KeyMapEditorDialog::Update;
};

constexpr char kHeader[] = "status\tkey\tcommand";
constexpr char kCustom[] =
    "status\tkey\tcommand\n"
    "DirectInput\tHenkan\tIMEOn\n"
    "Composition\tF8\tConvertToHalfWidth\n"
    "Conversion\tF7\tConvertToFullKatakana\n"
    "Composition\tF6\tConvertToHiragana\n"
    "Composition\tF7\tConvertToFullKatakana\n"
    "Composition\tF9\tCancel\n"
    "Composition\tF5\tCancel|Delay(75)|ConvertToHiragana\n"
    "Composition\tASCII\tInsertCharacter\n"
    "LiveConversion\tBackspace\tBackspace\n"
    "ZenzConversion\tSpace\tRevertZenzToMozc\n";

// Compare complete records including multiplicity, independent of view order.
using Rows = std::multiset<std::string>;
Rows Records(const std::string& text) {
  Rows rows;
  std::istringstream input(text);
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty() && line[0] != '#' && line != kHeader) rows.insert(line);
  }
  return rows;
}

bool CheckRuntime(const config::Config& config) {
  keymap::KeyMapManager manager(config);
  commands::KeyEvent key;
  keymap::DirectInputState::Commands direct;
  if (!KeyParser::ParseKey("Henkan", &key) ||
      !manager.GetCommandDirect(key, &direct) ||
      direct != keymap::DirectInputState::IME_ON)
    return false;
  for (const auto& [name, expected] :
       {std::pair{"F6", keymap::CompositionState::CONVERT_TO_HIRAGANA},
        std::pair{"F7", keymap::CompositionState::CONVERT_TO_FULL_KATAKANA},
        std::pair{"F8", keymap::CompositionState::CONVERT_TO_HALF_WIDTH}}) {
    keymap::CompositionState::Commands actual;
    key.Clear();
    if (!KeyParser::ParseKey(name, &key) ||
        !manager.GetCommandComposition(key, &actual) || actual != expected) {
      return false;
    }
  }
  return true;
}

bool RoundTrip(Editor& editor, const Rows& expected, bool custom) {
  if (!editor.Update() ||
      !editor.table().starts_with("status\tkey\tcommand\n") ||
      Records(editor.table()) != expected)
    return false;
  config::Config original;
  original.set_session_keymap(config::Config::CUSTOM);
  original.set_custom_keymap_table(editor.table());
  original.set_custom_roman_table("unchanged");
  config::Config decoded;
  if (!decoded.ParseFromString(original.SerializeAsString()) ||
      decoded.session_keymap() != config::Config::CUSTOM ||
      decoded.custom_roman_table() != "unchanged" ||
      decoded.custom_keymap_table() != editor.table())
    return false;
  Editor reopened;
  reopened.mutable_table_widget()->setSortingEnabled(false);
  return reopened.LoadFromString(decoded.custom_keymap_table()) &&
         reopened.Update() && reopened.table() == editor.table() &&
         (!custom || CheckRuntime(decoded));
}

bool LoadCase(const std::string& input, bool custom, int column,
              Qt::SortOrder order, bool enabled) {
  Editor editor;
  auto* table = editor.mutable_table_widget();
  table->setSortingEnabled(false);
  if (!editor.LoadFromString(kCustom)) return false;
  auto* header = table->horizontalHeader();
  header->setSortIndicator(column, order);
  table->setSortingEnabled(enabled);
  if (!editor.LoadFromString(input) || table->isSortingEnabled() != enabled ||
      header->sortIndicatorSection() != column ||
      header->sortIndicatorOrder() != order || table->rowCount() == 0) {
    return false;
  }
  for (int i = 0; i < table->rowCount(); ++i) {
    if (!table->item(i, 0) || !table->item(i, 1) || !table->item(i, 2) ||
        table->item(i, 2)->data(Qt::UserRole).toString().isEmpty()) {
      return false;
    }
    if (enabled && column >= 0 && i > 0) {
      const auto& prev = *table->item(i - 1, column);
      const auto& curr = *table->item(i, column);
      if (order == Qt::AscendingOrder ? curr < prev : prev < curr) return false;
    }
  }
  Rows expected = Records(input);
#ifdef NDEBUG
  // Release builds reject these two developer-only preset bindings.
  if (!custom) {
    expected.erase("Conversion\tF1\tReportBug");
    expected.erase("Conversion\tF3\tReportBug");
  }
#endif
  return RoundTrip(editor, expected, custom);
}

bool EditCase(Qt::SortOrder order, bool cancel) {
  Editor editor;
  auto* table = editor.mutable_table_widget();
  table->setSortingEnabled(false);  // Isolate delegate failures from import.
  if (!editor.LoadFromString(kCustom)) return false;
  table->setSortingEnabled(true);
  table->sortItems(2, order);
  const auto matches = table->findItems("F9", Qt::MatchExactly);
  if (matches.size() != 1) return false;
  const int row = matches.front()->row();
  auto* target = table->item(row, 2);
  const QString raw = QStringLiteral("MoveCursorToEnd|Delay(25)|Cancel");
  QString display;
  bool opened = false;
  int changes = 0;
  bool coherent = true;
  const auto connection = QObject::connect(
      table, &QTableWidget::itemChanged, table, [&](QTableWidgetItem* item) {
        ++changes;
        coherent &= item == target && item->text() == display &&
                    item->data(Qt::UserRole).toString() == raw;
      });
  QTimer::singleShot(0, table, [&] {
    auto* dialog = qobject_cast<CommandSequenceEditorDialog*>(
        QApplication::activeModalWidget());
    if (!dialog) return;
    opened = dialog->command_sequence() == "Cancel";
    dialog->SetCommandSequence(raw);
    display = dialog->display_text();
    auto* buttons = dialog->findChild<QDialogButtonBox*>();
    if (!buttons) {
      dialog->reject();
      opened = false;
      return;
    }
    buttons->button(cancel ? QDialogButtonBox::Cancel : QDialogButtonBox::Ok)
        ->click();
  });
  QKeyEvent event(QEvent::KeyPress, Qt::Key_F2, Qt::NoModifier);
  QStyleOptionViewItem option;
  option.widget = table;
  const bool handled = table->itemDelegateForColumn(2)->editorEvent(
      &event, table->model(), option, table->model()->index(row, 2));
  QObject::disconnect(connection);
  Rows expected = Records(kCustom);
  if (!cancel) {
    expected.erase("Composition\tF9\tCancel");
    expected.insert("Composition\tF9\t" + raw.toStdString());
  }
  const bool saved = RoundTrip(editor, expected, true);
  if (!saved || !coherent) {
    std::cout << "F9 row=" << row << "->" << target->row()
              << " raw=" << target->data(Qt::UserRole).toString().toStdString()
              << " notifications=" << changes << " saved=" << saved << '\n';
  }
  return opened && handled && saved && coherent &&
         changes == (cancel ? 0 : 1) &&
         (cancel ? target->row() == row : target->row() != row) &&
         table->isSortingEnabled() &&
         table->horizontalHeader()->sortIndicatorSection() == 2 &&
         table->horizontalHeader()->sortIndicatorOrder() == order;
}

// Exercise the nested event loop without mutating any configuration on disk.
bool DuringDialog(bool remove) {
  Editor editor;
  auto* table = editor.mutable_table_widget();
  table->setSortingEnabled(false);
  if (!editor.LoadFromString(kCustom)) return false;
  const auto matches = table->findItems("F9", Qt::MatchExactly);
  if (matches.size() != 1) return false;
  const int row = matches.front()->row();
  const QModelIndex index = table->model()->index(row, 2);
  bool opened = false;
  QTimer::singleShot(0, table, [&] {
    auto* dialog = qobject_cast<CommandSequenceEditorDialog*>(
        QApplication::activeModalWidget());
    if (!dialog) return;
    if (remove) {
      table->removeRow(row);
      opened = true;
    } else {
      table->sortItems(1, Qt::DescendingOrder);
      opened = matches.front()->row() != row;
    }
    dialog->SetCommandSequence("MoveCursorToEnd");
    dialog->accept();
  });
  QStyleOptionViewItem option;
  option.widget = table;
  table->itemDelegateForColumn(2)->createEditor(table, option, index);
  Rows expected = Records(kCustom);
  expected.erase("Composition\tF9\tCancel");
  if (!remove) expected.insert("Composition\tF9\tMoveCursorToEnd");
  return opened && RoundTrip(editor, expected, true);
}

class TestTranslator : public QTranslator {
 public:
  bool isEmpty() const override { return false; }
  QString translate(const char*, const char* source, const char*,
                    int) const override {
    const std::string_view name(source);
    if (name == "Composition") return QStringLiteral("入力中");
    if (name == "ConvertToHiragana") return QStringLiteral("ひらがなに変換");
    return {};
  }
};

bool LegacyCase() {
  Editor editor;
  auto* table = editor.mutable_table_widget();
  table->setSortingEnabled(false);
  const std::string input =
      std::string(kCustom) + "Composition\tF8\tConvertToHalfWidth\r\n";
  if (!editor.LoadFromString(input) || editor.LoadFromString("")) return false;
  const auto matches = table->findItems("F6", Qt::MatchExactly);
  if (matches.size() != 1) return false;
  const int row = matches.front()->row();
  if (table->item(row, 0)->text() != QStringLiteral("入力中") ||
      table->item(row, 2)->text() != QStringLiteral("ひらがなに変換"))
    return false;
  table->item(row, 2)->setData(Qt::UserRole, QVariant());
  return !table->isSortingEnabled() && RoundTrip(editor, Records(input), true);
}

bool InsertCase() {
  Editor editor;
  auto* table = editor.mutable_table_widget();
  table->setSortingEnabled(false);
  if (!editor.LoadFromString(kCustom)) return false;
  table->setSortingEnabled(true);
  table->sortItems(1, Qt::DescendingOrder);
  const int count = table->rowCount();
  editor.InsertEmptyItem(1);
  if (!table->isSortingEnabled() ||
      table->horizontalHeader()->sortIndicatorSection() != -1 ||
      table->rowCount() != count + 1)
    return false;
  for (int col = 0; col < 3; ++col) {
    if (!table->item(1, col) || !table->item(1, col)->text().isEmpty())
      return false;
  }
  table->removeRow(1);
  return RoundTrip(editor, Records(kCustom), true);
}

int Run() {
  int failures = 0;
  int total = 0;
  auto check = [&](const std::string& name, bool ok) {
    ++total;
    if (!ok) ++failures;
    std::cout << "KEYMAP544 " << name << (ok ? " PASS" : " FAIL") << std::endl;
  };
#ifdef __linux__
  {
    KeyBindingEditor binding(nullptr, nullptr);
    auto* edit = binding.findChild<QLineEdit*>("KeyBindingLineEdit");
    auto* ctrl = binding.findChild<QComboBox*>("CtrlSideComboBox");
    auto* shift = binding.findChild<QComboBox*>("ShiftSideComboBox");
    check("linux_selectors", edit && ctrl && shift);
    if (edit && ctrl && shift) {
      auto press = [&](int key, quint32 sym, Qt::KeyboardModifiers mods) {
        QKeyEvent event(QEvent::KeyPress, key, mods, 0, sym, 0);
        QApplication::sendEvent(edit, &event);
      };
      press(Qt::Key_Control, 0xffe4, Qt::NoModifier);
      press(Qt::Key_Shift, 0xffe1, Qt::ControlModifier);
      press(Qt::Key_F6, 0xffc3, Qt::ControlModifier | Qt::ShiftModifier);
      check("linux_capture_sides", binding.GetBinding() == "RightCtrl LeftShift F6"
            && ctrl->currentIndex() == 2 && shift->currentIndex() == 1);
      ctrl->setCurrentIndex(0);
      shift->setCurrentIndex(2);
      check("linux_generalize", binding.GetBinding() == "Ctrl RightShift F6");
      const QString both = "LeftCtrl RightCtrl LeftShift RightShift F6";
      binding.SetBinding(both);
      check("linux_both_sides_import", binding.GetBinding() == both
            && !ctrl->isEnabled() && !shift->isEnabled());
      binding.SetBinding("Ctrl k");
      check("linux_no_stale_shift", ctrl->isEnabled() && !shift->isEnabled()
            && ctrl->currentIndex() == 0);
    }
  }
#endif
  {
    KeyBindingEditor dialog(nullptr, nullptr);
    auto* edit = dialog.findChild<QLineEdit*>("KeyBindingLineEdit");
    auto* alt = dialog.findChild<QComboBox*>("AltSideComboBox");
    auto* buttons = dialog.findChild<QDialogButtonBox*>();
    auto* ok = buttons ? buttons->button(QDialogButtonBox::Ok) : nullptr;
    check("linux_alt_selector", alt && edit && ok);
    if (edit && ok) {
      auto type = [&](QEvent::Type t, int key, quint32 native,
                      Qt::KeyboardModifiers mods) {
        QKeyEvent e(t, key, mods, 0, native, 0);
        QApplication::sendEvent(edit, &e);
      };
      type(QEvent::KeyPress, Qt::Key_Alt, 0xffea, Qt::NoModifier);
      check("linux_alt_not_standalone", !ok->isEnabled());
      type(QEvent::KeyPress, Qt::Key_F6, 0xffc3, Qt::AltModifier);
      check("linux_keep_alt", dialog.GetBinding() == "RightAlt F6" &&
            ok->isEnabled());
      if (alt) {
        check("linux_right_alt", alt->isEnabled() && alt->currentIndex() == 2);
        alt->setCurrentIndex(0);
        check("linux_either_alt", dialog.GetBinding() == "Alt F6");
        alt->setCurrentIndex(1);
        check("linux_left_alt", dialog.GetBinding() == "LeftAlt F6");
        dialog.SetBinding("LeftAlt RightAlt Ctrl k");
        check("linux_both_alt", !alt->isEnabled() &&
              dialog.GetBinding() == "LeftAlt RightAlt Ctrl k");
      }
      type(QEvent::KeyRelease, Qt::Key_F6, 0xffc3, Qt::AltModifier);
      type(QEvent::KeyPress, Qt::Key_K, 'k', Qt::ControlModifier | Qt::AltModifier);
      check("linux_hidden_modifiers", dialog.GetBinding() == "Ctrl Alt k");
      type(QEvent::KeyRelease, Qt::Key_K, 'k', Qt::NoModifier);
      type(QEvent::KeyPress, Qt::Key_F6, 0xffc3, Qt::GroupSwitchModifier);
      check("linux_no_altgr_binding", !ok->isEnabled());
      type(QEvent::KeyRelease, Qt::Key_F6, 0xffc3, Qt::NoModifier);
      type(QEvent::KeyPress, Qt::Key_F6, 0xffc3, Qt::NoModifier);
      check("linux_alt_cleared", dialog.GetBinding() == "F6" && ok->isEnabled());
    }
  }
  for (auto order : {Qt::AscendingOrder, Qt::DescendingOrder}) {
    const std::string suffix = order == Qt::AscendingOrder ? "asc" : "desc";
    check("edit_" + suffix, EditCase(order, false));
    check("cancel_" + suffix, EditCase(order, true));
  }
  check("insert", InsertCase());
  check("edit_reorder", DuringDialog(false));
  check("edit_removed", DuringDialog(true));
  TestTranslator translator;
  QCoreApplication::installTranslator(&translator);
  check("legacy", LegacyCase());
  QCoreApplication::removeTranslator(&translator);
  for (auto preset : {config::Config::CUSTOM, config::Config::ATOK,
                      config::Config::MSIME, config::Config::KOTOERI}) {
    const bool custom = preset == config::Config::CUSTOM;
    std::string input = kCustom;
    std::string name = "custom";
    if (!custom) {
      name = keymap::KeyMapManager::GetKeyMapFileName(preset);
      auto stream = ConfigFileStream::OpenReadText(name);
      if (!stream || !*stream) return 2;
      std::ostringstream buffer;
      buffer << stream->rdbuf();
      input = buffer.str();
    }
    std::cout << "SOURCE " << name << " records=" << Records(input).size()
              << '\n';
    for (int col = 0; col < 3; ++col) {
      for (auto order : {Qt::AscendingOrder, Qt::DescendingOrder}) {
        check(name + "_" + std::to_string(col) +
                  (order == Qt::AscendingOrder ? "_asc" : "_desc"),
              LoadCase(input, custom, col, order, true));
      }
    }
    check(name + "_off",
          LoadCase(input, custom, 1, Qt::DescendingOrder, false));
    check(name + "_none",
          LoadCase(input, custom, -1, Qt::AscendingOrder, true));
  }
  std::cout << "KEYMAP544_RESULT " << total - failures << "/" << total
            << std::endl;
  return failures ? 1 : 0;
}
}  // namespace
}  // namespace mozc::gui

int main(int argc, char** argv) {
  QTemporaryDir profile;
  if (!profile.isValid()) return 2;
  mozc::SystemUtil::SetUserProfileDirectory(profile.path().toStdString());
  QLocale::setDefault(QLocale::c());
  QApplication app(argc, argv);
  app.setQuitOnLastWindowClosed(false);
  std::cout << "Qt " << qVersion() << std::endl;
  bool unexpected = false;
  QTimer watchdog;
  QObject::connect(&watchdog, &QTimer::timeout, [&] {
    if (auto* box =
            qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
      std::cerr << "Unexpected message: " << box->text().toStdString() << '\n';
      unexpected = true;
      box->reject();
    }
  });
  watchdog.start(50);
  const int result = mozc::gui::Run();
  return unexpected ? 2 : result;
}

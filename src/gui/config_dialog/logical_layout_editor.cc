// Copyright 2026, Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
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
//     * Neither the name of the copyright holder nor the names of its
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

// Simple character-layout editor for Mozkey.  No global key capture.
#include "gui/config_dialog/config_dialog.h"

#include <QByteArray>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFont>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QString>
#include <QVariant>
#include <QVBoxLayout>
#include <QWidget>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "config/simple_logical_layout_presets.h"
#include "protocol/config.pb.h"

namespace mozc::gui {
namespace {

constexpr auto kSources = config::kSimpleLogicalLayoutCharacters;

QString Ascii(std::string_view value) {
  return QString::fromLatin1(value.data(), static_cast<qsizetype>(value.size()));
}

QString Character(char value) {
  return QString(QChar::fromLatin1(value));
}

QString PresetName(std::string_view id) {
  if (id == "onishi") return ConfigDialog::tr("Onishi layout");
  if (id == "yamato") return ConfigDialog::tr("Yamato layout");
  if (id == "natsume") return ConfigDialog::tr("Natsume layout");
  if (id == "colemak") return ConfigDialog::tr("Colemak");
  if (id == "dvorak") return ConfigDialog::tr("US Dvorak");
  if (id == "seoto") return ConfigDialog::tr("Seoto layout");
  if (id == "seoto_lite") return ConfigDialog::tr("Seoto Lite layout");
  return Ascii(id);
}

// The same allowed character set as the runtime; omitted entries are identity.
// Duplicate targets are intentional (e.g. Seoto's omitted cursor keys).
template <typename Entries>
bool ReadCustom(const Entries& entries, std::string* target) {
  std::string result(kSources);
  std::array<bool, 128> seen{};
  for (const auto& entry : entries) {
    if (!entry.has_source() || !entry.has_target() ||
        !config::IsSimpleLogicalLayoutCode(entry.source()) ||
        !config::IsSimpleLogicalLayoutCode(entry.target()) ||
        seen[entry.source()]) {
      return false;
    }
    seen[entry.source()] = true;
    const auto index = kSources.find(static_cast<char>(entry.source()));
    result[index] = static_cast<char>(entry.target());
  }
  *target = std::move(result);
  return true;
}

// Require explicit source order and version. Check Unicode before narrowing.
bool ReadLayoutFile(const QByteArray& data, std::string* target) {
  QJsonParseError error;
  const auto document = QJsonDocument::fromJson(data, &error);
  if (error.error != QJsonParseError::NoError || !document.isObject()) {
    return false;
  }
  const auto object = document.object();
  if (object.value(QStringLiteral("version")).toDouble(-1) != 1 ||
      object.value(QStringLiteral("source")).toString() != Ascii(kSources)) {
    return false;
  }
  const QString value = object.value(QStringLiteral("target")).toString();
  if (value.size() != static_cast<qsizetype>(kSources.size())) return false;
  for (const QChar ch : value) {
    if (!config::IsSimpleLogicalLayoutCode(ch.unicode())) return false;
  }
  *target = value.toLatin1().toStdString();
  return true;
}

// Retain the saved custom mapping even while inactive.
struct LayoutState {
  QString selection;
  std::string custom = std::string(kSources);
  bool custom_valid = true;
  bool custom_dirty = false;
};

QString LayoutName(const QString& id) {
  if (id == QStringLiteral("disabled")) return ConfigDialog::tr("Do not change");
  if (id == QStringLiteral("custom")) return ConfigDialog::tr("Custom");
  const auto name = id.mid(7).toStdString();
  if (config::IsLegacySimpleLogicalLayoutPreset(name)) {
    return ConfigDialog::tr("%1 (legacy)").arg(PresetName(name));
  }
  if (config::FindSimpleLogicalLayoutPreset(name) != nullptr) return PresetName(name);
  return ConfigDialog::tr("Unavailable layout (%1)").arg(id.mid(7));
}

LayoutState ReadState(const config::Config& settings) {
  LayoutState state;
  const std::string& id = settings.simple_logical_layout_preset_id();
  if (!settings.enable_simple_logical_layout()) {
    state.selection = QStringLiteral("disabled");
  } else if (id.empty()) {
    state.selection = QStringLiteral("custom");
  } else {
    state.selection = QStringLiteral("preset:") + QString::fromStdString(id);
  }
  state.custom_valid = ReadCustom(settings.simple_logical_layout(), &state.custom);
  return state;
}

std::string DisplayMapping(const LayoutState& state) {
  if (state.selection == QStringLiteral("custom")) return state.custom;
  std::string result(kSources);
  if (!state.selection.startsWith(QStringLiteral("preset:"))) return result;
  if (const auto* preset = config::FindSimpleLogicalLayoutPreset(state.selection.mid(7).toStdString())) {
    for (std::size_t i = 0; i < preset->source.size(); ++i) {
      result[kSources.find(preset->source[i])] = preset->target[i];
    }
  }
  return result;
}

// Both selectors use the same stable IDs and compatibility-only entries.
void PopulateLayoutPresets(QComboBox* combo, const QString& selection) {
  const QSignalBlocker blocker(combo);
  combo->clear();
  combo->addItem(LayoutName(QStringLiteral("disabled")),
                 QStringLiteral("disabled"));
  for (const auto& preset : config::kSimpleLogicalLayoutPresets) {
    if (!config::IsLegacySimpleLogicalLayoutPreset(preset.id)) {
      combo->addItem(PresetName(preset.id),
                     QStringLiteral("preset:") + Ascii(preset.id));
    }
  }
  combo->addItem(LayoutName(QStringLiteral("custom")), QStringLiteral("custom"));
  // A currently selected legacy or unknown ID remains visible but is not
  // offered as a new preset after switching away from it.
  if (combo->findData(selection) < 0) {
    combo->addItem(LayoutName(selection), selection);
  }
  combo->setCurrentIndex(combo->findData(selection));
}

// Update selection only. In particular, disabling or selecting a built-in
// preset must never erase the saved custom mapping.
void WriteLayoutSelection(const QString& selection, config::Config* settings) {
  settings->set_enable_simple_logical_layout(
      selection != QStringLiteral("disabled"));
  if (selection == QStringLiteral("custom")) {
    settings->clear_simple_logical_layout_preset_id();
  } else if (selection != QStringLiteral("disabled")) {
    settings->set_simple_logical_layout_preset_id(selection.mid(7).toStdString());
  }
}

}  // namespace

void ConfigDialog::RefreshLogicalLayoutUi() {
  const auto state = ReadState(base_config_);
  PopulateLayoutPresets(logicalLayoutPresetComboBox, state.selection);
  const QString tooltip = tr("Configure the logical layout for Japanese romaji input.");
  logicalLayoutPresetComboBox->setToolTip(tooltip);
  editLogicalLayoutButton->setToolTip(tooltip);
}

void ConfigDialog::SelectLogicalLayoutPreset(int index) {
  if (index < 0 || index >= logicalLayoutPresetComboBox->count()) return;
  const auto state = ReadState(base_config_);
  const QString selection = logicalLayoutPresetComboBox->itemData(index).toString();
  if (selection == state.selection) return;
  if (selection == QStringLiteral("custom") && !state.custom_valid) {
    // Restore the selection before opening a modal warning; do not activate an
    // invalid saved mapping or discard it. The editor can repair it explicitly.
    RefreshLogicalLayoutUi();
    QMessageBox::warning(this, windowTitle(),
                         tr("The saved custom layout is invalid. Edit a key to replace it."));
    return;
  }
  WriteLayoutSelection(selection, &base_config_);
  RefreshLogicalLayoutUi();
  EnableApplyButton();
}

void ConfigDialog::EditLogicalLayout() {
  auto state = ReadState(base_config_);
  const auto initial_selection = state.selection;
  QDialog dialog(this);
  dialog.setWindowTitle(tr("Edit logical layout"));
  auto* outer = new QVBoxLayout(&dialog);
  const auto add_description = [&dialog, outer](const QString& text) {
    auto* label = new QLabel(text, &dialog);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    outer->addWidget(label);
    return label;
  };
  add_description(tr("Try a new logical layout on your usual QWERTY keyboard without changing your keyboard or OS settings."));
  add_description(tr("Logical layouts apply only to Japanese romaji input. Kana input, IME-off input, alphanumeric input (including temporary Shift mode), and shortcuts are unaffected. Presets reproduce character assignments only; shifted symbols, physical key positions, layers, and simultaneous keystrokes are not changed."));
  add_description(tr("If you have already changed your keyboard layout in hardware or the OS, select Do not change. For system-wide remapping or advanced layout features, we recommend a programmable keyboard or an external remapping tool."));
  auto* choices = new QHBoxLayout;
  auto* preset_combo = new QComboBox(&dialog);
  auto* preset_label = new QLabel(tr("Layout preset"), &dialog);
  preset_label->setBuddy(preset_combo);
  choices->addWidget(preset_label);
  choices->addWidget(preset_combo, 1);
  auto* reset_button = new QPushButton(tr("Reset to unchanged keys"), &dialog);
  reset_button->setAutoDefault(false);
  choices->addWidget(reset_button);
  outer->addLayout(choices);
  auto* notice = add_description(QString());
  add_description(tr("Select a key, then type its new character or choose it from the palette. Small: source; large: output."));

  // Use a compact, centered character grid, not an OS scan-code diagram.
  auto* keyboard_widget = new QWidget(&dialog);
  keyboard_widget->setMaximumWidth(760);
  auto* keyboard = new QGridLayout(keyboard_widget);
  keyboard->setContentsMargins(0, 0, 0, 0);
  keyboard->setSpacing(4);
  std::vector<QPushButton*> buttons;
  std::vector<QLabel*> outputs;
  for (std::size_t i = 0; i < kSources.size(); ++i) {
    auto* button = new QPushButton(keyboard_widget);
    button->setAutoDefault(false);
    button->setCheckable(true);
    button->setMinimumSize(38, 50);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto* labels = new QVBoxLayout(button);
    labels->setContentsMargins(3, 3, 3, 3);
    labels->setSpacing(1);
    auto* source = new QLabel(Character(kSources[i]), button);
    source->setTextFormat(Qt::PlainText);
    source->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    source->setAttribute(Qt::WA_TransparentForMouseEvents);
    QFont source_font = source->font();
    if (source_font.pointSizeF() > 0) {
      source_font.setPointSizeF(source_font.pointSizeF() * 0.85);
    }
    source->setFont(source_font);
    auto* output = new QLabel(button);
    output->setAlignment(Qt::AlignCenter);
    output->setAttribute(Qt::WA_TransparentForMouseEvents);
    output->setTextFormat(Qt::PlainText);
    QFont large = output->font();
    if (large.pointSizeF() > 0) large.setPointSizeF(large.pointSizeF() * 1.55);
    large.setBold(true);
    output->setFont(large);
    labels->addWidget(source);
    labels->addWidget(output, 1);
    buttons.push_back(button);
    outputs.push_back(output);
    if (i < 30) {
      keyboard->addWidget(button, static_cast<int>(i / 10), static_cast<int>(i % 10));
    } else {
      if (i == 30) keyboard->addWidget(new QLabel(tr("Additional symbol keys (US/JIS)"), keyboard_widget), 3, 0, 1, 10);
      keyboard->addWidget(button, 4, static_cast<int>(i - 30));
    }
  }
  for (int i = 0; i < 10; ++i) keyboard->setColumnStretch(i, 1);
  auto* keyboard_row = new QHBoxLayout;
  keyboard_row->addStretch(1);
  keyboard_row->addWidget(keyboard_widget, 8);
  keyboard_row->addStretch(1);
  outer->addLayout(keyboard_row);

  auto* selection = new QHBoxLayout;
  auto* selected_label = new QLabel(&dialog);
  selected_label->setTextFormat(Qt::PlainText);
  auto* assignment = new QLineEdit(&dialog);
  assignment->setAttribute(Qt::WA_InputMethodEnabled, false);
  assignment->setPlaceholderText(tr("Type a character"));
  assignment->setMaximumWidth(180);
  auto* reset_key = new QPushButton(tr("Reset selected key"), &dialog);
  reset_key->setAutoDefault(false);
  selection->addWidget(selected_label, 1);
  selection->addWidget(assignment);
  selection->addWidget(reset_key);
  outer->addLayout(selection);
  auto* palette_widget = new QWidget(&dialog);
  palette_widget->setMaximumWidth(760);
  auto* palette = new QGridLayout(palette_widget);
  palette->setContentsMargins(0, 0, 0, 0);
  palette->setSpacing(3);
  std::vector<QPushButton*> palette_buttons;
  for (std::size_t i = 0; i < kSources.size(); ++i) {
    auto* button = new QPushButton(Character(kSources[i]), palette_widget);
    button->setAutoDefault(false);
    button->setCheckable(true);
    palette->addWidget(button, static_cast<int>(i / 10), static_cast<int>(i % 10));
    palette_buttons.push_back(button);
  }
  auto* palette_row = new QHBoxLayout;
  palette_row->addStretch(1);
  palette_row->addWidget(palette_widget, 8);
  palette_row->addStretch(1);
  outer->addLayout(palette_row);
  auto* actions = new QHBoxLayout;
  auto* import_button = new QPushButton(tr("Import..."), &dialog);
  auto* export_button = new QPushButton(tr("Export..."), &dialog);
  for (auto* button : {import_button, export_button}) {
    button->setAutoDefault(false);
    actions->addWidget(button);
  }
  actions->addStretch();
  outer->addLayout(actions);
  auto* preview = new QGridLayout;
  auto* trial = new QLineEdit(&dialog);
  trial->setAttribute(Qt::WA_InputMethodEnabled, false);
  trial->setPlaceholderText(tr("Type source characters here"));
  auto* result = new QLineEdit(&dialog);
  result->setReadOnly(true);
  preview->addWidget(new QLabel(tr("Try unshifted input"), &dialog), 0, 0);
  preview->addWidget(trial, 0, 1);
  preview->addWidget(new QLabel(tr("Mapped text"), &dialog), 1, 0);
  preview->addWidget(result, 1, 1);
  outer->addLayout(preview);
  add_description(tr("Preview shows unshifted character assignments only, not actual IME conversion."));
  auto* links_caption = add_description(
      tr("Learn more about keyboard layouts (click a button to copy its URL)"));
  auto* links = new QHBoxLayout;
  const auto add_link = [&](const QString& name, const QString& description,
                            const QString& url) {
    auto* link = new QPushButton(name, &dialog);
    link->setAutoDefault(false);
    const QString details = description + QStringLiteral("\n") + url;
    link->setToolTip(details);
    link->setAccessibleDescription(details);
    QObject::connect(link, &QPushButton::clicked, &dialog,
                     [links_caption, url]() {
                       QGuiApplication::clipboard()->setText(url);
                       links_caption->setText(
                           ConfigDialog::tr("URL copied: %1").arg(url));
                     });
    links->addWidget(link);
  };
  add_link(tr("Shinhairetsu Catalog"), tr("Explore layouts"),
           QStringLiteral("https://shinhairetsu-catalog.pages.dev/"));
  add_link(QStringLiteral("Keyflow Analyzer"), tr("Analyze and design layouts"),
           QStringLiteral("https://keyflow.koyasi777.com/"));
  add_link(QStringLiteral("keydist"), tr("Compare and analyze layouts"),
           QStringLiteral("https://keydist.tokiokashi.com/"));
  links->addStretch();
  outer->addLayout(links);
  auto* confirm = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
  confirm->button(QDialogButtonBox::Ok)->setText(tr("  Ok  "));
  confirm->button(QDialogButtonBox::Cancel)->setText(tr("Cancel"));
  for (auto* button : confirm->buttons()) {
    if (auto* push = qobject_cast<QPushButton*>(button)) push->setAutoDefault(false);
  }
  outer->addWidget(confirm);

  std::size_t selected = 0;
  const auto refresh_preview = [&]() {
    const auto target = DisplayMapping(state);
    QString mapped;
    for (const QChar ch : trial->text()) {
      const auto index = ch.unicode() < 128 ? kSources.find(static_cast<char>(ch.unicode())) : std::string_view::npos;
      mapped += index == std::string_view::npos ? ch : QChar::fromLatin1(target[index]);
    }
    result->setText(mapped);
  };
  const auto refresh = [&]() {
    const auto target = DisplayMapping(state);
    PopulateLayoutPresets(preset_combo, state.selection);
    const bool valid = state.selection != QStringLiteral("custom") ||
                       state.custom_valid;
    if (!valid) {
      notice->setText(tr("The saved custom layout is invalid. Edit a key to replace it."));
    } else {
      int changed = 0;
      for (std::size_t i = 0; i < target.size(); ++i) {
        changed += target[i] != kSources[i];
      }
      notice->setText(tr("%1 changed keys").arg(changed));
    }
    for (std::size_t i = 0; i < buttons.size(); ++i) {
      outputs[i]->setText(Character(target[i]));
      // Native checked-state highlight; underline changes without relying on color.
      QFont font = outputs[i]->font();
      font.setUnderline(target[i] != kSources[i]);
      outputs[i]->setFont(font);
      buttons[i]->setChecked(i == selected);
      const QString label = tr("%1 to %2").arg(Character(kSources[i]), Character(target[i]));
      buttons[i]->setAccessibleName(label);
      buttons[i]->setToolTip(label);
      palette_buttons[i]->setChecked(kSources[i] == target[selected]);
    }
    selected_label->setText(tr("Selected: %1 to %2").arg(Character(kSources[selected]), Character(target[selected])));
    assignment->clear();
    refresh_preview();
  };
  const auto make_custom = [&](std::string target) {
    state.custom = std::move(target);
    state.custom_valid = true;
    state.custom_dirty = true;
    state.selection = QStringLiteral("custom");
    refresh();
  };
  const auto assign = [&](char ch) {
    auto target = DisplayMapping(state);
    if (target[selected] == ch && state.custom_valid) { refresh(); return; }
    target[selected] = ch;
    make_custom(std::move(target));
  };
  for (std::size_t i = 0; i < buttons.size(); ++i) {
    QObject::connect(buttons[i], &QPushButton::clicked, &dialog, [&, i]() {
      selected = i;
      refresh();
      if (assignment->isEnabled()) assignment->setFocus();
    });
    QObject::connect(palette_buttons[i], &QPushButton::clicked, &dialog, [&, i]() { assign(kSources[i]); });
  }
  QObject::connect(assignment, &QLineEdit::textEdited, &dialog, [&](const QString& text) {
    if (text.size() != 1) { assignment->clear(); return; }
    const auto code = text.at(0).toLower().unicode();
    if (config::IsSimpleLogicalLayoutCode(code)) assign(static_cast<char>(code));
    else assignment->clear();
  });
  QObject::connect(preset_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, [&](int index) {
    if (index < 0) return;
    state.selection = preset_combo->itemData(index).toString();
    refresh();
  });
  QObject::connect(trial, &QLineEdit::textChanged, &dialog, refresh_preview);
  QObject::connect(reset_key, &QPushButton::clicked, &dialog, [&]() { assign(kSources[selected]); });
  QObject::connect(reset_button, &QPushButton::clicked, &dialog, [&]() {
    state.selection = QStringLiteral("disabled");
    refresh();
  });
  QObject::connect(import_button, &QPushButton::clicked, &dialog, [&]() {
    const QString path = QFileDialog::getOpenFileName(&dialog, tr("Import..."), QString(), tr("Logical layout files (*.json)"));
    if (path.isEmpty()) return;
    QFile file(path);
    constexpr qint64 kMaxFileBytes = 64 * 1024;
    std::string imported;
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxFileBytes) {
      QMessageBox::warning(&dialog, dialog.windowTitle(), tr("Invalid logical layout file."));
      return;
    }
    const QByteArray bytes = file.read(kMaxFileBytes + 1);
    if (bytes.size() > kMaxFileBytes || file.error() != QFileDevice::NoError || !file.atEnd() || !ReadLayoutFile(bytes, &imported)) {
      QMessageBox::warning(&dialog, dialog.windowTitle(), tr("Invalid logical layout file."));
      return;
    }
    make_custom(std::move(imported));
  });
  QObject::connect(export_button, &QPushButton::clicked, &dialog, [&]() {
    const QString path = QFileDialog::getSaveFileName(&dialog, tr("Export..."), QString(), tr("Logical layout files (*.json)"));
    if (path.isEmpty()) return;
    QJsonObject object;
    object.insert(QStringLiteral("version"), 1);
    object.insert(QStringLiteral("source"), Ascii(kSources));
    object.insert(QStringLiteral("target"), Ascii(DisplayMapping(state)));
    const QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Indented);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) QMessageBox::warning(&dialog, dialog.windowTitle(), tr("Could not write the logical layout file."));
  });
  QObject::connect(confirm, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  QObject::connect(confirm, &QDialogButtonBox::accepted, &dialog, [&]() {
    if (state.custom_dirty && initial_selection != QStringLiteral("custom") &&
        base_config_.simple_logical_layout_size() != 0 &&
        QMessageBox::question(&dialog, dialog.windowTitle(),
                              tr("Replace the saved custom layout?"),
                              QMessageBox::Ok | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Ok) {
      return;
    }
    dialog.accept();
  });
  refresh();
  if (dialog.exec() != QDialog::Accepted) return;

  // Do not touch untouched settings, including unrecognized preset IDs.
  const auto write_custom = [](const LayoutState& state, auto* entries) {
    entries->Clear();
    for (std::size_t i = 0; i < kSources.size(); ++i) {
      if (state.custom[i] == kSources[i]) continue;
      auto* entry = entries->Add();
      entry->set_source(static_cast<unsigned char>(kSources[i]));
      entry->set_target(static_cast<unsigned char>(state.custom[i]));
    }
  };
  if (state.custom_dirty) {
    write_custom(state, base_config_.mutable_simple_logical_layout());
  }
  if (state.selection != initial_selection) {
    WriteLayoutSelection(state.selection, &base_config_);
  }
  RefreshLogicalLayoutUi();
  EnableApplyButton();
}

}  // namespace mozc::gui

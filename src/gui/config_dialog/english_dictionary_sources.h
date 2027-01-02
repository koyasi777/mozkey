// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_GUI_CONFIG_DIALOG_ENGLISH_DICTIONARY_SOURCES_H_
#define MOZC_GUI_CONFIG_DIALOG_ENGLISH_DICTIONARY_SOURCES_H_

#include <functional>

#include "gui/config_dialog/english_dictionary_config.h"
#include "protocol/commands.pb.h"

class QString;
class QWidget;

namespace mozc::gui::english_dictionary {

// Use the same default locale as the other programmatic settings controls.
QString UiText(const char* japanese, const char* english);

// All operations edit a draft. Only the main editor writes configuration.
using FetchReport = std::function<bool(Config*, commands::LocalLexiconReport*)>;
void EditSources(QWidget* parent, const FetchReport& fetch_report,
                 const Config& draft, DictionaryChanges* changes);
void RestoreSuppressed(QWidget* parent, const Config& draft,
                       DictionaryChanges* changes);

// Also protect references staged for addition or removal in this editor.
bool IsExportTargetProtected(const QString& destination, const Config& initial,
                             const DictionaryChanges& changes,
                             const Config& saved);

}  // namespace mozc::gui::english_dictionary
#endif  // MOZC_GUI_CONFIG_DIALOG_ENGLISH_DICTIONARY_SOURCES_H_

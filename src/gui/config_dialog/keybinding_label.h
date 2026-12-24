// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_GUI_CONFIG_DIALOG_KEYBINDING_LABEL_H_
#define MOZC_GUI_CONFIG_DIALOG_KEYBINDING_LABEL_H_

#include <QFontMetrics>
#include <QString>
#include <string_view>

#include "composer/key_display.h"

namespace mozc::gui {

inline QString KeyBindingLabel(std::string_view binding) {
  return QString::fromStdString(key_display::EditorLabel(binding));
}

inline int KeyBindingLabelWidth(const QFontMetrics &metrics) {
  return metrics.horizontalAdvance(KeyBindingLabel("Ctrl Shift Alt Delete")) +
         24;  // Leave room for cell margins and the editor button.
}

}  // namespace mozc::gui

#endif  // MOZC_GUI_CONFIG_DIALOG_KEYBINDING_LABEL_H_

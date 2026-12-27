// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_GUI_CONFIG_DIALOG_REFERENCE_TEXT_EDIT_H_
#define MOZC_GUI_CONFIG_DIALOG_REFERENCE_TEXT_EDIT_H_

#include <QInputMethodEvent>
#include <QPlainTextEdit>
#include <QString>

namespace mozc::gui {

class ReferenceTextEdit final : public QPlainTextEdit {
 public:
  using QPlainTextEdit::QPlainTextEdit;

 protected:
  void inputMethodEvent(QInputMethodEvent* event) override {
    // Preedit is drawn by the layout while the document is still empty.
    // Leave document content, undo and the saved character count to Qt.
    if (!event->preeditString().isEmpty() && !placeholderText().isEmpty()) {
      saved_placeholder_ = placeholderText();
      setPlaceholderText({});
    }
    QPlainTextEdit::inputMethodEvent(event);
    if (event->preeditString().isEmpty() && !saved_placeholder_.isEmpty()) {
      setPlaceholderText(saved_placeholder_);
      saved_placeholder_.clear();
    }
  }

 private:
  QString saved_placeholder_;
};

}  // namespace mozc::gui
#endif  // MOZC_GUI_CONFIG_DIALOG_REFERENCE_TEXT_EDIT_H_

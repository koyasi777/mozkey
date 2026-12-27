// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "gui/config_dialog/reference_text_edit.h"

#include <QApplication>
#include <QInputMethodEvent>
#include <QTextBlock>
#include <QTextLayout>

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  mozc::gui::ReferenceTextEdit edit;
  const QString hint = QStringLiteral("例：ご確認ください。");
  edit.setPlaceholderText(hint);

  const auto input = [&](const QString& preedit, const QString& commit = {}) {
    QInputMethodEvent event(preedit, {});
    event.setCommitString(commit);
    QApplication::sendEvent(&edit, &event);
    return edit.document()->firstBlock().layout()->preeditAreaText() == preedit;
  };
  if (!input("よ") || !input("よろしく") || !edit.placeholderText().isEmpty() ||
      !edit.toPlainText().isEmpty()) {
    return 1;
  }
  if (!input({}) || edit.placeholderText() != hint || !edit.toPlainText().isEmpty()) {
    return 2;  // Composition cancelled.
  }
  if (!input("よろしく") || !input("おねがい", "宜しく") ||
      !edit.placeholderText().isEmpty() || edit.toPlainText() != "宜しく") {
    return 3;  // Partial commit with another preedit.
  }
  if (!input({}, "お願い") || edit.toPlainText() != "宜しくお願い") return 4;
  edit.clear();
  return edit.placeholderText() == hint ? 0 : 5;
}

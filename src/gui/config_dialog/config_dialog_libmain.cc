// Copyright 2010-2021, Google Inc.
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
//     * Neither the name of Google Inc. nor the names of its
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

// The main function of configure dialog for Mozc.

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <unistd.h>
#include <QTimer>
#endif

#include <QApplication>
#include <QDialog>
#include <QStringList>
#include <QtGui>
#include <string>

#include "base/system_util.h"
#include "gui/base/singleton_window_helper.h"
#include "gui/base/util.h"
#include "gui/config_dialog/config_dialog.h"

#ifdef __APPLE__
namespace {
void QueueEnglishEditor(mozc::gui::ConfigDialog* dialog) {
  // Do not enter a modal event loop inside a system notification callback.
  QTimer::singleShot(0, dialog, [dialog] {
    if (!dialog->isVisible()) return;
    if (auto* modal = QApplication::activeModalWidget()) {
      modal->raise();
      modal->activateWindow();
      return;
    }
    dialog->raise();
    dialog->activateWindow();
    QMetaObject::invokeMethod(dialog, "EditEnglishInputExceptions",
                              Qt::DirectConnection);
  });
}

void OpenEnglishEditor(CFNotificationCenterRef, void* observer, CFStringRef,
                       const void*, CFDictionaryRef) {
  QueueEnglishEditor(static_cast<mozc::gui::ConfigDialog*>(observer));
}
}  // namespace
#endif

int RunConfigDialog(int argc, char *argv[]) {
  Q_INIT_RESOURCE(qrc_config_dialog);
  auto app = mozc::gui::GuiUtil::InitQt(argc, argv);

  std::string name = "config_dialog.";
  name += mozc::SystemUtil::GetDesktopNameAsString();
  mozc::gui::SingletonWindowHelper window_helper(name);
  if (window_helper.FindPreviousWindow()) {
    // already running
    window_helper.ActivatePreviousWindow();
    return -1;
  }

  mozc::gui::GuiUtil::InstallTranslator("config_dialog");
  mozc::gui::GuiUtil::InstallTranslator("keymap");
  mozc::gui::ConfigDialog mozc_config;

  mozc_config.show();
  mozc_config.raise();
#ifdef __APPLE__
  auto center = CFNotificationCenterGetDistributedCenter();
  CFStringRef notification_name = CFStringCreateWithFormat(
      nullptr, nullptr, CFSTR("org.mozc.Mozkey.OpenEnglishSpelling.%d"), getpid());
  CFNotificationCenterAddObserver(center, &mozc_config, OpenEnglishEditor,
                                  notification_name, nullptr,
                                  CFNotificationSuspensionBehaviorDeliverImmediately);
  if (qgetenv("MOZKEY_OPEN_ENGLISH_SPELLING") == "1") {
    qunsetenv("MOZKEY_OPEN_ENGLISH_SPELLING");
    QueueEnglishEditor(&mozc_config);
  }
  const int status = app->exec();
  CFNotificationCenterRemoveObserver(center, &mozc_config, notification_name, nullptr);
  CFRelease(notification_name);
  return status;
#else
  return app->exec();
#endif
}

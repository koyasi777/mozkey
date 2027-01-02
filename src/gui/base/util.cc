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

#include "gui/base/util.h"

#ifdef _WIN32
#include <windows.h>
#endif  // _WIN32

#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_map.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "base/const.h"

// Show the build number on the title for debugging when the build
// configuration is official dev channel.
#if defined(CHANNEL_DEV) && defined(GOOGLE_JAPANESE_INPUT_BUILD)
#define MOZC_SHOW_BUILD_NUMBER_ON_TITLE
#endif  // CHANNEL_DEV && GOOGLE_JAPANESE_INPUT_BUILD

#include <QAbstractButton>
#include <QApplication>
#include <QFont>
#include <QGuiApplication>
#include <QObject>
#include <QStyleFactory>
#include <QtGui>
#include <memory>
#include <string>
#include <utility>

#ifdef MOZC_SHOW_BUILD_NUMBER_ON_TITLE
#include "gui/base/window_title_modifier.h"
#endif  // MOZC_SHOW_BUILD_NUMBER_ON_TITLE

namespace mozc {
namespace gui {

namespace {
#if defined(__linux__) && !defined(__ANDROID__)
// Dictionary editors create transient input widgets (including delegates).
// Advertise this process-local preference to the platform input context
// after the widget has supplied its own hints. Don't change editor state.
class DictionaryApplication final : public QApplication {
 public:
  using QApplication::QApplication;

  bool notify(QObject* receiver, QEvent* event) override {
    const bool handled = QApplication::notify(receiver, event);
    if (event->type() == QEvent::InputMethodQuery) {
      auto* query = static_cast<QInputMethodQueryEvent*>(event);
      if (query->queries().testFlag(Qt::ImHints)) {
        const uint hints = query->value(Qt::ImHints).toUInt();
        query->setValue(Qt::ImHints, hints | uint(Qt::ImhNoPredictiveText));
      }
    }
    return handled;
  }
};
#endif

void InstallEventFilter() {
#ifdef MOZC_SHOW_BUILD_NUMBER_ON_TITLE
  static WindowTitleModifier window_title_modifier;
  // Install WindowTitleModifier for official dev channel
  // append a special footer (Dev x.x.x) to the all Windows.
  qApp->installEventFilter(&window_title_modifier);
#endif  // MOZC_SHOW_BUILD_NUMBER_ON_TITLE
}

void InstallDefaultTranslator() {
  // qApplication must be loaded first
  CHECK(qApp);
  static absl::NoDestructor<QTranslator> translator;

  // Load "<translation_path>/qt_<lang>.qm" from a qrc file.
  bool loaded = translator->load(
      QLocale::system(), QLatin1String("qt"), QLatin1String("_"),
      QLibraryInfo::path(QLibraryInfo::TranslationsPath),
      QLatin1String(".qm"));
  if (loaded) {
    qApp->installTranslator(translator.get());
  } else {
    // Load ":/qt_<lang>.qm" from a qrc file.
    GuiUtil::InstallTranslator("qt");
  }

  // Load ":/tr_<lang>.qm" from a qrc file for the product name.
  GuiUtil::InstallTranslator("tr");
}
}  // namespace

// static
std::unique_ptr<QApplication> GuiUtil::InitQt(
    int &argc, char *argv[], [[maybe_unused]] bool suppress_live_conversion) {
#ifdef _WIN32
  if (suppress_live_conversion &&
      !::SetEnvironmentVariableW(
          kSuppressLiveConversionProcessEnv,
          std::to_wstring(::GetCurrentProcessId()).c_str())) {
    LOG(WARNING) << "Failed to mark dictionary editing process";
  }
#endif  // _WIN32

  QApplication::setStyle(QStyleFactory::create(QLatin1String("fusion")));

  // QApplication takes argc as a reference.
  std::unique_ptr<QApplication> app;
#if defined(__linux__) && !defined(__ANDROID__)
  if (suppress_live_conversion) {
    app = std::make_unique<DictionaryApplication>(argc, argv);
  } else
#endif
  {
    app = std::make_unique<QApplication>(argc, argv);
  }
#ifdef __APPLE__
  app->setFont(QFont("Hiragino Sans"));
#endif  // __APPLE__

  InstallEventFilter();
  InstallDefaultTranslator();

  return app;
}

// static
void GuiUtil::InstallTranslator(absl::string_view resource_name) {
  static absl::NoDestructor<
      absl::flat_hash_map<std::string, std::unique_ptr<QTranslator>>>
      translators;
  if (translators->contains(resource_name)) {
    return;
  }
  auto translator = std::make_unique<QTranslator>();

  // Load ":/<resource_name>_<lang>.qm" from a qrc file.
  if (translator->load(
          QLocale::system(),
          QLatin1String(resource_name.data(), resource_name.size()),
          QLatin1String("_"), QLatin1String(":/"), QLatin1String(".qm"))) {
    qApp->installTranslator(translator.get());
    translators->emplace(resource_name, std::move(translator));
  }
}

// static
QString GuiUtil::ProductName() {
#ifdef GOOGLE_JAPANESE_INPUT_BUILD
  const QString name = QObject::tr("Google Japanese Input");
#else   // GOOGLE_JAPANESE_INPUT_BUILD
  const QString name = QObject::tr("Mozkey");
#endif  // GOOGLE_JAPANESE_INPUT_BUILD
  return name;
}

// static
void GuiUtil::ReplaceWidgetLabels(QWidget *widget) {
  ReplaceTitle(widget);
  for (auto *label : widget->findChildren<QLabel *>()) {
    ReplaceLabel(label);
  }
  for (auto *button : widget->findChildren<QAbstractButton *>()) {
    button->setText(ReplaceString(button->text()));
  }
}

// static
void GuiUtil::ReplaceLabel(QLabel *label) {
  label->setText(ReplaceString(label->text()));
}

// static
void GuiUtil::ReplaceTitle(QWidget *widget) {
  widget->setWindowTitle(GuiUtil::ReplaceString(widget->windowTitle()));
}

// static
QString GuiUtil::ReplaceString(const QString &str) {
  QString replaced(str);
  return replaced.replace(QLatin1String("[ProductName]"),
                          GuiUtil::ProductName());
}

}  // namespace gui
}  // namespace mozc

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

// Qt component of configure dialog for Mozc
#include "gui/config_dialog/config_dialog.h"

#if defined(__linux__) && !defined(__ANDROID__)
#include "gui/config_dialog/linux_ruby_editor.h"
#endif

#if defined(_WIN32) || defined(__APPLE__)
#include "gui/config_dialog/typing_sound_settings.h"
#endif  // _WIN32 || __APPLE__

#include <QAbstractItemView>
#include <QAction>
#include <QInputDialog>
#include <QSet>
#include <QUuid>
#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QByteArray>
#include <QComboBox>
#include <QStandardItemModel>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGraphicsOpacityEffect>
#include <QFont>
#include <QCheckBox>
#include <QClipboard>
#include <QFrame>
#include <QFormLayout>
#include <QGridLayout>
#include <QGuiApplication>
#include <QStyleHints>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QLinearGradient>
#include <QFontMetrics>
#include <QLineEdit>
#include <QMenu>
#include <QIcon>
#include <QPixmap>
#include <QMessageBox>
#include <QPushButton>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStyle>
#include <QStyleOptionButton>
#include <QStringList>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTabWidget>
#include <QPlainTextEdit>
#include <QTextBoundaryFinder>
#include <QAbstractTextDocumentLayout>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextLayout>
#include <QtMath>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QVariant>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <istream>
#include <iterator>
#include <map>
#include <set>
#include <memory>
#include <sstream>
#include <string>
#include <vector>
#include <utility>

#ifdef _WIN32
#include <msctf.h>
#include <objbase.h>
#endif  // _WIN32

#include <QColor>
#include <QColorDialog>
#include <QScrollArea>
#include <QScreen>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "base/config_file_stream.h"
#include "base/hash.h"
#include "client/client.h"
#include "gui/config_dialog/english_dictionary_config.h"
#include "config/linux_preedit.h"
#include "config/config_handler.h"
#include "config/local_lexicon_config.h"
#include "config/external_dictionary_config.h"
#include "config/roman_table_presets.h"
#include "gui/base/util.h"
#include "gui/base/external_dictionary_settings_dialog.h"
#include "composer/key_display.h"
#include "gui/config_dialog/keybinding_label.h"
#include "gui/config_dialog/keymap_editor.h"
#include "gui/config_dialog/roman_table_editor.h"
#include "protocol/config.pb.h"
#if defined(_WIN32) || defined(__APPLE__)
#include "base/coordinates.h"
#include "renderer/candidate_appearance_metrics.h"
#include "renderer/candidate_selection_layout.h"
#include "renderer/candidate_window_chrome_layout.h"
#include "renderer/table_layout.h"
#endif  // _WIN32 || __APPLE__
#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_OSX) || \
    defined(MOZKEY_LINUX_NAGAMOCHI)
#define MOZKEY_NAGAMOCHI_SETTINGS
#include "session/nagamochi_history.h"
#endif
#include "renderer/conversion_status_indicator.h"
#include "renderer/qt/qt_conversion_badge.h"
#include "renderer/candidate_color_presets.h"
#include "renderer/renderer_color_theme.h"
#include "renderer/renderer_style_handler.h"
#include "session/keymap.h"
#include "session/zenz_feedback_store.h"

#if defined(__ANDROID__) || defined(__wasm__)
#error "This platform is not supported."
#endif  // __ANDROID__ || __wasm__

#ifdef _WIN32
// clang-format off
#include <shellapi.h>
#include <windows.h>
#include <QGuiApplication>
// clang-format on

#include "base/run_level.h"
#include "gui/base/win_util.h"
#include "win32/base/imm_util.h"
#endif  // _WIN32

#ifdef __APPLE__
#include <TargetConditionals.h>

#include "base/mac/mac_util.h"
#include "mitsume/mac_runtime.h"
#endif  // __APPLE__
#if defined(__linux__) && !defined(__ANDROID__)
#include "mitsume/linux_runtime.h"
#endif

namespace {
template <typename T>
void Connect(const QList<T *> &objects, const char *signal,
             const QObject *receiver, const char *slot) {
  for (typename QList<T *>::const_iterator itr = objects.begin();
       itr != objects.end(); ++itr) {
    QObject::connect(*itr, signal, receiver, slot);
  }
}

QAbstractScrollArea *FindAncestorScrollArea(QWidget *widget) {
  for (QWidget *parent = widget->parentWidget(); parent != nullptr;
       parent = parent->parentWidget()) {
    if (QAbstractScrollArea *scroll_area =
            qobject_cast<QAbstractScrollArea *>(parent)) {
      return scroll_area;
    }
  }
  return nullptr;
}

void ForwardWheelEventToScrollArea(QWidget *source, QWheelEvent *event) {
  QAbstractScrollArea *scroll_area = FindAncestorScrollArea(source);
  if (scroll_area == nullptr) {
    return;
  }

  QWidget *viewport = scroll_area->viewport();
  const QPointF viewport_position =
      viewport->mapFromGlobal(event->globalPosition().toPoint());
  QWheelEvent forwarded_event(
      viewport_position, event->globalPosition(), event->pixelDelta(),
      event->angleDelta(), event->buttons(), event->modifiers(), event->phase(),
      event->inverted(), Qt::MouseEventNotSynthesized,
      event->pointingDevice());
  QCoreApplication::sendEvent(viewport, &forwarded_event);
}

int FindComboBoxItemByData(QComboBox *combo_box, const QString &data) {
  if (combo_box == nullptr) {
    return -1;
  }

  for (int i = 0; i < combo_box->count(); ++i) {
    if (combo_box->itemData(i).toString().compare(
            data, Qt::CaseInsensitive) == 0) {
      return i;
    }
  }

  return -1;
}

void AddComboBoxFontItemIfMissing(QComboBox *combo_box,
                                  const QString &font_name) {
  if (combo_box == nullptr || font_name.isEmpty()) {
    return;
  }

  if (FindComboBoxItemByData(combo_box, font_name) < 0) {
    combo_box->addItem(font_name, font_name);
  }
}

void SetComboBoxCurrentFontNameOrAdd(QComboBox *combo_box,
                                     const QString &font_name) {
  if (combo_box == nullptr) {
    return;
  }

  if (font_name.isEmpty()) {
    const int default_index = FindComboBoxItemByData(combo_box, QString());
    if (default_index >= 0) {
      combo_box->setCurrentIndex(default_index);
    }
    return;
  }

  int index = FindComboBoxItemByData(combo_box, font_name);
  if (index < 0) {
    combo_box->addItem(font_name, font_name);
    index = combo_box->count() - 1;
  }

  combo_box->setCurrentIndex(index);
}

bool FontFamilyExists(const QStringList &families, const QString &family) {
  return families.contains(family, Qt::CaseInsensitive);
}

void InitializeCandidateRubyFontComboBox(QComboBox *combo_box) {
  if (combo_box == nullptr) {
    return;
  }

  combo_box->clear();

  combo_box->setSizeAdjustPolicy(
      QComboBox::AdjustToMinimumContentsLengthWithIcon);
  combo_box->setMinimumContentsLength(18);
  combo_box->setMinimumWidth(180);
  combo_box->setMaximumWidth(280);

  // Empty data means the platform/default font.
  combo_box->addItem(
      QCoreApplication::translate("ConfigDialog", "Default"),
      QString());

  QFontDatabase font_database;
  const QStringList all_families = font_database.families();
  const QStringList japanese_families =
      font_database.families(QFontDatabase::Japanese);

  QStringList font_families;

  for (const QString &family : japanese_families) {
    // Skip vertical font aliases such as "@Yu Gothic".
    if (family.startsWith(QLatin1Char('@'))) {
      continue;
    }
    if (!FontFamilyExists(font_families, family)) {
      font_families.append(family);
    }
  }

  // Some Japanese UI fonts may not be returned by the Japanese writing-system
  // query on every environment.  Add known useful families if they exist, then
  // sort the final list so users can find fonts by name.
  const QStringList supplemental_families = {
      QString::fromUtf8("BIZ UDPGothic"),
      QString::fromUtf8("BIZ UDGothic"),
      QString::fromUtf8("Meiryo"),
      QString::fromUtf8("Meiryo UI"),
      QString::fromUtf8("MS Gothic"),
      QString::fromUtf8("MS PGothic"),
      QString::fromUtf8("Noto Sans CJK JP"),
      QString::fromUtf8("Noto Sans JP"),
      QString::fromUtf8("Yu Gothic"),
      QString::fromUtf8("Yu Gothic UI"),
  };

  for (const QString &family : supplemental_families) {
    if (FontFamilyExists(all_families, family) &&
        !FontFamilyExists(font_families, family)) {
      font_families.append(family);
    }
  }

  font_families.sort(Qt::CaseInsensitive);

  for (const QString &family : font_families) {
    AddComboBoxFontItemIfMissing(combo_box, family);
  }

  combo_box->setCurrentIndex(0);
}

}  // namespace

namespace mozc {
namespace gui {

namespace {
QString StatusUiText(const char* english, const char* japanese);

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
// Only an explicit settings action requests counts. Never open the profile
// here or expose saved text to the settings process.
void ShowLinuxFeedbackUsage(QWidget* parent, client::ClientInterface& client) {
  commands::LinuxProfileFeedbackStatus status;
  if (!client.CheckVersionOrRestartServer() ||
      !client.GetLinuxProfileFeedbackStatus(&status)) {
    QMessageBox::warning(
        parent, parent->windowTitle(),
        StatusUiText("Could not check saved AI feedback. Nothing was deleted.",
                     "AI 補正の保存状況を確認できませんでした。消去は行っていません。"));
    return;
  }
  auto text = StatusUiText(
      "%1 of %2 slots used, including %3 manual blocks.",
      "%2 組のうち %1 組を使用中です。うち %3 組は手動ブロックです。")
      .arg(status.used()).arg(status.capacity()).arg(status.manual_blocks());
  if (status.used() == status.capacity()) {
    text += StatusUiText(
        "\nStorage is full. New combinations cannot be saved.",
        "\n保存上限に達しています。新しい組み合わせは記録できません。");
  }
  QMessageBox box(QMessageBox::Information, parent->windowTitle(), text,
                  QMessageBox::Close, parent);
  box.setDefaultButton(QMessageBox::Close);
  box.setEscapeButton(QMessageBox::Close);
  auto* clear = box.addButton(
      StatusUiText("Clear automatic records…", "自動記録だけを消去…"),
      QMessageBox::ActionRole);
  clear->setObjectName(QStringLiteral("clearLinuxProfileObservationsButton"));
  clear->setEnabled(status.used() != 0);
  box.exec();
  if (box.clickedButton() != clear) return;
  if (QMessageBox::question(
          parent, parent->windowTitle(),
          StatusUiText("Clear all saved acceptance and rejection counts? "
                       "Manual blocks, field memory and Mozc history will remain.",
                       "保存した補正の採用・却下の自動記録をすべて消去しますか？ "
                       "手動ブロック、入力欄の一時記憶、Mozc の履歴は残ります。"),
          QMessageBox::Ok | QMessageBox::Cancel,
          QMessageBox::Cancel) != QMessageBox::Ok) return;
  if (!client.CheckVersionOrRestartServer() ||
      !client.ClearLinuxProfileObservations()) {
    QMessageBox::critical(
        parent, parent->windowTitle(),
        StatusUiText("Could not confirm deletion of automatic records.",
                     "自動記録の消去を確認できませんでした。"));
  }
}
#endif

#ifdef _WIN32
void NotifyDisplayAttributeUpdate();
#endif  // _WIN32

#ifdef MOZKEY_NAGAMOCHI_SETTINGS
constexpr uint32_t kMaxRightContextLength = 40;

// Soft wrapping is visual. Keep the model input on one logical line and count
// Unicode code points, not UTF-16 units. Reject a mid-string overflow rather
// than silently removing the user's existing suffix.
QString ReferenceText(QString text, int position = -1,
                      const QString &previous = {}) {
  text.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
  text.replace(u'\r', u' ').replace(u'\n', u' ').replace(u'\t', u' ');
  constexpr int limit = session::NagamochiHistory::kMaxReferenceChars;
  const auto chars = text.toStdU32String();
  if (chars.size() <= limit) {
    return text;
  }
  if (position >= 0 && position != text.size()) {
    return previous;
  }
  QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
  finder.setPosition(QString::fromUcs4(chars.data(), limit).size());
  return text.left(finder.isAtBoundary() ? finder.position()
                                        : finder.toPreviousBoundary());
}

// Size from the actual wrapped lines, including larger fallback fonts.
void FitReferenceText(QPlainTextEdit *edit) {
  const QTextDocument *doc = edit->document();
  const auto bounds = doc->firstBlock().layout()->boundingRect();
  const qreal lines = std::max<qreal>(bounds.height(),
                                     2 * edit->fontMetrics().lineSpacing());
  edit->setFixedHeight(qCeil(lines + 2 * doc->documentMargin()) +
                       2 * edit->frameWidth() + 2);
}
#else
constexpr uint32_t kMaxRightContextLength = 128;
#endif
}  // namespace

ConfigDialog::ConfigDialog()
    : client_(client::ClientFactory::NewClient()),
      initial_ime_hot_key_disabled_(false),
      initial_startup_enabled_(false),
      suppress_apply_button_update_(true),
      initial_preedit_method_(0),
      initial_use_keyboard_to_change_preedit_method_(false),
      initial_use_mode_indicator_(true),
      initial_windows_ime_icon_style_(
          static_cast<int>(config::Config::WINDOWS_IME_ICON_DEFAULT)) {
  setupUi(this);
#ifdef __APPLE__
  // Only the first occurrence denotes a physical key. In the second
  // sentence of the tooltip "Backspace" is a command name.
  const auto localize_backspace = [](QString text) {
    const QString key = QStringLiteral("Backspace");
    const auto pos = text.indexOf(key);
    if (pos >= 0) {
      text.replace(pos, key.size(), KeyBindingLabel("Backspace"));
    }
    return text;
  };
  liveBackspaceReadingCheckBox->setText(
      localize_backspace(liveBackspaceReadingCheckBox->text()));
  liveBackspaceReadingCheckBox->setToolTip(
      localize_backspace(liveBackspaceReadingCheckBox->toolTip()));
  deleteLearningOnCommitUndoCheckBox->setToolTip(
      localize_backspace(deleteLearningOnCommitUndoCheckBox->toolTip()));
#endif  // __APPLE__

  // Both scrollable tabs must preserve the native tab-page background and
  // avoid stylesheets that can affect checkbox and separator rendering.
  const auto prepare_scroll_area = [](QScrollArea* area, QWidget* contents) {
    area->setFrameShape(QFrame::NoFrame);
    area->setAutoFillBackground(false);
    area->viewport()->setAutoFillBackground(false);
    contents->setAutoFillBackground(false);
    area->setAttribute(Qt::WA_StyledBackground, false);
    area->viewport()->setAttribute(Qt::WA_StyledBackground, false);
    contents->setAttribute(Qt::WA_StyledBackground, false);
    area->viewport()->setAttribute(Qt::WA_TranslucentBackground, true);
    contents->setAttribute(Qt::WA_TranslucentBackground, true);
    area->viewport()->setAttribute(Qt::WA_NoSystemBackground, true);
    contents->setAttribute(Qt::WA_NoSystemBackground, true);
    area->setStyleSheet(QString());
    area->viewport()->setStyleSheet(QString());
    contents->setStyleSheet(QString());
  };
  prepare_scroll_area(inputSupportScrollArea,
                      inputSupportScrollAreaWidgetContents);
  prepare_scroll_area(inputAppearanceScrollArea,
                      inputAppearanceScrollAreaWidgetContents);

  // Keep short dialog windows usable on every tab. The Advanced and
  // Appearance pages already have scroll areas in the .ui file; the other
  // pages must also scroll instead of compressing wrapped explanatory text.
  // Reparent the existing page layout so generated widget pointers, signal
  // connections, translations and tab ordering remain unchanged.
  const auto make_scrollable_tab = [&prepare_scroll_area](
                                       QWidget* tab, const char* object_name) {
    QLayout* contents_layout = tab->layout();
    CHECK(contents_layout != nullptr);
    auto* contents = new QWidget;
    contents->setLayout(contents_layout);
    contents_layout->setSizeConstraint(QLayout::SetMinAndMaxSize);

    auto* area = new QScrollArea(tab);
    area->setObjectName(QString::fromLatin1(object_name));
    area->setWidgetResizable(true);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    area->setWidget(contents);
    prepare_scroll_area(area, contents);

    auto* outer_layout = new QVBoxLayout(tab);
    outer_layout->setContentsMargins(0, 0, 0, 0);
    outer_layout->setSpacing(0);
    outer_layout->addWidget(area);
  };
  make_scrollable_tab(basicTab, "basicScrollArea");
  make_scrollable_tab(dictionaryTab, "dictionaryScrollArea");
  make_scrollable_tab(suggestionsTab, "suggestionsScrollArea");
  make_scrollable_tab(privacyTab, "privacyScrollArea");
  make_scrollable_tab(miscTab, "miscScrollArea");

  // Move the existing TSF preedit widgets without recreating them. The
  // existing signal connections, config fields, and translations are reused.
  inputSupportContentLayout->removeWidget(preeditDisplayColorGroupBox);
  preeditDisplayColorGroupBox->setParent(
      inputAppearanceScrollAreaWidgetContents);
  inputAppearanceContentLayout->insertWidget(0, preeditDisplayColorGroupBox);
  preeditDisplayColorGroupBox->show();

  // Linux uses a reduced, functional renderer appearance editor below. TSF-only
  // preedit controls remain hidden, but the tab itself is available.

  Qt::WindowFlags flags = windowFlags();
  flags &= ~Qt::WindowContextHelpButtonHint;
  setWindowFlags(flags);
  setWindowModality(Qt::NonModal);

#ifdef _WIN32
  miscStartupWidget->setVisible(false);
#endif  // _WIN32

#ifdef __APPLE__
  miscDefaultIMEWidget->setVisible(false);
  miscAdministrationWidget->setVisible(false);
  setWindowTitle(tr("%1 Preferences").arg(GuiUtil::ProductName()));
#endif  // __APPLE__

#if defined(__linux__)
  miscDefaultIMEWidget->setVisible(false);
  miscAdministrationWidget->setVisible(false);
  miscStartupWidget->setVisible(false);
#endif  // __linux__

#ifdef NDEBUG
  // disable logging options
  miscLoggingWidget->setVisible(false);

#if defined(__linux__)
  // The last "misc" tab has no valid configs on Linux
  const int misc_index = configDialogTabWidget->indexOf(miscTab);
  if (misc_index >= 0) {
    configDialogTabWidget->removeTab(misc_index);
  }
#endif  // __linux__
#endif  // NDEBUG

  suggestionsSizeSpinBox->setRange(1, 9);

  pendingRomanDimnessSpinBox->setRange(0, 100);
  pendingRomanDimnessSpinBox->setSingleStep(1);
  pendingRomanDimnessSpinBox->setSuffix(QString::fromUtf8(" %"));

  liveConversionDelaySpinBox->setSingleStep(1);
  liveConversionDelaySpinBox->setSuffix(QString::fromUtf8(" ms"));
  liveConversionDelaySpinBox->setSpecialValueText(QString::fromUtf8("即時"));

  liveConversionMinKeyLengthSpinBox->setRange(1, 20);
  liveConversionMinKeyLengthSpinBox->setSingleStep(1);
  liveConversionMinKeyLengthSpinBox->setSuffix(QString::fromUtf8(" 文字"));

  zenzLiveCorrectionDelaySpinBox->setRange(0, 5000);
  zenzLiveCorrectionDelaySpinBox->setSingleStep(1);
  zenzLiveCorrectionDelaySpinBox->setSuffix(QString::fromUtf8(" ms"));
  zenzLiveCorrectionDelaySpinBox->setSpecialValueText(tr("Immediately"));

  zenzDeferredPresentationTimeoutSpinBox->setRange(0, 3000);
  zenzDeferredPresentationTimeoutSpinBox->setSingleStep(50);
  zenzDeferredPresentationTimeoutSpinBox->setSuffix(
      QString::fromUtf8(" ms"));

  zenzLiveCorrectionMinKeyLengthSpinBox->setRange(2, 20);
  zenzLiveCorrectionMinKeyLengthSpinBox->setSingleStep(1);
  zenzLiveCorrectionMinKeyLengthSpinBox->setSuffix(tr(" characters"));

#ifdef MOZKEY_NAGAMOCHI_SETTINGS
  // These four conditions are specific to the legacy Linux model. Keep
  // them out of both the widget state and the nagamochi prompt.
  zenzLiveCorrectionSectionLabel->setText(
      tr("AI live correction (nagamochi v1)"));
  zenzFeedbackLearningSectionLabel->setText(
      tr("AI correction learning (conversion history)"));
  zenzFeedbackLearningSubsectionLabel->setText(
      tr("AI correction learning (accepted and rejected corrections)"));
  zenzFeedbackDataLabel->setText(tr("Feedback and manual blocks"));
  zenzLearningIndependenceNoticeLabel->setText(
      tr("Manage AI correction personalization, learning and saved feedback "
         "under Advanced."));
  incognitoModeMessage->setText(
      tr("Temporarily disable conversion personalization (including AI "
         "reference text and recent choices), history-based suggestions and "
         "the user dictionary."));
  const QString context_limit = tr(
      "nagamochi uses at most 40 characters after the cursor, even if the "
      "saved limit is higher.");
  zenzLiveCorrectionRightContextLengthLabel->setToolTip(context_limit);
  zenzLiveCorrectionRightContextLengthSpinBox->setToolTip(context_limit);
  zenzLiveCorrectionProfileLabel->hide();
  zenzLiveCorrectionProfileLineEdit->hide();
  zenzLiveCorrectionTopicLabel->hide();
  zenzLiveCorrectionTopicLineEdit->hide();
  zenzLiveCorrectionStyleLabel->hide();
  zenzLiveCorrectionStyleLineEdit->hide();
  zenzLiveCorrectionSettingsLabel->hide();
  zenzLiveCorrectionSettingsLineEdit->hide();
  auto *edit = nagamochiReferenceEdit;
  connect(edit->document()->documentLayout(),
          &QAbstractTextDocumentLayout::documentSizeChanged, edit,
          [edit] { FitReferenceText(edit); });
  FitReferenceText(edit);
  connect(edit, &QPlainTextEdit::textChanged, this,
          [this, edit, previous = QString()]() mutable {
            const QString text = edit->toPlainText();
            QTextCursor cursor = edit->textCursor();
            const int position = cursor.position();
            previous = ReferenceText(text, position, previous);
            if (previous != text) {
              // Include normalization in the same undo step as the edit.
              const QSignalBlocker blocker(edit);
              cursor.joinPreviousEditBlock();
              cursor.select(QTextCursor::Document);
              cursor.insertText(previous);
              cursor.endEditBlock();
              cursor.setPosition(
                  std::min(position, static_cast<int>(previous.size())));
              edit->setTextCursor(cursor);
            }
            nagamochiReferenceCount->setText(
                QStringLiteral("%1 / %2").arg(previous.toUcs4().size()).arg(
                    session::NagamochiHistory::kMaxReferenceChars));
            EnableApplyButton();
          });
  connect(nagamochiReferenceCheckBox, &QCheckBox::toggled,
          nagamochiReferenceEdit, &QWidget::setEnabled);
  nagamochiReferenceEdit->setEnabled(
      nagamochiReferenceCheckBox->isChecked());
  // This immediate action is independent of the unsaved checkbox state.
  connect(clearNagamochiHistoryButton, &QPushButton::clicked, this,
          &ConfigDialog::ClearNagamochiHistory);
#else
  nagamochiReferenceWidget->hide();
  nagamochiHistoryCheckBox->hide();
  clearNagamochiHistoryButton->hide();
  zenzLiveCorrectionProfileLineEdit->setMaxLength(128);
  zenzLiveCorrectionTopicLineEdit->setMaxLength(128);
  zenzLiveCorrectionStyleLineEdit->setMaxLength(128);
  zenzLiveCorrectionSettingsLineEdit->setMaxLength(128);
#endif

  zenzLiveCorrectionRightContextLengthSpinBox->setRange(
      0, kMaxRightContextLength);
  zenzLiveCorrectionRightContextLengthSpinBox->setSingleStep(1);
  zenzLiveCorrectionRightContextLengthSpinBox->setSuffix(tr(" characters"));
  zenzLiveCorrectionRightContextLengthSpinBox->setSpecialValueText(
      tr("Do not use"));

  zenzFeedbackMinKeyLengthSpinBox->setToolTip(
      zenzFeedbackMinKeyLengthCheckBox->toolTip());

  zenzFeedbackAutoBlockRejectThresholdSpinBox->setRange(1, 999);
  zenzFeedbackAutoBlockRejectThresholdSpinBox->setSingleStep(1);
  zenzFeedbackAutoBlockRejectThresholdSpinBox->setSuffix(
      tr(" 回"));

  zenzFeedbackAutoBlockMinimumRejectPercentageSpinBox->setRange(1, 100);
  zenzFeedbackAutoBlockMinimumRejectPercentageSpinBox->setSingleStep(1);
  zenzFeedbackAutoBlockMinimumRejectPercentageSpinBox->setSuffix(
      tr(" % 以上"));

  punctuationsSettingComboBox->addItem(QString::fromUtf8("、。"));
  punctuationsSettingComboBox->addItem(QString::fromUtf8("，．"));
  punctuationsSettingComboBox->addItem(QString::fromUtf8("、．"));
  punctuationsSettingComboBox->addItem(QString::fromUtf8("，。"));

  symbolsSettingComboBox->addItem(QString::fromUtf8("「」・"));
  symbolsSettingComboBox->addItem(QString::fromUtf8("[]／"));
  symbolsSettingComboBox->addItem(QString::fromUtf8("「」／"));
  symbolsSettingComboBox->addItem(QString::fromUtf8("[]・"));

  keymapSettingComboBox->addItem(tr("Custom keymap"));
  keymapSettingComboBox->addItem(tr("ATOK"));
  keymapSettingComboBox->addItem(tr("MS-IME"));
  keymapSettingComboBox->addItem(tr("Kotoeri"));

  keymapname_sessionkeymap_map_[tr("ATOK")] = config::Config::ATOK;
  keymapname_sessionkeymap_map_[tr("MS-IME")] = config::Config::MSIME;
  keymapname_sessionkeymap_map_[tr("Kotoeri")] = config::Config::KOTOERI;

  inputModeComboBox->addItem(tr("Romaji"));
  inputModeComboBox->addItem(tr("Kana"));
#ifdef _WIN32
  // These options changing the preedit method by a hot key are only
  // supported by Windows.
  inputModeComboBox->addItem(tr("Romaji (switchable)"));
  inputModeComboBox->addItem(tr("Kana (switchable)"));
#endif  // _WIN32

  spaceCharacterFormComboBox->addItem(tr("Follow input mode"));
  spaceCharacterFormComboBox->addItem(tr("Fullwidth"));
  spaceCharacterFormComboBox->addItem(tr("Halfwidth"));

  selectionShortcutModeComboBox->addItem(tr("No shortcut"));
  selectionShortcutModeComboBox->addItem(tr("1 -- 9"));
  selectionShortcutModeComboBox->addItem(tr("A -- L"));
  commitOnShortcutLabel->setToolTip(commitOnShortcutComboBox->toolTip());
  const auto update_shortcut_controls = [this](int index) {
    const bool enabled = index > config::Config::NO_SHORTCUT;
    commitOnShortcutLabel->setEnabled(enabled);
    commitOnShortcutComboBox->setEnabled(enabled);
  };
  QObject::connect(selectionShortcutModeComboBox,
                   QOverload<int>::of(&QComboBox::currentIndexChanged),
                   this, update_shortcut_controls);
  update_shortcut_controls(selectionShortcutModeComboBox->currentIndex());

  historyLearningLevelComboBox->addItem(tr("Yes"));
  historyLearningLevelComboBox->addItem(tr("Yes (don't record new data)"));
  historyLearningLevelComboBox->addItem(tr("No"));

  shiftKeyModeSwitchComboBox->addItem(tr("Off"));
  shiftKeyModeSwitchComboBox->addItem(tr("Alphanumeric"));
  shiftKeyModeSwitchComboBox->addItem(tr("Katakana"));

  numpadCharacterFormComboBox->addItem(tr("Follow input mode"));
  numpadCharacterFormComboBox->addItem(tr("Fullwidth"));
  numpadCharacterFormComboBox->addItem(tr("Halfwidth"));
  numpadCharacterFormComboBox->addItem(tr("Direct input"));

  verboseLevelComboBox->addItem(tr("0"));
  verboseLevelComboBox->addItem(tr("1"));
  verboseLevelComboBox->addItem(tr("2"));

  yenSignComboBox->addItem(tr("Yen Sign ¥"));
  yenSignComboBox->addItem(tr("Backslash \\"));

#ifdef _WIN32
  modeIndicatorThemeComboBox->clear();
  modeIndicatorThemeComboBox->addItem(
      tr("System theme"),
      static_cast<int>(
          config::Config::WINDOWS_MODE_INDICATOR_THEME_SYSTEM));
  modeIndicatorThemeComboBox->addItem(
      tr("Dark"),
      static_cast<int>(config::Config::WINDOWS_MODE_INDICATOR_THEME_DARK));
  modeIndicatorThemeComboBox->addItem(
      tr("Light"),
      static_cast<int>(config::Config::WINDOWS_MODE_INDICATOR_THEME_LIGHT));
  modeIndicatorThemeComboBox->addItem(
      tr("Custom"),
      static_cast<int>(config::Config::WINDOWS_MODE_INDICATOR_THEME_CUSTOM));
#endif  // _WIN32

#ifndef __APPLE__
#if !defined(__linux__) || defined(__ANDROID__)
  yenSignLabel->hide();
  yenSignComboBox->hide();
#endif
  // On Windows/Linux, useJapaneseLayout checkbox should be invisible.
  useJapaneseLayout->hide();
#endif  // !__APPLE__

#if defined(__linux__) && !defined(__ANDROID__)
  // Keep the kana layout next to the other layout controls.
  gridLayout->removeWidget(yenSignLabel);
  gridLayout->removeWidget(yenSignComboBox);
  linux_kana_layout_ = new QComboBox(basicsGroup);
  linux_kana_layout_->setObjectName(QStringLiteral("linuxKanaLayoutComboBox"));
  linux_kana_layout_->addItem(StatusUiText("Automatic", "自動"),
                              config::Config::LINUX_KANA_AUTO);
  linux_kana_layout_->addItem(StatusUiText("Japanese (JIS)", "日本語（JIS）"),
                              config::Config::LINUX_KANA_JP);
  linux_kana_layout_->addItem(StatusUiText("US", "英語（US）"),
                              config::Config::LINUX_KANA_US);
  linux_kana_layout_->addItem(
      StatusUiText("JIS by key position", "日本語（JIS・キー位置優先）"),
      config::Config::LINUX_KANA_POSITION_JP);
  linux_kana_layout_->addItem(
      StatusUiText("US by key position", "英語（US・キー位置優先）"),
      config::Config::LINUX_KANA_POSITION_US);
  linux_kana_layout_->setToolTip(StatusUiText(
      "Use the layout reported by IBus or Fcitx 5. If none is reported, "
      "Automatic uses JIS. Position modes use physical keys for ASCII "
      "input when available, even with a remapped layout. "
      "Applies on the next focus without changing the system layout.",
      "自動では IBus・Fcitx 5 の配列情報を使い、不明な場合は JIS として扱います。"
      "キー位置優先では、位置情報がある英数・記号キーは配列変更後も物理位置で"
      "読み取ります。位置が不明なときは文字に従います。"
      "次のフォーカスから反映し、システムの配列は変更しません。"));
  auto* kana_label = new QLabel(
      StatusUiText("Kana layout", "かな入力の配列"), basicsGroup);
  kana_label->setBuddy(linux_kana_layout_);
  gridLayout->addWidget(kana_label, 3, 0);
  gridLayout->addWidget(linux_kana_layout_, 3, 1);
  linux_romaji_key_ = new QCheckBox(StatusUiText(
      "Switch with the Romaji key", "「ローマ字」キーで入力方式を切り替える"),
      basicsGroup);
  linux_romaji_key_->setObjectName(QStringLiteral("linuxRomajiKey"));
  linux_romaji_key_->setToolTip(StatusUiText(
      "When idle, switch between romaji and kana for this input field. "
      "Requires the XKB Romaji key. The saved romanization table is unchanged.",
      "入力開始前にローマ字入力とかな入力を一時的に切り替えます。"
      "XKB の Romaji キーが必要です。入力欄を移ると設定に戻ります。"
      "保存済みのローマ字テーブルは切り替わりません。"));
  gridLayout->addWidget(linux_romaji_key_, gridLayout->rowCount(), 0, 1, 2);
  connect(linux_romaji_key_, &QCheckBox::toggled, this, [this] {
    SelectInputModeSetting(inputModeComboBox->currentIndex());
    EnableApplyButton();
  });
  const int yen_row = gridLayout->rowCount();
  gridLayout->addWidget(yenSignLabel, yen_row, 0);
  gridLayout->addWidget(yenSignComboBox, yen_row, 1);
  yenSignLabel->setText(StatusUiText("Yen key (romaji)", "円記号（ローマ字入力）"));
  yenSignLabel->setBuddy(yenSignComboBox);
  yenSignComboBox->setItemText(0, StatusUiText("As typed", "配列どおり"));
  yenSignComboBox->setItemText(1, StatusUiText("Backslash", "バックスラッシュ"));
  yenSignComboBox->setToolTip(StatusUiText(
      "With the IME on, treat an unmodified ¥ as a backslash key. "
      "Kana and application shortcuts are unchanged.",
      "IME がオンのとき、修飾キーなしの ¥ をバックスラッシュキーとして扱います。"
      "かな入力やショートカットは変更しません。"));
  connect(yenSignComboBox, QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, [this] { EnableApplyButton(); });
  QWidget::setTabOrder(symbolsSettingComboBox, linux_kana_layout_);
  QWidget::setTabOrder(linux_kana_layout_, spaceCharacterFormComboBox);
  connect(linux_kana_layout_, QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, [this] { EnableApplyButton(); });
#endif

  InitializeWindowsImeIconStyleControls();
  InitializeRendererAppearanceControls();

#ifndef _WIN32
  // Linux reuses the general mode preference on the panel settings page.
#if !defined(__linux__) || defined(__ANDROID__)
  useModeIndicator->hide();
#endif
  modeIndicatorThemeComboBox->hide();

  // Linux reuses the supported color controls on its IBus tab.
  preeditDisplayColorGroupBox->hide();
#endif  // !_WIN32
#if !defined(_WIN32) && !defined(__APPLE__)
  // Detailed renderer appearance controls are supported by the Windows and
  // macOS desktop renderers.
  useDarkModeCandidateWindow->hide();
  candidateRubyFontLabel->hide();
  candidateRubyFontComboBox->hide();
#if !defined(__linux__) || defined(__ANDROID__)
  showLiveConversionRubyWindow->hide();
#endif
#endif  // !defined(_WIN32) && !defined(__APPLE__)

  // Reset texts explicitly for translations.
  configDialogButtonBox->button(QDialogButtonBox::Ok)->setText(tr("  Ok  "));
  configDialogButtonBox->button(QDialogButtonBox::Cancel)
      ->setText(tr("Cancel"));
  configDialogButtonBox->button(QDialogButtonBox::Apply)->setText(tr("Apply"));
#if defined(__linux__)
  // Keep Qt's native button style and ordering.  Make the primary action
  // explicit and give all three actions a consistent minimum hit target.
  QPushButton* ok_button = configDialogButtonBox->button(QDialogButtonBox::Ok);
  ok_button->setText(tr("OK"));
  ok_button->setDefault(true);
  QPushButton* action_buttons[] = {
      ok_button, configDialogButtonBox->button(QDialogButtonBox::Cancel),
      configDialogButtonBox->button(QDialogButtonBox::Apply)};
  for (QPushButton* button : action_buttons) {
    button->setMinimumSize(88, 34);
  }
#endif  // __linux__

  // signal/slot
  QObject::connect(configDialogButtonBox, SIGNAL(clicked(QAbstractButton *)),
                   this, SLOT(clicked(QAbstractButton *)));
  QObject::connect(clearUserHistoryButton, SIGNAL(clicked()), this,
                   SLOT(ClearUserHistory()));
  QObject::connect(clearUserPredictionButton, SIGNAL(clicked()), this,
                   SLOT(ClearUserPrediction()));
  QObject::connect(clearUnusedUserPredictionButton, SIGNAL(clicked()), this,
                   SLOT(ClearUnusedUserPrediction()));
#if defined(__linux__) && !defined(__ANDROID__)
  incognitoModeMessage->setText(StatusUiText(
      "Disable personalization, history suggestions and the user dictionary. "
      "On the next input session, withhold surrounding text from conversion and local AI.",
      "個人設定を使った変換、履歴からの予測、ユーザー辞書を無効にします。"
      "次の入力セッションから変換やローカル AI に周辺文を渡しません。"));
  const auto incognito_help = StatusUiText(
      "Some input modules do not report private fields. Enable this mode "
      "before typing and switch input methods away and back. Selection "
      "reconversion and context-dependent undo will be unavailable. Local AI can still process the reading.",
      "入力欄の非公開指定を伝えないモジュールがあります。入力前に有効にし、"
      "別の入力方式に切り替えてから戻してください。選択再変換と周辺文を"
      "使う取り消しは利用できません。ローカル AI は読みを処理できます。");
  incognitoModeCheckBox->setToolTip(incognito_help);
  incognitoModeMessage->setToolTip(incognito_help);
#endif
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  // This process cannot inspect another session's records. The server can
  // erase the temporary records of all clients without exporting their text.
  linux_session_feedback_ = new QCheckBox(
      StatusUiText("Remember AI corrections and manual blocks in this input field",
                   "この入力欄でのみ AI 補正と手動ブロックを記憶する"),
      zenzFeedbackLearningSubsectionWidget);
  linux_session_feedback_->setObjectName(QStringLiteral("linuxSessionFeedbackCheckBox"));
  zenzFeedbackLearningSubsectionLabel->hide();
  auto* scopes = new QVBoxLayout();
  scopes->setContentsMargins(0, 0, 0, 0);
  scopes->addWidget(linux_session_feedback_);
  linux_profile_feedback_ = new QCheckBox(
      StatusUiText("Save AI corrections and manual blocks across apps",
                   "AI 補正と手動ブロックを保存してアプリ間で共有する"),
      zenzFeedbackLearningSubsectionWidget);
  linux_profile_feedback_->setObjectName(QStringLiteral("linuxProfileFeedbackCheckBox"));
  scopes->addWidget(linux_profile_feedback_);
  auto* usage = new QPushButton(
      StatusUiText("Check saved feedback…", "AI 補正の保存状況を確認…"),
      zenzFeedbackLearningSubsectionWidget);
  usage->setObjectName(QStringLiteral("linuxProfileFeedbackUsageButton"));
  connect(usage, &QPushButton::clicked, this,
          [this] { ShowLinuxFeedbackUsage(this, *client_); });
  scopes->addWidget(usage, 0, Qt::AlignLeft);
  auto* erase = new QPushButton(
      StatusUiText("Clear saved feedback…", "保存した補正と手動ブロックを消去…"),
      zenzFeedbackLearningSubsectionWidget);
  erase->setObjectName(QStringLiteral("clearLinuxProfileFeedbackButton"));
  scopes->addWidget(erase, 0, Qt::AlignLeft);
  horizontalLayout_zenzFeedbackLearningSubsection->insertLayout(0, scopes);
  QWidget::setTabOrder(zenzMozcHistoryLearningCheckBox, linux_session_feedback_);
  QWidget::setTabOrder(linux_session_feedback_, linux_profile_feedback_);
  QWidget::setTabOrder(linux_profile_feedback_, usage);
  QWidget::setTabOrder(usage, erase);
  QWidget::setTabOrder(erase, zenzFeedbackRecordingCheckBox);
  connect(erase, &QPushButton::clicked, this, [this] {
    if (QMessageBox::question(
            this, windowTitle(),
            StatusUiText("Delete all saved corrections and manual blocks? "
                         "Temporary feedback and Mozc history are separate.",
                         "保存した補正と手動ブロックをすべて消去しますか？ "
                         "入力欄の一時記憶と Mozc の履歴は残ります。"),
            QMessageBox::Ok | QMessageBox::Cancel,
            QMessageBox::Cancel) != QMessageBox::Ok) return;
    if (!client_->CheckVersionOrRestartServer() ||
        !client_->ClearLinuxProfileFeedback()) {
      QMessageBox::critical(
          this, windowTitle(),
          StatusUiText("Could not confirm deletion of saved AI feedback.",
                       "保存した補正と手動ブロックの消去を確認できませんでした。"));
    }
  });
  zenzLearningIndependenceNoticeLabel->setText(StatusUiText(
      "Manage AI correction learning and storage under Advanced.",
      "AI 補正の学習と保存は詳細設定で変更できます。"));
  zenzFeedbackRecordingCheckBox->setText(StatusUiText(
      "Record accepted and rejected corrections", "補正の採用・却下を記録する"));
  zenzFeedbackRecordingCheckBox->setToolTip(StatusUiText(
      "Manual blocks work even when automatic recording is off. When all "
      "128 slots are in use, AI corrections and promotion are limited to "
      "readings, contexts and spellings already recorded together.",
      "自動記録がオフでも手動ブロックを利用できます。記録が128組に達すると、"
      "AI 補正と候補の優先表示は、記録済みの読み・文脈の種類・表記の組に限ります。"));
  zenzFeedbackUseLabel->setWordWrap(true);
  zenzFeedbackUseLabel->setText(StatusUiText(
      "Field memory is erased on focus change, private input or disabling. "
      "Saving shares readings, corrections, context categories and counts "
      "as plain text in your local profile (128 pairs). Turning saving off "
      "keeps the file. Clear it separately. Mozc history is independent.",
      "入力欄のみの場合、欄の移動・機密入力・設定オフで消去します。"
      "共有する場合、読み・補正結果・文脈の分類・集計値を端末内のプロファイルに"
      "平文で保存します（128組まで）。オフにしてもファイルは残るため、"
      "不要な場合は消去してください。Mozc の変換履歴とは別です。"));
  zenzFeedbackDataLabel->setText(StatusUiText(
      "All input sessions", "すべての入力セッション"));
  editZenzFeedbackButton->setText(StatusUiText(
      "Clear temporary feedback…", "補正の一時記憶を消去…"));
  editZenzFeedbackButton->setToolTip(StatusUiText(
      "Clear accepted and rejected corrections and manual blocks.",
      "補正の採用・却下と手動ブロックを消去します。"));
  connect(linux_session_feedback_, &QCheckBox::toggled, this, [this](bool on) {
    if (on) linux_profile_feedback_->setChecked(false);
    UpdateZenzFeedbackControls();
  });
  connect(linux_profile_feedback_, &QCheckBox::toggled, this, [this](bool on) {
    if (on) linux_session_feedback_->setChecked(false);
    UpdateZenzFeedbackControls();
  });
#endif
  QObject::connect(editZenzFeedbackButton, SIGNAL(clicked()), this,
                   SLOT(EditZenzFeedback()));
  QObject::connect(editUserDictionaryButton, SIGNAL(clicked()), this,
                   SLOT(EditUserDictionary()));
  const auto user_hint = QStringLiteral(
      "単語や表現を登録したり、外部ファイルを参照したりできます。"
      "登録語は本体の入力設定に従って使われます。");
  label_6->setToolTip(user_hint);
  editUserDictionaryButton->setToolTip(user_hint);
  // Keep the external overlay distinct from user_dictionary.db.
  auto* external_header = new QFrame(dictionaryTab);
  auto* header_layout = new QHBoxLayout(external_header);
  header_layout->setContentsMargins(9, 9, 9, 9);
  header_layout->setSpacing(6);
  const auto candidate_hint = QStringLiteral(
      "TSVファイルから、入力した読みに対応する文字列を変換候補に追加します。"
      "通常の第1候補は変更しません。");
  auto* candidate_title = new QLabel(QStringLiteral("変換候補辞書"), external_header);
  candidate_title->setToolTip(candidate_hint);
  header_layout->addWidget(candidate_title);
  auto* separator = new QFrame(external_header);
  separator->setFrameShape(QFrame::HLine);
  separator->setFrameShadow(QFrame::Sunken);
  header_layout->addWidget(separator, 1);
  auto* external_controls = new QFrame(dictionaryTab);
  auto* controls_layout = new QVBoxLayout(external_controls);
  controls_layout->setContentsMargins(24, 9, 24, 9);
  controls_layout->setSpacing(8);
  // Place the management action at the right edge of the same row as
  // the enable switch; the registered-file summary follows directly below.
  auto* external_action_row = new QHBoxLayout();
  external_dictionary_enabled_ =
      new QCheckBox(QStringLiteral("変換候補辞書を使用する"), external_controls);
  external_action_row->addWidget(external_dictionary_enabled_);
  external_action_row->addStretch(1);
  auto* manage_external =
      new QPushButton(QStringLiteral("変換候補辞書の設定…"), external_controls);
  manage_external->setToolTip(candidate_hint);
  external_action_row->addWidget(manage_external);
  controls_layout->addLayout(external_action_row);
  external_dictionary_summary_ =
      new QLabel(QStringLiteral("登録済み：0 ファイル"), external_controls);
  external_dictionary_summary_->setWordWrap(true);
  external_dictionary_summary_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  controls_layout->addWidget(external_dictionary_summary_);
  const int insert_index = dictionaryTabLayout->indexOf(userDictionaryGroup);
  dictionaryTabLayout->insertWidget(insert_index + 1, external_header);
  dictionaryTabLayout->insertWidget(insert_index + 2, external_controls);
  QObject::connect(manage_external, &QPushButton::clicked, this, [this]() {
    bool enabled = external_dictionary_enabled_->isChecked();
    auto sources = external_dictionary_sources_;
    if (ExternalDictionarySettingsDialog::Edit(this, &enabled, &sources, client_.get())) {
      external_dictionary_sources_ = std::move(sources);
      external_dictionary_enabled_->setChecked(enabled);
      external_dictionary_summary_->setText(
          QStringLiteral("登録済み：%1 ファイル").arg(
              static_cast<int>(external_dictionary_sources_.size())));
      EnableApplyButton();
    }
  });
  QObject::connect(inspectDictionaryCostButton, SIGNAL(clicked()), this,
                   SLOT(InspectDictionaryCosts()));
#if !defined(_WIN32) && !(defined(__APPLE__) && TARGET_OS_OSX) && \
    !(defined(__linux__) && !defined(__ANDROID__) && \
    !defined(OS_CHROMEOS) && !defined(GOOGLE_JAPANESE_INPUT_BUILD))
  // Hide the inspector on platforms without a dedicated query transport.
  inspectDictionaryCostButton->setVisible(false);
  dictionaryCostHeader->setVisible(false);
  dictionaryCostGroup->setVisible(false);
#endif
  QObject::connect(editKeymapButton, SIGNAL(clicked()), this,
                   SLOT(EditKeymap()));
  QObject::connect(resetToDefaultsButton, SIGNAL(clicked()), this,
                   SLOT(ResetToDefaults()));
  QObject::connect(editRomanTableButton, SIGNAL(clicked()), this,
                   SLOT(EditRomanTable()));
  QObject::connect(editEnglishExceptionsButton, SIGNAL(clicked()), this,
                   SLOT(EditEnglishInputExceptions()));
  QObject::connect(enableEnglishExceptionsCheckBox, SIGNAL(toggled(bool)),
                   this, SLOT(EnableApplyButton()));
  QObject::connect(romanTablePresetComboBox,
                   QOverload<int>::of(&QComboBox::currentIndexChanged),
                   this, &ConfigDialog::SelectRomanPreset);
  editKeymapButton->setText(tr("Edit..."));
  editRomanTableButton->setText(tr("Edit..."));
  editLogicalLayoutButton->setText(tr("Edit..."));
  QObject::connect(logicalLayoutPresetComboBox,
                   QOverload<int>::of(&QComboBox::currentIndexChanged),
                   this, &ConfigDialog::SelectLogicalLayoutPreset);
  QObject::connect(editLogicalLayoutButton, &QPushButton::clicked, this,
                   &ConfigDialog::EditLogicalLayout);
  QObject::connect(inputModeComboBox, SIGNAL(currentIndexChanged(int)), this,
                   SLOT(SelectInputModeSetting(int)));
  QObject::connect(dimPendingRomanInputCheckBox, SIGNAL(toggled(bool)),
                   pendingRomanDimnessLabel, SLOT(setEnabled(bool)));
  QObject::connect(dimPendingRomanInputCheckBox, SIGNAL(toggled(bool)),
                   pendingRomanDimnessSpinBox, SLOT(setEnabled(bool)));
  QObject::connect(liveConversionCheckBox, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectLiveConversionSetting(int)));
  connect(shiftKeyModeSwitchComboBox,
          QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, &ConfigDialog::UpdateLiveEditingControls);
  connect(liveBackspaceReadingCheckBox, &QCheckBox::toggled, this,
          &ConfigDialog::UpdateLiveEditingControls);
  connect(liveBackspaceResumeCheckBox, &QCheckBox::toggled, this,
          &ConfigDialog::UpdateLiveEditingControls);
  QObject::connect(zenzLiveCorrectionCheckBox, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectZenzLiveCorrectionSetting(int)));
  QObject::connect(zenzDeferLiveConversionDisplayCheckBox,
                   SIGNAL(stateChanged(int)), this,
                   SLOT(SelectZenzDeferredPresentationSetting(int)));
  QObject::connect(zenzLiveCorrectionRightContextCheckBox,
                   SIGNAL(stateChanged(int)), this,
                   SLOT(SelectZenzRightContextSetting(int)));
  for (QCheckBox* option : {zenzFeedbackReuseCheckBox,
                            zenzFeedbackAutoBlockCheckBox,
                            zenzFeedbackMinKeyLengthCheckBox}) {
    QObject::connect(option, &QCheckBox::toggled, this,
                     &ConfigDialog::UpdateZenzFeedbackControls);
  }
  // Align explanations with the checkbox text in the current platform style.
  zenzFeedbackUseLabel->setContentsMargins(0, 4, 0, 0);
  const auto format_hint = [](const QCheckBox* box, QLabel* label) {
    QStyleOptionButton option;
    option.initFrom(box);
    option.text = box->text();
    const QRect contents = box->style()->subElementRect(
        QStyle::SE_CheckBoxContents, &option, box);
    label->setContentsMargins(contents.left(), 0, 0, 0);
    QFont font = label->font();
    if (font.pointSizeF() > 8.5) {
      font.setPointSizeF(font.pointSizeF() - 0.5);
      label->setFont(font);
    }
    // Keep the theme's foreground color, including during a theme change.
    auto* fade = new QGraphicsOpacityEffect(label);
    fade->setOpacity(0.70);
    label->setGraphicsEffect(fade);
  };
  format_hint(zenzFeedbackReuseCheckBox, zenzFeedbackReuseHelpLabel);
  format_hint(zenzFeedbackAutoBlockCheckBox, zenzFeedbackAutoBlockHelpLabel);
  // Only the two reject thresholds belong to auto-block. Short readings
  // also affect reuse, so keep that row aligned with the two parent options.
  const int block_indent = zenzFeedbackAutoBlockHelpLabel->contentsMargins().left();
  zenzFeedbackAutoBlockRejectThresholdLabel->setIndent(block_indent);
  zenzFeedbackAutoBlockMinimumRejectPercentageLabel->setIndent(block_indent);

  QObject::connect(mitsumeRankingCheckBox, &QCheckBox::toggled, this,
                   [this](bool on) {
                     mitsumeModelComboBox->setEnabled(on && !useAutoConversion->isChecked());
                   });
  QObject::connect(useAutoConversion, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectAutoConversionSetting(int)));
  QObject::connect(useDirectCommit, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectDirectCommitSetting(int)));
  QObject::connect(useModeIndicator, SIGNAL(toggled(bool)),
                   modeIndicatorThemeComboBox, SLOT(setEnabled(bool)));
  QObject::connect(historySuggestCheckBox, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectSuggestionSetting(int)));
  QObject::connect(dictionarySuggestCheckBox, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectSuggestionSetting(int)));
  QObject::connect(realtimeConversionCheckBox, SIGNAL(stateChanged(int)), this,
                   SLOT(SelectSuggestionSetting(int)));
  QObject::connect(launchAdministrationDialogButton, SIGNAL(clicked()), this,
                   SLOT(LaunchAdministrationDialog()));
  QObject::connect(setDefaultImeButton, SIGNAL(clicked()), this,
                   SLOT(SetMozkeyAsDefaultIme()));
  QObject::connect(restoreDefaultImeButton, SIGNAL(clicked()), this,
                   SLOT(RestorePreviousDefaultImeSetting()));

  QObject::connect(inputPreeditTextColorButton, SIGNAL(clicked()), this,
                   SLOT(SelectPreeditColor()));
  QObject::connect(inputPreeditBackgroundColorButton, SIGNAL(clicked()), this,
                   SLOT(SelectPreeditColor()));
  QObject::connect(inputPreeditUnderlineColorButton, SIGNAL(clicked()), this,
                   SLOT(SelectPreeditColor()));
  QObject::connect(targetPreeditTextColorButton, SIGNAL(clicked()), this,
                   SLOT(SelectPreeditColor()));
  QObject::connect(targetPreeditBackgroundColorButton, SIGNAL(clicked()), this,
                   SLOT(SelectPreeditColor()));
  QObject::connect(targetPreeditUnderlineColorButton, SIGNAL(clicked()), this,
                   SLOT(SelectPreeditColor()));
  QObject::connect(zenzPreeditTextColorButton, SIGNAL(clicked()), this,
                   SLOT(SelectPreeditColor()));
  QObject::connect(zenzPreeditBackgroundColorButton, SIGNAL(clicked()), this,
                   SLOT(SelectPreeditColor()));
  QObject::connect(zenzPreeditUnderlineColorButton, SIGNAL(clicked()), this,
                   SLOT(SelectPreeditColor()));

  QObject::connect(inputPreeditTextColorCheckBox, SIGNAL(toggled(bool)),
                   inputPreeditTextColorButton, SLOT(setEnabled(bool)));
  QObject::connect(inputPreeditBackgroundColorCheckBox, SIGNAL(toggled(bool)),
                   inputPreeditBackgroundColorButton, SLOT(setEnabled(bool)));
  QObject::connect(inputPreeditUnderlineColorCheckBox, SIGNAL(toggled(bool)),
                   inputPreeditUnderlineColorButton, SLOT(setEnabled(bool)));
  QObject::connect(targetPreeditTextColorCheckBox, SIGNAL(toggled(bool)),
                   targetPreeditTextColorButton, SLOT(setEnabled(bool)));
  QObject::connect(targetPreeditBackgroundColorCheckBox, SIGNAL(toggled(bool)),
                   targetPreeditBackgroundColorButton, SLOT(setEnabled(bool)));
  QObject::connect(targetPreeditUnderlineColorCheckBox, SIGNAL(toggled(bool)),
                   targetPreeditUnderlineColorButton, SLOT(setEnabled(bool)));
  QObject::connect(zenzPreeditTextColorCheckBox, SIGNAL(toggled(bool)),
                   zenzPreeditTextColorButton, SLOT(setEnabled(bool)));
  QObject::connect(zenzPreeditBackgroundColorCheckBox, SIGNAL(toggled(bool)),
                   zenzPreeditBackgroundColorButton, SLOT(setEnabled(bool)));
  QObject::connect(zenzPreeditUnderlineColorCheckBox, SIGNAL(toggled(bool)),
                   zenzPreeditUnderlineColorButton, SLOT(setEnabled(bool)));

  InitializeCandidateRubyFontComboBox(candidateRubyFontComboBox);

  // Event handlers to update 'Apply' button state.
  Connect(findChildren<QCheckBox *>(), SIGNAL(stateChanged(int)), this,
          SLOT(EnableApplyButton()));
  Connect(findChildren<QComboBox *>(), SIGNAL(currentIndexChanged(int)), this,
          SLOT(EnableApplyButton()));
  // The character form delegate creates its combo box only during editing.
  // Recompute the dirty state after the choice reaches the table model.
  connect(characterFormEditor, &QTableWidget::itemChanged, this,
          &ConfigDialog::EnableApplyButton);
  Connect(findChildren<QSpinBox *>(), SIGNAL(valueChanged(int)), this,
          SLOT(EnableApplyButton()));
  Connect(findChildren<QLineEdit *>(), SIGNAL(textEdited(QString)), this,
          SLOT(EnableApplyButton()));
  // 'Apply' button is disabled on launching.
  configDialogButtonBox->button(QDialogButtonBox::Apply)->setEnabled(false);

  // Prevent mouse-wheel and trackpad scrolling from silently changing
  // combo-box and spin-box values anywhere in this dialog.  Install the
  // filter on the application so controls created later by item delegates are
  // covered too.
  if (QCoreApplication *application = QCoreApplication::instance()) {
    application->installEventFilter(this);
  }

  // When clicking these messages, CheckBoxs corresponding
  // to them should be toggled.
  // We cannot use connect/slot as QLabel doesn't define
  // clicked slot by default.
  incognitoModeMessage->installEventFilter(this);

#ifndef _WIN32
  defaultImeButtonsWidget->setVisible(false);
  checkDefaultLine->setVisible(false);
  checkDefaultLabel->setVisible(false);
#endif  // !_WIN32

#ifdef _WIN32
  launchAdministrationDialogButton->setEnabled(true);
  // if the current application is not elevated by UAC,
  // add a shield icon
  if (!mozc::RunLevel::IsElevatedByUAC()) {
    const QIcon &vista_shield_icon =
        QApplication::style()->standardIcon(QStyle::SP_VistaShield);
    launchAdministrationDialogButton->setIcon(vista_shield_icon);
  }

#else   // _WIN32
  launchAdministrationDialogButton->setEnabled(false);
  launchAdministrationDialogButton->setVisible(false);
  administrationLine->setVisible(false);
  administrationLabel->setVisible(false);
  dictionaryPreloadingAndUACLabel->setVisible(false);
#endif  // _WIN32

  GuiUtil::ReplaceWidgetLabels(this);

  Reload();

#ifdef _WIN32
  IMEHotKeyDisabledCheckBox->setChecked(WinUtil::GetIMEHotKeyDisabled());
#else   // _WIN32
  IMEHotKeyDisabledCheckBox->setVisible(false);
#endif  // _WIN32

#if defined(_WIN32) || defined(__APPLE__)
  auto typing_sound = AddTypingSoundControls(inputSupportContentLayout,
      inputSupportScrollAreaWidgetContents, [this] { EnableApplyButton(); });
  typing_sound_reset_ = std::move(typing_sound.reset);
  typing_sound_modified_ = std::move(typing_sound.modified);
  typing_sound_apply_ = std::move(typing_sound.apply);
  typing_sound_discard_ = std::move(typing_sound.discard);
  connect(this, &QDialog::rejected, this, [this] {
    if (typing_sound_discard_) typing_sound_discard_();
  });
#endif  // _WIN32 || __APPLE__

  // QScrollArea does not automatically propagate child minimumSizeHint().
  // Recalculate the two tab widths after translations and platform filtering.
  const auto synchronize_minimum_width = [](QScrollArea* area,
                                            QWidget* contents,
                                            QVBoxLayout* layout) {
    layout->invalidate();
    layout->activate();
    const int content_width = contents->minimumSizeHint().width();
    if (content_width > 0) {
      const int scrollbar_width =
          area->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, area);
      area->setMinimumWidth(content_width + scrollbar_width +
                            2 * area->frameWidth());
    }
  };
  synchronize_minimum_width(inputSupportScrollArea,
                            inputSupportScrollAreaWidgetContents,
                            inputSupportContentLayout);
#if defined(_WIN32) || defined(__APPLE__)
  synchronize_minimum_width(inputAppearanceScrollArea,
                            inputAppearanceScrollAreaWidgetContents,
                            inputAppearanceContentLayout);
#endif  // _WIN32 || __APPLE__
#if defined(__linux__)
  // The .ui file uses a compact cross-platform default. Linux has a larger
  // interactive appearance editor: give it a useful initial viewport while
  // retaining native fonts, DPI scaling, resizability and the visible footer.
  if (const QScreen* screen = QGuiApplication::primaryScreen()) {
    const QRect available = screen->availableGeometry();
    resize(std::min(690, std::max(480, available.width() - 48)),
           std::min(670, std::max(420, available.height() - 72)));
  } else {
    resize(690, 670);
  }
#endif  // __linux__
  RecordCurrentStateAsApplied();
  suppress_apply_button_update_ = false;
  EnableApplyButton();
}

commands::Output::ConfigUpdateResult ConfigDialog::SetConfig(
    const config::Config& config, config::Config* committed) {
  if (!server_config_snapshot_) {
    return commands::Output::CONFIG_UPDATE_UNKNOWN;
  }
  if (!client_->CheckVersionOrRestartServer()) {
    return commands::Output::CONFIG_UPDATE_FAILED;
  }
  return english_dictionary::Save(
      *client_, english_dictionary::Editor::kPreferences,
      *server_config_snapshot_, config, committed);
}

bool ConfigDialog::GetConfig(config::Config *config) {
  if (!client_->CheckVersionOrRestartServer()) {
    LOG(ERROR) << "CheckVersionOrRestartServer failed";
    return false;
  }

  if (!client_->GetConfig(config)) {
    LOG(ERROR) << "GetConfig failed";
    return false;
  }

  return true;
}

void ConfigDialog::Reload() {
  config::Config config;
  if (!GetConfig(&config)) {
    server_config_snapshot_.reset();
    QMessageBox::critical(this, windowTitle(),
                          tr("Failed to get current config values."));
  } else {
    server_config_snapshot_ = config;
  }

  const bool was_suppressed = suppress_apply_button_update_;
  suppress_apply_button_update_ = true;
  ConvertFromProto(config);
  UpdateDependentControls();
  suppress_apply_button_update_ = was_suppressed;
  initial_preedit_method_ = static_cast<int>(config.preedit_method());
  initial_use_keyboard_to_change_preedit_method_ =
      config.use_keyboard_to_change_preedit_method();
  initial_use_mode_indicator_ = config.use_mode_indicator();
  initial_use_mode_indicator_on_focus_ = config.use_mode_indicator_on_focus();
  initial_windows_ime_icon_style_ =
      static_cast<int>(config.windows_ime_icon_style());

  initial_use_custom_preedit_text_color_ =
      config.use_custom_preedit_text_color();
  initial_preedit_text_color_ = config.preedit_text_color();

  initial_use_custom_preedit_background_color_ =
      config.use_custom_preedit_background_color();
  initial_preedit_background_color_ = config.preedit_background_color();

  initial_use_custom_preedit_underline_color_ =
      config.use_custom_preedit_underline_color();
  initial_preedit_underline_color_ = config.preedit_underline_color();

  initial_use_custom_preedit_target_text_color_ =
      config.use_custom_preedit_target_text_color();
  initial_preedit_target_text_color_ = config.preedit_target_text_color();

  initial_use_custom_preedit_target_background_color_ =
      config.use_custom_preedit_target_background_color();
  initial_preedit_target_background_color_ =
      config.preedit_target_background_color();

  initial_use_custom_preedit_target_underline_color_ =
      config.use_custom_preedit_target_underline_color();
  initial_preedit_target_underline_color_ =
      config.preedit_target_underline_color();

  initial_use_custom_zenz_live_correction_text_color_ =
      config.use_custom_zenz_live_correction_text_color();
  initial_zenz_live_correction_text_color_ =
      config.zenz_live_correction_text_color();
  initial_use_custom_zenz_live_correction_background_color_ =
      config.use_custom_zenz_live_correction_background_color();
  initial_zenz_live_correction_background_color_ =
      config.zenz_live_correction_background_color();
  initial_use_custom_zenz_live_correction_underline_color_ =
      config.use_custom_zenz_live_correction_underline_color();
  initial_zenz_live_correction_underline_color_ =
      config.zenz_live_correction_underline_color();
}

#ifdef _WIN32
namespace {
// Forward declarations for Windows TSF profile icon update.  Definitions are
// placed near other local helpers below.
QString TrConfigDialog(const char* source);
bool IsTsfProfileIconCurrent(config::Config::WindowsImeIconStyle style);
bool ApplyTsfProfileIconStyle(config::Config::WindowsImeIconStyle style,
                              bool* refresh_succeeded);
bool RefreshTsfProfileIcon();
}  // namespace
#endif  // _WIN32

bool ConfigDialog::Update() {
  if (zenzDeferredPresentationTimeoutSpinBox->value() < 50) {
    QMessageBox::warning(
        this, windowTitle(),
        tr("AI correction maximum wait must be at least 50 ms."));
    zenzDeferredPresentationTimeoutSpinBox->setFocus();
    zenzDeferredPresentationTimeoutSpinBox->selectAll();
    return false;
  }

  config::Config config;
  ConvertToProto(&config);
#ifdef MOZKEY_NAGAMOCHI_SETTINGS
  if (!session::NagamochiHistory::IsValidReferenceText(
          config.nagamochi_reference_text())) {
    configDialogTabWidget->setCurrentWidget(inputsupport_tab);
    inputSupportScrollArea->ensureWidgetVisible(nagamochiReferenceWidget);
    QString warning =
        tr("The reference text contains unsupported characters or potentially "
           "sensitive information. Edit or clear it before saving.");
    if (!nagamochiReferenceCheckBox->isChecked()) {
      warning += QLatin1Char('\n');
      warning += tr("To edit or clear the text, temporarily turn on "
                    "“Register an example of your preferred spelling”.");
    }
    QMessageBox::warning(this, windowTitle(), warning);
    if (nagamochiReferenceCheckBox->isChecked()) {
      nagamochiReferenceEdit->setFocus();
    } else {
      nagamochiReferenceCheckBox->setFocus();
    }
    return false;
  }
#endif
  if (config.enable_external_dictionary() &&
      config.external_dictionary_paths_size() == 0) {
    QMessageBox::warning(this, windowTitle(),
                         QStringLiteral("変換候補辞書にファイルを追加してください。"));
    return false;
  }

  if (config.session_keymap() == config::Config::CUSTOM &&
      config.custom_keymap_table().empty()) {
    QMessageBox::warning(this, windowTitle(),
                         tr("The current custom keymap table is empty. "
                            "When custom keymap is selected, "
                            "you must customize it."));
    return false;
  }

  // The immutable server snapshot is independent of staged editor state.
  // Compare and save in a single server operation, not two IPC requests.
  config::Config committed;
  const auto result = SetConfig(config, &committed);
  if (result == commands::Output::CONFIG_UPDATE_CONFLICT) {
    QMessageBox::warning(
        this, windowTitle(),
        QStringLiteral("編集中に Mozkey の設定が更新されました。"
                       "\n変更内容の上書きを防ぐため、設定画面を開き直してください。"));
    return false;
  }
  if (result == commands::Output::CONFIG_UPDATE_UNKNOWN) {
    server_config_snapshot_.reset();
    QMessageBox::warning(
        this, windowTitle(),
        QStringLiteral("現在の設定または保存結果を確認できませんでした。"
                       "\n設定画面を開き直し、現在の設定を確認してください。"));
    return false;
  }
  if (result != commands::Output::CONFIG_UPDATE_SUCCESS) {
    QMessageBox::critical(this, windowTitle(), tr("Failed to update config"));
    return false;
  }

  // Always adopt the exact server snapshot. Rebuild controls only if the
  // server actually corrected values, not for metadata or zero verbose level.
  const bool refresh_display =
      config::ConfigHandler::RequiresDisplayRefresh(config, committed);
  server_config_snapshot_ = committed;
  base_config_ = committed;
  config = std::move(committed);
  if (refresh_display) {
    const bool was_suppressed = suppress_apply_button_update_;
    suppress_apply_button_update_ = true;
#ifdef __APPLE__
    // ConvertFromProto also reads the login item, which is not part of Config.
    const bool requested_startup = startupCheckBox->isChecked();
#endif  // __APPLE__
    ConvertFromProto(config);
    UpdateDependentControls();
#ifdef __APPLE__
    startupCheckBox->setChecked(requested_startup);
#endif  // __APPLE__
    suppress_apply_button_update_ = was_suppressed;
  }

  const bool preedit_setting_changed =
      (initial_preedit_method_ != static_cast<int>(config.preedit_method())) ||
      (initial_use_keyboard_to_change_preedit_method_ !=
       config.use_keyboard_to_change_preedit_method());

  const bool use_mode_indicator_changed =
      (initial_use_mode_indicator_ != config.use_mode_indicator()) ||
      (initial_use_mode_indicator_on_focus_ !=
       config.use_mode_indicator_on_focus());

#ifdef _WIN32
  const bool windows_ime_icon_style_changed =
      (initial_windows_ime_icon_style_ !=
       static_cast<int>(config.windows_ime_icon_style()));
  const bool windows_ime_icon_registry_mismatch =
      !IsTsfProfileIconCurrent(config.windows_ime_icon_style());
#endif  // _WIN32

  const bool preedit_display_color_changed =
      initial_use_custom_preedit_text_color_ !=
          config.use_custom_preedit_text_color() ||
      initial_preedit_text_color_ != config.preedit_text_color() ||
      initial_use_custom_preedit_background_color_ !=
          config.use_custom_preedit_background_color() ||
      initial_preedit_background_color_ !=
          config.preedit_background_color() ||
      initial_use_custom_preedit_underline_color_ !=
          config.use_custom_preedit_underline_color() ||
      initial_preedit_underline_color_ !=
          config.preedit_underline_color() ||
      initial_use_custom_preedit_target_text_color_ !=
          config.use_custom_preedit_target_text_color() ||
      initial_preedit_target_text_color_ !=
          config.preedit_target_text_color() ||
      initial_use_custom_preedit_target_background_color_ !=
          config.use_custom_preedit_target_background_color() ||
      initial_preedit_target_background_color_ !=
          config.preedit_target_background_color() ||
      initial_use_custom_preedit_target_underline_color_ !=
          config.use_custom_preedit_target_underline_color() ||
      initial_preedit_target_underline_color_ !=
          config.preedit_target_underline_color() ||
      initial_use_custom_zenz_live_correction_text_color_ !=
          config.use_custom_zenz_live_correction_text_color() ||
      initial_zenz_live_correction_text_color_ !=
          config.zenz_live_correction_text_color() ||
      initial_use_custom_zenz_live_correction_background_color_ !=
          config.use_custom_zenz_live_correction_background_color() ||
      initial_zenz_live_correction_background_color_ !=
          config.zenz_live_correction_background_color() ||
      initial_use_custom_zenz_live_correction_underline_color_ !=
          config.use_custom_zenz_live_correction_underline_color() ||
      initial_zenz_live_correction_underline_color_ !=
          config.zenz_live_correction_underline_color();

#if defined(_WIN32)
  if (preedit_setting_changed) {
    QMessageBox::information(this, windowTitle(),
                             tr("Romaji/Kana setting is enabled from"
                                " new applications."));
    initial_preedit_method_ = static_cast<int>(config.preedit_method());
    initial_use_keyboard_to_change_preedit_method_ =
        config.use_keyboard_to_change_preedit_method();
  }
#endif  // _WIN32

#ifdef _WIN32
  if (use_mode_indicator_changed) {
    QMessageBox::information(this, windowTitle(),
                             tr("Input mode indicator setting is enabled from"
                                " new applications."));
    initial_use_mode_indicator_ = config.use_mode_indicator();
    initial_use_mode_indicator_on_focus_ = config.use_mode_indicator_on_focus();
  }

#ifdef _WIN32
  if (windows_ime_icon_style_changed || windows_ime_icon_registry_mismatch) {
    const bool update_succeeded = ApplyTsfProfileIconStyle(
        config.windows_ime_icon_style(), nullptr);

    QMessageBox::information(
        this, windowTitle(),
        update_succeeded
            ? TrConfigDialog(
                  "IME icon setting has been applied to Windows. "
                  "The taskbar and IME list icons may not update immediately. "
                  "If they do not update, restart Windows.")
            : TrConfigDialog("IME icon setting has been saved, but it could not be "
                             "applied to Windows. If you canceled administrator approval, "
                             "click Apply again."));
    initial_windows_ime_icon_style_ =
        static_cast<int>(config.windows_ime_icon_style());
  }
#endif  // _WIN32

  if (preedit_display_color_changed) {
    NotifyDisplayAttributeUpdate();

    initial_use_custom_preedit_text_color_ =
        config.use_custom_preedit_text_color();
    initial_preedit_text_color_ = config.preedit_text_color();

    initial_use_custom_preedit_background_color_ =
        config.use_custom_preedit_background_color();
    initial_preedit_background_color_ = config.preedit_background_color();

    initial_use_custom_preedit_underline_color_ =
        config.use_custom_preedit_underline_color();
    initial_preedit_underline_color_ = config.preedit_underline_color();

    initial_use_custom_preedit_target_text_color_ =
        config.use_custom_preedit_target_text_color();
    initial_preedit_target_text_color_ = config.preedit_target_text_color();

    initial_use_custom_preedit_target_background_color_ =
        config.use_custom_preedit_target_background_color();
    initial_preedit_target_background_color_ =
        config.preedit_target_background_color();

    initial_use_custom_preedit_target_underline_color_ =
        config.use_custom_preedit_target_underline_color();
    initial_preedit_target_underline_color_ =
        config.preedit_target_underline_color();

    initial_use_custom_zenz_live_correction_text_color_ =
        config.use_custom_zenz_live_correction_text_color();
    initial_zenz_live_correction_text_color_ =
        config.zenz_live_correction_text_color();
    initial_use_custom_zenz_live_correction_background_color_ =
        config.use_custom_zenz_live_correction_background_color();
    initial_zenz_live_correction_background_color_ =
        config.zenz_live_correction_background_color();
    initial_use_custom_zenz_live_correction_underline_color_ =
        config.use_custom_zenz_live_correction_underline_color();
    initial_zenz_live_correction_underline_color_ =
        config.zenz_live_correction_underline_color();
  }
#endif  // _WIN32

#ifdef _WIN32
  // SetIMEHotKeyDisabled already checks the current registry value.
  if (!WinUtil::SetIMEHotKeyDisabled(IMEHotKeyDisabledCheckBox->isChecked())) {
    LOG(ERROR) << "Failed to update IME HotKey status";
    // Config is already committed. Keep the OS operation retryable without
    // treating the committed config as pending edits.
    ConvertToProto(&last_applied_config_);
    initial_ime_hot_key_disabled_ = WinUtil::GetIMEHotKeyDisabled();
    EnableApplyButton();
    QMessageBox::warning(
        this, windowTitle(),
        QStringLiteral("設定は保存されましたが、Windows の IME ホットキー設定を"
                       "反映できませんでした。\nもう一度適用してください。"));
    return false;
  }
#endif  // _WIN32

#ifdef __APPLE__
  if (startupCheckBox->isChecked()) {
    if (!MacUtil::CheckPrelauncherLoginItemStatus()) {
      MacUtil::AddPrelauncherLoginItem();
    }
  } else {
    if (MacUtil::CheckPrelauncherLoginItemStatus()) {
      MacUtil::RemovePrelauncherLoginItem();
    }
  }
#endif  // __APPLE__

  RecordCurrentStateAsApplied();
#if defined(_WIN32) || defined(__APPLE__)
  // Conversion config has committed. A failed sound save must stay retryable;
  // do not close the dialog or mark its draft applied.
  if (typing_sound_apply_ && !typing_sound_apply_()) {
    EnableApplyButton();
    return false;
  }
#endif  // _WIN32 || __APPLE__
  EnableApplyButton();

  return true;
}

#define SET_COMBOBOX(combobox, enumname, field)                    \
  do {                                                             \
    (combobox)->setCurrentIndex(static_cast<int>(config.field())); \
  } while (0)

#define SET_CHECKBOX(checkbox, field)       \
  do {                                      \
    (checkbox)->setChecked(config.field()); \
  } while (0)

#define GET_COMBOBOX(combobox, enumname, field)                              \
  do {                                                                       \
    config->set_##field(                                                     \
        static_cast<config::Config_##enumname>((combobox)->currentIndex())); \
  } while (0)

#define GET_CHECKBOX(checkbox, field)             \
  do {                                            \
    config->set_##field((checkbox)->isChecked()); \
  } while (0)

namespace {

static constexpr int kPreeditMethodSize = 2;

constexpr uint32_t kDefaultPendingRomanDimnessPercent = 85;
constexpr uint32_t kMinPendingRomanDimnessPercent = 0;
constexpr uint32_t kMaxPendingRomanDimnessPercent = 100;

constexpr uint32_t kDefaultLiveConversionMinKeyLength = 2;
constexpr uint32_t kMinLiveConversionMinKeyLength = 1;
constexpr uint32_t kMaxLiveConversionMinKeyLength = 20;
constexpr uint32_t kDefaultZenzLiveCorrectionDelayMsec = 700;
constexpr uint32_t kMaxZenzLiveCorrectionDelayMsec = 5000;
constexpr uint32_t kMinZenzDeferredPresentationTimeoutMsec = 50;
constexpr uint32_t kMaxZenzDeferredPresentationTimeoutMsec = 3000;
constexpr uint32_t kDefaultZenzLiveCorrectionMinKeyLength = 2;
constexpr uint32_t kMinZenzLiveCorrectionMinKeyLength = 2;
constexpr uint32_t kMaxZenzLiveCorrectionMinKeyLength = 20;
constexpr uint32_t kDefaultZenzAutoBlockMinimumRejectCount = 1;
constexpr uint32_t kMinZenzAutoBlockMinimumRejectCount = 1;
constexpr uint32_t kMaxZenzAutoBlockMinimumRejectCount = 999;
constexpr uint32_t kDefaultZenzAutoBlockMinimumRejectPercentage = 50;
constexpr uint32_t kMinZenzAutoBlockMinimumRejectPercentage = 1;
constexpr uint32_t kMaxZenzAutoBlockMinimumRejectPercentage = 100;

constexpr uint32_t kDefaultInputPreeditTextColor = 0xff5000;
constexpr uint32_t kDefaultInputPreeditBackgroundColor = 0xffffcc;

constexpr uint32_t kDefaultTargetPreeditTextColor = 0x000000;
constexpr uint32_t kDefaultTargetPreeditBackgroundColor = 0xddeeff;

constexpr uint32_t kDefaultZenzPreeditTextColor = 0x000000;
constexpr uint32_t kDefaultZenzPreeditBackgroundColor = 0xddeeff;
#if !defined(__linux__) || defined(__ANDROID__)
constexpr uint32_t kDefaultInputPreeditUnderlineColor = 0x30dcc8;
constexpr uint32_t kDefaultTargetPreeditUnderlineColor = 0xc1a5ab;
constexpr uint32_t kDefaultZenzPreeditUnderlineColor = 0xc4dc6c;
#endif

const config::Config::WindowsModeIndicatorCustomStyle&
GetDefaultModeIndicatorCustomStyle() {
  static const config::Config::WindowsModeIndicatorCustomStyle style;
  return style;
}

// BalloonImage uses a direct 2-D Gaussian convolution. Keep the custom
// indicator blur range close to its 4 px default to avoid disproportionate
// redraw cost, especially on high-DPI displays.
constexpr int kMaxModeIndicatorShadowBlur = 6;

constexpr int kDefaultRendererFontWeight = 400;
constexpr int kMinRendererFontWeight = 100;
constexpr int kMaxRendererFontWeight = 900;
constexpr int kRendererFontWeightStep = 100;

QColor RgbHexToQColor(const uint32_t rgb) {
  return QColor((rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff);
}

uint32_t QColorToRgbHex(const QColor &color) {
  return (static_cast<uint32_t>(color.red()) << 16) |
         (static_cast<uint32_t>(color.green()) << 8) |
         static_cast<uint32_t>(color.blue());
}

QString RgbHexText(const uint32_t rgb) {
  return QString("#%1").arg(rgb, 6, 16, QLatin1Char('0')).toUpper();
}

void SetColorButton(QPushButton *button, const uint32_t rgb) {
  if (button == nullptr) {
    return;
  }

  const QString background = RgbHexText(rgb);

  const int r = static_cast<int>((rgb >> 16) & 0xff);
  const int g = static_cast<int>((rgb >> 8) & 0xff);
  const int b = static_cast<int>(rgb & 0xff);
  const int luminance = (r * 299 + g * 587 + b * 114) / 1000;
  const QString foreground =
      luminance < 128 ? QStringLiteral("#ffffff") : QStringLiteral("#000000");

  button->setProperty("rgb", rgb);
  button->setText(background);
  button->setStyleSheet(
      QString("background-color: %1; color: %2;")
          .arg(background, foreground));
}

uint32_t GetColorButtonRgb(const QPushButton *button,
                           const uint32_t default_rgb) {
  if (button == nullptr) {
    return default_rgb;
  }

  const QVariant value = button->property("rgb");
  if (!value.isValid()) {
    return default_rgb;
  }

  return value.toUInt();
}

using renderer::candidate_appearance::CandidateWindowPaletteDefaults;
using renderer::candidate_appearance::kLightCandidatePalette;
using renderer::candidate_appearance::kDarkCandidatePalette;

struct RubyWindowPaletteDefaults {
  uint32_t background_color;
  uint32_t text_color;
  uint32_t border_color;
};

constexpr RubyWindowPaletteDefaults kLightRubyPalette = {
    0xffffff, 0x000000, 0x969696};
constexpr RubyWindowPaletteDefaults kDarkRubyPalette = {
    0x181b20, 0xe6edf3, 0x323840};

constexpr const char* kCandidatePaletteButtonNames[] = {
    "BackgroundColorButton", "TextColorButton", "SelectedBackgroundColorButton",
    "SelectedBorderColorButton", "BorderColorButton", "ShortcutTextColorButton",
    "ShortcutBackgroundColorButton", "DescriptionTextColorButton",
    "FooterTextColorButton", "FooterBackgroundColorButton",
    "FooterBorderColorButton", "ScrollbarBackgroundColorButton",
    "ScrollbarIndicatorColorButton"};

constexpr const char* kRubyPaletteButtonNames[] = {
    "BackgroundColorButton", "TextColorButton", "BorderColorButton"};

QComboBox* FindComboBox(const QObject* parent, const char* name) {
  return parent->findChild<QComboBox*>(QString::fromLatin1(name));
}

QSpinBox* FindSpinBox(const QObject* parent, const char* name) {
  return parent->findChild<QSpinBox*>(QString::fromLatin1(name));
}

QString TrConfigDialog(const char* source) {
  return QCoreApplication::translate("ConfigDialog", source);
}

int NormalizeRendererFontWeight(uint32_t weight) {
  const uint32_t clamped_weight =
      std::clamp(weight, static_cast<uint32_t>(kMinRendererFontWeight),
                 static_cast<uint32_t>(kMaxRendererFontWeight));
  const int clamped = static_cast<int>(clamped_weight);
  return ((clamped + kRendererFontWeightStep / 2) /
          kRendererFontWeightStep) *
         kRendererFontWeightStep;
}

void InitializeRendererFontWeightComboBox(QComboBox* combo) {
  if (combo == nullptr) {
    return;
  }
  combo->addItem(TrConfigDialog("Thin (100)"), 100);
  combo->addItem(TrConfigDialog("Extra Light (200)"), 200);
  combo->addItem(TrConfigDialog("Light (300)"), 300);
  combo->addItem(TrConfigDialog("Regular (400)"), 400);
  combo->addItem(TrConfigDialog("Medium (500)"), 500);
  combo->addItem(TrConfigDialog("SemiBold (600)"), 600);
  combo->addItem(TrConfigDialog("Bold (700)"), 700);
  combo->addItem(TrConfigDialog("Extra Bold (800)"), 800);
  combo->addItem(TrConfigDialog("Black (900)"), 900);
  const int default_index = combo->findData(kDefaultRendererFontWeight);
  combo->setCurrentIndex(default_index >= 0 ? default_index : 0);
}

QPushButton* FindButton(const QObject* parent, const QString& name) {
  return parent->findChild<QPushButton*>(name);
}

void SetComboCurrentData(QComboBox* combo, int value) {
  if (combo == nullptr) {
    return;
  }
  const int index = combo->findData(value);
  combo->setCurrentIndex(index >= 0 ? index : 0);
}

int GetComboCurrentData(const QComboBox* combo, int default_value) {
  if (combo == nullptr) {
    return default_value;
  }
  const QVariant data = combo->currentData();
  return data.isValid() ? data.toInt() : default_value;
}

#if defined(_WIN32) || defined(__APPLE__)
using CandidatePresentation = config::Config::CandidatePresentation;

CandidatePresentation ReadCandidatePresentation(const QObject* parent,
                                                const QString& prefix) {
  namespace appearance = renderer::candidate_appearance;
  CandidatePresentation result;
  if (const auto* mode = parent->findChild<QComboBox*>(prefix + "PagingComboBox")) {
    if (mode->currentData().toBool()) result.set_fixed_pages(true);
  }
  if (const auto* margin = parent->findChild<QSpinBox*>(prefix + "ScrollMarginSpinBox")) {
    const uint32_t rows = static_cast<uint32_t>(margin->value());
    if (rows != CandidatePresentation::default_instance().scroll_margin()) {
      result.set_scroll_margin(rows);
    }
  }
  if (const auto* spin = parent->findChild<QSpinBox*>(prefix + "SpacingAdjustmentSpinBox")) {
    const int value = appearance::ClampSpacingAdjustment(spin->value());
    if (value != 0) result.set_spacing_adjustment(value);
  }
  const auto mode = appearance::NormalizeSelectionMode(GetComboCurrentData(
      parent->findChild<QComboBox*>(prefix + "SelectionStyleComboBox"), 0));
  if (mode != appearance::SelectionMode::kAccent) {
    result.set_selection_style(static_cast<CandidatePresentation::SelectionStyle>(mode));
  }
  // A legacy absent color is initialized from the existing selected-border
  // chip when loading. In custom mode all 14 displayed colors are saved.
  // Outside custom mode retain a stored color without applying it.
  const auto* button = FindButton(parent, prefix + "SelectionColorButton");
  const bool custom = GetComboCurrentData(
      parent->findChild<QComboBox*>(prefix + "ColorThemeComboBox"),
      config::Config::RENDERER_WINDOW_COLOR_AUTO) ==
      config::Config::RENDERER_WINDOW_COLOR_CUSTOM;
  if (button && (custom || button->property("selectionColorExplicit").toBool())) {
    result.set_selection_color(GetColorButtonRgb(
        button, appearance::kDefaultCustomSelectionColor) & 0xffffff);
  }
  return result;
}

void UpdateCandidatePresentationControls(QObject* parent, const QString& prefix) {
  namespace appearance = renderer::candidate_appearance;
  const auto mode = appearance::NormalizeSelectionMode(GetComboCurrentData(
      parent->findChild<QComboBox*>(prefix + "SelectionStyleComboBox"), 0));
  const bool decorated = mode != appearance::SelectionMode::kBackground;
  if (auto* label = parent->findChild<QLabel*>(prefix + "SelectionColorLabel")) {
    label->setText(mode == appearance::SelectionMode::kAccent
                       ? StatusUiText("Accent color", "アクセントの色")
                   : mode == appearance::SelectionMode::kOutline
                       ? StatusUiText("Selection outline color", "選択枠の色")
                       : StatusUiText("Selection decoration color", "選択装飾の色"));
    label->setEnabled(decorated);
  }
  if (auto* button = FindButton(parent, prefix + "SelectionColorButton")) {
    button->setEnabled(decorated);
  }
}

void LoadCandidatePresentation(QObject* parent, const QString& prefix,
                               const CandidatePresentation& options) {
  namespace appearance = renderer::candidate_appearance;
  SetComboCurrentData(parent->findChild<QComboBox*>(prefix + "PagingComboBox"),
                      options.fixed_pages() ? 1 : 0);
  if (auto* margin = parent->findChild<QSpinBox*>(prefix + "ScrollMarginSpinBox")) {
    margin->setValue(std::min<uint32_t>(options.scroll_margin(), 4));
  }
  if (auto* spin = parent->findChild<QSpinBox*>(prefix + "SpacingAdjustmentSpinBox")) {
    spin->setValue(appearance::ClampSpacingAdjustment(options.spacing_adjustment()));
  }
  SetComboCurrentData(parent->findChild<QComboBox*>(prefix + "SelectionStyleComboBox"),
      static_cast<int>(appearance::NormalizeSelectionMode(options.selection_style())));
  // Load after the 13 ordinary palette chips so legacy unset colors use the
  // same preferred RGB as C3, not an unrelated hard-coded color.
  if (auto* button = FindButton(parent, prefix + "SelectionColorButton")) {
    SetColorButton(button, options.has_selection_color()
        ? options.selection_color() & 0xffffff
        : GetColorButtonRgb(FindButton(parent, prefix + "SelectedBorderColorButton"),
                            kLightCandidatePalette.selected_border_color));
    const bool custom = GetComboCurrentData(
        parent->findChild<QComboBox*>(prefix + "ColorThemeComboBox"),
        config::Config::RENDERER_WINDOW_COLOR_AUTO) ==
        config::Config::RENDERER_WINDOW_COLOR_CUSTOM;
    button->setProperty("selectionColorExplicit",
                        options.has_selection_color() || custom);
  }
  UpdateCandidatePresentationControls(parent, prefix);
}

// Preserve unknown nested fields from a newer release when editing known
// controls. Defaults need not create a new submessage in an existing config.
void SaveCandidatePresentation(const CandidatePresentation& pending,
                               CandidatePresentation* output) {
  output->clear_spacing_adjustment();
  output->clear_selection_style();
  output->clear_selection_color();
  output->clear_fixed_pages();
  output->clear_scroll_margin();
  output->MergeFrom(pending);
}
#endif  // _WIN32 || __APPLE__

void SetCandidatePaletteButtons(QObject* parent, const QString& prefix,
                                const CandidateWindowPaletteDefaults& palette) {
  const uint32_t values[] = {
      palette.background_color,
      palette.text_color,
      palette.selected_background_color,
      palette.selected_border_color,
      palette.border_color,
      palette.shortcut_text_color,
      palette.shortcut_background_color,
      palette.description_text_color,
      palette.footer_text_color,
      palette.footer_background_color,
      palette.footer_border_color,
      palette.scrollbar_background_color,
      palette.scrollbar_indicator_color,
  };
  for (size_t i = 0; i < std::size(kCandidatePaletteButtonNames); ++i) {
    SetColorButton(FindButton(parent, prefix + kCandidatePaletteButtonNames[i]),
                   values[i]);
  }
}

CandidateWindowPaletteDefaults GetCandidatePaletteButtons(
    const QObject* parent, const QString& prefix,
    const CandidateWindowPaletteDefaults& defaults) {
  CandidateWindowPaletteDefaults palette = defaults;
  uint32_t* values[] = {
      &palette.background_color,
      &palette.text_color,
      &palette.selected_background_color,
      &palette.selected_border_color,
      &palette.border_color,
      &palette.shortcut_text_color,
      &palette.shortcut_background_color,
      &palette.description_text_color,
      &palette.footer_text_color,
      &palette.footer_background_color,
      &palette.footer_border_color,
      &palette.scrollbar_background_color,
      &palette.scrollbar_indicator_color,
  };
  for (size_t i = 0; i < std::size(kCandidatePaletteButtonNames); ++i) {
    *values[i] = GetColorButtonRgb(
        FindButton(parent, prefix + kCandidatePaletteButtonNames[i]),
        *values[i]);
  }
  return palette;
}

#if !defined(_WIN32) && !defined(__APPLE__)
// Preserve optional palette field presence when Linux controls have not
// actually changed any of the 13 stored colors.  A default-only read must not
// create a new message in base_config_ on an unrelated Apply operation.
bool CandidatePaletteMatchesProto(
    const CandidateWindowPaletteDefaults& colors,
    const config::Config::CandidateWindowColorPalette& proto) {
  return colors.background_color == proto.background_color() &&
         colors.text_color == proto.text_color() &&
         colors.selected_background_color == proto.selected_background_color() &&
         colors.selected_border_color == proto.selected_border_color() &&
         colors.border_color == proto.border_color() &&
         colors.shortcut_text_color == proto.shortcut_text_color() &&
         colors.shortcut_background_color == proto.shortcut_background_color() &&
         colors.description_text_color == proto.description_text_color() &&
         colors.footer_text_color == proto.footer_text_color() &&
         colors.footer_background_color == proto.footer_background_color() &&
         colors.footer_border_color == proto.footer_border_color() &&
         colors.scrollbar_background_color == proto.scrollbar_background_color() &&
         colors.scrollbar_indicator_color == proto.scrollbar_indicator_color();
}
#endif  // !defined(_WIN32) && !defined(__APPLE__)

void SetRubyPaletteButtons(QObject* parent, const QString& prefix,
                           const RubyWindowPaletteDefaults& palette) {
  const uint32_t values[] = {palette.background_color, palette.text_color,
                             palette.border_color};
  for (size_t i = 0; i < std::size(kRubyPaletteButtonNames); ++i) {
    SetColorButton(FindButton(parent, prefix + kRubyPaletteButtonNames[i]),
                   values[i]);
  }
}

RubyWindowPaletteDefaults GetRubyPaletteButtons(
    const QObject* parent, const QString& prefix,
    const RubyWindowPaletteDefaults& defaults) {
  RubyWindowPaletteDefaults palette = defaults;
  uint32_t* values[] = {&palette.background_color, &palette.text_color,
                        &palette.border_color};
  for (size_t i = 0; i < std::size(kRubyPaletteButtonNames); ++i) {
    *values[i] = GetColorButtonRgb(
        FindButton(parent, prefix + kRubyPaletteButtonNames[i]), *values[i]);
  }
  return palette;
}

#if defined(_WIN32) || defined(__APPLE__)
void SetSelectionPaletteButton(QObject* parent, const QString& prefix,
                               uint32_t rgb) {
  if (auto* button = FindButton(parent, prefix + "SelectionColorButton")) {
    SetColorButton(button, rgb & 0xffffff);
    button->setProperty("selectionColorExplicit", true);
  }
}
#endif  // _WIN32 || __APPLE__

#if defined(_WIN32) || defined(__APPLE__)
constexpr int kCustomPalettePreset = -1;
constexpr int kThemePalettePreset = -2;

void RefreshColorPresetPicker(QObject* parent, const QString& prefix) {
  namespace appearance = renderer::candidate_appearance;
  auto* picker = parent->findChild<QComboBox*>(prefix + "ColorPresetPicker");
  if (!picker) return;
  const bool custom = GetComboCurrentData(
      parent->findChild<QComboBox*>(prefix + "ColorThemeComboBox"),
      config::Config::RENDERER_WINDOW_COLOR_AUTO) ==
      config::Config::RENDERER_WINDOW_COLOR_CUSTOM;
  int matching = kThemePalettePreset;
  if (custom) {
    if (prefix == QStringLiteral("rubyWindow")) {
      const auto colors = GetRubyPaletteButtons(parent, prefix, kLightRubyPalette);
      matching = appearance::FindRubyColorPreset(
          colors.background_color, colors.text_color, colors.border_color);
    } else {
      const auto colors = GetCandidatePaletteButtons(parent, prefix, kLightCandidatePalette);
      matching = appearance::FindCandidateColorPreset(colors, GetColorButtonRgb(
          FindButton(parent, prefix + "SelectionColorButton"), colors.selected_border_color));
    }
  }
  const QSignalBlocker blocker(picker);
  SetComboCurrentData(picker, matching);
}
#endif  // _WIN32 || __APPLE__

void SetCandidatePaletteButtonsFromProto(
    QObject* parent, const QString& prefix,
    const config::Config::CandidateWindowColorPalette& proto) {
  SetCandidatePaletteButtons(
      parent, prefix,
      {proto.background_color(), proto.text_color(),
       proto.selected_background_color(), proto.selected_border_color(),
       proto.border_color(), proto.shortcut_text_color(),
       proto.shortcut_background_color(), proto.description_text_color(),
       proto.footer_text_color(), proto.footer_background_color(),
       proto.footer_border_color(), proto.scrollbar_background_color(),
       proto.scrollbar_indicator_color()});
}

void SetRubyPaletteButtonsFromProto(
    QObject* parent, const QString& prefix,
    const config::Config::RubyWindowColorPalette& proto) {
  SetRubyPaletteButtons(parent, prefix,
                        {proto.background_color(), proto.text_color(),
                         proto.border_color()});
}

void SaveCandidatePaletteToProto(
    const QObject* parent, const QString& prefix,
    config::Config::CandidateWindowColorPalette* proto) {
  const CandidateWindowPaletteDefaults palette =
      GetCandidatePaletteButtons(parent, prefix, kLightCandidatePalette);
  proto->set_background_color(palette.background_color);
  proto->set_text_color(palette.text_color);
  proto->set_selected_background_color(palette.selected_background_color);
  proto->set_selected_border_color(palette.selected_border_color);
  proto->set_border_color(palette.border_color);
  proto->set_shortcut_text_color(palette.shortcut_text_color);
  proto->set_shortcut_background_color(palette.shortcut_background_color);
  proto->set_description_text_color(palette.description_text_color);
  proto->set_footer_text_color(palette.footer_text_color);
  proto->set_footer_background_color(palette.footer_background_color);
  proto->set_footer_border_color(palette.footer_border_color);
  proto->set_scrollbar_background_color(palette.scrollbar_background_color);
  proto->set_scrollbar_indicator_color(palette.scrollbar_indicator_color);
}

void SaveRubyPaletteToProto(const QObject* parent, const QString& prefix,
                            config::Config::RubyWindowColorPalette* proto) {
  const RubyWindowPaletteDefaults palette =
      GetRubyPaletteButtons(parent, prefix, kLightRubyPalette);
  proto->set_background_color(palette.background_color);
  proto->set_text_color(palette.text_color);
  proto->set_border_color(palette.border_color);
}

QString ToQString(absl::string_view s) {
  return QString::fromUtf8(s.data(), static_cast<int>(s.size()));
}

// The legacy master switch gates both preferences. A disabled master may
// still have a stored auto-block preference that was never active.
bool ReuseAcceptedCorrections(const config::Config& config) {
  return config.use_zenz_feedback_reuse() &&
         config.use_zenz_feedback_promotion();
}

bool AutoBlockRejectedCorrections(const config::Config& config) {
  return config.use_zenz_feedback_reuse() &&
         config.use_zenz_auto_block_rejected_correction();
}

QString FeedbackReasonLabel(absl::string_view reason) {
  if (reason == "feedback_preferred") {
    return StatusUiText("Preferred", "優先スコアあり");
  }
  if (reason == "feedback_hard_rejected") {
    return StatusUiText("Manually blocked", "手動ブロック中");
  }
  if (reason == "feedback_auto_blocked") {
    return StatusUiText("Auto-blocked", "自動ブロック中");
  }
  if (reason == "feedback_reject_count_dominant") {
    return StatusUiText("More rejections", "却下数優勢");
  }
  if (reason == "feedback_rejected" || reason == "feedback_downgraded") {
    return StatusUiText("Downranked", "却下スコアあり");
  }
  return StatusUiText("Neutral", "中立");
}

void SetTableItem(QTableWidget* table,
                  int row,
                  int column,
                  const QString& text) {
  QTableWidgetItem* item = new QTableWidgetItem(text);
  item->setFlags(item->flags() & ~Qt::ItemIsEditable);
  table->setItem(row, column, item);
}

void ShowJapaneseInformation(QWidget* parent,
                             const QString& title,
                             const QString& text) {
  QMessageBox message_box(parent);
  message_box.setWindowTitle(title);
  message_box.setIcon(QMessageBox::Information);
  message_box.setText(text);

  QPushButton* ok_button =
      message_box.addButton(QString::fromUtf8("OK"),
                            QMessageBox::AcceptRole);
  message_box.setDefaultButton(ok_button);
  message_box.exec();
}

void ShowJapaneseLongInformation(QWidget* parent,
                                 const QString& title,
                                 const QString& text) {
  QDialog dialog(parent);
  dialog.setWindowTitle(title);
  dialog.setModal(true);

  QVBoxLayout* root_layout = new QVBoxLayout(&dialog);

  QPlainTextEdit* text_view = new QPlainTextEdit(&dialog);
  text_view->setPlainText(text);
  text_view->setReadOnly(true);
  text_view->setFrameShape(QFrame::NoFrame);
  text_view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  text_view->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  text_view->setLineWrapMode(QPlainTextEdit::WidgetWidth);
  root_layout->addWidget(text_view, 1);

  QDialogButtonBox* button_box =
      new QDialogButtonBox(QDialogButtonBox::Ok, &dialog);
  if (QPushButton* ok_button = button_box->button(QDialogButtonBox::Ok)) {
    ok_button->setText(QString::fromUtf8("OK"));
    ok_button->setDefault(true);
  }
  QObject::connect(button_box, &QDialogButtonBox::accepted,
                   &dialog, &QDialog::accept);
  root_layout->addWidget(button_box);

  int dialog_width = 960;
  int dialog_height = 720;
  QScreen* screen = parent != nullptr ? parent->screen() : nullptr;
  if (screen != nullptr) {
    const QRect available = screen->availableGeometry();
    constexpr int kScreenMargin = 64;
    dialog_width = std::min(
        dialog_width, std::max(1, available.width() - kScreenMargin));
    dialog_height = std::min(
        dialog_height, std::max(1, available.height() - kScreenMargin));
    dialog.setMaximumSize(
        std::max(1, available.width() - kScreenMargin),
        std::max(1, available.height() - kScreenMargin));
  }

  dialog.resize(dialog_width, dialog_height);
  if (screen != nullptr) {
    const QRect available = screen->availableGeometry();
    dialog.move(
        available.left() + (available.width() - dialog.width()) / 2,
        available.top() + (available.height() - dialog.height()) / 2);
  }
  dialog.exec();
}

void ShowJapaneseCritical(QWidget* parent,
                          const QString& title,
                          const QString& text) {
  QMessageBox message_box(parent);
  message_box.setWindowTitle(title);
  message_box.setIcon(QMessageBox::Critical);
  message_box.setText(text);

  QPushButton* ok_button =
      message_box.addButton(QString::fromUtf8("OK"),
                            QMessageBox::AcceptRole);
  message_box.setDefaultButton(ok_button);
  message_box.exec();
}

#ifdef _WIN32
int RunPowerShellScript(const std::wstring& script) {
  const std::wstring parameters =
      L"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -Command \"" +
      script + L"\"";

  SHELLEXECUTEINFOW execute_info = {};
  execute_info.cbSize = sizeof(execute_info);
  execute_info.fMask = SEE_MASK_NOCLOSEPROCESS;
  execute_info.lpVerb = L"open";
  execute_info.lpFile = L"powershell.exe";
  execute_info.lpParameters = parameters.c_str();
  execute_info.nShow = SW_HIDE;

  if (!::ShellExecuteExW(&execute_info) ||
      execute_info.hProcess == nullptr) {
    return -1;
  }

  ::WaitForSingleObject(execute_info.hProcess, INFINITE);

  DWORD exit_code = 1;
  if (!::GetExitCodeProcess(execute_info.hProcess, &exit_code)) {
    ::CloseHandle(execute_info.hProcess);
    return -1;
  }

  ::CloseHandle(execute_info.hProcess);
  return static_cast<int>(exit_code);
}

std::wstring BuildSetDefaultImeScript(const std::wstring& mozkey_input_tip) {
  return std::wstring(
             L"$ErrorActionPreference='Stop';"
             L"$path='HKCU:\\Software\\Mozkey\\DefaultImeOverrideBackup';"

             // Read the current Windows default input method override.
             L"$current=Get-WinDefaultInputMethodOverride;"
             L"$currentTip='';"
             L"if ($null -ne $current -and "
             L"    -not [string]::IsNullOrWhiteSpace($current.InputMethodTip)) {"
             L"  $currentTip=[string]$current.InputMethodTip;"
             L"};"
             L"$mozkeyInputTip='") +
         mozkey_input_tip +
         std::wstring(
             L"';"

             // Do not overwrite an active backup.  This preserves the
             // original restore point even if the user presses the button
             // multiple times.
             L"$backupActive=0;"
             L"if (Test-Path $path) {"
             L"  $backup=Get-ItemProperty -Path $path;"
             L"  if ($backup.BackupActive -eq 1) { $backupActive=1 }"
             L"};"

             L"$alreadyMozkey=($currentTip -eq $mozkeyInputTip);"
             L"$list=Get-WinUserLanguageList;"
             L"$ja=@($list | Where-Object { $_.LanguageTag -eq 'ja' });"
             L"if ($ja.Count -ne 1) { throw 'Expected one Japanese language'; };"
             L"$currentTips=@($ja[0].InputMethodTips);"
             L"$alreadyFirst=($currentTips.Count -gt 0 -and "
             L"  $currentTips[0] -ieq $mozkeyInputTip);"
             L"$needsBackup=(-not $alreadyMozkey -or -not $alreadyFirst);"
             // Reject a missing or duplicated target before creating a
             // historical restore point.
             L"$matchingTips=@($currentTips | Where-Object { $_ -ieq $mozkeyInputTip });"
             L"if ($matchingTips.Count -ne 1) {"
             L"  throw 'Mozkey InputTip missing/duplicate';"
             L"};"
             // Reject malformed active backups before any persistent change.
             L"if ($backupActive -eq 1) {"
             L"  if ($null -eq $backup.WasEmpty -or"
             L"      [string]::IsNullOrWhiteSpace($backup.JapaneseInputMethodTips)) {"
             L"    throw 'Incomplete active default IME restore point';"
             L"  };"
             L"  $wasEmpty=[int]$backup.WasEmpty;"
             L"  if (($wasEmpty -ne 0 -and $wasEmpty -ne 1) -or"
             L"      ($wasEmpty -eq 0 -and"
             L"       [string]::IsNullOrWhiteSpace($backup.InputTip)) -or"
             L"      ($wasEmpty -eq 1 -and"
             L"       -not [string]::IsNullOrWhiteSpace($backup.InputTip))) {"
             L"    throw 'Invalid active default IME restore point';"
             L"  };"
             L"};"
             // An inactive key may contain an interrupted older backup.
             // Never overwrite it without explicit user inspection.
             L"if ((Test-Path -LiteralPath $path) -and $backupActive -ne 1) {"
             L"  throw 'Incomplete default IME restore point exists';"
             L"};"

             // Keep the first restore point, but never skip repairing an
             // already-selected override: it may not match the active TSF.
             // Back up even if override=Mozkey when this operation
             // will change Japanese IME ordering.
             L"if ($backupActive -ne 1 -and $needsBackup) {"
             L"if (!(Test-Path $path)) {"
             L"  New-Item -Path $path -Force | Out-Null;"
             L"};"

             // Save the current Windows default input method override.
             L"if ([string]::IsNullOrWhiteSpace($currentTip)) {"
             L"  New-ItemProperty -Path $path -Name WasEmpty -PropertyType DWord "
             L"    -Value 1 -Force | Out-Null;"
             L"  Remove-ItemProperty -Path $path -Name InputTip "
             L"    -ErrorAction SilentlyContinue;"
             L"} else {"
             L"  New-ItemProperty -Path $path -Name WasEmpty -PropertyType DWord "
             L"    -Value 0 -Force | Out-Null;"
             L"  New-ItemProperty -Path $path -Name InputTip -PropertyType String "
             L"    -Value $currentTip -Force | Out-Null;"
             L"};"

             // Save the current ja InputMethodTips order because
             // Set-WinDefaultInputMethodOverride may reorder the list.
             L"$list=Get-WinUserLanguageList;"
             L"$ja=$list | Where-Object { $_.LanguageTag -eq 'ja' } | "
             L"  Select-Object -First 1;"
             L"if ($null -ne $ja) {"
             L"  $tips=@($ja.InputMethodTips) -join '|';"
             L"  New-ItemProperty -Path $path -Name JapaneseInputMethodTips "
             L"    -PropertyType String -Value $tips -Force | Out-Null;"
             L"};"

             L"New-ItemProperty -Path $path -Name BackupActive "
             L"  -PropertyType DWord -Value 1 -Force | Out-Null;"
             // This phase only stores the historical restore point.
             // Persistent changes happen in BuildFinalizeDefaultImeScript,
             // which can roll back its own in-memory pre-attempt snapshot.
             L"};");
}

// A single PowerShell process owns the persistent changes and can restore
// its pre-attempt state if any write or verification fails. In particular,
// the historical Restore-button snapshot is never used as a transaction.
std::wstring BuildFinalizeDefaultImeScript(
    const std::wstring& mozkey_input_tip) {
  return std::wstring(
             L"$ErrorActionPreference='Stop';"
             L"$target='") + mozkey_input_tip +
         std::wstring(
             L"';"
             L"$originalOverride=Get-WinDefaultInputMethodOverride;"
             L"$originalTip='';"
             L"if ($null -ne $originalOverride) {"
             L"  $originalTip=[string]$originalOverride.InputMethodTip;"
             L"};"
             L"$list=Get-WinUserLanguageList;"
             L"$ja=@($list | Where-Object { $_.LanguageTag -eq 'ja' });"
             L"if ($ja.Count -ne 1) { throw 'Expected one Japanese language'; };"
             L"$tips=@($ja[0].InputMethodTips);"
             L"$matchingTips=@($tips | Where-Object { $_ -ieq $target });"
             L"if ($matchingTips.Count -ne 1) {"
             L"  throw 'Mozkey InputTip missing/duplicate';"
             L"};"
             L"$expected=@($target) + @($tips | Where-Object { $_ -ine $target });"
             // Include other-language flags, not just their TIP sequences.
             L"function OtherState($langs) {"
             L"  return (@($langs | Where-Object { $_.LanguageTag -ne 'ja' } | "
             L"    ForEach-Object {"
             L"      $_.LanguageTag + ':' + [string]$_.Autocorrect + ':' + "
             L"      [string]$_.Handwriting + ':' + "
             L"      [string]$_.Spellchecking + ':' + "
             L"      (@($_.InputMethodTips) -join '|')"
             L"    }) -join ';;');"
             L"};"
             L"$otherBefore=OtherState $list;"
             L"$languageOrderBefore=@($list | ForEach-Object { $_.LanguageTag }) -join '|';"
             L"$jaFlagsBefore=([string]$ja[0].Autocorrect + ':' + "
             L"[string]$ja[0].Handwriting + ':' + "
             L"[string]$ja[0].Spellchecking);"
             L"try {"
             L"  if (($tips -join '|') -ine ($expected -join '|')) {"
             L"    $ja[0].InputMethodTips.Clear();"
             L"    foreach ($tip in $expected) {"
             L"      $ja[0].InputMethodTips.Add($tip) | Out-Null;"
             L"    };"
             L"    $defaultImeWriteStarted=$true;"
             L"    Set-WinUserLanguageList -LanguageList $list -Force;"
             L"  };"
             L"  $defaultImeWriteStarted=$true;"
             L"  Set-WinDefaultInputMethodOverride -InputTip $target;"
             L"  $verify=Get-WinDefaultInputMethodOverride;"
             L"  if ($null -eq $verify -or $verify.InputMethodTip -ine $target) {"
             L"    throw 'Override verification failed';"
             L"  };"
             L"  $after=Get-WinUserLanguageList;"
             L"  $afterJa=@($after | Where-Object { $_.LanguageTag -eq 'ja' });"
             L"  if ($afterJa.Count -ne 1 -or"
             L"      (@($afterJa[0].InputMethodTips) -join '|') -ine "
             L"      ($expected -join '|')) {"
             L"    throw 'Japanese IME order verification failed';"
             L"  };"
             L"  if ((OtherState $after) -cne $otherBefore -or"
             L"      (@($after | ForEach-Object { $_.LanguageTag }) -join '|')"
             L"      -cne $languageOrderBefore) {"
             L"    throw 'Other user languages changed';"
             L"  };"
             L"  $jaFlagsAfter=([string]$afterJa[0].Autocorrect + ':' + "
             L"    [string]$afterJa[0].Handwriting + ':' + "
             L"    [string]$afterJa[0].Spellchecking);"
             L"  if ($jaFlagsAfter -cne $jaFlagsBefore) {"
             L"    throw 'Japanese language flags changed';"
             L"  };"
             L"} catch {"
             L"  $failure=[string]$_.Exception.Message;"
             L"  try {"
             L"    $restore=Get-WinUserLanguageList;"
             L"    $restoreJa=@($restore | Where-Object { $_.LanguageTag -eq 'ja' });"
             L"    if ($restoreJa.Count -ne 1) {"
             L"      throw 'Cannot locate Japanese language for rollback';"
             L"    };"
             L"    $restoreFlags=([string]$restoreJa[0].Autocorrect + ':' + "
             L"      [string]$restoreJa[0].Handwriting + ':' + "
             L"      [string]$restoreJa[0].Spellchecking);"
             L"    if ((@($restoreJa[0].InputMethodTips) -join '|') -ine "
             L"        ($tips -join '|') -or"
             L"        (OtherState $restore) -cne $otherBefore -or"
             L"        (@($restore | ForEach-Object { $_.LanguageTag })"
             L"          -join '|') -cne $languageOrderBefore -or"
             L"        $restoreFlags -cne $jaFlagsBefore) {"
             // Use the pre-attempt language objects, not the mutated OS state.
             L"      $ja[0].InputMethodTips.Clear();"
             L"      foreach ($tip in $tips) {"
             L"        $ja[0].InputMethodTips.Add($tip) | Out-Null;"
             L"      };"
             L"      Set-WinUserLanguageList -LanguageList $list -Force;"
             L"    };"
             L"    if ([string]::IsNullOrWhiteSpace($originalTip)) {"
             L"      Set-WinDefaultInputMethodOverride;"
             L"    } else {"
             L"      Set-WinDefaultInputMethodOverride -InputTip $originalTip;"
             L"    };"
             L"    $backOverride=Get-WinDefaultInputMethodOverride;"
             L"    $backTip='';"
             L"    if ($null -ne $backOverride) {"
             L"      $backTip=[string]$backOverride.InputMethodTip;"
             L"    };"
             L"    if ($backTip -ine $originalTip) {"
             L"      throw 'Override rollback verification failed';"
             L"    };"
             L"    $back=Get-WinUserLanguageList;"
             L"    $backJa=@($back | Where-Object { $_.LanguageTag -eq 'ja' });"
             L"    if ($backJa.Count -ne 1 -or"
             L"        (@($backJa[0].InputMethodTips) -join '|') -ine"
             L"        ($tips -join '|') -or"
             L"        (OtherState $back) -cne $otherBefore -or"
             L"        (@($back | ForEach-Object { $_.LanguageTag }) -join '|')"
             L"          -cne $languageOrderBefore) {"
             L"      throw 'Language rollback verification failed';"
             L"    };"
             L"    $backFlags=([string]$backJa[0].Autocorrect + ':' + "
             L"      [string]$backJa[0].Handwriting + ':' + "
             L"      [string]$backJa[0].Spellchecking);"
             L"    if ($backFlags -cne $jaFlagsBefore) {"
             L"      throw 'Japanese flags rollback verification failed';"
             L"    };"
             L"  } catch {"
             L"    throw ('SET_FAILED_ROLLBACK_FAILED: ' + $failure +"
             L"           '; rollback: ' + $_.Exception.Message);"
             L"  };"
             L"  $defaultImeRollbackVerified=$true;"
             L"  throw ('SET_FAILED_ROLLBACK_VERIFIED: ' + $failure);"
             L"};");
}

// Keep backup creation and persistent settings in the same PowerShell
// invocation. A new restore point is discarded only if no persistent write
// occurred or a write failure's rollback was verified. Pre-existing points
// are never discarded here.
std::wstring BuildSafeSetDefaultImeScript(
    const std::wstring& mozkey_input_tip) {
  return std::wstring(
             L"$ErrorActionPreference='Stop';"
             L"$backupPath='HKCU:\\Software\\Mozkey\\DefaultImeOverrideBackup';"
             L"$backupExisted=Test-Path -LiteralPath $backupPath;"
             L"$defaultImeWriteStarted=$false;"
             L"$defaultImeRollbackVerified=$false;"
             L"try {") +
         BuildSetDefaultImeScript(mozkey_input_tip) +
         BuildFinalizeDefaultImeScript(mozkey_input_tip) +
         std::wstring(
             L"} catch {"
             L"  $failure=[string]$_.Exception.Message;"
             L"  if (-not $backupExisted -and"
             L"      (-not $defaultImeWriteStarted -or"
             L"       $defaultImeRollbackVerified) -and"
             L"      (Test-Path -LiteralPath $backupPath)) {"
             L"    try {"
             L"      Remove-Item -LiteralPath $backupPath -Recurse -Force"
             L"        -ErrorAction Stop;"
             L"    } catch {"
             L"      throw ('SET_BACKUP_CLEANUP_FAILED: ' + $failure +"
             L"        '; cleanup: ' + $_.Exception.Message);"
             L"    };"
             L"  };"
             L"  throw;"
             L"};");
}

std::wstring BuildRestoreDefaultImeScript() {
  // Preflight rejects malformed/stale restore points before any write.
  // The restore-point key is consumed only after all settings are verified.
  // If a write fails, restore the pre-attempt state instead of assuming the
  // historical backup is an appropriate transaction rollback target.
  return
      L"$ErrorActionPreference='Stop';"
      L"$path='HKCU:\\Software\\Mozkey\\DefaultImeOverrideBackup';"
      L"if (!(Test-Path -LiteralPath $path)) { exit 2; };"
      L"$backup=Get-ItemProperty -LiteralPath $path;"
      L"if ($backup.BackupActive -ne 1) { exit 2; };"
      L"if ($null -eq $backup.WasEmpty) { throw 'Invalid restore point: WasEmpty missing'; };"
      L"$wasEmpty=[int]$backup.WasEmpty;"
      L"if ($wasEmpty -ne 0 -and $wasEmpty -ne 1) { throw 'Invalid restore point: WasEmpty'; };"
      L"$savedOverride=[string]$backup.InputTip;"
      L"if ($wasEmpty -eq 0 -and [string]::IsNullOrWhiteSpace($savedOverride)) { throw 'Invalid restore point: missing override'; };"
      L"if ($wasEmpty -eq 1 -and -not [string]::IsNullOrWhiteSpace($savedOverride)) { throw 'Invalid restore point: unexpected override'; };"
      L"$savedString=[string]$backup.JapaneseInputMethodTips;"
      L"if ([string]::IsNullOrWhiteSpace($savedString)) { throw 'Invalid restore point: Japanese IME order missing'; };"
      L"$saved=@($savedString -split '\\|');"
      L"if (@($saved | Where-Object { [string]::IsNullOrWhiteSpace($_) }).Count -ne 0) { throw 'Invalid restore point: empty input tip'; };"
      L"if (@($saved | Sort-Object -Unique).Count -ne $saved.Count) { throw 'Invalid restore point: duplicate input tip'; };"
      L"$beforeOverride=Get-WinDefaultInputMethodOverride;"
      L"$beforeTip='';"
      L"if ($null -ne $beforeOverride) { $beforeTip=[string]$beforeOverride.InputMethodTip; };"
      L"$list=Get-WinUserLanguageList;"
      L"$ja=@($list | Where-Object { $_.LanguageTag -eq 'ja' });"
      L"if ($ja.Count -ne 1) { throw 'Restore requires exactly one Japanese language'; };"
      L"$beforeTips=@();"
      L"foreach ($tip in $ja[0].InputMethodTips) { $beforeTips += [string]$tip; };"
      L"if ($beforeTips.Count -ne $saved.Count -or (@($beforeTips | Sort-Object) -join '|') -ine (@($saved | Sort-Object) -join '|')) { throw 'Japanese IME set changed since backup; restore refused'; };"
      L"function LanguageState($languages) {"
      L"$records=@();"
      L"foreach ($language in $languages) {"
      L"$tips=@();"
      L"foreach ($tip in $language.InputMethodTips) { $tips += [string]$tip; };"
      L"$records += ([string]$language.LanguageTag + ':' + [string]$language.Autocorrect + ':' + [string]$language.Handwriting + ':' + [string]$language.Spellchecking + ':' + ($tips -join '|'));"
      L"};"
      L"return ($records -join ';;');"
      L"};"
      L"function ReadOverrideTip() {"
      L"$current=Get-WinDefaultInputMethodOverride;"
      L"if ($null -eq $current) { return ''; };"
      L"return [string]$current.InputMethodTip;"
      L"};"
      L"function BackupSignature($point) {"
      L"return ([string]$point.BackupActive + ':' + [string]$point.WasEmpty + ':' + [string]$point.InputTip + ':' + [string]$point.JapaneseInputMethodTips);"
      L"};"
      L"$backupSignature=BackupSignature $backup;"
      L"$beforeSignature=LanguageState $list;"
      L"$writeStarted=$false;"
      L"try {"
      L"if (($beforeTips -join '|') -ine ($saved -join '|')) {"
      L"$ja[0].InputMethodTips.Clear();"
      L"foreach ($tip in $saved) { $ja[0].InputMethodTips.Add($tip) | Out-Null; };"
      L"$writeStarted=$true;"
      L"Set-WinUserLanguageList -LanguageList $list -Force;"
      L"};"
      L"$expectedSignature=LanguageState $list;"
      L"$writeStarted=$true;"
      L"if ($wasEmpty -eq 1) { Set-WinDefaultInputMethodOverride; }"
      L"else { Set-WinDefaultInputMethodOverride -InputTip $savedOverride; };"
      L"$targetTip='';"
      L"if ($wasEmpty -eq 0) { $targetTip=$savedOverride; };"
      L"if ((ReadOverrideTip) -ine $targetTip) { throw 'Restore override verification failed'; };"
      L"if ((LanguageState (Get-WinUserLanguageList)) -cne $expectedSignature) { throw 'Restore language settings verification failed'; };"
      L"if (!(Test-Path -LiteralPath $path)) { throw 'Restore point disappeared'; };"
      L"if ((BackupSignature (Get-ItemProperty -LiteralPath $path)) -cne $backupSignature) { throw 'Restore point changed concurrently'; };"
      L"} catch {"
      L"$failure=[string]$_.Exception.Message;"
      L"if (-not $writeStarted) { throw ('RESTORE_PREFLIGHT_FAILED: ' + $failure); };"
      L"try {"
      L"$ja[0].InputMethodTips.Clear();"
      L"foreach ($tip in $beforeTips) { $ja[0].InputMethodTips.Add($tip) | Out-Null; };"
      L"if ((LanguageState (Get-WinUserLanguageList)) -cne $beforeSignature) { Set-WinUserLanguageList -LanguageList $list -Force; };"
      L"if ($beforeTip -eq '') { Set-WinDefaultInputMethodOverride; }"
      L"else { Set-WinDefaultInputMethodOverride -InputTip $beforeTip; };"
      L"if ((ReadOverrideTip) -ine $beforeTip -or (LanguageState (Get-WinUserLanguageList)) -cne $beforeSignature) { throw 'Rollback verification failed'; };"
      L"} catch {"
      L"throw ('RESTORE_FAILED_ROLLBACK_FAILED: ' + $failure + '; rollback: ' + $_.Exception.Message);"
      L"};"
      L"throw ('RESTORE_FAILED_ROLLBACK_VERIFIED: ' + $failure);"
      L"};"
      L"try { Remove-Item -LiteralPath $path -Recurse -Force -ErrorAction Stop; }"
      L"catch { exit 3; };";
}
#endif  // _WIN32

void ShowZenzFeedbackManagementDialog(QWidget* parent,
                                      const config::Config& current_config) {
  QDialog dialog(parent);
  dialog.setWindowTitle(StatusUiText(
      "AI feedback and manual blocks",
      "AI 補正のフィードバックと手動ブロック"));
  dialog.resize(760, 440);

  session::ZenzFeedbackStore store;
  const bool reuse = !current_config.incognito_mode() &&
                     ReuseAcceptedCorrections(current_config);
  const bool block = !current_config.incognito_mode() &&
                     AutoBlockRejectedCorrections(current_config);
  const bool automatic = reuse || block;

  session::ZenzFeedbackReusePolicy reuse_policy;
  reuse_policy.minimum_key_length_enabled =
      current_config.use_zenz_feedback_min_key_length();
  reuse_policy.minimum_key_length = std::clamp<uint32_t>(
      current_config.zenz_feedback_min_key_length(), 1, 20);
  reuse_policy.auto_block_policy.enabled = block;
  reuse_policy.auto_block_policy.minimum_reject_count =
      static_cast<int>(current_config.zenz_auto_block_reject_threshold());
  reuse_policy.auto_block_policy.minimum_reject_percentage =
      static_cast<int>(current_config.zenz_auto_block_minimum_reject_percentage());

  QVBoxLayout* root_layout = new QVBoxLayout(&dialog);

  QWidget* description_widget = new QWidget(&dialog);
  QHBoxLayout* description_layout = new QHBoxLayout(description_widget);
  description_layout->setContentsMargins(0, 0, 0, 0);
  description_layout->setSpacing(8);

  QLabel* description_label = new QLabel(
      StatusUiText(
          "Manage accepted and rejected corrections and manual blocks. "
          "Deleting entries here leaves Mozc learning and recent model history intact.",
          "AI 補正の採用・却下履歴と手動ブロックを管理します。ここで削除しても、"
          "Mozc の変換履歴と AI の一時履歴は残ります。"),
      &dialog);
  description_label->setWordWrap(true);

  QPushButton* details_button =
      new QPushButton(StatusUiText("Details...", "詳しく..."), &dialog);
  details_button->setFixedWidth(84);
  details_button->setToolTip(StatusUiText(
      "Learn what the statuses mean and how feedback is recorded.",
      "状態ラベル、フィードバック学習の記録条件、通常の変換履歴との違いを表示します"));

  description_layout->addWidget(description_label, 1);
  description_layout->addWidget(details_button, 0, Qt::AlignTop);
  root_layout->addWidget(description_widget);

  QObject::connect(details_button, &QPushButton::clicked,
                   &dialog, [&]() {
                     ShowJapaneseLongInformation(
                         &dialog, dialog.windowTitle(),
                         StatusUiText(
                             "What is saved\n"
                             "Each record refers to the complete reading, corrected text and "
                             "a context category. Surrounding text is not stored. An ordinary "
                             "choice without a matching correction does not count. Neither do "
                             "unchanged, unsafe or invalid corrections.\n"
                             "\n"
                             "Accepting or rejecting\n"
                             "When recording is on, confirming an AI correction with %1 or "
                             "punctuation records it as accepted immediately. If the IME "
                             "undoes the confirmation right away via %2, %3, Revert or Undo, "
                             "your settings determine whether the IME retains what it learned. "
                             "Returning to normal "
                             "conversion with %4 or moving to a candidate and confirming a "
                             "different result for the same reading counts as rejection. "
                             "Auto-blocked corrections can also be compared with the final "
                             "text, but these comparisons only affect feedback.\n"
                             "\n"
                             "How decisions are used\n"
                             "Reuse and automatic blocking work independently. Reuse can "
                             "raise a candidate's rank or apply a saved correction directly. "
                             "Automatic blocking checks the rejection count and rate. The "
                             "rate includes accepted choices even when reuse is off. A "
                             "block can lift when the rate falls. The minimum reading "
                             "length applies to both features. Manual blocks remain until "
                             "you delete the entry.\n"
                             "\n"
                             "Clearing history\n"
                             "Use Dictionary to clear Mozc learning and temporary model "
                             "history. Deleting feedback here leaves them intact.",
                             "記録の単位\n"
                             "読み全体、補正結果、文脈の種類ごとに記録します。前後の文章そのものは保存しません。補正と無関係な通常の"
                             "変換や、読みを追加した後の確定は集計しません。Mozc と同じ結果、安全性や採用条件を満たさない補正も対象外です。\n"
                             "\n"
                             "採用と却下\n"
                             "記録が有効なときは、%1 や句読点で AI 補正を確定した時点で採用として記録します。"
                             "%2、%3、Revert、Undo などで IME が直前の確定を取り消した場合は、"
                             "設定に応じてその学習も取り消します。%4 "
                             "や候補移動で通常変換に戻り、同じ読み全体を別の表記で確定すると却下になります。自動ブロックで表示しなか"
                             "った補正も最終結果と照合します。この照合はフィードバックにだけ反映します。\n"
                             "\n"
                             "反映の仕組み\n"
                             "再利用と自動ブロックは個別に設定できます。再利用を有効にすると、採用した補正を候補の上位に移したり、"
                             "そのまま適用したりします。自動ブロックは却下回数と却下率の両方が基準に達すると働きます。"
                             "再利用がオフでも、採用と却下の合計に占める却下の割合を計算します。"
                             "この割合が下がると自動で解除されます。読みの文字数制限は再利用と自動ブロックの両方に適用されます。"
                             "手動ブロックを解除するには該当する項目を削除してください。\n"
                             "\n"
                             "履歴の削除\n"
                             "Mozc の学習とモデルの一時履歴は「辞書」の「学習履歴のクリア」で削除できます。この画面でフィードバ"
                             "ックを削除しても、これらの履歴は残ります。")
                             .arg(KeyBindingLabel("Enter"),
                                  KeyBindingLabel("Backspace"),
                                  KeyBindingLabel("Escape"),
                                  KeyBindingLabel("Space")));
                   });

  QHBoxLayout* search_layout = new QHBoxLayout;
  QLabel* search_label = new QLabel(StatusUiText("Search", "検索"), &dialog);
  QLineEdit* search_edit = new QLineEdit(&dialog);
  search_edit->setPlaceholderText(
      StatusUiText("Filter by reading, candidate or context", "読み、候補、文脈クラスで絞り込み"));
  search_layout->addWidget(search_label);
  search_layout->addWidget(search_edit);
  root_layout->addLayout(search_layout);

  QTableWidget* table = new QTableWidget(&dialog);
  table->setColumnCount(8);
  table->setHorizontalHeaderLabels(QStringList()
                                   << StatusUiText("Reading", "読み")
                                   << StatusUiText("Candidate", "候補")
                                   << StatusUiText("Context", "文脈クラス")
                                   << StatusUiText("Accepted", "採用")
                                   << StatusUiText("Rejected", "却下")
                                   << StatusUiText("Rejection rate", "却下率")
                                   << StatusUiText("Status", "状態")
                                   << StatusUiText("Use", "適用状況"));
  table->setSelectionBehavior(QAbstractItemView::SelectRows);
  table->setSelectionMode(QAbstractItemView::SingleSelection);
  table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table->horizontalHeader()->setStretchLastSection(true);
  root_layout->addWidget(table);

  QLabel* status_label = new QLabel(&dialog);
  status_label->setWordWrap(true);
  root_layout->addWidget(status_label);

  QHBoxLayout* button_layout = new QHBoxLayout;
  QPushButton* import_button =
      new QPushButton(StatusUiText("Import...", "インポート..."), &dialog);
  QPushButton* export_button =
      new QPushButton(StatusUiText("Export...", "エクスポート..."), &dialog);
  QPushButton* block_button =
      new QPushButton(StatusUiText("Block correction", "この補正をブロック"), &dialog);
  block_button->setToolTip(StatusUiText(
      "Block this AI correction for this reading and context.",
      "同じ読み・文脈でこの AI 補正を表示しないようにします。"));
  QPushButton* delete_button =
      new QPushButton(StatusUiText("Delete selected", "選択項目を削除"), &dialog);
  QPushButton* clear_button =
      new QPushButton(StatusUiText("Delete all", "すべて削除"), &dialog);
  QDialogButtonBox* close_buttons =
      new QDialogButtonBox(QDialogButtonBox::Close, &dialog);

  if (QPushButton* close_button =
          close_buttons->button(QDialogButtonBox::Close)) {
    close_button->setText(StatusUiText("Close", "閉じる"));
  }

  button_layout->addWidget(import_button);
  button_layout->addWidget(export_button);
  button_layout->addWidget(block_button);
  button_layout->addWidget(delete_button);
  button_layout->addWidget(clear_button);
  button_layout->addStretch();
  button_layout->addWidget(close_buttons);
  root_layout->addLayout(button_layout);

  auto selected_row_is_hard_rejected = [&]() -> bool {
    const int row = table->currentRow();
    if (row < 0) {
      return false;
    }
    QTableWidgetItem* reason_item = table->item(row, 6);
    if (reason_item == nullptr) {
      return false;
    }
    return reason_item->data(Qt::UserRole).toString() ==
           QStringLiteral("feedback_hard_rejected");
  };

  auto update_selection_buttons = [&]() {
    const bool has_selected_row = table->currentRow() >= 0;
    delete_button->setEnabled(has_selected_row);

    if (!has_selected_row) {
      block_button->setText(StatusUiText("Block correction", "この補正をブロック"));
      block_button->setEnabled(false);
      block_button->setToolTip(StatusUiText(
          "Block this AI correction for this reading and context.",
          "同じ読み・文脈でこの AI 補正を表示しないようにします。"));
      return;
    }

    if (selected_row_is_hard_rejected()) {
      block_button->setText(StatusUiText("Blocked", "ブロック済み"));
      block_button->setEnabled(false);
      block_button->setToolTip(StatusUiText(
          "This correction is already blocked. Delete the entry to remove "
          "the block.",
          "この AI 補正はすでにブロックされています。解除する場合は「選択項目を削除」を使用します"));
      return;
    }

    block_button->setText(StatusUiText("Block correction", "この補正をブロック"));
    block_button->setEnabled(true);
    block_button->setToolTip(StatusUiText(
        "Block this AI correction for this reading and context.",
        "同じ読み・文脈でこの AI 補正を表示しないようにします。"));
  };

  auto reload_table = [&]() {
    const QString filter = search_edit->text();
    const std::vector<session::ZenzFeedbackEntry> entries =
        store.ListEntries(reuse_policy);

    table->setRowCount(0);

    int visible_count = 0;
    for (const session::ZenzFeedbackEntry& entry : entries) {
      const QString key = ToQString(entry.key);
      const QString value = ToQString(entry.value);
      const QString context_class = ToQString(entry.context_class);

      if (!filter.isEmpty() &&
          !key.contains(filter, Qt::CaseInsensitive) &&
          !value.contains(filter, Qt::CaseInsensitive) &&
          !context_class.contains(filter, Qt::CaseInsensitive)) {
        continue;
      }

      const int row = table->rowCount();
      table->insertRow(row);

      SetTableItem(table, row, 0, key);
      SetTableItem(table, row, 1, value);
      SetTableItem(table, row, 2, context_class);
      SetTableItem(table, row, 3, QString::number(entry.accepted_count));
      SetTableItem(table, row, 4, QString::number(entry.rejected_count));
      SetTableItem(
          table, row, 5,
          entry.hard_rejected
              ? QString::fromUtf8("-")
              : QString::fromUtf8("%1 %")
                    .arg(entry.auto_block_reject_percentage));
      QString feedback_status = FeedbackReasonLabel(entry.reason);
      if (!entry.hard_rejected && (!automatic || entry.reuse_excluded)) {
        feedback_status = StatusUiText("Recorded", "記録済み");
      } else if (!reuse && !entry.hard_rejected && !entry.auto_blocked) {
        feedback_status = StatusUiText("Not blocked", "ブロックなし");
      }
      SetTableItem(table, row, 6, feedback_status);
      QString application = StatusUiText("Enabled", "有効");
      if (current_config.incognito_mode()) {
        application = StatusUiText("Paused", "停止中");
      } else if (entry.hard_rejected) {
        application = StatusUiText("Manual block", "手動ブロック有効");
      } else if (!automatic) {
        application = StatusUiText("Paused", "停止中");
      } else if (entry.reuse_excluded) {
        application = StatusUiText("Short reading", "短い読みのため対象外");
      } else if (!reuse) {
        application = StatusUiText("Auto-block only", "自動ブロックのみ");
      } else if (!block) {
        application = StatusUiText("Reuse only", "再利用のみ");
      }
      SetTableItem(table, row, 7, application);
      if (automatic && entry.reuse_excluded) {
        table->item(row, 0)->setToolTip(StatusUiText(
            "Too short for reuse or auto-blocking. Recording is independent.",
            "短い読みのため、再利用と自動ブロックの対象外です。記録の有無は保存設定に従います。"));
      }

      table->item(row, 0)->setData(Qt::UserRole, key);
      table->item(row, 1)->setData(Qt::UserRole, value);
      table->item(row, 2)->setData(Qt::UserRole, context_class);
      table->item(row, 6)->setData(Qt::UserRole, ToQString(entry.reason));

      ++visible_count;
    }

    table->resizeColumnsToContents();

    const QString auto_block_status =
        block
            ? StatusUiText(
                " / Auto-block after %1 rejections at %2% or more",
                " / 自動ブロック条件 却下 %1 回以上・却下率 %2 % 以上")
                  .arg(reuse_policy.auto_block_policy.minimum_reject_count)
                  .arg(reuse_policy.auto_block_policy.minimum_reject_percentage)
            : StatusUiText(" / Auto-block off", " / 自動ブロック OFF");
    const QString min_key_status =
        reuse_policy.minimum_key_length_enabled
            ? StatusUiText(" / Skip readings of %1 characters or fewer",
                           " / %1 文字以下は自動利用の対象外")
                  .arg(reuse_policy.minimum_key_length - 1)
            : StatusUiText(" / No minimum length", " / 読み文字数制限 OFF");
    status_label->setText(
        StatusUiText("Showing %1 of %2%3%4%5", "表示 %1 件 / 全 %2 件%3%4%5")
            .arg(visible_count)
            .arg(static_cast<int>(entries.size()))
            .arg(reuse ? StatusUiText(" / Reuse on", " / 再利用 ON")
                       : StatusUiText(" / Reuse off", " / 再利用 OFF"))
            .arg(auto_block_status)
            .arg(automatic ? min_key_status : QString()));

    export_button->setEnabled(!entries.empty());
    clear_button->setEnabled(!entries.empty());
    update_selection_buttons();
  };

  QObject::connect(table, &QTableWidget::itemSelectionChanged,
                   &dialog, [&]() {
                     update_selection_buttons();
                   });

  QObject::connect(search_edit, &QLineEdit::textChanged,
                   &dialog, [&](const QString&) {
                     reload_table();
                   });

  QObject::connect(close_buttons, &QDialogButtonBox::rejected,
                   &dialog, &QDialog::reject);

  QObject::connect(export_button, &QPushButton::clicked,
                   &dialog, [&]() {
                     const QString path = QFileDialog::getSaveFileName(
                         &dialog,
                         StatusUiText(
                             "Export correction feedback",
                             "フィードバック学習データをエクスポート"),
                         QStringLiteral("ai_feedback.tsv"),
                         StatusUiText(
                             "TSV files (*.tsv);;All files (*)",
                             "TSV ファイル (*.tsv);;すべてのファイル (*)"));
                     if (path.isEmpty()) {
                       return;
                     }

                     if (!store.ExportToFile(path.toUtf8().toStdString())) {
                       ShowJapaneseCritical(
                           &dialog, dialog.windowTitle(),
                           StatusUiText(
                               "Could not export correction feedback.",
                               "フィードバック学習データをエクスポートできませんでした。"));
                       return;
                     }

                     ShowJapaneseInformation(
                         &dialog, dialog.windowTitle(),
                         StatusUiText(
                             "Correction feedback exported.",
                             "フィードバック学習データをエクスポートしました。"));
                   });

  QObject::connect(import_button, &QPushButton::clicked,
                   &dialog, [&]() {
                     const QString path = QFileDialog::getOpenFileName(
                         &dialog,
                         StatusUiText(
                             "Import correction feedback",
                             "フィードバック学習データをインポート"),
                         QString(),
                         StatusUiText(
                             "TSV files (*.tsv);;All files (*)",
                             "TSV ファイル (*.tsv);;すべてのファイル (*)"));
                     if (path.isEmpty()) {
                       return;
                     }

                     QMessageBox message_box(&dialog);
                     message_box.setWindowTitle(dialog.windowTitle());
                     message_box.setIcon(QMessageBox::Question);
                     message_box.setText(
                         StatusUiText(
                             "Import correction feedback?",
                             "フィードバック学習データをインポートします。"));
                     message_box.setInformativeText(
                         StatusUiText(
                             "Append adds records to your saved feedback. Replace deletes the "
                             "existing data before importing.",
                             "「追加」は保存済みデータに追加します。「置き換え」は保存済みデータを削除してから取り込みます。"));

                     QPushButton* append_button =
                         message_box.addButton(StatusUiText("Append", "追加"),
                                               QMessageBox::AcceptRole);
                     QPushButton* replace_button =
                         message_box.addButton(StatusUiText("Replace", "置き換え"),
                                               QMessageBox::DestructiveRole);
                     QPushButton* cancel_button =
                         message_box.addButton(StatusUiText("Cancel", "キャンセル"),
                                               QMessageBox::RejectRole);

                     message_box.setDefaultButton(append_button);
                     message_box.exec();

                     if (message_box.clickedButton() == cancel_button) {
                       return;
                     }

                     const session::ZenzFeedbackImportMode import_mode =
                         message_box.clickedButton() == replace_button
                             ? session::ZenzFeedbackImportMode::kReplace
                             : session::ZenzFeedbackImportMode::kAppend;

                     if (!store.ImportFromFile(path.toUtf8().toStdString(),
                                               import_mode)) {
                       ShowJapaneseCritical(
                           &dialog, dialog.windowTitle(),
                           StatusUiText(
                               "Could not import correction feedback. The file is invalid or "
                               "contains unsupported rows.",
                               "フィードバック学習データをインポートできませんでした。\n"
                               "ファイル形式が壊れているか、未対応の行が含まれています。"));
                       return;
                     }

                     reload_table();

                     ShowJapaneseInformation(
                         &dialog, dialog.windowTitle(),
                         StatusUiText(
                             "Correction feedback imported.",
                             "フィードバック学習データをインポートしました。"));
                   });

  QObject::connect(block_button, &QPushButton::clicked,
                   &dialog, [&]() {
                     const int row = table->currentRow();
                     if (row < 0 || selected_row_is_hard_rejected()) {
                       return;
                     }

                     QTableWidgetItem* key_item = table->item(row, 0);
                     QTableWidgetItem* value_item = table->item(row, 1);
                     QTableWidgetItem* context_item = table->item(row, 2);
                     if (key_item == nullptr ||
                         value_item == nullptr ||
                         context_item == nullptr) {
                       return;
                     }

                     const QString key =
                         key_item->data(Qt::UserRole).toString();
                     const QString value =
                         value_item->data(Qt::UserRole).toString();
                     const QString context_class =
                         context_item->data(Qt::UserRole).toString();

                     QMessageBox message_box(&dialog);
                     message_box.setWindowTitle(dialog.windowTitle());
                     message_box.setIcon(QMessageBox::Warning);
                     message_box.setText(
                         StatusUiText(
                             "Block the selected AI correction?",
                             "選択した AI 補正をブロックしますか？"));
                     message_box.setInformativeText(
                         StatusUiText(
                             "This blocks the correction for this reading and context. Delete "
                             "the entry to unblock it.\n"
                             "\n"
                             "Reading %1\n"
                             "Candidate %2\n"
                             "Context %3",
                             "同じ読み・文脈でこの補正を表示しないようにします。解除するにはこの項目を削除してください。\n"
                             "\n"
                             "読み　%1\n"
                             "候補　%2\n"
                             "文脈クラス　%3")
                             .arg(key, value, context_class));

                     QPushButton* block_confirm_button =
                         message_box.addButton(StatusUiText("Block", "ブロック"),
                                               QMessageBox::DestructiveRole);
                     QPushButton* cancel_button =
                         message_box.addButton(StatusUiText("Cancel", "キャンセル"),
                                               QMessageBox::RejectRole);

                     message_box.setDefaultButton(cancel_button);
                     message_box.exec();

                     if (message_box.clickedButton() != block_confirm_button) {
                       return;
                     }

                     if (!store.RecordManualBlock(
                             key.toUtf8().constData(),
                             context_class.toUtf8().constData(),
                             value.toUtf8().constData())) {
                       ShowJapaneseCritical(
                           &dialog, dialog.windowTitle(),
                           StatusUiText(
                               "Could not save the block.",
                               "AI 補正のブロックを保存できませんでした。"));
                       return;
                     }

                     reload_table();

                     ShowJapaneseInformation(
                         &dialog, dialog.windowTitle(),
                         StatusUiText(
                             "AI correction blocked.",
                             "選択した AI 補正をブロックしました。"));
                   });

  QObject::connect(delete_button, &QPushButton::clicked,
                   &dialog, [&]() {
                     const int row = table->currentRow();
                     if (row < 0) {
                       return;
                     }

                     QTableWidgetItem* key_item = table->item(row, 0);
                     QTableWidgetItem* value_item = table->item(row, 1);
                     QTableWidgetItem* context_item = table->item(row, 2);
                     if (key_item == nullptr ||
                         value_item == nullptr ||
                         context_item == nullptr) {
                       return;
                     }

                     const QString key =
                         key_item->data(Qt::UserRole).toString();
                     const QString value =
                         value_item->data(Qt::UserRole).toString();
                     const QString context_class =
                         context_item->data(Qt::UserRole).toString();

                     QMessageBox message_box(&dialog);
                     message_box.setWindowTitle(dialog.windowTitle());
                     message_box.setIcon(QMessageBox::Warning);
                     message_box.setText(
                         StatusUiText(
                             "Delete this feedback entry?",
                             "選択したフィードバック学習エントリを削除しますか？"));
                     message_box.setInformativeText(
                         StatusUiText(
                             "Reading %1\n"
                             "Candidate %2\n"
                             "Context %3",
                             "読み　%1\n"
                             "候補　%2\n"
                             "文脈クラス　%3")
                             .arg(key, value, context_class));

                     QPushButton* delete_confirm_button =
                         message_box.addButton(StatusUiText("Delete", "削除"),
                                               QMessageBox::DestructiveRole);
                     QPushButton* cancel_button =
                         message_box.addButton(StatusUiText("Cancel", "キャンセル"),
                                               QMessageBox::RejectRole);

                     message_box.setDefaultButton(cancel_button);
                     message_box.exec();

                     if (message_box.clickedButton() != delete_confirm_button) {
                       return;
                     }

                     if (!store.DeleteEntry(
                             key.toUtf8().constData(),
                             context_class.toUtf8().constData(),
                             value.toUtf8().constData())) {
                       ShowJapaneseCritical(
                           &dialog, dialog.windowTitle(),
                           StatusUiText(
                               "Could not delete the feedback entry.",
                               "フィードバック学習エントリを削除できませんでした。"));
                       return;
                     }

                     reload_table();
                   });

  QObject::connect(clear_button, &QPushButton::clicked,
                   &dialog, [&]() {
                     QMessageBox message_box(&dialog);
                     message_box.setWindowTitle(dialog.windowTitle());
                     message_box.setIcon(QMessageBox::Warning);
                     message_box.setText(
                         StatusUiText(
                             "Delete all saved feedback and manual blocks?",
                             "保存したフィードバックと手動ブロックをすべて削除しますか？"));
                     message_box.setInformativeText(
                         StatusUiText(
                             "This cannot be undone. Mozc learning and temporary AI history "
                             "will be kept.",
                             "この操作は元に戻せません。Mozc の学習と AI の一時履歴は残ります。"));

                     QPushButton* clear_confirm_button =
                         message_box.addButton(StatusUiText("Delete all", "すべて削除"),
                                              QMessageBox::DestructiveRole);
                     QPushButton* cancel_button =
                         message_box.addButton(StatusUiText("Cancel", "キャンセル"),
                                               QMessageBox::RejectRole);

                     message_box.setDefaultButton(cancel_button);
                     message_box.exec();

                     if (message_box.clickedButton() != clear_confirm_button) {
                       return;
                     }

                     if (!store.ClearAll()) {
                       ShowJapaneseCritical(
                           &dialog, dialog.windowTitle(),
                           StatusUiText(
                               "Could not delete saved feedback.",
                               "フィードバック学習データを削除できませんでした。"));
                       return;
                     }

                     reload_table();
                   });

  reload_table();
  dialog.exec();
}

#ifdef _WIN32
void NotifyDisplayAttributeUpdate() {
  HRESULT coinit_result = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool should_uninitialize =
      (coinit_result == S_OK || coinit_result == S_FALSE);

  if (SUCCEEDED(coinit_result) || coinit_result == RPC_E_CHANGED_MODE) {
    ITfDisplayAttributeMgr *display_attribute_mgr = nullptr;
    const HRESULT hr = ::CoCreateInstance(
        CLSID_TF_DisplayAttributeMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfDisplayAttributeMgr,
        reinterpret_cast<void **>(&display_attribute_mgr));

    if (SUCCEEDED(hr) && display_attribute_mgr != nullptr) {
      display_attribute_mgr->OnUpdateInfo();
      display_attribute_mgr->Release();
    }
  }

  if (should_uninitialize) {
    ::CoUninitialize();
  }
}
#endif  // _WIN32

void SetComboboxForPreeditMethod(const config::Config &config,
                                 QComboBox *combobox) {
  int index = static_cast<int>(config.preedit_method());
#ifdef _WIN32
  if (config.use_keyboard_to_change_preedit_method()) {
    index += kPreeditMethodSize;
  }
#endif  // _WIN32
  combobox->setCurrentIndex(index);
}

void GetComboboxForPreeditMethod(const QComboBox *combobox,
                                 config::Config *config) {
  const int index = combobox->currentIndex();
#if defined(__linux__) && !defined(__ANDROID__)
  // The Romaji key is an independent preference on Linux.
  if (config::Config::PreeditMethod_IsValid(index) &&
      index != config->preedit_method()) {
    config->set_preedit_method(static_cast<config::Config_PreeditMethod>(index));
  }
#else
  if (index >= kPreeditMethodSize) {
    // |use_keyboard_to_change_preedit_method| should be true and
    // |index| should be adjusted to smaller than kPreeditMethodSize.
    config->set_preedit_method(
        static_cast<config::Config_PreeditMethod>(index - kPreeditMethodSize));
    config->set_use_keyboard_to_change_preedit_method(true);
  } else {
    config->set_preedit_method(
        static_cast<config::Config_PreeditMethod>(index));
    config->set_use_keyboard_to_change_preedit_method(false);
  }
#endif
}
#ifdef _WIN32

constexpr int kTsfProfileIconIndexDefault = 0;

// These values are TSF language profile icon indices in mozc_tip*.dll, not
// resource IDs.  With the current tip_resource.rc order, IDI_IMM32 is exposed
// as index 0, the black/white monochrome icons are indices 15 and 16, and the
// static high-contrast variant that preserves the black icon silhouette is
// expected at index 17.  Validate the built DLL whenever this list changes.
// Keep these values in sync with resource-order validation
// whenever the TIP icon resource list is changed.
constexpr int kTsfProfileIconIndexSimpleBlack = 15;
constexpr int kTsfProfileIconIndexSimpleWhite = 16;
constexpr int kTsfProfileIconIndexSimpleHighContrast = 17;

constexpr wchar_t kTsfProfileSubKey[] =
    L"SOFTWARE\\Microsoft\\CTF\\TIP\\"
    L"{10A67BC8-22FA-4A59-90DC-2546652C56BF}\\"
    L"LanguageProfile\\0x00000411\\"
    L"{186F700C-71CF-43FE-A00E-AACB1D9E6D3D}";

bool EndsWithCaseInsensitive(const std::wstring& text,
                             const std::wstring& suffix) {
  if (text.size() < suffix.size()) {
    return false;
  }
  return ::CompareStringOrdinal(
             text.c_str() + text.size() - suffix.size(),
             static_cast<int>(suffix.size()), suffix.c_str(),
             static_cast<int>(suffix.size()), TRUE) == CSTR_EQUAL;
}

int GetTsfProfileIconIndexForImeIconStyle(
    config::Config::WindowsImeIconStyle style) {
  switch (style) {
    case config::Config::WINDOWS_IME_ICON_MONOCHROME_BLACK:
      return kTsfProfileIconIndexSimpleBlack;
    case config::Config::WINDOWS_IME_ICON_MONOCHROME_WHITE:
      return kTsfProfileIconIndexSimpleWhite;
    case config::Config::WINDOWS_IME_ICON_MONOCHROME_HIGH_CONTRAST:
      return kTsfProfileIconIndexSimpleHighContrast;
    case config::Config::WINDOWS_IME_ICON_DEFAULT:
    default:
      return kTsfProfileIconIndexDefault;
  }
}

bool ReadTsfProfileIconState(std::wstring* icon_file,
                             DWORD* icon_index) {
  using RegGetValueWFunction = LSTATUS(WINAPI *)(HKEY, LPCWSTR, LPCWSTR,
                                                 DWORD, LPDWORD, PVOID,
                                                 LPDWORD);

  HMODULE advapi32 = ::LoadLibraryW(L"Advapi32.dll");
  if (advapi32 == nullptr) {
    return false;
  }

  const auto reg_get_value = reinterpret_cast<RegGetValueWFunction>(
      ::GetProcAddress(advapi32, "RegGetValueW"));
  if (reg_get_value == nullptr) {
    ::FreeLibrary(advapi32);
    return false;
  }

  DWORD current_icon_index = 0;
  DWORD icon_index_size = sizeof(current_icon_index);
  const LSTATUS icon_index_status = reg_get_value(
      HKEY_LOCAL_MACHINE, kTsfProfileSubKey, L"IconIndex",
      RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr,
      &current_icon_index, &icon_index_size);

  std::vector<wchar_t> icon_file_buffer(32768);
  DWORD icon_file_size = static_cast<DWORD>(
      icon_file_buffer.size() * sizeof(wchar_t));
  const LSTATUS icon_file_status = reg_get_value(
      HKEY_LOCAL_MACHINE, kTsfProfileSubKey, L"IconFile",
      RRF_RT_ANY | RRF_NOEXPAND | RRF_SUBKEY_WOW6464KEY, nullptr,
      icon_file_buffer.data(), &icon_file_size);

  ::FreeLibrary(advapi32);

  if (icon_index_status != ERROR_SUCCESS ||
      icon_file_status != ERROR_SUCCESS) {
    return false;
  }

  *icon_index = current_icon_index;
  *icon_file = icon_file_buffer.data();
  return true;
}

bool IsTsfProfileIconCurrent(config::Config::WindowsImeIconStyle style) {
  std::wstring icon_file;
  DWORD icon_index = 0;
  if (!ReadTsfProfileIconState(&icon_file, &icon_index)) {
    return false;
  }

  return icon_index ==
             static_cast<DWORD>(GetTsfProfileIconIndexForImeIconStyle(style)) &&
         EndsWithCaseInsensitive(icon_file, L"\\mozc_tip32.dll");
}

const wchar_t* GetTsfProfileIconStyleFlagValue(
    config::Config::WindowsImeIconStyle style) {
  switch (style) {
    case config::Config::WINDOWS_IME_ICON_MONOCHROME_BLACK:
      return L"monochrome_black";
    case config::Config::WINDOWS_IME_ICON_MONOCHROME_WHITE:
      return L"monochrome_white";
    case config::Config::WINDOWS_IME_ICON_MONOCHROME_HIGH_CONTRAST:
      return L"monochrome_high_contrast";
    case config::Config::WINDOWS_IME_ICON_DEFAULT:
    default:
      return L"default";
  }
}

std::wstring GetCurrentExecutablePath() {
  std::vector<wchar_t> buffer(MAX_PATH);
  for (;;) {
    const DWORD length = ::GetModuleFileNameW(
        nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) {
      return std::wstring();
    }
    if (length < buffer.size() - 1) {
      return std::wstring(buffer.data(), length);
    }
    buffer.resize(buffer.size() * 2);
  }
}

std::wstring GetMozcToolExecutablePath() {
  const std::wstring current_executable = GetCurrentExecutablePath();
  if (current_executable.empty()) {
    return std::wstring();
  }

  constexpr wchar_t kMozcToolFileName[] = L"mozc_tool.exe";
  const size_t separator = current_executable.find_last_of(L"\\/");
  const std::wstring current_file_name =
      separator == std::wstring::npos
          ? current_executable
          : current_executable.substr(separator + 1);

  if (::CompareStringOrdinal(
          current_file_name.c_str(),
          static_cast<int>(current_file_name.size()),
          kMozcToolFileName,
          static_cast<int>(std::char_traits<wchar_t>::length(kMozcToolFileName)),
          TRUE) == CSTR_EQUAL) {
    return current_executable;
  }

  if (separator == std::wstring::npos) {
    LOG(ERROR) << "Cannot resolve mozc_tool.exe path from current executable";
    return std::wstring();
  }

  const std::wstring current_dir = current_executable.substr(0, separator);
  const std::wstring mozc_tool = current_dir + L"\\mozc_tool.exe";
  const DWORD attributes = ::GetFileAttributesW(mozc_tool.c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES &&
      (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    return mozc_tool;
  }

  LOG(ERROR) << "mozc_tool.exe is not found next to current executable";
  return std::wstring();
}

bool LaunchElevatedTsfProfileIconUpdate(
    config::Config::WindowsImeIconStyle style) {
  const std::wstring executable_path = GetMozcToolExecutablePath();
  if (executable_path.empty()) {
    return false;
  }

  const std::wstring parameters =
      L"--mode=tsf_profile_icon_style_update --windows_ime_icon_style=" +
      std::wstring(GetTsfProfileIconStyleFlagValue(style));

  SHELLEXECUTEINFOW execute_info = {};
  execute_info.cbSize = sizeof(execute_info);
  execute_info.fMask = SEE_MASK_NOCLOSEPROCESS;
  execute_info.lpVerb = L"runas";
  execute_info.lpFile = executable_path.c_str();
  execute_info.lpParameters = parameters.c_str();
  execute_info.nShow = SW_SHOWNORMAL;

  if (!::ShellExecuteExW(&execute_info) ||
      execute_info.hProcess == nullptr) {
    return false;
  }

  ::WaitForSingleObject(execute_info.hProcess, INFINITE);

  DWORD exit_code = 1;
  const bool got_exit_code =
      ::GetExitCodeProcess(execute_info.hProcess, &exit_code);
  ::CloseHandle(execute_info.hProcess);

  return got_exit_code && exit_code == 0;
}

bool ApplyTsfProfileIconStyle(config::Config::WindowsImeIconStyle style,
                              bool* refresh_succeeded) {
  if (refresh_succeeded != nullptr) {
    *refresh_succeeded = false;
  }

  if (!IsTsfProfileIconCurrent(style) &&
      !LaunchElevatedTsfProfileIconUpdate(style)) {
    return false;
  }

  const bool refreshed = RefreshTsfProfileIcon();
  if (refresh_succeeded != nullptr) {
    *refresh_succeeded = refreshed;
  }
  return true;
}

bool ActivateMozkeyTsfProfile(ITfInputProcessorProfileMgr* profile_mgr,
                             const CLSID& mozc_tip_guid,
                             const GUID& mozc_profile_guid,
                             DWORD sleep_msec) {
  if (profile_mgr == nullptr) {
    return false;
  }

  const HRESULT hr = profile_mgr->ActivateProfile(
      TF_PROFILETYPE_INPUTPROCESSOR, 0x0411, mozc_tip_guid,
      mozc_profile_guid, nullptr, TF_IPPMF_FORSESSION);
  ::Sleep(sleep_msec);
  return SUCCEEDED(hr);
}

bool RefreshTsfProfileIconViaInstalledInputProcessorProfile(
    ITfInputProcessorProfileMgr* profile_mgr,
    const CLSID& mozc_tip_guid,
    const GUID& mozc_profile_guid) {
  if (profile_mgr == nullptr) {
    return false;
  }

  IEnumTfInputProcessorProfiles* profiles = nullptr;
  const HRESULT enum_hr = profile_mgr->EnumProfiles(0x0411, &profiles);
  if (FAILED(enum_hr) || profiles == nullptr) {
    return false;
  }

  bool result = false;
  for (;;) {
    TF_INPUTPROCESSORPROFILE profile = {};
    ULONG fetched = 0;
    const HRESULT next_hr = profiles->Next(1, &profile, &fetched);
    if (next_hr != S_OK || fetched != 1) {
      break;
    }

    if (profile.dwProfileType != TF_PROFILETYPE_INPUTPROCESSOR ||
        profile.langid != 0x0411) {
      continue;
    }

    if (::IsEqualGUID(profile.clsid, mozc_tip_guid) &&
        ::IsEqualGUID(profile.guidProfile, mozc_profile_guid)) {
      continue;
    }

    const HRESULT other_hr = profile_mgr->ActivateProfile(
        TF_PROFILETYPE_INPUTPROCESSOR, profile.langid, profile.clsid,
        profile.guidProfile, nullptr, TF_IPPMF_FORSESSION);
    if (FAILED(other_hr)) {
      continue;
    }

    ::Sleep(700);
    if (ActivateMozkeyTsfProfile(profile_mgr, mozc_tip_guid,
                                 mozc_profile_guid, 500)) {
      result = true;
      break;
    }
  }

  profiles->Release();
  return result;
}

bool RefreshTsfProfileIconViaTemporaryKeyboardLayout(
    ITfInputProcessorProfileMgr* profile_mgr,
    const CLSID& mozc_tip_guid,
    const GUID& mozc_profile_guid) {
  if (profile_mgr == nullptr) {
    return false;
  }

  constexpr DWORD kLoadKeyboardFlags =
      KLF_SUBSTITUTE_OK | KLF_NOTELLSHELL;
  const HKL hkl = ::LoadKeyboardLayoutW(L"00000409", kLoadKeyboardFlags);

  CLSID null_clsid = CLSID_NULL;
  GUID null_guid = GUID_NULL;

  HRESULT keyboard_hr = E_FAIL;
  if (hkl != nullptr) {
    keyboard_hr = profile_mgr->ActivateProfile(
        TF_PROFILETYPE_KEYBOARDLAYOUT, 0x0409, null_clsid, null_guid,
        hkl, TF_IPPMF_FORSESSION);
  }

  ::Sleep(500);
  const bool mozc_activated = ActivateMozkeyTsfProfile(
      profile_mgr, mozc_tip_guid, mozc_profile_guid, 300);

  bool unloaded = true;
  if (hkl != nullptr) {
    unloaded = ::UnloadKeyboardLayout(hkl) != FALSE;
  }

  return SUCCEEDED(keyboard_hr) && mozc_activated && unloaded;
}

bool RefreshTsfProfileIcon() {
  HRESULT coinit_result = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool should_uninitialize =
      (coinit_result == S_OK || coinit_result == S_FALSE);

  bool result = false;
  if (SUCCEEDED(coinit_result) || coinit_result == RPC_E_CHANGED_MODE) {
    ITfInputProcessorProfileMgr* profile_mgr = nullptr;
    const HRESULT create_hr = ::CoCreateInstance(
        CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfInputProcessorProfileMgr,
        reinterpret_cast<void**>(&profile_mgr));

    if (SUCCEEDED(create_hr) && profile_mgr != nullptr) {
      CLSID mozc_tip_guid = {};
      GUID mozc_profile_guid = {};
      const HRESULT clsid_hr = ::CLSIDFromString(
          L"{10A67BC8-22FA-4A59-90DC-2546652C56BF}", &mozc_tip_guid);
      const HRESULT profile_guid_hr = ::CLSIDFromString(
          L"{186F700C-71CF-43FE-A00E-AACB1D9E6D3D}", &mozc_profile_guid);

      if (SUCCEEDED(clsid_hr) && SUCCEEDED(profile_guid_hr)) {
        result = RefreshTsfProfileIconViaInstalledInputProcessorProfile(
                     profile_mgr, mozc_tip_guid, mozc_profile_guid) ||
                 RefreshTsfProfileIconViaTemporaryKeyboardLayout(
                     profile_mgr, mozc_tip_guid, mozc_profile_guid);
      }

      profile_mgr->Release();
    }
  }

  if (should_uninitialize) {
    ::CoUninitialize();
  }

  return result;
}

#endif  // _WIN32
}  // namespace

void ConfigDialog::InitializeWindowsImeIconStyleControls() {
#ifndef _WIN32
  return;
#else   // _WIN32
  QWidget* group = new QWidget(widgetMisc);
  group->setObjectName(QStringLiteral("windowsImeIconStyleGroup"));
  group->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

  QVBoxLayout* group_layout = new QVBoxLayout(group);
  group_layout->setSpacing(0);
  group_layout->setContentsMargins(0, 0, 0, 0);

  QWidget* header = new QWidget(group);
  header->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

  QHBoxLayout* header_layout = new QHBoxLayout(header);
  header_layout->setSpacing(6);
  header_layout->setContentsMargins(9, 9, 9, 9);

  QLabel* title = new QLabel(TrConfigDialog("IME icon"), header);
  title->setObjectName(QStringLiteral("windowsImeIconStyleTitle"));
  header_layout->addWidget(title);

  QFrame* line = new QFrame(header);
  line->setObjectName(QStringLiteral("windowsImeIconStyleLine"));
  line->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);
  line->setFrameShape(QFrame::HLine);
  line->setFrameShadow(QFrame::Sunken);
  header_layout->addWidget(line);

  group_layout->addWidget(header);

  QWidget* body = new QWidget(group);
  body->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

  QGridLayout* body_layout = new QGridLayout(body);
  body_layout->setContentsMargins(24, 9, 24, 9);

  QLabel* label = new QLabel(TrConfigDialog("IME icon style"), body);
  label->setObjectName(QStringLiteral("windowsImeIconStyleLabel"));
  label->setMinimumHeight(24);

  QComboBox* combo = new QComboBox(body);
  combo->setObjectName(QStringLiteral("windowsImeIconStyleComboBox"));
  combo->setMinimumHeight(24);
  combo->setMinimumWidth(180);
  combo->setToolTip(TrConfigDialog(
      "Changes the IME icon shown next to the input mode indicator."));
  combo->addItem(TrConfigDialog("Default"),
                 static_cast<int>(
                     config::Config::WINDOWS_IME_ICON_DEFAULT));
  combo->addItem(
      TrConfigDialog("Monochrome (Light/Dark)"),
      static_cast<int>(
          config::Config::WINDOWS_IME_ICON_MONOCHROME_HIGH_CONTRAST));
  combo->addItem(TrConfigDialog("Monochrome (Black)"),
                 static_cast<int>(
                     config::Config::WINDOWS_IME_ICON_MONOCHROME_BLACK));
  combo->addItem(TrConfigDialog("Monochrome (White)"),
                 static_cast<int>(
                     config::Config::WINDOWS_IME_ICON_MONOCHROME_WHITE));

  body_layout->addWidget(label, 0, 0);
  body_layout->setColumnStretch(1, 1);
  body_layout->addWidget(combo, 0, 2);

  group_layout->addWidget(body);

  QLabel* note = new QLabel(
      TrConfigDialog("* Administrator approval may be required when applying "
                     "this setting. The taskbar and IME list icons may not "
                     "update immediately. If they do not update, restart "
                     "Windows."),
      group);
  note->setObjectName(QStringLiteral("windowsImeIconStyleNote"));
  note->setWordWrap(true);
  note->setContentsMargins(24, 0, 24, 9);
  group_layout->addWidget(note);

  const int insert_index = verticalLayout->indexOf(miscAdministrationWidget);
  verticalLayout->insertWidget(
      insert_index >= 0 ? insert_index : verticalLayout->count(), group);
#endif  // _WIN32
}

// TODO(taku)
// Actually ConvertFromProto and ConvertToProto are almost the same.
// The difference only SET_ and GET_. We would like to unify the twos.
namespace {
// Follow the Qt application's translation where provided. Existing .qm files
// predate this dynamically created section; Japanese OS users still receive a
// native Japanese fallback without forcing Japanese on English installations.
QString StatusUiText(const char* english, const char* japanese) {
  const QString translated = QCoreApplication::translate("ConfigDialog", english);
  if (translated != QString::fromUtf8(english)) return translated;
  return QLocale::system().language() == QLocale::Japanese
             ? QString::fromUtf8(japanese) : translated;
}


#if !defined(_WIN32) && !defined(__APPLE__)
// A settings-only sample. Never changes the globally active renderer style or
// writes config: the independent candidate/suggestion styles are built from
// the currently displayed controls and painted directly into this widget.
QColor PreviewRGBA(const renderer::RendererStyle::RGBAColor& c) {
  return QColor(std::clamp(static_cast<int>(std::lround(c.r())), 0, 255),
                std::clamp(static_cast<int>(std::lround(c.g())), 0, 255),
                std::clamp(static_cast<int>(std::lround(c.b())), 0, 255));
}

// Keep color labels legible at GNOME font sizes without making the settings
// page wider than the display.  Reflow actual row widgets (not duplicate
// controls) so existing objectName, signal connections, and config state stay
// unchanged across one/two-column transitions.
class LinuxResponsivePaletteGrid final : public QWidget {
 public:
  explicit LinuxResponsivePaletteGrid(QWidget* parent) : QWidget(parent) {
    grid_ = new QGridLayout(this);
    grid_->setContentsMargins(0, 0, 0, 0);
    grid_->setHorizontalSpacing(16);
    grid_->setVerticalSpacing(7);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
  }

  void AddColorRow(const QString& caption, QPushButton* button) {
    auto* row = new QWidget(this);
    auto* row_layout = new QHBoxLayout(row);
    row_layout->setContentsMargins(0, 0, 0, 0);
    row_layout->setSpacing(10);
    auto* label = new QLabel(caption, row);
    label->setWordWrap(false);
    label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    button->setParent(row);
    button->setFixedSize(84, 30);
    row_layout->addWidget(label, 1);
    row_layout->addWidget(button, 0, Qt::AlignRight);
    minimum_column_width_ = std::max(
        minimum_column_width_,
        QFontMetrics(label->font()).horizontalAdvance(caption) + 84 + 10 + 8);
    rows_.push_back(row);
  }

  void Complete() { Reflow(1); }

  QSize minimumSizeHint() const override {
    QSize hint = QWidget::minimumSizeHint();
    // A two-column layout must never force the containing scroll area to
    // exceed its viewport.  The one-column width is always sufficient.
    hint.setWidth(std::min(hint.width(), minimum_column_width_));
    return hint;
  }

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QWidget::resizeEvent(event);
    const int two_column_width = 2 * minimum_column_width_ + 16;
    Reflow(width() >= two_column_width ? 2 : 1);
  }

 private:
  void Reflow(int columns) {
    if (columns_ == columns) return;
    for (QWidget* row : rows_) grid_->removeWidget(row);
    for (size_t i = 0; i < rows_.size(); ++i) {
      grid_->addWidget(rows_[i], static_cast<int>(i) / columns,
                       static_cast<int>(i) % columns);
    }
    grid_->setColumnStretch(0, 1);
    grid_->setColumnStretch(1, columns == 2 ? 1 : 0);
    columns_ = columns;
    grid_->invalidate();
    updateGeometry();
  }

  QGridLayout* grid_ = nullptr;
  std::vector<QWidget*> rows_;
  int minimum_column_width_ = 0;
  int columns_ = 0;
};

class LinuxRendererAppearancePreview final : public QWidget {
 public:
  explicit LinuxRendererAppearancePreview(QWidget* parent) : QWidget(parent) {
    setFixedHeight(kFrameHeight + 2 * 28);  // Updated by Configure().
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAttribute(Qt::WA_TransparentForMouseEvents);
  }

  void Configure(
      const renderer::RendererStyle& style, int corner_radius,
      int opacity_percent, bool suggestion,
      const renderer::RendererStyleHandler::WindowShadowStyle& shadow) {
    style_.CopyFrom(style);
    radius_ = std::clamp(corner_radius, 0, 24);
    opacity_ = std::clamp(opacity_percent, 20, 100);
    suggestion_ = suggestion;
    shadow_ = shadow;
    const PreviewShadowMetrics metrics = ShadowMetrics();
    setFixedHeight(kFrameHeight + 2 * CandidateRowHeight() +
                   2 * metrics.margin_y);
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const PreviewShadowMetrics shadow_metrics = ShadowMetrics();
    const QRectF bounds(
        10 + shadow_metrics.margin_x, 8 + shadow_metrics.margin_y,
        std::max(0, width() - 20 - 2 * shadow_metrics.margin_x),
        std::max(0, height() - 16 - 2 * shadow_metrics.margin_y));
    if (bounds.width() < 30 || bounds.height() < 40) return;

    // The real Qt shadow is rasterized by QtWindowShadow. This embedded
    // preview uses a compact approximation, preserving direction, intensity
    // and the zero-size/zero-opacity behavior without opening a popup.
    if (shadow_metrics.spread > 0) {
      painter.setPen(Qt::NoPen);
      const QRectF shadow_bounds = bounds.translated(
          shadow_metrics.dx, shadow_metrics.dy);
      const double layer_opacity =
          std::clamp(shadow_.opacity_percent, 0u, 100u) /
          (100.0 * shadow_metrics.spread);
      for (int layer = shadow_metrics.spread; layer >= 1; --layer) {
        QColor shade(Qt::black);
        shade.setAlphaF(layer_opacity);
        painter.setBrush(shade);
        painter.drawRoundedRect(
            shadow_bounds.adjusted(-layer, -layer, layer, layer),
            radius_ + layer, radius_ + layer);
      }
    }

    const auto& text_style = style_.candidate_style();
    QColor background = PreviewRGBA(text_style.background_color());
    background.setAlpha((255 * opacity_) / 100);
    const QColor border = PreviewRGBA(style_.border_color());
    painter.setPen(QPen(border, 1));
    painter.setBrush(background);
    painter.drawRoundedRect(bounds, radius_, radius_);

    const QFont candidate_font = CandidateFont();
    const QFontMetrics metrics(candidate_font);
    const int row_height = CandidateRowHeight();
    const int start_y = static_cast<int>(bounds.top()) + 5;
    // Reserve a narrow strip for the renderer's page indicator.
    const int row_width = static_cast<int>(bounds.width()) - 19;
    if (start_y + 2 * row_height + 16 >= bounds.bottom()) return;

    const QColor foreground = PreviewRGBA(text_style.foreground_color());
    const QColor shortcut = PreviewRGBA(
        style_.shortcut_style().foreground_color());
    const QColor description = PreviewRGBA(
        style_.description_style().foreground_color());
    const QColor focused = PreviewRGBA(style_.focused_background_color());
    const QColor focused_border = PreviewRGBA(style_.focused_border_color());
    const QColor shortcut_background = PreviewRGBA(
        style_.shortcut_style().background_color());
    const QColor footer_text = PreviewRGBA(
        style_.footer_style().foreground_color());
    const QColor scrollbar_background = PreviewRGBA(
        style_.scrollbar_background_color());
    const QColor scrollbar_indicator = PreviewRGBA(
        style_.scrollbar_indicator_color());
    painter.setFont(candidate_font);
    const QStringList samples = suggestion_
        ? QStringList{QString::fromUtf8("こんにちは"),
                      QString::fromUtf8("今晩は")}
        : QStringList{QString::fromUtf8("今日は"),
                      QString::fromUtf8("きょうは")};
    for (int i = 0; i < samples.size(); ++i) {
      const int y = start_y + i * row_height;
      const QRect row(static_cast<int>(bounds.left()) + 5, y, row_width,
                      row_height);
      if (i == 0) {
        painter.fillRect(row, focused);
        painter.setPen(QPen(focused_border, 1));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(row.adjusted(0, 0, -1, -1));
      }
      painter.fillRect(QRect(row.left() + 4, row.top() + 3, 24,
                             std::max(0, row.height() - 6)),
                       shortcut_background);
      painter.setPen(shortcut);
      painter.drawText(QRect(row.left() + 6, row.top(), 22, row.height()),
                       Qt::AlignVCenter, QString::number(i + 1));
      const int description_width = row.width() >= 175 ? 50 : 0;
      painter.setPen(foreground);
      painter.drawText(QRect(row.left() + 31, row.top(),
                             std::max(0, row.width() - 42 - description_width),
                             row.height()),
                       Qt::AlignVCenter | Qt::TextSingleLine,
                       metrics.elidedText(samples.at(i), Qt::ElideRight,
                           std::max(0, row.width() - 42 - description_width)));
      if (description_width > 0) {
        painter.setPen(description);
        painter.drawText(QRect(row.right() - description_width, row.top(),
                               description_width, row.height()),
                         Qt::AlignVCenter | Qt::AlignRight,
                         QString::fromUtf8("説明"));
      }
    }
    const QRectF scrollbar_track(bounds.right() - 11, start_y, 5,
                                 2 * row_height);
    painter.fillRect(scrollbar_track, scrollbar_background);
    painter.fillRect(QRectF(scrollbar_track.left(), scrollbar_track.top(),
                            scrollbar_track.width(), row_height),
                     scrollbar_indicator);

    const int footer_y = start_y + 2 * row_height + 5;
    const QRectF footer_rect(bounds.left() + 1, footer_y,
                             bounds.width() - 2, 24);
    QLinearGradient footer_gradient(footer_rect.topLeft(),
                                    footer_rect.bottomLeft());
    footer_gradient.setColorAt(0.0, PreviewRGBA(style_.footer_top_color()));
    footer_gradient.setColorAt(1.0, PreviewRGBA(style_.footer_bottom_color()));
    painter.fillRect(footer_rect, footer_gradient);
    if (style_.footer_border_colors_size() > 0) {
      painter.setPen(PreviewRGBA(style_.footer_border_colors(0)));
      painter.drawLine(footer_rect.topLeft(), footer_rect.topRight());
    }
    painter.setPen(footer_text);
    painter.setFont(font());
    painter.drawText(footer_rect.adjusted(5, 0, -5, 0),
                     Qt::AlignVCenter | Qt::AlignRight,
                     QStringLiteral("1 / 5"));
  }

 private:
  struct PreviewShadowMetrics {
    int spread = 0;
    double dx = 0;
    double dy = 0;
    int margin_x = 0;
    int margin_y = 0;
  };

  PreviewShadowMetrics ShadowMetrics() const {
    PreviewShadowMetrics metrics;
    if (shadow_.size == 0 || shadow_.opacity_percent == 0) {
      return metrics;
    }
    // Compress large pixel distances for the embedded sample. The editable
    // values themselves are not scaled when written to the Config proto.
    metrics.spread = std::max(1, static_cast<int>(std::lround(
        24.0 * std::sqrt(std::min(shadow_.size, 96u) / 96.0))));
    const double distance =
        18.0 * std::sqrt(std::min(shadow_.distance, 96u) / 96.0);
    const double radians = (shadow_.angle_degrees % 360u) *
                           3.141592653589793 / 180.0;
    metrics.dx = std::cos(radians) * distance;
    metrics.dy = std::sin(radians) * distance;
    metrics.margin_x =
        static_cast<int>(std::ceil(metrics.spread + std::abs(metrics.dx) + 3));
    metrics.margin_y =
        static_cast<int>(std::ceil(metrics.spread + std::abs(metrics.dy) + 3));
    return metrics;
  }

  // paintEvent() uses the same row metrics as the layout calculation.
  // 58 = 8 (top outer) + 5 (row inset) + 5 (footer gap) +
  //      24 (footer) + 8 (inner bottom) + 8 (bottom outer).
  static constexpr int kFrameHeight = 58;
  QFont CandidateFont() const {
    const auto& text_style = style_.candidate_style();
    QFont candidate_font = font();
    if (!text_style.font_name().empty()) {
      candidate_font.setFamily(QString::fromStdString(text_style.font_name()));
    }
    if (text_style.font_size() > 0) {
      candidate_font.setPixelSize(std::max(1, static_cast<int>(
          std::lround(text_style.font_size()))));
    }
    candidate_font.setWeight(static_cast<QFont::Weight>(
        std::clamp(text_style.font_weight(), 100, 900)));
    return candidate_font;
  }
  int CandidateRowHeight() const {
    return std::clamp(QFontMetrics(CandidateFont()).height() + 10, 24, 40);
  }
  renderer::RendererStyle style_;
  int radius_ = 6;
  int opacity_ = 100;
  bool suggestion_ = false;
  renderer::RendererStyleHandler::WindowShadowStyle shadow_;
};

renderer::RendererStyle BuildLinuxAppearancePreviewStyle(
    const config::Config& config, bool suggestion,
    renderer::SystemColorTheme system_theme) {
  const auto candidate_theme = renderer::ResolveRendererWindowColorTheme(
      config.candidate_window_color_theme(), system_theme);
  const auto theme = suggestion
      ? renderer::ResolveDependentRendererWindowColorTheme(
            config.suggest_window_color_theme(), candidate_theme,
            system_theme)
      : candidate_theme;
  const bool follow = suggestion &&
      config.suggest_window_color_theme() ==
          config::Config::RENDERER_WINDOW_COLOR_FOLLOW_CANDIDATE;
  const auto& colors = suggestion && !follow
      ? config.suggest_window_custom_color_palette()
      : config.candidate_window_custom_color_palette();

  renderer::RendererStyle style;
  renderer::RendererStyleHandler::GetDefaultRendererStyle(&style);
  renderer::RendererStyleHandler::ApplyCandidateWindowTheme(
      theme == config::Config::RENDERER_WINDOW_COLOR_DARK, &style);
  if (theme == config::Config::RENDERER_WINDOW_COLOR_CUSTOM) {
    renderer::RendererStyleHandler::ApplyCandidateWindowCustomColors(
        colors.background_color(), colors.text_color(),
        colors.selected_background_color(), colors.selected_border_color(),
        colors.border_color(), colors.shortcut_text_color(),
        colors.shortcut_background_color(), colors.description_text_color(),
        colors.footer_text_color(), colors.footer_background_color(),
        colors.footer_border_color(), colors.scrollbar_background_color(),
        colors.scrollbar_indicator_color(), &style);
  }

  const std::string& legacy_font = config.candidate_ruby_font_name();
  const std::string font_name = suggestion
      ? (config.has_suggest_window_font_name()
             ? config.suggest_window_font_name() : legacy_font)
      : (config.has_candidate_window_font_name()
             ? config.candidate_window_font_name() : legacy_font);
  renderer::RendererStyleHandler::ApplyCandidateRubyFont(font_name, &style);
  style.mutable_candidate_style()->set_font_weight(static_cast<int>(
      suggestion ? config.suggest_window_font_weight()
                 : config.candidate_window_font_weight()));
  renderer::RendererStyleHandler::ApplyCandidateWindowSize(
      suggestion ? config.suggest_window_size_percent()
                 : config.candidate_window_size_percent(), &style);
  return style;
}
// Explicit refresh also covers a reload where color buttons change while
// theme, font and spin values stay identical (so no Qt change signals fire).
void RefreshLinuxAppearancePreviews(QObject* parent,
                                    const config::Config& config) {
  renderer::SystemColorTheme system_theme = renderer::GetSystemColorTheme();
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
  system_theme = QGuiApplication::styleHints()->colorScheme() ==
                         Qt::ColorScheme::Dark
                     ? renderer::SystemColorTheme::kDark
                     : renderer::SystemColorTheme::kLight;
#endif
  const auto refresh = [&](const char* name, bool suggestion) {
    auto* preview = static_cast<LinuxRendererAppearancePreview*>(
        parent->findChild<QWidget*>(QString::fromLatin1(name)));
    if (preview == nullptr) return;
    renderer::RendererStyleHandler::WindowShadowStyle shadow;
    shadow.size = suggestion ? config.suggest_window_shadow_size()
                             : config.candidate_window_shadow_size();
    shadow.opacity_percent = suggestion
        ? config.suggest_window_shadow_opacity_percent()
        : config.candidate_window_shadow_opacity_percent();
    shadow.angle_degrees = suggestion
        ? config.suggest_window_shadow_angle_degrees()
        : config.candidate_window_shadow_angle_degrees();
    shadow.distance = suggestion ? config.suggest_window_shadow_distance()
                                 : config.candidate_window_shadow_distance();
    preview->Configure(
        BuildLinuxAppearancePreviewStyle(config, suggestion, system_theme),
        static_cast<int>(suggestion
            ? config.suggest_window_custom_corner_radius()
            : config.candidate_window_custom_corner_radius()),
        static_cast<int>(suggestion
            ? config.suggest_window_opacity_percent()
            : config.candidate_window_opacity_percent()),
        suggestion, shadow);
  };
  refresh("linuxCandidateAppearancePreview", false);
  refresh("linuxSuggestionAppearancePreview", true);
}
#endif  // !defined(_WIN32) && !defined(__APPLE__)

// Presets own the entire style, except the enabled state.  Default font and
// automatic placement are intentional parts of each preset.
config::Config::ConversionStatusIndicatorStyle ConversionStatusPreset(int preset) {
  config::Config::ConversionStatusIndicatorStyle style;
  if (preset == 1) {
    style.set_shape(config::Config::CONVERSION_STATUS_CIRCLE);
    style.set_label(config::Config::CONVERSION_STATUS_COLOR_ONLY);
    style.set_height(14);
    style.set_opacity_percent(90);
    style.set_shadow_size(0);
    style.set_shadow_opacity_percent(0);
    style.set_shadow_distance(0);
  } else if (preset == 2) {
    style.set_width(84);
    style.set_height(27);
    style.set_font_size(13);
  }
  return style;
}

// Compare logical values, not SerializeAsString(): proto2 field presence is
// different for freshly created defaults and settings saved by the UI.
bool SameConversionStatusStyle(
    const config::Config::ConversionStatusIndicatorStyle& a,
    const config::Config::ConversionStatusIndicatorStyle& b) {
  return a.shape() == b.shape() && a.label() == b.label() &&
         a.placement() == b.placement() &&
         a.mozc_color() == b.mozc_color() &&
         a.zenz_pending_color() == b.zenz_pending_color() &&
         a.zenz_color() == b.zenz_color() &&
         a.reading_color() == b.reading_color() &&
         a.text_color() == b.text_color() &&
         a.border_color() == b.border_color() &&
         a.width() == b.width() && a.height() == b.height() &&
         a.font_size() == b.font_size() &&
         a.font_family() == b.font_family() &&
         a.corner_radius() == b.corner_radius() &&
         a.border_width() == b.border_width() &&
         a.opacity_percent() == b.opacity_percent() &&
         a.shadow_size() == b.shadow_size() &&
         a.shadow_opacity_percent() == b.shadow_opacity_percent() &&
         a.shadow_angle_degrees() == b.shadow_angle_degrees() &&
         a.shadow_distance() == b.shadow_distance() &&
         a.offset_x() == b.offset_x() && a.offset_y() == b.offset_y() &&
         a.gap() == b.gap();
}

class ConversionStatusPreviewWidget final : public QWidget {
 public:
  explicit ConversionStatusPreviewWidget(QWidget* parent) : QWidget(parent) {
    setFixedHeight(98);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAutoFillBackground(false);
  }
  void Configure(const config::Config::ConversionStatusIndicatorStyle& style) {
    style_.CopyFrom(style);
    update();
  }

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QWidget::resizeEvent(event);
    const int desired = width() < 520 ? 166 : 98;
    if (height() != desired) setFixedHeight(desired);
  }
  void paintEvent(QPaintEvent*) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QColor canvas = palette().color(QPalette::Base);
    QColor edge = palette().color(QPalette::Mid);
    edge.setAlpha(90);
    p.setPen(Qt::NoPen);
    p.setBrush(canvas);
    p.drawRoundedRect(QRectF(rect()), 9, 9);
    p.setPen(QPen(edge, 1));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 9, 9);

    // Four independent status samples.  At narrow widths, flow into two rows.
    // Neither the host application's preedit nor ruby affects this preview.
    const int columns = width() < 520 ? 2 : 4;
    const int rows = 4 / columns;
    const double cell_width = (width() - 20.0) / columns;
    const double cell_height = (height() - 12.0) / rows;
    const QString labels[4] = {
        StatusUiText("Reading", "入力中"), QStringLiteral("Mozc"),
        StatusUiText("AI processing", "AI 処理中"),
        StatusUiText("AI applied", "AI 適用済み")};
    using DisplayStatus = renderer::ConversionDisplayStatus;
    constexpr DisplayStatus statuses[4] = {
        DisplayStatus::kReading, DisplayStatus::kMozc,
        DisplayStatus::kZenzPending, DisplayStatus::kZenz};
    const bool japanese = QLocale::system().language() == QLocale::Japanese;
    for (int state = 0; state < 4; ++state) {
      const int col = state % columns;
      const int row = state / columns;
      const QRectF cell(10.0 + col * cell_width,
                        6.0 + row * cell_height, cell_width, cell_height);
      p.save();
      p.setClipRect(cell.adjusted(1, 1, -1, -1));
      QFont caption_font = font();
      caption_font.setPointSizeF(std::max(8.0, caption_font.pointSizeF() - 1.0));
      p.setFont(caption_font);
      p.setPen(palette().color(QPalette::Text));
      p.drawText(QRectF(cell.left() + 3, cell.top() + 2, cell.width() - 6, 18),
                 Qt::AlignHCenter | Qt::AlignVCenter, labels[state]);
      const renderer::QtConversionBadge badge(style_, statuses[state], font(),
                                               false, japanese);
      const QRect ink = badge.bounds();
      const double zoom = std::clamp(std::min((cell.width() - 14) / ink.width(),
                                               (cell.height() - 30) / ink.height()),
                                     0.1, 1.0);
      p.translate(cell.center().x(), cell.center().y() + 10);
      p.scale(zoom, zoom);
      p.translate(-QRectF(ink).center());
      badge.Draw(p);
      p.restore();
    }
  }

 private:
  config::Config::ConversionStatusIndicatorStyle style_;
};
#ifdef _WIN32
// Keep the standard palette constants in one place: the live preview and
// "Load light/dark colors" actions must use exactly the same values.
// These are the palettes used by renderer/win32/indicator_window.cc.
struct ModeIndicatorPalette {
  uint32_t background;
  uint32_t border;
  uint32_t shadow;
  uint32_t text;
};

constexpr ModeIndicatorPalette kModeIndicatorLightPalettes[3] = {
    {0xf5f8fc, 0x5c7491, 0x788291, 0x1c2634},
    {0xebfcf8, 0x24968c, 0x69918a, 0x124e48},
    {0xf4f4ff, 0x626cd7, 0x78789b, 0x303469},
};
constexpr ModeIndicatorPalette kModeIndicatorDarkPalettes[3] = {
    {0x1e2634, 0x6082aa, 0x000000, 0xebf2fa},
    {0x14403d, 0x46beb4, 0x000000, 0xf5ffff},
    {0x2a2c46, 0x7e87f5, 0x000000, 0xf5f5ff},
};

// Read the editor controls directly so that the preview includes unsaved
// changes. The real overlay uses BalloonImage/GDI; this is a Qt approximation
// with the same theme colors, nominal geometry and mode labels.
class ModeIndicatorPreviewWidget final : public QWidget {
 public:
  ModeIndicatorPreviewWidget(QWidget* settings, QWidget* parent)
      : QWidget(parent), settings_(settings) {
    setFixedHeight(122);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAutoFillBackground(false);
  }

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QWidget::resizeEvent(event);
    // Three labels and compact glyphs fit side by side above 310 logical px.
    // At 150% Windows scaling, a visually wide preview can be <450 logical px.
    const int desired = width() < 310 ? 224 : 122;
    if (height() != desired) setFixedHeight(desired);
  }

  void paintEvent(QPaintEvent*) override {
    const auto& defaults = GetDefaultModeIndicatorCustomStyle();
    auto spin = [this](const char* name, int fallback) {
      const auto* widget = settings_->findChild<QSpinBox*>(name);
      return widget != nullptr ? widget->value() : fallback;
    };
    auto color = [this](const char* name, uint32_t fallback) {
      return GetColorButtonRgb(settings_->findChild<QPushButton*>(name),
                               fallback);
    };
    const auto* theme_combo =
        settings_->findChild<QComboBox*>("modeIndicatorThemeComboBox");
    const int theme = theme_combo != nullptr
        ? theme_combo->currentData().toInt()
        : static_cast<int>(config::Config::WINDOWS_MODE_INDICATOR_THEME_SYSTEM);
    const bool custom = theme ==
        static_cast<int>(config::Config::WINDOWS_MODE_INDICATOR_THEME_CUSTOM);
    const bool dark = renderer::ResolveWindowsModeIndicatorTheme(
        static_cast<config::Config::WindowsModeIndicatorTheme>(theme),
        renderer::GetSystemColorTheme()) == renderer::SystemColorTheme::kDark;

    const ModeIndicatorPalette custom_colors[3] = {
        {color("modeIndicatorAsciiBackgroundColorButton", defaults.ascii_background_color()),
         color("modeIndicatorAsciiBorderColorButton", defaults.ascii_border_color()),
         color("modeIndicatorAsciiShadowColorButton", defaults.ascii_shadow_color()),
         color("modeIndicatorAsciiTextColorButton", defaults.ascii_text_color())},
        {color("modeIndicatorHiraganaBackgroundColorButton", defaults.hiragana_background_color()),
         color("modeIndicatorHiraganaBorderColorButton", defaults.hiragana_border_color()),
         color("modeIndicatorHiraganaShadowColorButton", defaults.hiragana_shadow_color()),
         color("modeIndicatorHiraganaTextColorButton", defaults.hiragana_text_color())},
        {color("modeIndicatorKatakanaBackgroundColorButton", defaults.katakana_background_color()),
         color("modeIndicatorKatakanaBorderColorButton", defaults.katakana_border_color()),
         color("modeIndicatorKatakanaShadowColorButton", defaults.katakana_shadow_color()),
         color("modeIndicatorKatakanaTextColorButton", defaults.katakana_text_color())},
    };
    const ModeIndicatorPalette* palettes = custom ? custom_colors
        : (dark ? kModeIndicatorDarkPalettes : kModeIndicatorLightPalettes);
    const int chip_width = custom
        ? spin("modeIndicatorWidthSpinBox", defaults.width()) : 36;
    const int chip_height = custom
        ? spin("modeIndicatorHeightSpinBox", defaults.height()) : 28;
    const int corner = custom
        ? spin("modeIndicatorCornerRadiusSpinBox", defaults.corner_radius()) : 8;
    const int label_size = custom
        ? spin("modeIndicatorLabelSizeSpinBox", defaults.label_size()) : 12;
    const int border = custom
        ? spin("modeIndicatorBorderThicknessSpinBox", defaults.border_thickness()) : 1;
    const int blur = custom
        ? spin("modeIndicatorShadowBlurSpinBox", defaults.shadow_blur()) : 4;
    const int opacity = custom
        ? spin("modeIndicatorShadowOpacitySpinBox", defaults.shadow_opacity_percent())
        : (dark ? 25 : 22);
    const int shadow_x = custom
        ? spin("modeIndicatorShadowOffsetXSpinBox", defaults.shadow_offset_x()) : 0;
    const int shadow_y = custom
        ? spin("modeIndicatorShadowOffsetYSpinBox", defaults.shadow_offset_y()) : 1;

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(palette().color(QPalette::Base));
    painter.drawRoundedRect(QRectF(rect()), 9, 9);
    QColor outline = palette().color(QPalette::Mid);
    outline.setAlpha(90);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(outline, 1));
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 9, 9);

    const bool narrow = width() < 310;
    const double cell_width = narrow ? width() - 20.0 : (width() - 20.0) / 3;
    const double cell_height = narrow ? (height() - 12.0) / 3 : height() - 12.0;
    const QString captions[3] = {
        StatusUiText("Alphanumeric", "英数"),
        StatusUiText("Hiragana", "ひらがな"),
        StatusUiText("Katakana", "カタカナ")};
    const QString glyphs[3] = {
        QStringLiteral("A"), QString::fromUtf8("あ"), QString::fromUtf8("ア")};
    QFont caption_font = font();
    caption_font.setPointSizeF(std::max(8.0, caption_font.pointSizeF() - 1.0));
    QFont glyph_font = font();
    glyph_font.setPointSize(std::clamp(label_size, 8, 32));

    for (int i = 0; i < 3; ++i) {
      const QRectF cell(10.0 + (narrow ? 0 : i) * cell_width,
                        6.0 + (narrow ? i : 0) * cell_height,
                        cell_width, cell_height);
      painter.save();
      painter.setClipRect(cell.adjusted(2, 2, -2, -2));
      painter.setFont(caption_font);
      painter.setPen(palette().color(QPalette::Text));
      painter.drawText(QRectF(cell.left(), cell.top() + 2,
                              cell.width(), 19),
                       Qt::AlignCenter, captions[i]);
      const double shadow_extent = blur * 2.0 +
          std::max(std::abs(shadow_x), std::abs(shadow_y));
      const double scale = std::clamp(std::min(
          (cell.width() - 18.0) / (chip_width + shadow_extent + 6.0),
          (cell.height() - 30.0) / (chip_height + shadow_extent + 6.0)),
          0.1, 1.0);
      painter.translate(cell.center().x(), cell.center().y() + 10);
      painter.scale(scale, scale);
      const QRectF chip(-chip_width / 2.0, -chip_height / 2.0,
                        chip_width, chip_height);
      const double radius = std::clamp(static_cast<double>(corner), 0.0,
                                       std::min(chip.width(), chip.height()) / 2.0);
      for (int spread = blur; spread > 0 && opacity > 0; --spread) {
        QColor shade = RgbHexToQColor(palettes[i].shadow);
        shade.setAlpha(std::clamp(opacity * (blur - spread + 1) * 255 /
                                  (blur * 100 * 2), 0, 255));
        painter.setPen(Qt::NoPen);
        painter.setBrush(shade);
        painter.drawRoundedRect(
            chip.adjusted(-spread, -spread, spread, spread)
                .translated(shadow_x, shadow_y),
            radius + spread, radius + spread);
      }
      painter.setBrush(RgbHexToQColor(palettes[i].background));
      painter.setPen(border > 0
                         ? QPen(RgbHexToQColor(palettes[i].border), border)
                         : QPen(Qt::NoPen));
      painter.drawRoundedRect(chip, radius, radius);
      painter.setPen(RgbHexToQColor(palettes[i].text));
      painter.setFont(glyph_font);
      painter.drawText(chip, Qt::AlignCenter | Qt::TextSingleLine, glyphs[i]);
      painter.restore();
    }
  }

 private:
  QWidget* settings_;
};
#endif  // _WIN32

#if defined(_WIN32) || defined(__APPLE__)
// Qt paints the preview, but v7 geometry and contrast policy are shared with
// the native renderer. Never create a native renderer window or save config
// while editing. Use measured sample text rather than a fixed-size mockup.
void PaintRefinedCandidatePreview(
    QPainter& painter, const QRectF& available, const QFont& base_font,
    const CandidateWindowPaletteDefaults& palette, bool suggestion,
    int size_percent, int corner, int opacity, int spread, int shadow_opacity,
    int distance, int angle, const CandidatePresentation& presentation) {
  namespace appearance = renderer::candidate_appearance;
  const auto mode = appearance::NormalizeSelectionMode(presentation.selection_style());
  const uint32_t preferred_selection_color = presentation.has_selection_color()
      ? presentation.selection_color() : palette.selected_border_color;
  renderer::RendererStyle style;
  renderer::RendererStyleHandler::GetDefaultRendererStyle(&style);
  renderer::RendererStyleHandler::ApplyCandidateWindowSize(
      std::clamp(size_percent, 80, 300), &style);
  const auto role_font = [&](const renderer::RendererStyle::TextStyle& role,
                             bool candidate, double factor = 1.0) {
    QFont font = base_font;
    if (!candidate) {
      font.setWeight(QFont::Normal);
    }
    if (role.has_font_size() && role.font_size() > 0) {
      font.setPixelSize(std::max(1, static_cast<int>(
          std::lround(role.font_size() * factor))));
    } else if (factor != 1.0) {
      const QFontMetricsF metrics(font);
      font.setPixelSize(std::max(1, static_cast<int>(
          std::lround(metrics.height() * factor))));
    }
    return font;
  };
  const QFont value_font = role_font(style.candidate_style(), true);
  const QFont shortcut_font = role_font(style.shortcut_style(), false);
  const QFont description_font = role_font(style.description_style(), false);
  const QFont footer_font = role_font(style.footer_style(), false);
  const QFont label_font = role_font(style.footer_style(), false,
                                     appearance::kFooterLabelFontScale);
  const auto measure = [](const QFont& font, const QString& text) {
    const QFontMetricsF metrics(font);
    return Size(static_cast<int>(std::ceil(metrics.horizontalAdvance(text))),
                static_cast<int>(std::ceil(metrics.height())));
  };
  const auto to_qrect = [](const Rect& rect) {
    return QRectF(rect.Left(), rect.Top(), rect.Width(), rect.Height());
  };
  constexpr int kRows = 3;
  enum Column { kAccent, kShortcut, kGap1, kValue, kGap2, kDescription,
                kMarker, kColumns };
  const QString values[kRows] = {QStringLiteral("進める"),
                                 QStringLiteral("勧める"),
                                 QStringLiteral("すすめる")};
  const QString description = QStringLiteral("ひらがな");
  const QString label = QString::fromStdString(
      key_display::DefaultCandidateActionLabel(suggestion));
#ifdef __APPLE__
  constexpr int edge = 0;  // Native Mac layout has no extra body edge row.
#else
  const int edge = suggestion ? appearance::kCompactBodyEdgePadding
                              : appearance::kBodyEdgePadding;
#endif
  const QString index = presentation.fixed_pages() ? QStringLiteral("1/2")
                                                   : QStringLiteral("1/6");
  const int border = appearance::CandidateChromeSafeInset(corner, 1);
  const int base_padding = std::max({0, style.row_rect_padding(),
      suggestion ? 0 : appearance::kHorizontalConversionPadding});
  const int padding = appearance::CandidateSelectionHorizontalPadding(
      base_padding, 1.0, mode);
  renderer::TableLayout layout;
  layout.Initialize(kRows, kColumns);
  layout.SetWindowBorder(border);
  layout.SetRowRectPadding(padding, appearance::AdjustCandidateSpacing(
      base_padding, presentation.spacing_adjustment(), 1.0, mode,
      appearance::CandidateStandardSpacingAdjustment(
          /*vertical=*/false, /*conversion=*/!suggestion)));
  layout.SetVScrollBar(appearance::CandidateScrollbarReservation(
      std::max(1, style.scrollbar_width()), appearance::kScrollbarExtraWidth,
      appearance::kScrollbarMinimumVisibleWidth, appearance::kScrollbarInset));
  layout.EnsureHeaderSize(Size(0, edge));
  if (mode == appearance::SelectionMode::kAccent) {
    layout.EnsureCellSize(kAccent, Size(appearance::kAccentGutter, 0));
  }
#ifdef __APPLE__
  // Mirror CandidateView's logical-point metrics; Qt's rasterization remains
  // illustrative. AppKit pads text cells using the renderer TextStyle.
  const auto measure_role = [&](const QFont& font, const QString& text,
                                const renderer::RendererStyle::TextStyle& role) {
    Size size = measure(font, text);
    size.width += role.left_padding() + role.right_padding();
    return size;
  };
  layout.EnsureCellSize(kGap1, measure(
      role_font(style.gap1_style(), false), QStringLiteral(" ")));
  for (int i = 0; i < kRows; ++i) {
    layout.EnsureCellSize(kShortcut, measure_role(shortcut_font,
        QString::number(i + 1), style.shortcut_style()));
    layout.EnsureCellSize(kValue, measure_role(value_font,
        values[i] + QStringLiteral("  "), style.candidate_style()));
  }
  layout.EnsureCellSize(kDescription, measure_role(description_font,
      description, style.description_style()));
  layout.EnsureColumnsWidth(kValue, kDescription,
      measure(value_font, QString::fromStdString(
          style.column_minimum_width_string())).width);
#else
  layout.EnsureCellSize(kGap1, measure(value_font, QStringLiteral(" ")));
  layout.EnsureCellSize(kGap2, measure(value_font, QStringLiteral("   ")));
  for (int i = 0; i < kRows; ++i) {
    layout.EnsureCellSize(kShortcut, measure(shortcut_font,
        QStringLiteral(" %1 ").arg(i + 1)));
    layout.EnsureCellSize(kValue, measure(value_font, values[i]));
  }
  layout.EnsureCellSize(kDescription,
                        measure(description_font, description + QStringLiteral(" ")));
#endif
  layout.EnsureCellSize(kMarker, Size(
      appearance::CandidateInformationMarkerReservation(
          appearance::kInformationMarkerThickness,
          appearance::kInformationMarkerTrailingGap,
          appearance::kInformationMarkerTextGap, padding), 0));
#ifdef __APPLE__
  const Size label_size = label.isEmpty() ? Size() : measure_role(
      label_font, label, style.footer_style());
  const Size index_size = measure_role(footer_font, index, style.footer_style());
  const int label_gap = label.isEmpty() ? 0 : appearance::kFooterHorizontalPadding;
#else
  const Size label_size = measure(label_font, QStringLiteral(" ") + label + QStringLiteral(" "));
  const Size index_size = measure(footer_font, index);
  constexpr int label_gap = 0;
#endif
  Size footer_size = appearance::PadCandidateFooter(
      Size(label_size.width + label_gap + index_size.width,
           std::max(label_size.height, index_size.height)),
      appearance::kFooterHorizontalPadding,
      appearance::kFooterVerticalPadding,
      appearance::kFooterSeparatorHeight);
  footer_size.height += edge;
  layout.EnsureFooterSize(footer_size);
  layout.FreezeLayout();
  const Size size = layout.GetTotalSize();
  if (size.width <= 0 || size.height <= 0 || available.isEmpty()) {
    return;
  }
  // Account for the shadow when fitting the complete natural layout. The
  // sample is scaled as a whole, including font, corner and marker metrics.
  const int shadow_extent = spread > 0 && shadow_opacity > 0
      ? spread + distance : 0;
  const double scale = std::min({1.20,
      available.width() / (size.width + 2.0 * shadow_extent),
      available.height() / (size.height + 2.0 * shadow_extent)});
  painter.save();
  painter.translate(available.center());
  painter.scale(scale, scale);
  painter.translate(-size.width / 2.0, -size.height / 2.0);
  const QRectF window(0, 0, size.width, size.height);
  const double radius = std::clamp<double>(corner, 0.0,
      std::min(size.width, size.height) / 2.0);
  const double radians = angle * 3.141592653589793 / 180.0;
  const double dx = std::cos(radians) * distance;
  const double dy = std::sin(radians) * distance;
  // Shadow and font rasterization remain illustrative, as in the old preview.
  for (int i = std::min(spread, 16); i >= 1; --i) {
    QColor shade = Qt::black;
    shade.setAlpha(std::clamp(shadow_opacity * 255 /
        (100 * std::max(1, std::min(spread, 16))), 0, 255));
    painter.setPen(Qt::NoPen);
    painter.setBrush(shade);
    painter.drawRoundedRect(window.adjusted(-i, -i, i, i).translated(dx, dy),
                            radius + i, radius + i);
  }
  painter.setOpacity(opacity / 100.0);
  const auto rounded = [&](const Rect& r, int radius, uint32_t rgb) {
    if (r.IsRectEmpty()) return;
    painter.setPen(Qt::NoPen);
    painter.setBrush(RgbHexToQColor(rgb));
    painter.drawRoundedRect(to_qrect(r), radius, radius);
  };
  const uint32_t frame = appearance::ResolveSelectionContrastColor(
      palette.border_color, palette.background_color, appearance::kFrameContrast);
  painter.setPen(QPen(RgbHexToQColor(frame), 1));
  painter.setBrush(RgbHexToQColor(palette.background_color));
  painter.drawRoundedRect(window.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
  QPainterPath clip;
  clip.addRoundedRect(window.adjusted(1, 1, -1, -1),
                      std::max(0.0, radius - 1), std::max(0.0, radius - 1));
  painter.setClipPath(clip);
  painter.fillRect(to_qrect(layout.GetColumnRect(kShortcut)),
                   RgbHexToQColor(palette.shortcut_background_color));
  const auto selection = appearance::MakeCandidateSelectionGeometry(
      layout.GetRowRect(0), false, layout.GetColumnRect(kAccent).Right(),
      appearance::kSelectionHorizontalInset, appearance::kSelectionVerticalInset,
      appearance::kSelectionAccentMargin,
      mode == appearance::SelectionMode::kAccent ? appearance::kSelectionAccentThickness : 0,
      appearance::kSelectionTextGap, appearance::kSelectionRadius);
  if (mode != appearance::SelectionMode::kOutline) {
    rounded(selection.background, selection.radius, palette.selected_background_color);
  }
  if (mode == appearance::SelectionMode::kOutline) {
    const auto inner = appearance::MakeCandidateSelectionInterior(selection, 1);
    rounded(selection.background, selection.radius,
        appearance::ResolveSelectionContrastColor(preferred_selection_color,
            palette.selected_background_color, appearance::kSelectionOutlineContrast));
    rounded(inner.background, inner.radius, palette.selected_background_color);
  } else if (mode == appearance::SelectionMode::kAccent && !selection.accent.IsRectEmpty()) {
    rounded(selection.accent, appearance::CandidateScrollbarRadius(selection.accent),
        appearance::ResolveSelectionAccent(preferred_selection_color,
                                          palette.selected_background_color));
  }
  const auto draw_text = [&](const Rect& rect, const QFont& font,
                             uint32_t color, int alignment, const QString& text) {
    painter.setFont(font);
    painter.setPen(RgbHexToQColor(color));
    painter.drawText(to_qrect(rect), alignment | Qt::AlignVCenter |
                     Qt::TextSingleLine, text);
  };
  for (int i = 0; i < kRows; ++i) {
    draw_text(layout.GetCellRect(i, kShortcut), shortcut_font,
              palette.shortcut_text_color, Qt::AlignHCenter, QString::number(i + 1));
    draw_text(layout.GetCellRect(i, kValue), value_font, palette.text_color,
              Qt::AlignLeft, values[i]);
  }
  draw_text(layout.GetCellRect(2, kDescription), description_font,
            palette.description_text_color, Qt::AlignLeft, description);
  const Rect marker = appearance::MakeCandidateInformationMarkerRect(
      layout.GetRowRect(0), false, appearance::kInformationMarkerThickness,
      appearance::kInformationMarkerTrailingGap,
      appearance::kInformationMarkerCrossInset);
  rounded(marker, appearance::CandidateScrollbarRadius(marker),
#ifdef __APPLE__
          palette.selected_border_color);
#else
          palette.scrollbar_indicator_color);
#endif
  const auto scrollbar = appearance::MakeCandidateScrollbarGeometry(
      layout.GetVScrollBarRect(), false, 0, appearance::kScrollbarInset,
      0, kRows - 1, 6);
  rounded(scrollbar.track, appearance::CandidateScrollbarRadius(scrollbar.track),
          palette.scrollbar_background_color);
  rounded(scrollbar.thumb, appearance::CandidateScrollbarRadius(scrollbar.thumb),
          appearance::ResolveSelectionContrastColor(
              palette.scrollbar_indicator_color, palette.scrollbar_background_color,
              appearance::kScrollbarThumbContrast));
  Rect footer = layout.GetFooterRect();
  footer.DeflateRect(0, edge, 0, 0);
  const Rect separator = appearance::InsetCandidateFooter(
      Rect(footer.Left(), footer.Top(), footer.Width(),
           appearance::kFooterSeparatorHeight),
      appearance::kFooterHorizontalPadding, 0);
  painter.fillRect(to_qrect(separator), RgbHexToQColor(
      appearance::ResolveSelectionContrastColor(palette.footer_border_color,
          palette.background_color, appearance::kFooterSeparatorContrast)));
  footer.DeflateRect(0, appearance::kFooterSeparatorHeight, 0, 0);
  painter.fillRect(to_qrect(footer), RgbHexToQColor(palette.footer_background_color));
  const auto footer_geometry = appearance::MakeCandidateFooterGeometry(
      appearance::InsetCandidateFooter(footer, appearance::kFooterHorizontalPadding,
                                       appearance::kFooterVerticalPadding),
      Size(), index_size.width);
#ifdef __APPLE__
  // The footer gap is a reserved lane, not text padding. Keep text within
  // its measured slot just as the native renderer does.
  Rect label_rect = footer_geometry.label;
  label_rect.DeflateRect(style.footer_style().left_padding(), 0,
      style.footer_style().right_padding() + label_gap, 0);
  Rect index_rect = footer_geometry.index;
  index_rect.DeflateRect(style.footer_style().left_padding(), 0,
      style.footer_style().right_padding(), 0);
  if (!label.isEmpty() && !label_rect.IsRectEmpty()) {
    draw_text(label_rect, label_font, palette.footer_text_color, Qt::AlignLeft, label);
  }
  draw_text(index_rect, footer_font, palette.footer_text_color, Qt::AlignRight, index);
#else
  draw_text(footer_geometry.label, label_font, palette.footer_text_color,
            Qt::AlignLeft, QStringLiteral(" ") + label + QStringLiteral(" "));
  draw_text(footer_geometry.index, footer_font, palette.footer_text_color,
            Qt::AlignRight, index);
#endif
  painter.restore();
}
#endif  // _WIN32 || __APPLE__

// A settings-only approximation of the renderer output.  This never creates
// a renderer window or writes to ConfigHandler: it reads the unsaved Qt widgets.
class RendererWindowAppearancePreview final : public QWidget {
 public:
  enum class Kind { kCandidate, kSuggestion, kRuby };

  RendererWindowAppearancePreview(QWidget* settings, Kind kind, QWidget* parent)
      : QWidget(parent), settings_(settings), kind_(kind) {
    setFixedHeight(170);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  }

  void Refresh() {
    if (isVisible()) {
      repaint();
    } else {
      update();
    }
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor base = palette().color(QPalette::Base);
    QColor outline = palette().color(QPalette::Mid);
    outline.setAlpha(95);
    painter.setPen(Qt::NoPen);
    painter.setBrush(base);
    painter.drawRoundedRect(QRectF(rect()), 8, 8);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(outline, 1));
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                            8, 8);

    auto get_value = [this](const QString& name, int fallback) {
      const QSpinBox* control = settings_->findChild<QSpinBox*>(name);
      return control ? control->value() : fallback;
    };
    auto get_theme = [this](const char* name) {
      return static_cast<config::Config::RendererWindowColorTheme>(
          GetComboCurrentData(FindComboBox(settings_, name),
                              config::Config::RENDERER_WINDOW_COLOR_AUTO));
    };

    const auto system_theme = renderer::GetSystemColorTheme();
    const auto candidate_theme = renderer::ResolveRendererWindowColorTheme(
        get_theme("candidateWindowColorThemeComboBox"), system_theme);
    const auto target_theme = kind_ == Kind::kCandidate
        ? candidate_theme
        : renderer::ResolveDependentRendererWindowColorTheme(
              get_theme(kind_ == Kind::kSuggestion
                            ? "suggestWindowColorThemeComboBox"
                            : "rubyWindowColorThemeComboBox"),
              candidate_theme, system_theme);
    const bool dark = target_theme ==
        config::Config::RENDERER_WINDOW_COLOR_DARK;
    const QString candidate_prefix = QStringLiteral("candidateWindow");
    const auto candidate_palette =
        candidate_theme == config::Config::RENDERER_WINDOW_COLOR_CUSTOM
            ? GetCandidatePaletteButtons(settings_, candidate_prefix,
                                         kLightCandidatePalette)
            : (candidate_theme == config::Config::RENDERER_WINDOW_COLOR_DARK
                   ? kDarkCandidatePalette : kLightCandidatePalette);

    const bool follows_candidate = kind_ != Kind::kCandidate &&
        get_theme(kind_ == Kind::kSuggestion
                      ? "suggestWindowColorThemeComboBox"
                      : "rubyWindowColorThemeComboBox") ==
            config::Config::RENDERER_WINDOW_COLOR_FOLLOW_CANDIDATE;
    CandidateWindowPaletteDefaults candidate_like =
        dark ? kDarkCandidatePalette : kLightCandidatePalette;
    if (kind_ == Kind::kCandidate || follows_candidate) {
      candidate_like = candidate_palette;
    } else if (target_theme == config::Config::RENDERER_WINDOW_COLOR_CUSTOM &&
               kind_ == Kind::kSuggestion) {
      candidate_like = GetCandidatePaletteButtons(
          settings_, QStringLiteral("suggestWindow"), kLightCandidatePalette);
    }
    RubyWindowPaletteDefaults ruby =
        dark ? kDarkRubyPalette : kLightRubyPalette;
    if (follows_candidate) {
      ruby = {candidate_palette.background_color,
              candidate_palette.text_color, candidate_palette.border_color};
    } else if (kind_ == Kind::kRuby &&
               target_theme == config::Config::RENDERER_WINDOW_COLOR_CUSTOM) {
      ruby = GetRubyPaletteButtons(settings_, QStringLiteral("rubyWindow"),
                                   kLightRubyPalette);
    }

    const QString prefix = kind_ == Kind::kCandidate
        ? QStringLiteral("candidateWindow")
        : (kind_ == Kind::kSuggestion
               ? QStringLiteral("suggestWindow")
               : QStringLiteral("rubyWindow"));
    const int size_percent = get_value(prefix + "SizePercentSpinBox", 100);
    const auto& defaults = config::Config::default_instance();
    const int corner = get_value(prefix + "CornerRadiusSpinBox",
        kind_ == Kind::kCandidate
            ? defaults.candidate_window_custom_corner_radius()
            : kind_ == Kind::kSuggestion
                ? defaults.suggest_window_custom_corner_radius()
                : defaults.ruby_window_custom_corner_radius());
    const int opacity = get_value(prefix + "OpacityPercentSpinBox",
                                  kind_ == Kind::kRuby ? 90 : 100);
    const int spread = get_value(prefix + "ShadowSizeSpinBox", 5);
    const int shadow_opacity = get_value(
        prefix + "ShadowOpacityPercentSpinBox", kind_ == Kind::kRuby ? 8 : 10);
    const int distance = get_value(prefix + "ShadowDistanceSpinBox",
                                   kind_ == Kind::kRuby ? 3 : 6);
    const int angle = get_value(prefix + "ShadowAngleDegreesSpinBox", 45);
    int font_weight = kind_ == Kind::kRuby ? defaults.ruby_window_font_weight()
                                          : kDefaultRendererFontWeight;
    if (const auto* combo = FindComboBox(
            settings_, (prefix + "FontWeightComboBox").toLatin1().constData())) {
      font_weight = GetComboCurrentData(combo, font_weight);
    }

    QFont text_font = font();
    const char* font_picker = kind_ == Kind::kCandidate
        ? "candidateRubyFontComboBox"
        : (kind_ == Kind::kSuggestion
               ? "suggestWindowFontNameComboBox"
               : "rubyWindowFontNameComboBox");
    if (const QComboBox* font_combo = FindComboBox(settings_, font_picker)) {
      const QString family = font_combo->currentData().toString();
      if (!family.isEmpty()) {
        text_font.setFamily(family);
      }
    }
    text_font.setWeight(static_cast<QFont::Weight>(
        std::clamp(font_weight, 100, 900)));
    const double size_factor = size_percent / 100.0;
    text_font.setPointSizeF(kind_ == Kind::kRuby
        ? std::clamp(13.0 * size_factor, 10.4, 26.0)
        : std::clamp(10.0 * size_factor, 8.0, 18.0));

#if defined(_WIN32) || defined(__APPLE__)
    if (kind_ != Kind::kRuby) {
      auto presentation = ReadCandidatePresentation(settings_, prefix);
      if (target_theme != config::Config::RENDERER_WINDOW_COLOR_CUSTOM) {
        presentation.clear_selection_color();
      } else if (follows_candidate) {
        const auto candidate = ReadCandidatePresentation(settings_, candidate_prefix);
        if (candidate.has_selection_color()) {
          presentation.set_selection_color(candidate.selection_color());
        } else {
          presentation.clear_selection_color();
        }
      }
      PaintRefinedCandidatePreview(
          painter, QRectF(rect()).adjusted(15, 28, -15, -10), text_font,
          candidate_like, kind_ == Kind::kSuggestion, size_percent, corner,
          opacity, spread, shadow_opacity, distance, angle, presentation);
      painter.setPen(palette().color(QPalette::Text));
      QFont label_font = font();
      label_font.setPointSizeF(std::max(8.0, label_font.pointSizeF() - 1));
      painter.setFont(label_font);
      painter.drawText(QRectF(12, 6, width() - 24, 19),
                       Qt::AlignLeft | Qt::AlignVCenter,
                       StatusUiText("Preview (illustrative)", "プレビュー（表示例）"));
      return;
    }
#endif  // _WIN32 || __APPLE__

    // The real Windows ruby window sizes itself to the measured reading text
    // plus horizontal/vertical padding, rather than using a fixed 225x60 box.
    // A short reading makes the representative live-conversion overlay clear.
    const QString ruby_reading = QStringLiteral("きょうは");
    const QString ruby_composition = QStringLiteral("今日は");
    const QFontMetricsF ruby_metrics(text_font);
    // Native ruby spacing uses 144 DPI as its design baseline. Qt measures
    // here in logical pixels, so normalize the spacing for the preview.
#ifdef __APPLE__
    // RubyWindow.mm converts horizontal padding to Cocoa points. The
    // vertical inset and the gap are already expressed in points.
    constexpr double ruby_dpi_factor = 72.0 / 144.0;
    constexpr double ruby_vertical_factor = 1.0;
#else
    const double ruby_dpi_factor =
        std::clamp(logicalDpiX() / 144.0, 0.5, 2.0);
    const double ruby_vertical_factor = ruby_dpi_factor;
#endif
    const double ruby_pad_x =
        get_value("rubyWindowHorizontalPaddingSpinBox",
                  defaults.ruby_window_horizontal_padding()) *
        size_factor * ruby_dpi_factor;
    const double ruby_pad_y =
        get_value("rubyWindowVerticalPaddingSpinBox",
                  defaults.ruby_window_vertical_padding()) *
        size_factor * ruby_vertical_factor;
    const double target_width = kind_ == Kind::kRuby
        ? ruby_metrics.horizontalAdvance(ruby_reading) + 2 * ruby_pad_x
        : 275.0 * size_factor;
    const double target_height = kind_ == Kind::kRuby
        ? ruby_metrics.height() + 2 * ruby_pad_y
        : 105.0 * size_factor;
    const double available_width = std::max(80, width() - 58);
    const double scale = std::min({1.20, available_width / target_width,
                                   (kind_ == Kind::kRuby ? 100.0 : 130.0) /
                                       target_height});
    painter.save();
    painter.translate(width() / 2.0, height() / 2.0 + 6);
    painter.scale(scale, scale);
    const QRectF window(-target_width / 2, -target_height / 2,
                        target_width, target_height);
    const double radius = std::clamp<double>(corner, 0.0, 24.0);
    const double radians = angle * 3.141592653589793 / 180.0;
    const double dx = std::cos(radians) * distance;
    const double dy = std::sin(radians) * distance;
    // A lightweight approximate shadow, kept separate from production GDI.
    for (int i = std::min(spread, 16); i >= 1; --i) {
      QColor shade = Qt::black;
      shade.setAlpha(std::clamp(shadow_opacity * 255 /
                                    (100 * std::max(1, std::min(spread, 16))),
                                0, 255));
      painter.setPen(Qt::NoPen);
      painter.setBrush(shade);
      painter.drawRoundedRect(window.adjusted(-i, -i, i, i).translated(dx, dy),
                              radius + i, radius + i);
    }
    painter.setOpacity(opacity / 100.0);
    const QColor background = RgbHexToQColor(
        kind_ == Kind::kRuby ? ruby.background_color
                             : candidate_like.background_color);
    const QColor border = RgbHexToQColor(
        kind_ == Kind::kRuby ? ruby.border_color
                             : candidate_like.border_color);
    const QColor foreground = RgbHexToQColor(
        kind_ == Kind::kRuby ? ruby.text_color
                             : candidate_like.text_color);
    painter.setPen(QPen(border, 1));
    painter.setBrush(background);
    painter.drawRoundedRect(window, radius, radius);

    QPainterPath clip;
    clip.addRoundedRect(window.adjusted(1, 1, -1, -1), radius, radius);
    painter.setClipPath(clip);
    painter.setFont(text_font);
    if (kind_ == Kind::kRuby) {
      const QRectF ruby_text = window.adjusted(
          ruby_pad_x, ruby_pad_y, -ruby_pad_x, -ruby_pad_y);
      painter.setPen(foreground);
      painter.drawText(ruby_text, Qt::AlignCenter | Qt::TextSingleLine,
                       ruby_reading);
      painter.setClipping(false);
      painter.setOpacity(1.0);
      painter.setPen(palette().color(QPalette::Text));
      // The reading overlay floats above the composition text. The gap is
      // the configured distance from the real composition, not inner padding.
      const double gap = get_value("rubyWindowCompositionGapSpinBox",
                                   defaults.ruby_window_composition_gap()) *
                         size_factor * ruby_vertical_factor;
      QFont composition_font = font();
      composition_font.setPointSizeF(12.0);
      painter.setFont(composition_font);
      const QFontMetricsF composition_metrics(composition_font);
      painter.drawText(QRectF(window.center().x() -
                                  composition_metrics.horizontalAdvance(
                                      ruby_composition) / 2.0,
                              window.bottom() + gap,
                              composition_metrics.horizontalAdvance(
                                  ruby_composition),
                              composition_metrics.height()),
                       Qt::AlignCenter | Qt::TextSingleLine,
                       ruby_composition);
    } else {
      const QString candidates[] = {
          QStringLiteral("今日はいい天気です"),
          QStringLiteral("今日もいい天気です"),
          QStringLiteral("今日は良い天気")};
      const double row_height = std::max(19.0, (window.height() - 25) / 3.0);
      for (int i = 0; i < 3; ++i) {
        const QRectF row(window.left() + 5,
                         window.top() + 2 + row_height * i,
                         window.width() - 10, row_height);
        if (i == 0) {
          painter.setPen(QPen(RgbHexToQColor(
              candidate_like.selected_border_color), 1));
          painter.setBrush(RgbHexToQColor(
              candidate_like.selected_background_color));
          painter.drawRoundedRect(row, 3, 3);
        }
        const QRectF shortcut(row.left() + 2, row.top() + 3, 24, row.height() - 6);
        painter.fillRect(shortcut, RgbHexToQColor(
            candidate_like.shortcut_background_color));
        painter.setFont(text_font);
        painter.setPen(RgbHexToQColor(candidate_like.shortcut_text_color));
        painter.drawText(shortcut, Qt::AlignCenter,
                         QString::number(i + 1));
        painter.setPen(foreground);
        painter.drawText(row.adjusted(32, 0, -4, 0),
                         Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                         candidates[i]);
      }
      const QRectF footer(window.left() + 1, window.bottom() - 27,
                          window.width() - 2, 26);
      painter.fillRect(footer, RgbHexToQColor(
          candidate_like.footer_background_color));
      painter.setPen(QPen(RgbHexToQColor(
          candidate_like.footer_border_color), 1));
      painter.drawLine(footer.topLeft(), footer.topRight());
      painter.setPen(RgbHexToQColor(candidate_like.footer_text_color));
      QFont footer_font = text_font;
      footer_font.setPointSizeF(std::max(8.0, text_font.pointSizeF() - 1.0));
      painter.setFont(footer_font);
      painter.drawText(footer.adjusted(9, 0, -8, 0),
                       Qt::AlignVCenter | Qt::AlignRight,
                       kind_ == Kind::kCandidate
                           ? QStringLiteral("1 / 3")
                           : QStringLiteral("予測候補"));
      const QRectF track(window.right() - 8, window.top() + 4,
                         4, window.height() - 36);
      painter.fillRect(track, RgbHexToQColor(
          candidate_like.scrollbar_background_color));
      painter.fillRect(QRectF(track.left(), track.top(), 4, track.height() / 2),
                       RgbHexToQColor(candidate_like.scrollbar_indicator_color));
    }
    painter.restore();
    painter.setPen(palette().color(QPalette::Text));
    QFont label_font = font();
    label_font.setPointSizeF(std::max(8.0, label_font.pointSizeF() - 1));
    painter.setFont(label_font);
    painter.drawText(QRectF(12, 6, width() - 24, 19),
                     Qt::AlignLeft | Qt::AlignVCenter,
                     StatusUiText("Preview (illustrative)", "プレビュー（表示例）"));
  }

 private:
  QWidget* settings_;
  Kind kind_;
};
}  // namespace

void ConfigDialog::UpdateConversionStatusPreview() {
  if (!conversion_status_preview_) return;
  config::Config config;
  ReadConversionStatus(&config);
  const auto& style = config.conversion_status_indicator_style();
  auto* preview = static_cast<ConversionStatusPreviewWidget*>(conversion_status_preview_);
  preview->Configure(style);
  if (QComboBox* preset = FindComboBox(this, "conversionStatusPresetComboBox")) {
    int matching = -1;  // Custom, including custom font and placement.
    for (int i = 0; i < 3; ++i) {
      if (SameConversionStatusStyle(style, ConversionStatusPreset(i))) {
        matching = i;
        break;
      }
    }
    const QSignalBlocker block(preset);
    SetComboCurrentData(preset, matching);
    if (QPushButton* apply =
            findChild<QPushButton*>("conversionStatusApplyPresetButton")) {
      apply->setEnabled(matching >= 0);
    }
  }
}

QWidget* ConfigDialog::CreateConversionStatusEditor(QWidget* parent) {
  // A self-contained editor: it never depends on the ruby-visibility checkbox.
  auto* status_group = new QFrame(parent);
  status_group->setObjectName(QStringLiteral("conversionStatusAppearanceGroupBox"));
  status_group->setFrameShape(QFrame::NoFrame);
  status_group->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  auto* status_root = new QVBoxLayout(status_group);
  status_root->setContentsMargins(0, 18, 0, 9);
  status_root->setSpacing(9);

  // Match the existing Input mode indicator section, including its header
  // baseline and horizontal separator instead of a one-off bold heading.
  auto* header_widget = new QWidget(status_group);
  auto* header = new QHBoxLayout(header_widget);
  header->setContentsMargins(9, 9, 9, 9);
  header->setSpacing(0);
  auto* status_heading = new QLabel(
      StatusUiText("Conversion status indicator", "変換状態インジケータ"),
      header_widget);
  status_heading->setObjectName(QStringLiteral("conversionStatusHeaderLabel"));
  header->addWidget(status_heading, 0, Qt::AlignVCenter);
  header->addSpacing(8);
  auto* header_line = new QFrame(header_widget);
  header_line->setObjectName(QStringLiteral("conversionStatusHeaderLine"));
  header_line->setFrameShape(QFrame::HLine);
  header_line->setFrameShadow(QFrame::Sunken);
  header->addWidget(header_line, 1, Qt::AlignVCenter);
  status_root->addWidget(header_widget);

  auto* enabled = new QCheckBox(
      StatusUiText("Show near composition", "未確定文字の近くに表示する"),
      status_group);
  enabled->setObjectName(QStringLiteral("conversionStatusEnabledCheckBox"));
  auto* enabled_row = new QWidget(status_group);
  auto* enabled_layout = new QHBoxLayout(enabled_row);
  enabled_layout->setContentsMargins(24, 0, 12, 0);
  enabled_layout->addWidget(enabled);
  status_root->addWidget(enabled_row);
#if defined(__linux__) && !defined(__ANDROID__)
  auto* status_hint = new QLabel(StatusUiText(
      "Appearance settings apply to the Mozkey window in IBus. Native IBus and "
      "Fcitx5 panels use text and cannot display a color-only indicator.",
      "外観設定は IBus の Mozkey ウィンドウに適用されます。IBus 標準パネルと "
      "Fcitx5 では文字で表示し、「色のみ」の場合は表示しません。"), status_group);
  status_hint->setWordWrap(true);
  status_hint->setContentsMargins(24, 0, 12, 0);
  status_root->addWidget(status_hint);
#endif

  // The preview remains visible when the production overlay is disabled,
  // while the related appearance controls become unavailable for editing.
  auto* preview_section = new QFrame(status_group);
  auto* preview_layout = new QVBoxLayout(preview_section);
  preview_layout->setContentsMargins(16, 0, 16, 0);
  preview_layout->setSpacing(6);
  auto* preview_title = new QLabel(
      StatusUiText("Live preview", "プレビュー"), preview_section);
  preview_title->setContentsMargins(8, 0, 0, 0);
  preview_layout->addWidget(preview_title);
  auto* preview_widget = new ConversionStatusPreviewWidget(preview_section);
  preview_widget->setObjectName(QStringLiteral("conversionStatusLivePreview"));
  conversion_status_preview_ = preview_widget;
  preview_layout->addWidget(preview_widget);
  status_root->addWidget(preview_section);

  QComboBox* preset_combo = nullptr;
  QPushButton* preset_button = nullptr;
  auto make_section = [&](const QString& title, bool is_basic = false) -> QGridLayout* {
    auto* section = new QFrame(status_group);
    // The preview and visibility toggle stay usable; style edits do not.
    // The checked state is restored from config after this UI is constructed.
    section->setEnabled(enabled->isChecked());
    QObject::connect(enabled, &QCheckBox::toggled,
                     section, &QWidget::setEnabled);
    auto* layout = new QVBoxLayout(section);
    // Match the small gaps above the preedit color subsections.
    // Basic follows the preview directly; subsequent subsections get 8 px
    // more breathing room without enlarging their internal controls.
    layout->setContentsMargins(0, is_basic ? 2 : 10, 0, 0);
    layout->setSpacing(5);
    auto* section_header = new QHBoxLayout;
    section_header->setContentsMargins(24, 0, 16, 0);
    section_header->setSpacing(9);
    auto* name = new QLabel(title, section);
    section_header->addWidget(name);
    if (is_basic) {
      preset_combo = new QComboBox(section);
      preset_combo->setObjectName(QStringLiteral("conversionStatusPresetComboBox"));
      preset_combo->addItem(StatusUiText("Custom", "カスタム"), -1);
      preset_combo->addItem(StatusUiText("Standard", "標準"), 0);
      preset_combo->addItem(StatusUiText("Minimal", "ミニマル"), 1);
      preset_combo->addItem(StatusUiText("Detailed", "詳細"), 2);
      preset_combo->setMinimumWidth(114);
      preset_combo->setToolTip(StatusUiText("Select a preset, then apply it.",
                                            "プリセットを選び、適用ボタンを押してください。"));
      preset_button = new QPushButton(
          StatusUiText("Apply", "適用"), section);
      preset_button->setObjectName(QStringLiteral("conversionStatusApplyPresetButton"));
      preset_button->setEnabled(false);
      preset_button->setToolTip(StatusUiText("Apply only the indicator style preset.",
                                              "変換状態インジケータの外観だけを変更します。"));
      section_header->addWidget(
          new QLabel(StatusUiText("Preset", "プリセット"), section));
      section_header->addWidget(preset_combo);
      section_header->addWidget(preset_button);
      QObject::connect(preset_combo,
                       QOverload<int>::of(&QComboBox::currentIndexChanged),
                       preset_button, [preset_combo, preset_button](int) {
                         preset_button->setEnabled(preset_combo->currentData().toInt() >= 0);
                       });
    }
    section_header->addStretch();
    layout->addLayout(section_header);
    auto* grid = new QGridLayout;
    grid->setContentsMargins(24, 3, 16, 3);
    grid->setHorizontalSpacing(9);
    grid->setVerticalSpacing(7);
    layout->addLayout(grid);
    status_root->addWidget(section);
    return grid;
  };
  auto add_combo = [&](QGridLayout* grid, int row, int column,
                       const QString& label, const char* id) {
    auto* widget = new QComboBox(status_group);
    widget->setObjectName(QString::fromLatin1(id));
    widget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    grid->addWidget(new QLabel(label, status_group), row, column * 2);
    grid->addWidget(widget, row, column * 2 + 1);
    QObject::connect(widget, QOverload<int>::of(&QComboBox::currentIndexChanged),
                     this, [this](int) {
                       UpdateConversionStatusPreview();
                       EnableApplyButton();
                     });
    return widget;
  };
  auto add_spin = [&](QGridLayout* grid, int row, int column,
                      const QString& label, const char* id,
                      int min, int max, int def, const QString& suffix) {
    auto* spin = new QSpinBox(status_group);
    spin->setObjectName(QString::fromLatin1(id));
    spin->setRange(min, max);
    spin->setValue(def);
    spin->setSuffix(suffix);
    spin->setMinimumWidth(88);
    spin->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    grid->addWidget(new QLabel(label, status_group), row, column * 2);
    grid->addWidget(spin, row, column * 2 + 1);
    QObject::connect(spin, QOverload<int>::of(&QSpinBox::valueChanged),
                     this, [this](int) {
                       UpdateConversionStatusPreview();
                       EnableApplyButton();
                     });
    return spin;
  };

  auto* basic = make_section(StatusUiText("Basic", "基本"), true);
  auto* shape = add_combo(basic, 0, 0, StatusUiText("Shape", "形状"),
                          "conversionStatusShapeComboBox");
  shape->addItem(StatusUiText("Capsule", "カプセル"),
                 static_cast<int>(config::Config::CONVERSION_STATUS_PILL));
  shape->addItem(StatusUiText("Circle", "円形"),
                 static_cast<int>(config::Config::CONVERSION_STATUS_CIRCLE));
  shape->addItem(StatusUiText("Rounded rectangle", "角丸四角形"),
                 static_cast<int>(config::Config::CONVERSION_STATUS_ROUNDED_RECT));
  auto* label = add_combo(basic, 0, 1, StatusUiText("Label", "ラベル"),
                          "conversionStatusLabelComboBox");
  label->addItem(StatusUiText("Name", "名称を表示"),
                 static_cast<int>(config::Config::CONVERSION_STATUS_FULL_LABEL));
  label->addItem(StatusUiText("Symbol", "記号のみ"),
                 static_cast<int>(config::Config::CONVERSION_STATUS_SYMBOL));
  label->addItem(StatusUiText("Color only", "色のみ"),
                 static_cast<int>(config::Config::CONVERSION_STATUS_COLOR_ONLY));
  auto* placement = add_combo(basic, 1, 0,
                              StatusUiText("Position", "表示位置"),
                              "conversionStatusPlacementComboBox");
  placement->addItem(StatusUiText("Automatic", "自動（重なりを回避）"),
                     static_cast<int>(config::Config::CONVERSION_STATUS_AUTO));
#if defined(__linux__) && !defined(__ANDROID__)
  placement->addItem(StatusUiText("Beside ruby or text", "ルビまたは未確定文字の横"),
                     static_cast<int>(config::Config::CONVERSION_STATUS_RUBY_SIDE));
  placement->addItem(StatusUiText("Outside ruby or text", "ルビまたは未確定文字の外側"),
                     static_cast<int>(config::Config::CONVERSION_STATUS_RUBY_ABOVE));
#else
  placement->addItem(StatusUiText("Beside ruby", "ルビの横"),
                     static_cast<int>(config::Config::CONVERSION_STATUS_RUBY_SIDE));
  placement->addItem(StatusUiText("Above ruby", "ルビの上"),
                     static_cast<int>(config::Config::CONVERSION_STATUS_RUBY_ABOVE));
#endif
  placement->addItem(StatusUiText("Above text", "未確定文字の上"),
                     static_cast<int>(config::Config::CONVERSION_STATUS_PREEDIT_ABOVE));
  placement->addItem(StatusUiText("Below text", "未確定文字の下"),
                     static_cast<int>(config::Config::CONVERSION_STATUS_PREEDIT_BELOW));
  placement->setToolTip(StatusUiText(
      "Fixed positions stay on the selected side. If no non-overlapping "
      "position exists, the indicator is hidden.",
      "位置を指定した場合、別の方向には移動しません。空きがなければ非表示になります。"));
  auto* status_font = add_combo(basic, 1, 1,
                                StatusUiText("Font", "フォント"),
                                "conversionStatusFontComboBox");
  status_font->clear();
  status_font->addItem(StatusUiText("System default", "既定（OS標準）"), QString());
  QFontDatabase font_database;
  for (const QString& family : font_database.families()) {
    if (!family.startsWith(QLatin1Char('@'))) {
      status_font->addItem(family, family);
    }
  }
  status_font->setToolTip(StatusUiText("Default uses the system font.",
                                      "既定ではOSの標準フォントを使用します。"));
  basic->setColumnStretch(1, 1);
  basic->setColumnStretch(3, 1);

  auto* colors = make_section(StatusUiText("Status colors", "状態別の色"));
  const struct { const char* english; const char* japanese;
                 const char* id; uint32_t rgb; } color_items[] = {
      {"Mozc", "Mozc", "conversionStatusMozcColorButton", 0x586b85},
      {"AI processing", "AI 処理中", "conversionStatusPendingColorButton", 0x847438},
      {"AI applied", "AI 適用済み", "conversionStatusZenzColorButton", 0x338d85},
      {"Reading", "入力中", "conversionStatusReadingColorButton", 0x747d8c},
      {"Text", "文字", "conversionStatusTextColorButton", 0xffffff},
      {"Border", "枠線", "conversionStatusBorderColorButton", 0x354357},
  };
  for (int i = 0; i < 6; ++i) {
    const int row = i / 2;
    const int col = (i % 2) * 2;
    auto* button = new QPushButton(status_group);
    button->setObjectName(QString::fromLatin1(color_items[i].id));
    button->setFixedWidth(96);
    button->setMinimumHeight(26);
    SetColorButton(button, color_items[i].rgb);
    colors->addWidget(new QLabel(StatusUiText(color_items[i].english,
                                              color_items[i].japanese),
                                 status_group), row, col);
    colors->addWidget(button, row, col + 1, Qt::AlignLeft);
    QObject::connect(button, SIGNAL(clicked()), this,
                     SLOT(SelectRendererAppearanceColor()));
  }
  colors->setColumnStretch(1, 1);
  colors->setColumnStretch(3, 1);

  auto* geometry = make_section(StatusUiText("Size and appearance", "サイズと外観"));
  add_spin(geometry, 0, 0, StatusUiText("Minimum width", "最小幅"),
           "conversionStatusWidthSpinBox", 12, 240, 58, QStringLiteral(" px"));
  add_spin(geometry, 0, 1, StatusUiText("Height", "高さ"),
           "conversionStatusHeightSpinBox", 12, 100, 24, QStringLiteral(" px"));
  add_spin(geometry, 1, 0, StatusUiText("Font size", "文字サイズ"),
           "conversionStatusFontSizeSpinBox", 8, 24, 12, QStringLiteral(" pt"));
  add_spin(geometry, 1, 1, StatusUiText("Opacity", "透明度"),
           "conversionStatusOpacitySpinBox", 20, 100, 93, QStringLiteral(" %"));
  add_spin(geometry, 2, 0, StatusUiText("Corner radius", "角丸"),
           "conversionStatusCornerSpinBox", 0, 50, 7, QStringLiteral(" px"));
  add_spin(geometry, 2, 1, StatusUiText("Border width", "枠線の太さ"),
           "conversionStatusBorderWidthSpinBox", 0, 5, 0, QStringLiteral(" px"));
  geometry->setColumnStretch(1, 1);
  geometry->setColumnStretch(3, 1);

  auto* detail = make_section(StatusUiText("Shadow and placement", "影と位置の微調整"));
  add_spin(detail, 0, 0, StatusUiText("Shadow blur", "影のぼかし"),
           "conversionStatusShadowSizeSpinBox", 0, 24, 3, QStringLiteral(" px"));
  add_spin(detail, 0, 1, StatusUiText("Shadow opacity", "影の濃さ"),
           "conversionStatusShadowOpacitySpinBox", 0, 100, 12, QStringLiteral(" %"));
  add_spin(detail, 1, 0, StatusUiText("Shadow angle", "影の方向"),
           "conversionStatusShadowAngleSpinBox", 0, 359, 45, QStringLiteral(" °"));
  add_spin(detail, 1, 1, StatusUiText("Shadow distance", "影の距離"),
           "conversionStatusShadowDistanceSpinBox", 0, 24, 2, QStringLiteral(" px"));
  add_spin(detail, 2, 0, StatusUiText("Horizontal offset", "水平方向の補正"),
           "conversionStatusOffsetXSpinBox", -100, 100, 0, QStringLiteral(" px"));
  add_spin(detail, 2, 1, StatusUiText("Vertical offset", "垂直方向の補正"),
           "conversionStatusOffsetYSpinBox", -100, 100, 0, QStringLiteral(" px"));
  add_spin(detail, 3, 0, StatusUiText("Spacing", "文字との間隔"),
           "conversionStatusGapSpinBox", 0, 60, 5, QStringLiteral(" px"));
  detail->setColumnStretch(1, 1);
  detail->setColumnStretch(3, 1);

  QObject::connect(enabled, &QCheckBox::toggled, this, [this](bool) {
    UpdateConversionStatusPreview();
    EnableApplyButton();
  });
  QObject::connect(preset_button, &QPushButton::clicked, this,
                   [this, preset_combo]() {
    const int preset = preset_combo->currentData().toInt();
    if (preset < 0 || preset > 2) return;
    const auto style = ConversionStatusPreset(preset);
    auto set_spin = [this](const char* id, int value) {
      if (QSpinBox* spin = FindSpinBox(this, id)) spin->setValue(value);
    };
    auto set_color = [this](const char* id, uint32_t rgb) {
      SetColorButton(findChild<QPushButton*>(id), rgb);
    };
    SetComboCurrentData(FindComboBox(this, "conversionStatusShapeComboBox"),
                        static_cast<int>(style.shape()));
    SetComboCurrentData(FindComboBox(this, "conversionStatusLabelComboBox"),
                        static_cast<int>(style.label()));
    SetComboCurrentData(FindComboBox(this, "conversionStatusPlacementComboBox"),
                        static_cast<int>(style.placement()));
    SetComboBoxCurrentFontNameOrAdd(
        FindComboBox(this, "conversionStatusFontComboBox"),
        QString::fromStdString(style.font_family()));
    set_spin("conversionStatusWidthSpinBox", style.width());
    set_spin("conversionStatusHeightSpinBox", style.height());
    set_spin("conversionStatusFontSizeSpinBox", style.font_size());
    set_spin("conversionStatusCornerSpinBox", style.corner_radius());
    set_spin("conversionStatusBorderWidthSpinBox", style.border_width());
    set_spin("conversionStatusOpacitySpinBox", style.opacity_percent());
    set_spin("conversionStatusShadowSizeSpinBox", style.shadow_size());
    set_spin("conversionStatusShadowOpacitySpinBox", style.shadow_opacity_percent());
    set_spin("conversionStatusShadowAngleSpinBox", style.shadow_angle_degrees());
    set_spin("conversionStatusShadowDistanceSpinBox", style.shadow_distance());
    set_spin("conversionStatusOffsetXSpinBox", style.offset_x());
    set_spin("conversionStatusOffsetYSpinBox", style.offset_y());
    set_spin("conversionStatusGapSpinBox", style.gap());
    set_color("conversionStatusMozcColorButton", style.mozc_color());
    set_color("conversionStatusPendingColorButton", style.zenz_pending_color());
    set_color("conversionStatusZenzColorButton", style.zenz_color());
    set_color("conversionStatusReadingColorButton", style.reading_color());
    set_color("conversionStatusTextColorButton", style.text_color());
    set_color("conversionStatusBorderColorButton", style.border_color());
    UpdateConversionStatusPreview();
    EnableApplyButton();
  });
  UpdateConversionStatusPreview();
  return status_group;
}

#if defined(__linux__) && !defined(__ANDROID__)
LinuxRubyEditor::LinuxRubyEditor(QWidget* parent, const QString& help,
                                 const std::function<void()>& changed)
    : QWidget(parent) {
  using C = config::Config;
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  enabled_ = new QCheckBox(StatusUiText(
      "Also show the live reading in a separate window (IBus, Mozkey Qt)",
      "ライブ変換の読みを別窓にも表示（IBus・Mozkey Qt）"), this);
  enabled_->setObjectName(QStringLiteral("linuxIbusRubyWindowCheckBox"));
  enabled_->setToolTip(help);
  layout->addWidget(enabled_);
  auto* panel = new QWidget(this);
  layout->addWidget(panel);
  auto* grid = new QGridLayout(panel);
  grid->setContentsMargins(0, 0, 0, 0);
  fixed_ = new QCheckBox(StatusUiText(
      "Fix the reading window on the current screen",
      "使用中の画面内に読みを固定する"), panel);
  fixed_->setObjectName(QStringLiteral("linuxRubyFixedCheckBox"));
  grid->addWidget(fixed_, 0, 0, 1, 4);
  const auto add = [grid, panel](QWidget* widget, int row, int col,
                                  const QString& label, const char* name) {
    widget->setObjectName(QString::fromLatin1(name));
    auto* caption = new QLabel(label, panel);
    caption->setBuddy(widget);
    grid->addWidget(caption, row, col);
    grid->addWidget(widget, row + 1, col);
  };
  font_ = new QComboBox(panel);
  InitializeCandidateRubyFontComboBox(font_);
  font_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  font_->setMinimumContentsLength(8);
  add(font_, 1, 0, StatusUiText("Font family", "フォント"), "linuxRubyFont");
  weight_ = new QComboBox(panel);
  InitializeRendererFontWeightComboBox(weight_);
  add(weight_, 1, 1, StatusUiText("Font weight", "太さ"), "linuxRubyWeight");
  for (auto* combo : {font_, weight_}) {
    connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, changed);
  }
  auto field = [&](int row, int col, const char* name, const QString& label,
                   int min, int max, const QString& suffix, auto get, auto set) {
    auto* spin = new QSpinBox(panel);
    spin->setRange(min, max);
    spin->setSuffix(suffix);
    add(spin, row, col, label, name);
    fields_.push_back({spin, get, set});
    connect(spin, &QSpinBox::valueChanged, this, changed);
    return spin;
  };
  const QString pct = QStringLiteral("%");
  const QString px = QStringLiteral(" px");
  field(1, 2, "linuxRubySize", StatusUiText("Size", "文字サイズ"), 80, 300, pct,
        &C::ruby_window_size_percent, &C::set_ruby_window_size_percent);
  field(1, 3, "linuxRubyOpacity", StatusUiText("Opacity", "不透明度"), 20, 100,
        pct, &C::ruby_window_opacity_percent, &C::set_ruby_window_opacity_percent);
  field(3, 0, "linuxRubyHorizontalPadding", StatusUiText("Padding X", "左右余白"),
        0, 40, px, &C::ruby_window_horizontal_padding,
        &C::set_ruby_window_horizontal_padding);
  field(3, 1, "linuxRubyVerticalPadding", StatusUiText("Padding Y", "上下余白"),
        0, 24, px, &C::ruby_window_vertical_padding,
        &C::set_ruby_window_vertical_padding);
  field(3, 2, "linuxRubyRadius", StatusUiText("Corner radius", "角の丸み"),
        0, 24, px, &C::ruby_window_custom_corner_radius,
        &C::set_ruby_window_custom_corner_radius);
  auto* gap = field(3, 3, "linuxRubyGap", StatusUiText("Preedit gap", "本文との間隔"),
                    0, 32, px, &C::ruby_window_composition_gap,
                    &C::set_ruby_window_composition_gap);
  const QString spacing = StatusUiText(
      "Spacing uses a 150% design scale and follows text size. "
      "Vertical writing swaps the padding axes.",
      "余白と本文との間隔は表示倍率150%基準で、文字サイズに連動します。"
      "縦書きでは左右と上下の余白を入れ替えます。");
  for (const Field& f : fields_) {
    if (f.spin == gap || f.get == &C::ruby_window_horizontal_padding ||
        f.get == &C::ruby_window_vertical_padding) f.spin->setToolTip(spacing);
  }
  auto* x = field(5, 0, "linuxRubyX", StatusUiText("Center X", "中心 X"), 0, 100,
                  pct, &C::ruby_window_fixed_x_percent,
                  &C::set_ruby_window_fixed_x_percent);
  auto* y = field(5, 1, "linuxRubyY", StatusUiText("Center Y", "中心 Y"), 0, 100,
                  pct, &C::ruby_window_fixed_y_percent,
                  &C::set_ruby_window_fixed_y_percent);
  auto* wrap = field(5, 2, "linuxRubyWrap", StatusUiText("Wrap at", "折り返し"),
                     10, 100, pct, &C::ruby_window_fixed_wrap_width_percent,
                     &C::set_ruby_window_fixed_wrap_width_percent);
  wrap->setToolTip(StatusUiText(
      "Limit the line width or vertical column height to a share of the usable screen.",
      "画面の使用可能な領域に対して、横書きでは行の幅を、縦書きでは列の高さを指定します。"));
  auto placement = [gap, x, y, wrap](bool fixed) {
    gap->setEnabled(!fixed);
    for (auto* spin : {x, y, wrap}) spin->setEnabled(fixed);
  };
  connect(enabled_, &QCheckBox::toggled, panel, &QWidget::setEnabled);
  connect(fixed_, &QCheckBox::toggled, this, placement);
  for (auto* option : {enabled_, fixed_}) {
    connect(option, &QCheckBox::toggled, this, changed);
  }
  panel->setEnabled(false);
  placement(false);
}

uint32_t LinuxRubyEditor::Field::DisplayValue(const config::Config& config) const {
  return std::clamp((config.*get)(), static_cast<uint32_t>(spin->minimum()),
                    static_cast<uint32_t>(spin->maximum()));
}

static QString RubyFontFamily(const config::Config& config) {
  return QString::fromStdString(config.has_ruby_window_font_name()
                                    ? config.ruby_window_font_name()
                                    : config.candidate_ruby_font_name());
}

void LinuxRubyEditor::Load(const config::Config& config) {
  enabled_->setChecked(config.linux_ibus_ruby_window());
  fixed_->setChecked(config.ruby_window_placement_mode() ==
                     config::Config::RUBY_WINDOW_FIXED_SCREEN);
  SetComboBoxCurrentFontNameOrAdd(font_, RubyFontFamily(config));
  SetComboCurrentData(weight_, NormalizeRendererFontWeight(
                                    config.ruby_window_font_weight()));
  for (const Field& field : fields_) {
    field.spin->setValue(field.DisplayValue(config));
  }
}

void LinuxRubyEditor::Save(config::Config* config) const {
  // Compare to the projected value. Do not materialize defaults or overwrite
  // an imported font, custom weight or out-of-range value on unrelated Apply.
  if (enabled_->isChecked() != config->linux_ibus_ruby_window()) {
    config->set_linux_ibus_ruby_window(enabled_->isChecked());
  }
  const auto mode = fixed_->isChecked()
                        ? config::Config::RUBY_WINDOW_FIXED_SCREEN
                        : config::Config::RUBY_WINDOW_FOLLOW_PREEDIT;
  if (mode != config->ruby_window_placement_mode()) {
    config->set_ruby_window_placement_mode(mode);
  }
  const QString family = font_->currentData().toString();
  if (family != RubyFontFamily(*config)) {
    config->set_ruby_window_font_name(family.toStdString());
  }
  const int weight = weight_->currentData().toInt();
  if (weight != NormalizeRendererFontWeight(config->ruby_window_font_weight())) {
    config->set_ruby_window_font_weight(weight);
  }
  for (const Field& field : fields_) {
    const uint32_t value = field.spin->value();
    if (value != field.DisplayValue(*config)) (config->*field.set)(value);
  }
}
#endif

void ConfigDialog::InitializeRendererAppearanceControls() {
  // The section title, reset button, and separator are shared by all
  // desktop platforms; the editor widgets below can remain renderer-specific.
  const auto create_appearance_header = [this](QWidget* parent) -> QWidget* {
    QWidget* section = new QWidget(parent);
    QHBoxLayout* section_layout = new QHBoxLayout(section);
    section_layout->setContentsMargins(9, 9, 9, 9);
    QLabel* section_label =
        new QLabel(tr("Candidate, suggestion, and ruby window appearance"),
                   section);
    QPushButton* reset_button = new QPushButton(tr("Reset"), section);
    reset_button->setObjectName(QStringLiteral("rendererAppearanceResetButton"));
    reset_button->setFixedWidth(64);
    reset_button->setMinimumHeight(24);
#if defined(__linux__)
    reset_button->setToolTip(StatusUiText(
        "Reset Linux appearance and placement options",
        "Linux の表示と配置の設定を初期化します"));
#else
    reset_button->setToolTip(tr(
        "Reset candidate, suggestion, and ruby window appearance to defaults"));
#endif  // __linux__
    QFrame* section_line = new QFrame(section);
    section_line->setFrameShape(QFrame::HLine);
    section_line->setFrameShadow(QFrame::Sunken);
    section_label->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    reset_button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    section_line->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    section_layout->setSpacing(0);
    section_layout->addWidget(section_label, 0, Qt::AlignVCenter);
    section_layout->addSpacing(8);
    section_layout->addWidget(reset_button, 0, Qt::AlignVCenter);
    section_layout->addSpacing(8);
    section_layout->addWidget(section_line, 1, Qt::AlignVCenter);
    QObject::connect(reset_button, SIGNAL(clicked()), this,
                     SLOT(ResetRendererAppearanceControls()));
    return section;
  };

#if !defined(_WIN32) && !defined(__APPLE__)
  // A single scroll area for the settings belongs INSIDE each platform tab.
  // Keeping the preview OUTSIDE that area makes it visible as colors/shadows
  // are edited and avoids nested scrolling with inputAppearanceScrollArea.
  auto* linux_group = new QWidget(inputAppearanceTab);
  linux_group->setObjectName(QStringLiteral("linuxRendererAppearanceGroupBox"));
  auto* layout = new QVBoxLayout(linux_group);
  layout->setContentsMargins(8, 4, 8, 6);
  layout->setSpacing(6);
  layout->addWidget(create_appearance_header(linux_group));
  auto* linux_window_tabs = new QTabWidget(linux_group);
  linux_window_tabs->setObjectName(QStringLiteral("rendererWindowAppearanceTabs"));
  linux_window_tabs->setDocumentMode(true);
  auto* candidate_page = new QWidget(linux_window_tabs);
  candidate_page->setObjectName(QStringLiteral("candidateWindowAppearanceTab"));
  auto* suggestion_page = new QWidget(linux_window_tabs);
  suggestion_page->setObjectName(QStringLiteral("suggestWindowAppearanceTab"));
  struct LinuxAppearancePage {
    QFormLayout* appearance;
    QVBoxLayout* sections;
  };
  const auto make_page = [](QWidget* page, const char* scroll_name,
                            const char* preview_name) -> LinuxAppearancePage {
    auto* page_layout = new QVBoxLayout(page);
    page_layout->setContentsMargins(8, 6, 8, 6);
    page_layout->setSpacing(7);

    auto* preview_container = new QWidget(page);
    auto* preview_layout = new QVBoxLayout(preview_container);
    preview_layout->setContentsMargins(0, 0, 0, 0);
    preview_layout->setSpacing(3);
    auto* caption = new QLabel(
        StatusUiText("Live preview", "プレビュー"), preview_container);
    QFont caption_font = caption->font();
    caption_font.setBold(true);
    caption->setFont(caption_font);
    preview_layout->addWidget(caption);
    auto* preview = new LinuxRendererAppearancePreview(preview_container);
    preview->setObjectName(QString::fromLatin1(preview_name));
    preview_layout->addWidget(preview);
    page_layout->addWidget(preview_container, 0);

    auto* editor_scroll = new QScrollArea(page);
    editor_scroll->setObjectName(QString::fromLatin1(scroll_name));
    editor_scroll->setFrameShape(QFrame::NoFrame);
    editor_scroll->setWidgetResizable(true);
    editor_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    editor_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    auto* editor_contents = new QWidget(editor_scroll);
    auto* sections = new QVBoxLayout(editor_contents);
    sections->setContentsMargins(2, 9, 8, 12);
    sections->setSpacing(10);
    auto* appearance_box = new QGroupBox(
        StatusUiText("Appearance", "外観"), editor_contents);
    auto* form = new QFormLayout(appearance_box);
    form->setContentsMargins(10, 8, 10, 10);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(10);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    sections->addWidget(appearance_box);
    editor_scroll->setWidget(editor_contents);
    page_layout->addWidget(editor_scroll, 1);
    return {form, sections};
  };
  const auto candidate_editor = make_page(
      candidate_page, "linuxCandidateAppearanceEditorScrollArea",
      "linuxCandidateAppearancePreview");
  const auto suggestion_editor = make_page(
      suggestion_page, "linuxSuggestionAppearanceEditorScrollArea",
      "linuxSuggestionAppearancePreview");
  QFormLayout* candidate_layout = candidate_editor.appearance;
#if defined(__linux__) && !defined(__ANDROID__)
  useModeIndicator->setParent(candidate_page);
  useModeIndicator->setText(StatusUiText(
      "Briefly show input mode changes in the panel",
      "入力モードを切り替えたときにパネルに短く表示"));
  useModeIndicator->setToolTip(StatusUiText(
      "Display the input mode for 0.8 seconds when the panel is free. "
      "The desktop controls panel visibility. Applies on next focus.",
      "他の表示がないとき、入力モードをパネルに0.8秒間表示します。"
      "パネルの表示はデスクトップ環境に依存します。次のフォーカスから反映します。"));
  candidate_layout->addRow(useModeIndicator);
  useModeIndicator->show();
  use_mode_indicator_on_focus_ = new QCheckBox(StatusUiText(
      "Also show when an input field gains focus (IBus, Fcitx 5)",
      "入力欄にフォーカスしたときも表示（IBus・Fcitx 5）"), candidate_page);
  use_mode_indicator_on_focus_->setObjectName(
      QStringLiteral("useModeIndicatorOnFocus"));
  use_mode_indicator_on_focus_->setToolTip(StatusUiText(
      "Fcitx 5 can show this on subsequent focus changes after loading your "
      "settings. The panel must be free and the cursor position confirmed.",
      "Fcitx 5 では設定を取得した後の再フォーカスから表示できます。"
      "パネルが空いていて、カーソル位置を確認できた場合に表示します。"));
  candidate_layout->addRow(use_mode_indicator_on_focus_);
  connect(useModeIndicator, &QCheckBox::toggled,
          use_mode_indicator_on_focus_, &QCheckBox::setEnabled);
  for (auto* control : {useModeIndicator, use_mode_indicator_on_focus_}) {
    connect(control, &QCheckBox::toggled, this, [this] { EnableApplyButton(); });
  }
  linux_candidate_groups_ = new QCheckBox(
      StatusUiText("Group other character forms", "「そのほかの文字種」にまとめる"),
      candidate_page);
  linux_candidate_groups_->setObjectName(QStringLiteral("linuxCandidateGroupingCheckBox"));
  linux_candidate_groups_->setToolTip(StatusUiText(
      "Selecting the group opens its choices in the same panel. "
      "Use the arrow keys to move through the group.",
      "変換候補の一覧でグループを選ぶと、同じ欄に文字種の候補を表示します。"
      "矢印キーでグループ内を移動できます。"));
  candidate_layout->addRow(StatusUiText("Character forms", "文字種の候補"),
                            linux_candidate_groups_);
  linux_candidate_menu_ = new QComboBox(candidate_page);
  linux_candidate_menu_->setObjectName(QStringLiteral("linuxCandidateMenuKeyComboBox"));
  linux_candidate_menu_->addItem(QStringLiteral("Menu"),
                                 static_cast<int>(config::Config::MENU_KEY_ONLY));
  linux_candidate_menu_->addItem(
      StatusUiText("Menu or Shift+F10", "Menu または Shift+F10"),
      static_cast<int>(config::Config::MENU_KEY_OR_SHIFT_F10));
  linux_candidate_menu_->addItem(
      StatusUiText("Disabled", "使用しない"),
      static_cast<int>(config::Config::NO_CANDIDATE_MENU_KEY));
  linux_candidate_menu_->setToolTip(StatusUiText(
      "With an actionable candidate selected in the IBus or Fcitx 5 panel, "
      "open the menu. R shows the reading, U the usage and S the numbered "
      "senses. Use Home or End for the first or last page. P pins or unpins, "
      "D removes a history entry and H hides the candidate. Esc closes the "
      "menu. Only available actions appear.",
      "IBus・Fcitx 5 の候補欄でメニューを開くと、R で読み、U で用例、S で語義の"
      "番号一覧を表示します。Home で先頭、End で末尾へ移動できます。P で固定・解除、"
      "D で履歴から削除、H で候補を非表示にします。Esc で閉じます。"
      "選択中の候補で使える操作だけを表示します。"));
  candidate_layout->addRow(StatusUiText("Candidate menu key", "候補メニューのキー"),
                            linux_candidate_menu_);
  connect(linux_candidate_menu_,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [this] { EnableApplyButton(); });
  linux_preedit_placement_ = new QComboBox(candidate_page);
  linux_preedit_placement_->setObjectName(
      QStringLiteral("linuxPreeditPlacementComboBox"));
  linux_preedit_placement_->addItem(
      StatusUiText("Application (default)", "アプリ内（標準）"),
      static_cast<int>(config::Config::LINUX_PREEDIT_INLINE));
  linux_preedit_placement_->addItem(
      StatusUiText("Panel for reported selections", "選択範囲の通知時のみパネル"),
      static_cast<int>(config::Config::LINUX_PREEDIT_SELECTION));
  linux_preedit_placement_->addItem(
      StatusUiText("Panel for all ordinary typing", "通常入力は常にパネル"),
      static_cast<int>(config::Config::LINUX_PREEDIT_PANEL));
  linux_preedit_placement_->setToolTip(StatusUiText(
      "Use a visible IBus or Fcitx 5 panel. For apps that omit selection "
      "notifications, choose all ordinary typing. Excludes private fields, "
      "reconversion and rejected commits. Applies on next focus.",
      "パネル表示には IBus または Fcitx 5 のパネルが必要です。選択が通知されない"
      "アプリでは「通常入力は常にパネル」を選べます。非公開欄・再変換・確定拒否は"
      "対象外です。次のフォーカスから反映します。"));
  candidate_layout->addRow(
      StatusUiText("Preedit placement (experimental)", "未確定文字の表示先（試験機能）"),
      linux_preedit_placement_);
  connect(linux_preedit_placement_,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [this] { EnableApplyButton(); });
  linux_disable_reconversion_keys_ = new QCheckBox(
      StatusUiText("Disable reconversion keys, including the shared space key",
                   "再変換キーを無効にする（空白との兼用キーを含む）"),
      candidate_page);
  linux_disable_reconversion_keys_->setObjectName(
      QStringLiteral("linuxDisableReconversionKeysCheckBox"));
  linux_disable_reconversion_keys_->setToolTip(StatusUiText(
      "Ignores the entire binding, including macros, even when no text is "
      "selected. In the standard MS-IME layout Ctrl+Shift+Space inserts a "
      "full-width space. Conversion while "
      "composing is unaffected.",
      "未選択時も、再変換を含むマクロごと無効にします。標準のMS-IME設定では"
      "Ctrl+Shift+Spaceで全角空白を入力できます。入力中の変換には影響しません。"));
  candidate_layout->addRow(linux_disable_reconversion_keys_);
  connect(linux_disable_reconversion_keys_, &QCheckBox::toggled, this,
          [this] { EnableApplyButton(); });
  auto* reconversion_notice = new QLabel(candidate_page);
  reconversion_notice->setObjectName(QStringLiteral("linuxReconversionNotice"));
  reconversion_notice->setWordWrap(true);
  candidate_layout->addRow(reconversion_notice);
  linux_reconversion_bindings_ = new QLabel(candidate_page);
  linux_reconversion_bindings_->setObjectName(
      QStringLiteral("linuxReconversionBindings"));
  linux_reconversion_bindings_->setTextFormat(Qt::PlainText);
  linux_reconversion_bindings_->setWordWrap(true);
  candidate_layout->addRow(linux_reconversion_bindings_);
  auto* edit_bindings = new QPushButton(
      StatusUiText("Edit keymap…", "キー設定を編集…"), candidate_page);
  edit_bindings->setObjectName(QStringLiteral("linuxEditReconversionBindings"));
  edit_bindings->setAutoDefault(false);
  candidate_layout->addRow(edit_bindings);
  connect(edit_bindings, &QPushButton::clicked, this, &ConfigDialog::EditKeymap);
  connect(keymapSettingComboBox, &QComboBox::currentIndexChanged, this,
          &ConfigDialog::UpdateLinuxReconversionBindings);
  const auto update_notice = [this, reconversion_notice] {
    const bool disabled = linux_disable_reconversion_keys_->isChecked();
    reconversion_notice->setText(disabled ? StatusUiText(
        "Reconversion keys are disabled, including the shared space key. "
        "Bind a separate space key. Conversion while typing is unaffected.",
        "空白との兼用を含め、再変換キーは無効です。空白には専用キーを"
        "割り当ててください。入力中の変換には影響しません。") : StatusUiText(
        "Experimental. The selection stays in the document until commit. "
        "The shared key never inserts a space. A visible panel and selection "
        "reports are required. If the document changes, press Esc and reselect.",
        "試験機能です。確定まで選択文字を本文に残し、兼用キーでは空白を"
        "入力しません。パネル表示と選択範囲を通知するアプリが必要です。"
        "編集時は Esc で取り消し、範囲を選択し直してください。"));
  };
  connect(linux_disable_reconversion_keys_, &QCheckBox::toggled, this,
          update_notice);
  update_notice();
  linux_candidate_paging_ = new QComboBox(candidate_page);
  linux_candidate_paging_->setObjectName(QStringLiteral("linuxCandidatePagingComboBox"));
  linux_candidate_paging_->addItem(
      StatusUiText("Continuous scrolling", "連続スクロール"), false);
  linux_candidate_paging_->addItem(
      StatusUiText("Fixed pages", "固定ページ"), true);
  candidate_layout->addRow(StatusUiText("Navigation", "候補の移動方式"),
                            linux_candidate_paging_);
  linux_candidate_margin_ = new QSpinBox(candidate_page);
  linux_candidate_margin_->setObjectName(QStringLiteral("linuxCandidateScrollMarginSpinBox"));
  linux_candidate_margin_->setRange(0, 4);
  linux_candidate_margin_->setToolTip(StatusUiText(
      "Rows to keep visible ahead of the selection. Zero scrolls at the edge.",
      "移動する方向に先に表示する行数です。0 行では表示範囲を越えるとスクロールします。"));
  candidate_layout->addRow(StatusUiText("Scroll margin (rows)",
                                         "スクロールマージン（行）"),
                            linux_candidate_margin_);
  connect(linux_candidate_groups_, &QCheckBox::toggled, this,
          [this] { EnableApplyButton(); });
  connect(linux_candidate_paging_,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
            linux_candidate_margin_->setEnabled(
                !linux_candidate_paging_->currentData().toBool());
            EnableApplyButton();
          });
  connect(linux_candidate_margin_, QOverload<int>::of(&QSpinBox::valueChanged),
          this, [this] { EnableApplyButton(); });
#endif
  QFormLayout* suggestion_layout = suggestion_editor.appearance;
  linux_window_tabs->addTab(candidate_page,
                      StatusUiText("Candidate window", "候補ウィンドウ"));
  linux_window_tabs->addTab(suggestion_page,
                      StatusUiText("Suggestion window", "サジェストウィンドウ"));
  // The Linux frontends share the visibility preference with the desktop
  // renderers. The framework panel owns placement and typography.
  showLiveConversionRubyWindow->setText(StatusUiText(
      "Show the reading during live conversion", "ライブ変換中に読みを表示"));
  const QString reading_help = StatusUiText(
      "Enable readings in Live conversion. IBus and Fcitx 5 normally use "
      "panel text. The separate window sends the reading as plain text to "
      "the local Mozkey renderer for IBus. It requires inline input and "
      "a reported caret. In vertical writing, readings flow from top to bottom.",
      "ライブ変換で読みを有効にしてください。通常は IBus・Fcitx 5 の補助欄を"
      "使います。別窓では読みを平文でローカルの Mozkey 描画プロセスに渡します。"
      "IBus のインライン入力とカーソル位置の通知が必要です。縦書き時は読みを上から下へ表示します。");
  showLiveConversionRubyWindow->setToolTip(reading_help);
  auto* ruby_page = new QWidget(linux_window_tabs);
  ruby_page->setObjectName(QStringLiteral("rubyWindowAppearanceTab"));
  auto* ruby_layout = new QVBoxLayout(ruby_page);
  auto* ruby_notice = new QLabel(reading_help, ruby_page);
  ruby_notice->setWordWrap(true);
  ruby_layout->addWidget(ruby_notice);
#if defined(__linux__) && !defined(__ANDROID__)
  const auto option = [this, ruby_page, ruby_layout](
                          const char* name, const QString& label) {
    auto* box = new QCheckBox(label, ruby_page);
    box->setObjectName(QString::fromLatin1(name));
    ruby_layout->addWidget(box);
    connect(box, &QCheckBox::toggled, this, [this] { EnableApplyButton(); });
    return box;
  };
  linux_focused_reading_ = option(
      "linuxFocusedReadingCheckBox",
      StatusUiText("Show the selected clause's reading during conversion",
                   "変換中に選択した文節の読みを自動表示"));
  linux_usage_preview_ = option(
      "linuxUsagePreviewCheckBox",
      StatusUiText("Automatically show dictionary usage for the selected candidate",
                   "選択した候補の意味・用例を自動表示"));
  auto* details = new QLabel(StatusUiText(
      "These choices are independent of live conversion. When an option is "
      "off, you can still open available details from the candidate menu.",
      "ライブ変換中の読みとは個別に設定できます。自動表示をオフにしても、"
      "読みや用例がある候補では候補メニューから確認できます。"), ruby_page);
  details->setWordWrap(true);
  ruby_layout->addWidget(details);
  linux_reading_editor_ = new LinuxRubyEditor(
      ruby_page, reading_help, [this] { EnableApplyButton(); });
  ruby_layout->addWidget(linux_reading_editor_);
#endif
  ruby_layout->addStretch();
  auto* reading_scroll = new QScrollArea(linux_window_tabs);
  reading_scroll->setFrameShape(QFrame::NoFrame);
  reading_scroll->setWidgetResizable(true);
  reading_scroll->setWidget(ruby_page);
  linux_window_tabs->addTab(
      reading_scroll, StatusUiText("Reading", "読みの表示"));
#if defined(__linux__) && !defined(__ANDROID__)
  auto* preedit = new QWidget(linux_window_tabs);
  preedit->setObjectName(QStringLiteral("ibusPreeditAppearanceTab"));
  auto* preedit_colors = new QGridLayout(preedit);
  preedit_colors->setContentsMargins(16, 16, 16, 16);
  preedit_colors->setHorizontalSpacing(12);
  preedit_colors->setVerticalSpacing(12);
  // Move existing controls so Apply, Cancel and the color picker all use
  // the same bindings as the other platforms.
  const auto add_preedit_row = [&](int row, const QString& caption, QCheckBox* text,
                           QPushButton* fg, QCheckBox* background,
                           QPushButton* bg) {
    preedit_colors->addWidget(new QLabel(caption, preedit), row, 0);
    text->setText(StatusUiText("Text", "文字色"));
    background->setText(StatusUiText("Background", "背景色"));
    preedit_colors->addWidget(text, row, 1);
    preedit_colors->addWidget(fg, row, 2);
    preedit_colors->addWidget(background, row, 3);
    preedit_colors->addWidget(bg, row, 4);
  };
  add_preedit_row(0, StatusUiText("Input", "入力中"), inputPreeditTextColorCheckBox,
          inputPreeditTextColorButton, inputPreeditBackgroundColorCheckBox,
          inputPreeditBackgroundColorButton);
  add_preedit_row(1, StatusUiText("Converted", "変換対象"), targetPreeditTextColorCheckBox,
          targetPreeditTextColorButton, targetPreeditBackgroundColorCheckBox,
          targetPreeditBackgroundColorButton);
  add_preedit_row(2, StatusUiText("AI live correction", "AIライブ補正"),
          zenzPreeditTextColorCheckBox, zenzPreeditTextColorButton,
          zenzPreeditBackgroundColorCheckBox, zenzPreeditBackgroundColorButton);
  auto* notice = new QLabel(StatusUiText(
      "IBus applies colors on the next focus change. Applications may ignore "
      "them. Unchecked AI colors follow the converted text. Fcitx 5 uses "
      "bold for live corrections where supported. The application controls underline colors.",
      "IBusでは次に入力欄を切り替えたときに反映します。アプリによっては色を"
      "表示できません。AIライブ補正で未指定の色は変換対象の設定に従います。"
      "Fcitx 5では対応アプリでAIライブ補正を太字で示します。"
      "下線の色はアプリ側で決まります。"), preedit);
  notice->setWordWrap(true);
  preedit_colors->addWidget(notice, 3, 0, 1, 5);
  preedit_colors->setColumnStretch(0, 1);
  preedit_colors->setRowStretch(4, 1);
  linux_window_tabs->addTab(
      preedit, StatusUiText("IBus preedit", "未確定文字（IBus）"));
#endif
  layout->addWidget(linux_window_tabs, 1);

  const auto add_theme = [&](const char* object_name, bool follow_candidate) {
    auto* combo = new QComboBox(linux_group);
    combo->setObjectName(QString::fromLatin1(object_name));
    const auto add_item = [combo](const QString& label, int value) {
      combo->addItem(label, value);
    };
    add_item(StatusUiText("System theme", "システムに合わせる"),
             config::Config::RENDERER_WINDOW_COLOR_AUTO);
    add_item(StatusUiText("Light", "ライト"),
             config::Config::RENDERER_WINDOW_COLOR_LIGHT);
    add_item(StatusUiText("Dark", "ダーク"),
             config::Config::RENDERER_WINDOW_COLOR_DARK);
    if (follow_candidate) {
      add_item(StatusUiText("Follow candidate", "候補に合わせる"),
               config::Config::RENDERER_WINDOW_COLOR_FOLLOW_CANDIDATE);
    }
    add_item(StatusUiText("Custom colors", "カスタム配色"),
             config::Config::RENDERER_WINDOW_COLOR_CUSTOM);
    QObject::connect(combo, SIGNAL(currentIndexChanged(int)), this,
                     SLOT(EnableApplyButton()));
    QObject::connect(combo, SIGNAL(currentIndexChanged(int)), this,
                     SLOT(UpdateRendererAppearanceControls()));
    return combo;
  };
  candidate_layout->addRow(StatusUiText("Color theme", "配色テーマ"),
                 add_theme("candidateWindowColorThemeComboBox", false));
  suggestion_layout->addRow(StatusUiText("Color theme", "配色テーマ"),
                 add_theme("suggestWindowColorThemeComboBox", true));

  // RendererStyle already carries independent text settings. Expose them only
  // after the Qt renderer uses the selected font and scaled metrics.
  const auto add_size = [&](const char* object_name) {
    auto* spin = new QSpinBox(linux_group);
    spin->setObjectName(QString::fromLatin1(object_name));
    spin->setRange(80, 300);  // Matches renderer_style_config.cc clamps.
    spin->setSingleStep(10);
    spin->setSuffix(QStringLiteral(" %"));
    QObject::connect(spin, QOverload<int>::of(&QSpinBox::valueChanged),
                     this, [this](int) { EnableApplyButton(); });
    return spin;
  };
  candidate_layout->addRow(StatusUiText("Size", "表示サイズ"),
                 add_size("candidateWindowSizePercentSpinBox"));
  suggestion_layout->addRow(StatusUiText("Size", "表示サイズ"),
                 add_size("suggestWindowSizePercentSpinBox"));

  const auto add_font = [&](const char* object_name) {
    auto* combo = new QComboBox(linux_group);
    combo->setObjectName(QString::fromLatin1(object_name));
    InitializeCandidateRubyFontComboBox(combo);
    QObject::connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                     this, [this](int) { EnableApplyButton(); });
    return combo;
  };
  candidate_layout->addRow(StatusUiText("Font family", "フォント"),
                 add_font("linuxCandidateWindowFontComboBox"));
  suggestion_layout->addRow(StatusUiText("Font family", "フォント"),
                 add_font("linuxSuggestWindowFontComboBox"));

  const auto add_weight = [&](const char* object_name) {
    auto* combo = new QComboBox(linux_group);
    combo->setObjectName(QString::fromLatin1(object_name));
    InitializeRendererFontWeightComboBox(combo);
    QObject::connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                     this, [this](int) { EnableApplyButton(); });
    return combo;
  };
  candidate_layout->addRow(StatusUiText("Font weight", "フォントの太さ"),
                 add_weight("linuxCandidateWindowFontWeightComboBox"));
  suggestion_layout->addRow(StatusUiText("Font weight", "フォントの太さ"),
                 add_weight("linuxSuggestWindowFontWeightComboBox"));

  // Expose only effects handled by the current Qt renderer. Its translucent
  // shadow window is independent of the candidate's background opacity.
  const auto add_effect_spin = [&](const char* name, int low, int high,
                                   int value, const QString& suffix) {
    auto* spin = new QSpinBox(linux_group);
    spin->setObjectName(QString::fromLatin1(name));
    spin->setRange(low, high);
    spin->setValue(value);
    spin->setSuffix(suffix);
    QObject::connect(spin, QOverload<int>::of(&QSpinBox::valueChanged),
                     this, [this](int) { EnableApplyButton(); });
    return spin;
  };
  candidate_layout->addRow(StatusUiText("Corner radius", "角丸"),
                 add_effect_spin("candidateWindowCornerRadiusSpinBox", 0, 24,
                     config::Config::default_instance().candidate_window_custom_corner_radius(),
                     QStringLiteral(" px")));
  suggestion_layout->addRow(StatusUiText("Corner radius", "角丸"),
                 add_effect_spin("suggestWindowCornerRadiusSpinBox", 0, 24,
                     config::Config::default_instance().suggest_window_custom_corner_radius(),
                     QStringLiteral(" px")));
  candidate_layout->addRow(StatusUiText("Opacity", "透明度"),
                 add_effect_spin("candidateWindowOpacityPercentSpinBox", 20,
                                 100, 100, QStringLiteral(" %")));
  suggestion_layout->addRow(StatusUiText("Opacity", "透明度"),
                 add_effect_spin("suggestWindowOpacityPercentSpinBox", 20,
                                 100, 100, QStringLiteral(" %")));

  // The objectNames match the existing cross-platform shadow editor and the
  // persisted Config fields. Each tab edits only its own window type.
  const config::Config shadow_defaults;
  const auto add_shadow_controls = [&](QWidget* page, QVBoxLayout* sections,
                                       const QString& prefix, bool suggestion) {
    auto* shadow_group = new QGroupBox(
        StatusUiText("Shadow", "影"), page);
    auto* grid = new QGridLayout(shadow_group);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(7);
    const auto add_spin = [&](int row, const QString& label,
                              const QString& suffix, int maximum,
                              int default_value, const char* field) {
      auto* spin = new QSpinBox(shadow_group);
      spin->setObjectName(prefix + QString::fromLatin1(field));
      spin->setRange(0, maximum);
      spin->setSuffix(suffix);
      spin->setValue(default_value);
      grid->addWidget(new QLabel(label, shadow_group), row, 0);
      grid->addWidget(spin, row, 1);
      QObject::connect(spin, QOverload<int>::of(&QSpinBox::valueChanged),
                       this, [this](int) { EnableApplyButton(); });
      return spin;
    };
    const int default_size = static_cast<int>(suggestion
        ? shadow_defaults.suggest_window_shadow_size()
        : shadow_defaults.candidate_window_shadow_size());
    const int default_opacity = static_cast<int>(suggestion
        ? shadow_defaults.suggest_window_shadow_opacity_percent()
        : shadow_defaults.candidate_window_shadow_opacity_percent());
    const int default_angle = static_cast<int>(suggestion
        ? shadow_defaults.suggest_window_shadow_angle_degrees()
        : shadow_defaults.candidate_window_shadow_angle_degrees());
    const int default_distance = static_cast<int>(suggestion
        ? shadow_defaults.suggest_window_shadow_distance()
        : shadow_defaults.candidate_window_shadow_distance());
    add_spin(0, StatusUiText("Spread", "広がり"), QStringLiteral(" px"),
             96, default_size, "ShadowSizeSpinBox");
    add_spin(1, StatusUiText("Opacity", "濃さ"), QStringLiteral(" %"),
             100, default_opacity, "ShadowOpacityPercentSpinBox");
    QSpinBox* angle_spin = add_spin(
        2, StatusUiText("Angle", "角度"), QStringLiteral("°"),
        359, default_angle, "ShadowAngleDegreesSpinBox");
    QSpinBox* distance_spin = add_spin(
        3, StatusUiText("Distance", "距離"), QStringLiteral(" px"),
        96, default_distance, "ShadowDistanceSpinBox");

    auto* direction_pad = new QWidget(shadow_group);
    auto* direction_layout = new QGridLayout(direction_pad);
    direction_layout->setContentsMargins(0, 0, 0, 0);
    direction_layout->setSpacing(2);
    struct Direction { int row; int column; const char* symbol; int angle; };
    constexpr Direction kDirections[] = {
        {0, 0, "↖", 225}, {0, 1, "↑", 270}, {0, 2, "↗", 315},
        {1, 0, "←", 180}, {1, 1, "●", 0}, {1, 2, "→", 0},
        {2, 0, "↙", 135}, {2, 1, "↓", 90}, {2, 2, "↘", 45}};
    for (const Direction& direction : kDirections) {
      auto* button = new QPushButton(QString::fromUtf8(direction.symbol),
                                     direction_pad);
      button->setFixedSize(26, 26);
      button->setProperty("angleSpinBox", angle_spin->objectName());
      button->setProperty("distanceSpinBox", distance_spin->objectName());
      button->setProperty("angle", direction.angle);
      button->setProperty("defaultDistance", default_distance);
      button->setProperty("center", direction.row == 1 &&
                                    direction.column == 1);
      button->setToolTip(direction.row == 1 && direction.column == 1
          ? StatusUiText("Even shadow", "全方向に均等な影")
          : StatusUiText("Set shadow direction", "影の方向を設定"));
      direction_layout->addWidget(button, direction.row, direction.column);
      QObject::connect(button, &QPushButton::clicked, this,
                       &ConfigDialog::SelectRendererShadowDirectionPreset);
    }
    grid->addWidget(new QLabel(
        StatusUiText("Direction", "方向"), shadow_group), 4, 0);
    grid->addWidget(direction_pad, 4, 1, Qt::AlignLeft);
    QObject::connect(distance_spin, QOverload<int>::of(&QSpinBox::valueChanged),
                     this, [this](int) { UpdateRendererAppearanceControls(); });

    auto* reset = new QPushButton(
        StatusUiText("Reset shadow", "影を初期値に戻す"), shadow_group);
    reset->setObjectName(prefix + QStringLiteral("ShadowResetButton"));
    grid->addWidget(reset, 5, 0, 1, 2, Qt::AlignRight);
    QObject::connect(reset, &QPushButton::clicked, this,
                     [this, prefix, default_size, default_opacity,
                      default_angle, default_distance]() {
      const auto set = [this, &prefix](const char* field, int value) {
        if (auto* spin = findChild<QSpinBox*>(
                prefix + QString::fromLatin1(field))) {
          spin->setValue(value);
        }
      };
      set("ShadowSizeSpinBox", default_size);
      set("ShadowOpacityPercentSpinBox", default_opacity);
      set("ShadowAngleDegreesSpinBox", default_angle);
      set("ShadowDistanceSpinBox", default_distance);
    });
    sections->addWidget(shadow_group);
  };
  add_shadow_controls(candidate_page, candidate_editor.sections,
                      QStringLiteral("candidateWindow"), false);
  add_shadow_controls(suggestion_page, suggestion_editor.sections,
                      QStringLiteral("suggestWindow"), true);

  // 13 colors are already shared by the desktop Config proto and Qt renderer.
  // Use the existing cross-platform chip IDs and palette helpers, but keep
  // the palette of each Linux tab independent until Apply / OK.
  const auto add_palette_controls = [&](QWidget* page, QVBoxLayout* sections,
                                        const QString& prefix,
                                        bool can_copy_candidate) {
    auto* group = new QGroupBox(
        StatusUiText("Custom palette (13 colors)", "カスタム配色（13色）"), page);
    group->setObjectName(prefix + QStringLiteral("PaletteGroupBox"));
    auto* root = new QVBoxLayout(group);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(7);
    auto* grid = new LinuxResponsivePaletteGrid(group);
    grid->setObjectName(prefix + QStringLiteral("ResponsivePaletteGrid"));
    const QString labels[] = {
        StatusUiText("Background", "背景"),
        StatusUiText("Text", "文字"),
        StatusUiText("Selected background", "選択背景"),
        StatusUiText("Selected border", "選択枠"),
        StatusUiText("Border", "外枠"),
        StatusUiText("Shortcut text", "ショートカット文字"),
        StatusUiText("Shortcut background", "ショートカット背景"),
        StatusUiText("Description", "説明文"),
        StatusUiText("Footer text", "フッター文字"),
        StatusUiText("Footer background", "フッター背景"),
        StatusUiText("Footer border", "フッター境界"),
        StatusUiText("Scrollbar track", "スクロールバー背景"),
        StatusUiText("Scrollbar thumb", "スクロールバーつまみ"),
    };
    for (size_t i = 0; i < std::size(kCandidatePaletteButtonNames); ++i) {
      auto* button = new QPushButton(group);
      button->setObjectName(prefix +
                            QString::fromLatin1(kCandidatePaletteButtonNames[i]));
      grid->AddColorRow(labels[i], button);
      QObject::connect(button, &QPushButton::clicked, this,
                       &ConfigDialog::SelectRendererAppearanceColor);
    }
    grid->Complete();
    root->addWidget(grid);

    auto* presets = new QHBoxLayout();
    presets->setSpacing(6);
    const auto add_preset = [&](const QString& caption, const char* suffix,
                                 const auto& fill) {
      auto* button = new QPushButton(caption, group);
      button->setObjectName(prefix + QString::fromLatin1(suffix));
      QObject::connect(button, &QPushButton::clicked, this,
                       [fill]() { fill(); });
      presets->addWidget(button);
    };
    add_preset(StatusUiText("Light", "ライト配色"), "PaletteLightButton",
               [this, prefix]() {
      SetCandidatePaletteButtons(this, prefix, kLightCandidatePalette);
      EnableApplyButton();
    });
    add_preset(StatusUiText("Dark", "ダーク配色"), "PaletteDarkButton",
               [this, prefix]() {
      SetCandidatePaletteButtons(this, prefix, kDarkCandidatePalette);
      EnableApplyButton();
    });
    if (can_copy_candidate) {
      add_preset(StatusUiText("Copy candidate", "候補の配色をコピー"),
                 "PaletteCopyCandidateButton", [this, prefix]() {
        const auto candidate = GetCandidatePaletteButtons(
            this, QStringLiteral("candidateWindow"), kLightCandidatePalette);
        SetCandidatePaletteButtons(this, prefix, candidate);
        EnableApplyButton();
      });
    }
    root->addLayout(presets);
    SetCandidatePaletteButtons(this, prefix, kLightCandidatePalette);
    sections->addWidget(group);
  };
  add_palette_controls(candidate_page, candidate_editor.sections,
                       QStringLiteral("candidateWindow"), false);
  add_palette_controls(suggestion_page, suggestion_editor.sections,
                       QStringLiteral("suggestWindow"), true);
  candidate_editor.sections->addStretch();
  suggestion_editor.sections->addStretch();

  auto* description = new QLabel(
      StatusUiText("Edit candidate and suggestion palettes independently. "
                   "Changes are saved only on Apply or OK.",
                   "候補とサジェストの配色は個別に編集できます。保存は適用またはOKの操作時のみです。"),
      linux_group);
  description->setWordWrap(true);
  description->setContentsMargins(8, 1, 8, 0);
  layout->addWidget(description, 0);
#if defined(__linux__) && !defined(__ANDROID__)
  auto* status_page = new QScrollArea(linux_window_tabs);
  status_page->setObjectName(QStringLiteral("linuxConversionStatusTab"));
  status_page->setFrameShape(QFrame::NoFrame);
  status_page->setWidgetResizable(true);
  status_page->setWidget(CreateConversionStatusEditor(status_page));
  linux_window_tabs->addTab(status_page, StatusUiText("Conversion status", "変換状態"));
#endif
  // The remaining controls in the old scroll area are Windows-specific.
  inputAppearanceScrollArea->hide();
  inputAppearanceTabLayout->addWidget(linux_group, 1);

  const auto update_previews = [this]() {
    config::Config pending = base_config_;
    ConvertRendererAppearanceToProto(&pending);
    RefreshLinuxAppearancePreviews(this, pending);
  };
  // QColorDialog is synchronous; these receivers were connected after the
  // color setter so they observe the newly selected value, not the old chip.
  for (const QString& prefix : {QStringLiteral("candidateWindow"),
                                QStringLiteral("suggestWindow")}) {
    for (const char* suffix : kCandidatePaletteButtonNames) {
      if (auto* button = FindButton(this, prefix + suffix)) {
        QObject::connect(button, &QPushButton::clicked, this,
                         [update_previews]() { update_previews(); });
      }
    }
    for (const char* suffix : {"PaletteLightButton", "PaletteDarkButton",
                               "PaletteCopyCandidateButton"}) {
      if (auto* button = FindButton(this, prefix + suffix)) {
        QObject::connect(button, &QPushButton::clicked, this,
                         [update_previews]() { update_previews(); });
      }
    }
  }
  for (const char* name : {
           "candidateWindowColorThemeComboBox",
           "suggestWindowColorThemeComboBox",
           "linuxCandidateWindowFontComboBox",
           "linuxSuggestWindowFontComboBox",
           "linuxCandidateWindowFontWeightComboBox",
           "linuxSuggestWindowFontWeightComboBox"}) {
    if (auto* combo = FindComboBox(this, name)) {
      QObject::connect(combo,
                       QOverload<int>::of(&QComboBox::currentIndexChanged),
                       this, [update_previews](int) { update_previews(); });
    }
  }
  for (const char* name : {
           "candidateWindowSizePercentSpinBox",
           "suggestWindowSizePercentSpinBox",
           "candidateWindowCornerRadiusSpinBox",
           "suggestWindowCornerRadiusSpinBox",
           "candidateWindowOpacityPercentSpinBox",
           "suggestWindowOpacityPercentSpinBox",
           "candidateWindowShadowSizeSpinBox",
           "candidateWindowShadowOpacityPercentSpinBox",
           "candidateWindowShadowAngleDegreesSpinBox",
           "candidateWindowShadowDistanceSpinBox",
           "suggestWindowShadowSizeSpinBox",
           "suggestWindowShadowOpacityPercentSpinBox",
           "suggestWindowShadowAngleDegreesSpinBox",
           "suggestWindowShadowDistanceSpinBox"}) {
    if (auto* spin = FindSpinBox(this, name)) {
      QObject::connect(spin, QOverload<int>::of(&QSpinBox::valueChanged),
                       this, [update_previews](int) { update_previews(); });
    }
  }
  update_previews();
  return;
#endif  // !defined(_WIN32) && !defined(__APPLE__)

  useDarkModeCandidateWindow->hide();
  candidateRubyFontLabel->hide();
  candidateRubyFontComboBox->hide();

  inputAppearanceContentLayout->insertWidget(
      1, CreateConversionStatusEditor(inputAppearanceScrollAreaWidgetContents));

#ifdef _WIN32
  // Keep the input-mode indicator controls together with renderer appearance.
  // The checkbox and theme combo are defined in the .ui file for config
  // serialization compatibility, then reparented here.
  QWidget* mode_indicator_group =
      new QWidget(inputAppearanceScrollAreaWidgetContents);
  mode_indicator_group->setObjectName(
      QStringLiteral("modeIndicatorAppearanceGroupBox"));
  mode_indicator_group->setSizePolicy(QSizePolicy::Preferred,
                                      QSizePolicy::Fixed);

  QVBoxLayout* mode_indicator_root_layout =
      new QVBoxLayout(mode_indicator_group);
  mode_indicator_root_layout->setContentsMargins(0, 0, 0, 0);
  mode_indicator_root_layout->setSpacing(0);

  QWidget* mode_indicator_section = new QWidget(mode_indicator_group);
  QHBoxLayout* mode_indicator_section_layout =
      new QHBoxLayout(mode_indicator_section);
  mode_indicator_section_layout->setContentsMargins(9, 9, 9, 9);
  QLabel* mode_indicator_section_label =
      new QLabel(tr("Input mode indicator"), mode_indicator_section);
  QPushButton* mode_indicator_reset_button =
      new QPushButton(tr("Reset"), mode_indicator_section);
  mode_indicator_reset_button->setObjectName(
      QStringLiteral("modeIndicatorAppearanceResetButton"));
  mode_indicator_reset_button->setFixedWidth(64);
  mode_indicator_reset_button->setMinimumHeight(24);
  QFrame* mode_indicator_section_line = new QFrame(mode_indicator_section);
  mode_indicator_section_line->setFrameShape(QFrame::HLine);
  mode_indicator_section_line->setFrameShadow(QFrame::Sunken);
  mode_indicator_section_label->setSizePolicy(QSizePolicy::Maximum,
                                               QSizePolicy::Preferred);
  mode_indicator_reset_button->setSizePolicy(QSizePolicy::Fixed,
                                              QSizePolicy::Fixed);
  mode_indicator_section_line->setSizePolicy(QSizePolicy::Expanding,
                                              QSizePolicy::Fixed);
  mode_indicator_section_layout->setSpacing(0);
  mode_indicator_section_layout->addWidget(mode_indicator_section_label, 0,
                                           Qt::AlignVCenter);
  mode_indicator_section_layout->addSpacing(8);
  mode_indicator_section_layout->addWidget(mode_indicator_reset_button, 0,
                                           Qt::AlignVCenter);
  mode_indicator_section_layout->addSpacing(8);
  mode_indicator_section_layout->addWidget(mode_indicator_section_line, 1,
                                           Qt::AlignVCenter);
  mode_indicator_root_layout->addWidget(mode_indicator_section);

  QWidget* mode_indicator_body = new QWidget(mode_indicator_group);
  mode_indicator_body->setSizePolicy(QSizePolicy::Preferred,
                                     QSizePolicy::Fixed);
  QGridLayout* mode_indicator_layout = new QGridLayout(mode_indicator_body);
  mode_indicator_layout->setContentsMargins(24, 9, 24, 9);
  mode_indicator_layout->setHorizontalSpacing(8);
  mode_indicator_layout->setVerticalSpacing(6);

  useModeIndicator->setParent(mode_indicator_body);
  useModeIndicator->show();
  mode_indicator_layout->addWidget(useModeIndicator, 0, 0, 1, 2);
  use_mode_indicator_on_focus_ = new QCheckBox(
      StatusUiText("Also show when a text field gains focus",
                   "入力箇所がアクティブになったときにも表示する"),
      mode_indicator_body);
  use_mode_indicator_on_focus_->setObjectName(
      QStringLiteral("useModeIndicatorOnFocus"));
  mode_indicator_layout->addWidget(use_mode_indicator_on_focus_, 1, 0, 1, 2);
  QObject::connect(useModeIndicator, &QCheckBox::toggled,
                   use_mode_indicator_on_focus_, &QCheckBox::setEnabled);
  QWidget::setTabOrder(useModeIndicator, use_mode_indicator_on_focus_);

  QLabel* mode_indicator_theme_label =
      new QLabel(tr("Theme"), mode_indicator_body);
  mode_indicator_theme_label->setMinimumHeight(24);
  modeIndicatorThemeComboBox->setParent(mode_indicator_body);
  modeIndicatorThemeComboBox->show();
  modeIndicatorThemeComboBox->setMinimumHeight(24);
  modeIndicatorThemeComboBox->setSizePolicy(QSizePolicy::Fixed,
                                             QSizePolicy::Fixed);
  mode_indicator_layout->addWidget(mode_indicator_theme_label, 2, 0);
  mode_indicator_layout->addWidget(modeIndicatorThemeComboBox, 2, 1, 1, 1,
                                   Qt::AlignRight);
  mode_indicator_layout->setColumnStretch(1, 1);

  // Keep the preview outside the custom-only controls so that Standard,
  // Dark, Light and disabled indicators can all be inspected without Apply.
  auto* mode_preview_section = new QWidget(mode_indicator_body);
  auto* mode_preview_layout = new QVBoxLayout(mode_preview_section);
  mode_preview_layout->setContentsMargins(8, 4, 8, 6);
  mode_preview_layout->setSpacing(5);
  auto* mode_preview_title = new QLabel(
      StatusUiText("Live preview", "プレビュー"), mode_preview_section);
  mode_preview_layout->addWidget(mode_preview_title);
  auto* mode_preview = new ModeIndicatorPreviewWidget(this, mode_preview_section);
  mode_preview->setObjectName(QStringLiteral("modeIndicatorLivePreview"));
  mode_preview_layout->addWidget(mode_preview);
  mode_indicator_layout->addWidget(mode_preview_section, 3, 0, 1, 2);

  // A combo box popup can defer a scheduled update() until the next input
  // event. Paint synchronously on selection so theme changes are immediate.
  QObject::connect(modeIndicatorThemeComboBox,
                   QOverload<int>::of(&QComboBox::currentIndexChanged),
                   mode_preview,
                   [mode_preview](int) { mode_preview->repaint(); });

  QGroupBox* mode_indicator_custom_box =
      new QGroupBox(tr("Custom design"), mode_indicator_body);
  mode_indicator_custom_box->setObjectName(
      QStringLiteral("modeIndicatorCustomGroupBox"));
  mode_indicator_custom_box->setSizePolicy(QSizePolicy::Preferred,
                                           QSizePolicy::Fixed);
  QVBoxLayout* mode_indicator_custom_layout =
      new QVBoxLayout(mode_indicator_custom_box);
  mode_indicator_custom_layout->setContentsMargins(8, 8, 8, 8);
  mode_indicator_custom_layout->setSpacing(8);

  // Load only the four colors for each displayed input-mode family. Geometry,
  // shadow strength and the selected CUSTOM theme are intentionally preserved.
  auto* palette_actions = new QHBoxLayout();
  palette_actions->setContentsMargins(0, 0, 0, 0);
  palette_actions->setSpacing(8);
  auto* load_light = new QPushButton(
      StatusUiText("Load light colors", "ライト配色を読み込む"),
      mode_indicator_custom_box);
  auto* load_dark = new QPushButton(
      StatusUiText("Load dark colors", "ダーク配色を読み込む"),
      mode_indicator_custom_box);
  load_light->setObjectName(QStringLiteral("modeIndicatorLoadLightColorsButton"));
  load_dark->setObjectName(QStringLiteral("modeIndicatorLoadDarkColorsButton"));
  const QString palette_tooltip = StatusUiText(
      "Replace the colors for all three modes, keeping size and shadow settings.",
      "英数・ひらがな・カタカナの配色のみ変更します。サイズや影の設定は維持します。");
  load_light->setToolTip(palette_tooltip);
  load_dark->setToolTip(palette_tooltip);
  palette_actions->addWidget(load_light);
  palette_actions->addWidget(load_dark);
  palette_actions->addStretch(1);
  mode_indicator_custom_layout->addLayout(palette_actions);

  auto load_mode_palette = [this, mode_preview](
      const ModeIndicatorPalette (&colors)[3]) {
    const char* const controls[3][4] = {
        {"modeIndicatorAsciiBackgroundColorButton",
         "modeIndicatorAsciiBorderColorButton",
         "modeIndicatorAsciiShadowColorButton",
         "modeIndicatorAsciiTextColorButton"},
        {"modeIndicatorHiraganaBackgroundColorButton",
         "modeIndicatorHiraganaBorderColorButton",
         "modeIndicatorHiraganaShadowColorButton",
         "modeIndicatorHiraganaTextColorButton"},
        {"modeIndicatorKatakanaBackgroundColorButton",
         "modeIndicatorKatakanaBorderColorButton",
         "modeIndicatorKatakanaShadowColorButton",
         "modeIndicatorKatakanaTextColorButton"},
    };
    for (int i = 0; i < 3; ++i) {
      const uint32_t values[4] = {
          colors[i].background, colors[i].border,
          colors[i].shadow, colors[i].text};
      for (int j = 0; j < 4; ++j) {
        SetColorButton(FindButton(this, QString::fromLatin1(controls[i][j])),
                       values[j]);
      }
    }
    mode_preview->repaint();
    EnableApplyButton();
  };
  QObject::connect(load_light, &QPushButton::clicked, this,
                   [load_mode_palette]() {
                     load_mode_palette(kModeIndicatorLightPalettes);
                   });
  QObject::connect(load_dark, &QPushButton::clicked, this,
                   [load_mode_palette]() {
                     load_mode_palette(kModeIndicatorDarkPalettes);
                   });

  QGridLayout* mode_indicator_color_layout = new QGridLayout();
  mode_indicator_color_layout->setHorizontalSpacing(8);
  mode_indicator_color_layout->setVerticalSpacing(6);
  mode_indicator_color_layout->addWidget(
      new QLabel(tr("Target"), mode_indicator_custom_box), 0, 0);
  mode_indicator_color_layout->addWidget(
      new QLabel(tr("Background"), mode_indicator_custom_box), 0, 1);
  mode_indicator_color_layout->addWidget(
      new QLabel(tr("Border"), mode_indicator_custom_box), 0, 2);
  mode_indicator_color_layout->addWidget(
      new QLabel(tr("Text"), mode_indicator_custom_box), 0, 3);
  mode_indicator_color_layout->addWidget(
      new QLabel(tr("Shadow"), mode_indicator_custom_box), 0, 4);

  auto add_mode_indicator_color_button =
      [&](int row, int column, const char* object_name,
          uint32_t default_color) {
        QPushButton* button = new QPushButton(mode_indicator_custom_box);
        button->setObjectName(QString::fromLatin1(object_name));
        button->setMinimumSize(78, 26);
        SetColorButton(button, default_color);
        mode_indicator_color_layout->addWidget(button, row, column);
        QObject::connect(button, SIGNAL(clicked()), this,
                         SLOT(SelectRendererAppearanceColor()));
      };

  mode_indicator_color_layout->addWidget(
      new QLabel(tr("Alphanumeric"), mode_indicator_custom_box), 1, 0);
  add_mode_indicator_color_button(
      1, 1, "modeIndicatorAsciiBackgroundColorButton",
      GetDefaultModeIndicatorCustomStyle().ascii_background_color());
  add_mode_indicator_color_button(
      1, 2, "modeIndicatorAsciiBorderColorButton",
      GetDefaultModeIndicatorCustomStyle().ascii_border_color());
  add_mode_indicator_color_button(
      1, 3, "modeIndicatorAsciiTextColorButton",
      GetDefaultModeIndicatorCustomStyle().ascii_text_color());
  add_mode_indicator_color_button(
      1, 4, "modeIndicatorAsciiShadowColorButton",
      GetDefaultModeIndicatorCustomStyle().ascii_shadow_color());

  mode_indicator_color_layout->addWidget(
      new QLabel(tr("Hiragana"), mode_indicator_custom_box), 2, 0);
  add_mode_indicator_color_button(
      2, 1, "modeIndicatorHiraganaBackgroundColorButton",
      GetDefaultModeIndicatorCustomStyle().hiragana_background_color());
  add_mode_indicator_color_button(
      2, 2, "modeIndicatorHiraganaBorderColorButton",
      GetDefaultModeIndicatorCustomStyle().hiragana_border_color());
  add_mode_indicator_color_button(
      2, 3, "modeIndicatorHiraganaTextColorButton",
      GetDefaultModeIndicatorCustomStyle().hiragana_text_color());
  add_mode_indicator_color_button(
      2, 4, "modeIndicatorHiraganaShadowColorButton",
      GetDefaultModeIndicatorCustomStyle().hiragana_shadow_color());

  mode_indicator_color_layout->addWidget(
      new QLabel(tr("Katakana"), mode_indicator_custom_box), 3, 0);
  add_mode_indicator_color_button(
      3, 1, "modeIndicatorKatakanaBackgroundColorButton",
      GetDefaultModeIndicatorCustomStyle().katakana_background_color());
  add_mode_indicator_color_button(
      3, 2, "modeIndicatorKatakanaBorderColorButton",
      GetDefaultModeIndicatorCustomStyle().katakana_border_color());
  add_mode_indicator_color_button(
      3, 3, "modeIndicatorKatakanaTextColorButton",
      GetDefaultModeIndicatorCustomStyle().katakana_text_color());
  add_mode_indicator_color_button(
      3, 4, "modeIndicatorKatakanaShadowColorButton",
      GetDefaultModeIndicatorCustomStyle().katakana_shadow_color());
  mode_indicator_custom_layout->addLayout(mode_indicator_color_layout);

  QGridLayout* mode_indicator_shape_layout = new QGridLayout();
  mode_indicator_shape_layout->setHorizontalSpacing(8);
  mode_indicator_shape_layout->setVerticalSpacing(6);

  auto add_mode_indicator_spin =
      [&](int row, int pair, const QString& label_text,
          const char* object_name, int minimum, int maximum, int value,
          const QString& suffix) {
        const int label_column = pair * 2;
        QLabel* label = new QLabel(label_text, mode_indicator_custom_box);
        QSpinBox* spin = new QSpinBox(mode_indicator_custom_box);
        spin->setObjectName(QString::fromLatin1(object_name));
        spin->setRange(minimum, maximum);
        spin->setValue(value);
        spin->setSuffix(suffix);
        spin->setMinimumWidth(84);
        spin->setMinimumHeight(24);
        mode_indicator_shape_layout->addWidget(label, row, label_column);
        mode_indicator_shape_layout->addWidget(spin, row, label_column + 1);
      };

  add_mode_indicator_spin(
      0, 0, tr("Width"), "modeIndicatorWidthSpinBox", 20, 96,
      static_cast<int>(GetDefaultModeIndicatorCustomStyle().width()),
      QStringLiteral(" px"));
  add_mode_indicator_spin(
      0, 1, tr("Height"), "modeIndicatorHeightSpinBox", 20, 96,
      static_cast<int>(GetDefaultModeIndicatorCustomStyle().height()),
      QStringLiteral(" px"));
  add_mode_indicator_spin(
      1, 0, tr("Corner radius"), "modeIndicatorCornerRadiusSpinBox", 0, 32,
      static_cast<int>(GetDefaultModeIndicatorCustomStyle().corner_radius()),
      QStringLiteral(" px"));
  add_mode_indicator_spin(
      1, 1, tr("Text size"), "modeIndicatorLabelSizeSpinBox", 8, 32,
      static_cast<int>(GetDefaultModeIndicatorCustomStyle().label_size()),
      QStringLiteral(" pt"));
  add_mode_indicator_spin(
      2, 0, tr("Border thickness"), "modeIndicatorBorderThicknessSpinBox", 0,
      6,
      static_cast<int>(
          GetDefaultModeIndicatorCustomStyle().border_thickness()),
      QStringLiteral(" px"));
  add_mode_indicator_spin(
      2, 1, tr("Shadow blur"), "modeIndicatorShadowBlurSpinBox", 0,
      kMaxModeIndicatorShadowBlur,
      static_cast<int>(GetDefaultModeIndicatorCustomStyle().shadow_blur()),
      QStringLiteral(" px"));
  add_mode_indicator_spin(
      3, 0, tr("Shadow opacity"), "modeIndicatorShadowOpacitySpinBox", 0, 100,
      static_cast<int>(
          GetDefaultModeIndicatorCustomStyle().shadow_opacity_percent()),
      QStringLiteral(" %"));
  add_mode_indicator_spin(
      3, 1, tr("Shadow X offset"), "modeIndicatorShadowOffsetXSpinBox", -24,
      24, GetDefaultModeIndicatorCustomStyle().shadow_offset_x(),
      QStringLiteral(" px"));
  add_mode_indicator_spin(
      4, 0, tr("Shadow Y offset"), "modeIndicatorShadowOffsetYSpinBox", -24,
      24, GetDefaultModeIndicatorCustomStyle().shadow_offset_y(),
      QStringLiteral(" px"));
  mode_indicator_shape_layout->setColumnStretch(1, 1);
  mode_indicator_shape_layout->setColumnStretch(3, 1);
  mode_indicator_custom_layout->addLayout(mode_indicator_shape_layout);

  // Spin changes update the preview immediately; no configuration is saved.
  for (QSpinBox* spin : mode_indicator_custom_box->findChildren<QSpinBox*>()) {
    QObject::connect(spin, QOverload<int>::of(&QSpinBox::valueChanged),
                     mode_preview, [mode_preview](int) { mode_preview->repaint(); });
  }

  mode_indicator_layout->addWidget(mode_indicator_custom_box, 4, 0, 1, 2);
  mode_indicator_root_layout->addWidget(mode_indicator_body);

  QObject::connect(
      mode_indicator_reset_button, &QPushButton::clicked, this, [this]() {
        const config::Config::WindowsModeIndicatorCustomStyle& defaults =
            GetDefaultModeIndicatorCustomStyle();

        auto reset_color = [this](const char* object_name, uint32_t rgb) {
          SetColorButton(
              FindButton(this, QString::fromLatin1(object_name)), rgb);
        };
        reset_color("modeIndicatorAsciiBackgroundColorButton",
                    defaults.ascii_background_color());
        reset_color("modeIndicatorAsciiBorderColorButton",
                    defaults.ascii_border_color());
        reset_color("modeIndicatorAsciiTextColorButton",
                    defaults.ascii_text_color());
        reset_color("modeIndicatorAsciiShadowColorButton",
                    defaults.ascii_shadow_color());
        reset_color("modeIndicatorHiraganaBackgroundColorButton",
                    defaults.hiragana_background_color());
        reset_color("modeIndicatorHiraganaBorderColorButton",
                    defaults.hiragana_border_color());
        reset_color("modeIndicatorHiraganaTextColorButton",
                    defaults.hiragana_text_color());
        reset_color("modeIndicatorHiraganaShadowColorButton",
                    defaults.hiragana_shadow_color());
        reset_color("modeIndicatorKatakanaBackgroundColorButton",
                    defaults.katakana_background_color());
        reset_color("modeIndicatorKatakanaBorderColorButton",
                    defaults.katakana_border_color());
        reset_color("modeIndicatorKatakanaTextColorButton",
                    defaults.katakana_text_color());
        reset_color("modeIndicatorKatakanaShadowColorButton",
                    defaults.katakana_shadow_color());

        auto reset_spin = [this](const char* object_name, int value) {
          if (QSpinBox* spin = FindSpinBox(this, object_name)) {
            spin->setValue(value);
          }
        };
        reset_spin("modeIndicatorWidthSpinBox",
                   static_cast<int>(defaults.width()));
        reset_spin("modeIndicatorHeightSpinBox",
                   static_cast<int>(defaults.height()));
        reset_spin("modeIndicatorCornerRadiusSpinBox",
                   static_cast<int>(defaults.corner_radius()));
        reset_spin("modeIndicatorLabelSizeSpinBox",
                   static_cast<int>(defaults.label_size()));
        reset_spin("modeIndicatorBorderThicknessSpinBox",
                   static_cast<int>(defaults.border_thickness()));
        reset_spin("modeIndicatorShadowBlurSpinBox",
                   static_cast<int>(defaults.shadow_blur()));
        reset_spin("modeIndicatorShadowOpacitySpinBox",
                   static_cast<int>(defaults.shadow_opacity_percent()));
        reset_spin("modeIndicatorShadowOffsetXSpinBox",
                   defaults.shadow_offset_x());
        reset_spin("modeIndicatorShadowOffsetYSpinBox",
                   defaults.shadow_offset_y());

        SetComboCurrentData(
            modeIndicatorThemeComboBox,
            static_cast<int>(
                config::Config::WINDOWS_MODE_INDICATOR_THEME_SYSTEM));
        UpdateRendererAppearanceControls();
        EnableApplyButton();
      });

  QObject::connect(modeIndicatorThemeComboBox,
                   SIGNAL(currentIndexChanged(int)), this,
                   SLOT(UpdateRendererAppearanceControls()));
  QObject::connect(useModeIndicator, SIGNAL(toggled(bool)), this,
                   SLOT(UpdateRendererAppearanceControls()));
#endif  // _WIN32

  QWidget* group = new QWidget(inputAppearanceScrollAreaWidgetContents);
  group->setObjectName(QStringLiteral("rendererAppearanceGroupBox"));
  group->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

  QVBoxLayout* root_layout = new QVBoxLayout(group);
  // Keep the renderer section in the same layout system as the static
  // Advanced-tab groups.  Use layout margins instead of a dialog-wide
  // stylesheet so native checkbox and frame rendering stays untouched.
  root_layout->setContentsMargins(0, 0, 0, 0);
  root_layout->setSpacing(0);

  root_layout->addWidget(create_appearance_header(group));

  QWidget* body = new QWidget(group);
  body->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  QVBoxLayout* body_layout = new QVBoxLayout(body);
  body_layout->setContentsMargins(24, 9, 24, 9);
  body_layout->setSpacing(6);
  root_layout->addWidget(body);

  // The pre-existing font picker is reused in the candidate tab; the other
  // two editors get independent pickers. Keep the original widget identity.
  candidateRubyFontComboBox->setParent(group);
  candidateRubyFontComboBox->setMinimumHeight(24);

  QGroupBox* font_weight_box = new QGroupBox(tr("Font weight"), group);
  font_weight_box->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  QGridLayout* font_weight_layout = new QGridLayout(font_weight_box);
  font_weight_layout->setContentsMargins(8, 8, 8, 8);
  font_weight_layout->setHorizontalSpacing(8);
  font_weight_layout->setVerticalSpacing(4);

  auto add_font_weight_row = [&](int row, const QString& label_text,
                                 const char* object_name) {
    QLabel* label = new QLabel(label_text, font_weight_box);
    label->setMinimumHeight(24);
    font_weight_layout->addWidget(label, row, 0);

    QComboBox* combo = new QComboBox(font_weight_box);
    combo->setObjectName(QString::fromLatin1(object_name));
    combo->setMinimumHeight(24);
    combo->setMinimumWidth(160);
    InitializeRendererFontWeightComboBox(combo);
    font_weight_layout->addWidget(combo, row, 1);
    font_weight_layout->setColumnStretch(0, 1);
    QObject::connect(combo, SIGNAL(currentIndexChanged(int)), this,
                     SLOT(EnableApplyButton()));
  };

  add_font_weight_row(0, tr("Candidate window"),
                      "candidateWindowFontWeightComboBox");
  add_font_weight_row(1, tr("Suggestion window"),
                      "suggestWindowFontWeightComboBox");
  add_font_weight_row(2, tr("Ruby window"),
                      "rubyWindowFontWeightComboBox");
  body_layout->addWidget(font_weight_box);

  QWidget* color_grid_widget = new QWidget(group);
  color_grid_widget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  QGridLayout* grid = new QGridLayout(color_grid_widget);
  grid->setContentsMargins(0, 0, 0, 0);
  grid->setHorizontalSpacing(8);
  grid->setVerticalSpacing(2);
  body_layout->addWidget(color_grid_widget);

  auto add_color_theme_combo = [](QComboBox* combo, bool allow_follow) {
    if (allow_follow) {
      combo->addItem(
          tr("Follow candidate window"),
          static_cast<int>(
              config::Config::RENDERER_WINDOW_COLOR_FOLLOW_CANDIDATE));
    }
    combo->addItem(
        tr("Auto (follow system theme)"),
        static_cast<int>(config::Config::RENDERER_WINDOW_COLOR_AUTO));
    combo->addItem(
        tr("Light"),
        static_cast<int>(config::Config::RENDERER_WINDOW_COLOR_LIGHT));
    combo->addItem(
        tr("Dark"),
        static_cast<int>(config::Config::RENDERER_WINDOW_COLOR_DARK));
    combo->addItem(
        tr("Custom"),
        static_cast<int>(config::Config::RENDERER_WINDOW_COLOR_CUSTOM));
  };

  auto add_row = [&](int row, const QString& title, const char* color_name,
                     bool color_follow, const char* size_name,
                     const char* corner_name, const char* opacity_name,
                     int default_corner_radius, int default_opacity) {
    QLabel* title_label = new QLabel(title, group);
    title_label->setMinimumHeight(24);
    grid->addWidget(title_label, row, 0);

    QComboBox* color_combo = new QComboBox(group);
    color_combo->setObjectName(QString::fromLatin1(color_name));
    add_color_theme_combo(color_combo, color_follow);
    color_combo->setMinimumHeight(24);
    grid->addWidget(color_combo, row, 1);

    QSpinBox* size_spin = new QSpinBox(group);
    size_spin->setObjectName(QString::fromLatin1(size_name));
    size_spin->setRange(80, 300);
    size_spin->setSingleStep(1);
    size_spin->setSuffix(QStringLiteral(" %"));
    size_spin->setValue(100);
    size_spin->setMinimumHeight(24);
    grid->addWidget(size_spin, row, 2);

    QSpinBox* corner_spin = new QSpinBox(group);
    corner_spin->setObjectName(QString::fromLatin1(corner_name));
    corner_spin->setRange(0, 24);
    corner_spin->setSuffix(QStringLiteral(" px"));
    corner_spin->setValue(default_corner_radius);
    corner_spin->setMinimumHeight(24);
    grid->addWidget(corner_spin, row, 3);

    QSpinBox* opacity_spin = new QSpinBox(group);
    opacity_spin->setObjectName(QString::fromLatin1(opacity_name));
    opacity_spin->setRange(20, 100);
    opacity_spin->setSuffix(QStringLiteral(" %"));
    opacity_spin->setValue(default_opacity);
    opacity_spin->setMinimumHeight(24);
    grid->addWidget(opacity_spin, row, 4);

    QObject::connect(color_combo, SIGNAL(currentIndexChanged(int)), this,
                     SLOT(UpdateRendererAppearanceControls()));
    QObject::connect(color_combo, SIGNAL(currentIndexChanged(int)), this,
                     SLOT(EnableApplyButton()));
    QObject::connect(size_spin, SIGNAL(valueChanged(int)), this,
                     SLOT(EnableApplyButton()));
    QObject::connect(corner_spin, SIGNAL(valueChanged(int)), this,
                     SLOT(EnableApplyButton()));
    QObject::connect(opacity_spin, SIGNAL(valueChanged(int)), this,
                     SLOT(EnableApplyButton()));
  };

  grid->addWidget(new QLabel(tr("Target"), group), 0, 0);
  grid->addWidget(new QLabel(tr("Color"), group), 0, 1);
  grid->addWidget(new QLabel(tr("Size"), group), 0, 2);
  grid->addWidget(new QLabel(tr("Corner radius"), group), 0, 3);
  grid->addWidget(new QLabel(tr("Opacity"), group), 0, 4);

  add_row(1, tr("Candidate window"), "candidateWindowColorThemeComboBox",
          false, "candidateWindowSizePercentSpinBox",
          "candidateWindowCornerRadiusSpinBox",
          "candidateWindowOpacityPercentSpinBox",
          config::Config::default_instance().candidate_window_custom_corner_radius(), 100);
  add_row(2, tr("Suggestion window"), "suggestWindowColorThemeComboBox", true,
          "suggestWindowSizePercentSpinBox", "suggestWindowCornerRadiusSpinBox",
          "suggestWindowOpacityPercentSpinBox",
          config::Config::default_instance().suggest_window_custom_corner_radius(), 100);
  add_row(3, tr("Ruby window"), "rubyWindowColorThemeComboBox", true,
          "rubyWindowSizePercentSpinBox", "rubyWindowCornerRadiusSpinBox",
          "rubyWindowOpacityPercentSpinBox",
          config::Config::default_instance().ruby_window_custom_corner_radius(), 90);
  for (int row = 0; row <= 3; ++row) {
    grid->setRowMinimumHeight(row, 24);
    grid->setRowStretch(row, 0);
  }

  body_layout->addSpacing(12);

  QGroupBox* ruby_spacing_box =
      new QGroupBox(tr("Ruby window spacing and gap"), group);
  ruby_spacing_box->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  QGridLayout* ruby_spacing_layout = new QGridLayout(ruby_spacing_box);
  ruby_spacing_layout->setContentsMargins(8, 8, 8, 8);
  ruby_spacing_layout->setHorizontalSpacing(8);
  ruby_spacing_layout->setVerticalSpacing(6);

  auto add_ruby_spacing_spin = [&](int row, const QString& label_text,
                                   const QString& tooltip,
                                   const char* object_name, int maximum,
                                   int default_value) {
    QLabel* label = new QLabel(label_text, ruby_spacing_box);
    label->setToolTip(tooltip);
    ruby_spacing_layout->addWidget(label, row, 0);

    QSpinBox* spin = new QSpinBox(ruby_spacing_box);
    spin->setObjectName(QString::fromLatin1(object_name));
    spin->setRange(0, maximum);
    spin->setValue(default_value);
    spin->setMinimumHeight(24);
    spin->setMinimumWidth(72);
    spin->setToolTip(tooltip);
    ruby_spacing_layout->addWidget(spin, row, 1);
    QObject::connect(spin, SIGNAL(valueChanged(int)), this,
                     SLOT(EnableApplyButton()));
  };

  add_ruby_spacing_spin(
      0, tr("Horizontal padding"),
      tr("Space between the ruby text and the left and right window edges."),
      "rubyWindowHorizontalPaddingSpinBox", 40,
      config::Config::default_instance().ruby_window_horizontal_padding());
  add_ruby_spacing_spin(
      1, tr("Vertical padding"),
      tr("Space between the ruby text and the top and bottom window edges."),
      "rubyWindowVerticalPaddingSpinBox", 24,
      config::Config::default_instance().ruby_window_vertical_padding());
  add_ruby_spacing_spin(
      2, tr("Distance from input text"),
      tr("Distance between the ruby window and the text being composed."),
      "rubyWindowCompositionGapSpinBox", 32,
      config::Config::default_instance().ruby_window_composition_gap());
  ruby_spacing_layout->setColumnStretch(0, 1);
  body_layout->addWidget(ruby_spacing_box);

  body_layout->addSpacing(12);

  QWidget* shadow_grid_widget = new QWidget(group);
  shadow_grid_widget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  QGridLayout* shadow_grid = new QGridLayout(shadow_grid_widget);
  shadow_grid->setContentsMargins(0, 0, 0, 0);
  shadow_grid->setHorizontalSpacing(8);
  shadow_grid->setVerticalSpacing(6);
  body_layout->addWidget(shadow_grid_widget);

  auto add_shadow_spin = [&](int row, int column, const char* name, int min,
                             int max, const QString& suffix, int value) {
    QSpinBox* spin = new QSpinBox(group);
    spin->setObjectName(QString::fromLatin1(name));
    spin->setRange(min, max);
    spin->setSuffix(suffix);
    spin->setValue(value);
    spin->setMinimumHeight(24);
    spin->setMinimumWidth(58);
    shadow_grid->addWidget(spin, row, column);
    QObject::connect(spin, SIGNAL(valueChanged(int)), this,
                     SLOT(UpdateRendererAppearanceControls()));
    QObject::connect(spin, SIGNAL(valueChanged(int)), this,
                     SLOT(EnableApplyButton()));
    return spin;
  };

  auto add_direction_button = [&](QGridLayout* layout, int row, int column,
                                  const QString& text, const char* angle_name,
                                  const char* distance_name, int angle,
                                  int default_distance, bool center) {
    QPushButton* button = new QPushButton(text, group);
    button->setFixedSize(24, 24);
    button->setProperty("angleSpinBox", QString::fromLatin1(angle_name));
    button->setProperty("distanceSpinBox", QString::fromLatin1(distance_name));
    button->setProperty("angle", angle);
    button->setProperty("defaultDistance", default_distance);
    button->setProperty("center", center);
    button->setToolTip(center ? tr("Even shadow on all sides")
                              : tr("Set shadow direction"));
    layout->addWidget(button, row, column);
    QObject::connect(button, SIGNAL(clicked()), this,
                     SLOT(SelectRendererShadowDirectionPreset()));
  };

  auto add_direction_pad = [&](int row, int column, const char* angle_name,
                               const char* distance_name,
                               int default_distance) {
    QWidget* pad = new QWidget(group);
    QGridLayout* pad_layout = new QGridLayout(pad);
    pad_layout->setContentsMargins(0, 0, 0, 0);
    pad_layout->setHorizontalSpacing(1);
    pad_layout->setVerticalSpacing(1);
    add_direction_button(pad_layout, 0, 0, QStringLiteral("↖"), angle_name,
                         distance_name, 225, default_distance, false);
    add_direction_button(pad_layout, 0, 1, QStringLiteral("↑"), angle_name,
                         distance_name, 270, default_distance, false);
    add_direction_button(pad_layout, 0, 2, QStringLiteral("↗"), angle_name,
                         distance_name, 315, default_distance, false);
    add_direction_button(pad_layout, 1, 0, QStringLiteral("←"), angle_name,
                         distance_name, 180, default_distance, false);
    add_direction_button(pad_layout, 1, 1, QStringLiteral("●"), angle_name,
                         distance_name, 0, default_distance, true);
    add_direction_button(pad_layout, 1, 2, QStringLiteral("→"), angle_name,
                         distance_name, 0, default_distance, false);
    add_direction_button(pad_layout, 2, 0, QStringLiteral("↙"), angle_name,
                         distance_name, 135, default_distance, false);
    add_direction_button(pad_layout, 2, 1, QStringLiteral("↓"), angle_name,
                         distance_name, 90, default_distance, false);
    add_direction_button(pad_layout, 2, 2, QStringLiteral("↘"), angle_name,
                         distance_name, 45, default_distance, false);
    shadow_grid->addWidget(pad, row, column);
  };

  auto add_shadow_row = [&](int row, const QString& title, const char* size_name,
                            const char* opacity_name, const char* distance_name,
                            const char* angle_name, int default_size,
                            int default_opacity, int default_distance,
                            int default_angle) {
    shadow_grid->addWidget(new QLabel(title, group), row, 0);
    add_shadow_spin(row, 1, size_name, 0, 96, QStringLiteral(" px"),
                    default_size);
    add_shadow_spin(row, 2, opacity_name, 0, 100, QStringLiteral(" %"),
                    default_opacity);
    add_direction_pad(row, 3, angle_name, distance_name, default_distance);
    add_shadow_spin(row, 4, angle_name, 0, 359, QStringLiteral("°"),
                    default_angle);
    add_shadow_spin(row, 5, distance_name, 0, 96, QStringLiteral(" px"),
                    default_distance);
  };

  shadow_grid->addWidget(new QLabel(tr("Target"), group), 0, 0);
  shadow_grid->addWidget(new QLabel(tr("Shadow spread"), group), 0, 1);
  shadow_grid->addWidget(new QLabel(tr("Shadow opacity"), group), 0, 2);
  shadow_grid->addWidget(new QLabel(tr("Shadow direction"), group), 0, 3);
  shadow_grid->addWidget(new QLabel(tr("Shadow angle"), group), 0, 4);
  shadow_grid->addWidget(new QLabel(tr("Shadow distance"), group), 0, 5);
  add_shadow_row(1, tr("Candidate window"),
                 "candidateWindowShadowSizeSpinBox",
                 "candidateWindowShadowOpacityPercentSpinBox",
                 "candidateWindowShadowDistanceSpinBox",
                 "candidateWindowShadowAngleDegreesSpinBox", 5, 10, 6, 45);
  add_shadow_row(2, tr("Suggestion window"),
                 "suggestWindowShadowSizeSpinBox",
                 "suggestWindowShadowOpacityPercentSpinBox",
                 "suggestWindowShadowDistanceSpinBox",
                 "suggestWindowShadowAngleDegreesSpinBox", 5, 10, 6, 45);
  add_shadow_row(3, tr("Ruby window"),
                 "rubyWindowShadowSizeSpinBox",
                 "rubyWindowShadowOpacityPercentSpinBox",
                 "rubyWindowShadowDistanceSpinBox",
                 "rubyWindowShadowAngleDegreesSpinBox", 5, 8, 3, 45);

  auto add_palette_button = [&](QGridLayout* layout, int row, int col,
                                const QString& prefix, const char* suffix,
                                const QString& label) {
    QLabel* text = new QLabel(label, group);
    text->setMinimumHeight(26);
    text->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    // Keep two color entries per row without imposing the full label text
    // width as the minimum width of the entire nested editor. In compact
    // layouts a long label wraps rather than clipping its color swatch.
    text->setWordWrap(true);
    text->setMinimumWidth(0);
    text->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    QPushButton* button = new QPushButton(group);
    button->setObjectName(prefix + suffix);
    // A compact, predictable color chip leaves room for both label columns.
    // Seven-character #RRGGBB labels still remain visible.
    button->setFixedSize(76, 26);
    layout->addWidget(text, row, col * 2);
    layout->addWidget(button, row, col * 2 + 1);
    QObject::connect(button, SIGNAL(clicked()), this,
                     SLOT(SelectRendererAppearanceColor()));
    return button;
  };

  auto add_load_button = [&](QHBoxLayout* layout, const QString& text,
                             const QString& target, const char* slot) {
    QPushButton* button = new QPushButton(text, group);
    button->setProperty("target", target);
    button->setMinimumHeight(26);
    layout->addWidget(button);
    QObject::connect(button, SIGNAL(clicked()), this, slot);
  };

  auto add_candidate_palette_group = [&](const QString& title,
                                         const QString& prefix,
                                         bool allow_candidate_load) {
    QGroupBox* box = new QGroupBox(title, group);
    box->setObjectName(prefix + QStringLiteral("PaletteGroupBox"));
    box->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    QVBoxLayout* box_layout = new QVBoxLayout(box);
    box_layout->setContentsMargins(8, 8, 8, 8);
    box_layout->setSpacing(8);
    QGridLayout* palette_grid = new QGridLayout();
    palette_grid->setHorizontalSpacing(8);
    palette_grid->setVerticalSpacing(8);
    box_layout->addLayout(palette_grid);
    const QString labels[] = {
        tr("Background"),
        tr("Text"),
        tr("Selected background"),
#if defined(_WIN32) || defined(__APPLE__)
        StatusUiText("Selection base color", "選択境界の基本色"),
#else
        tr("Selected border"),
#endif  // _WIN32 || __APPLE__
        tr("Border"),
        tr("Shortcut text"),
        tr("Shortcut background"),
        tr("Description"),
        tr("Footer text"),
        tr("Footer background"),
        tr("Footer border"),
        tr("Scrollbar background"),
        tr("Scrollbar thumb")};
    // Two color entries per row as in the original appearance editor.
    // Flexible, wrapping label columns protect the compact editor width.
    palette_grid->setHorizontalSpacing(6);
    for (size_t i = 0; i < std::size(kCandidatePaletteButtonNames); ++i) {
      add_palette_button(palette_grid, static_cast<int>(i / 2),
                         static_cast<int>(i % 2), prefix,
                         kCandidatePaletteButtonNames[i], labels[i]);
    }
#if defined(_WIN32) || defined(__APPLE__)
    auto* decoration = add_palette_button(
        palette_grid, 6, 1, prefix, "SelectionColorButton",
        StatusUiText("Accent color", "アクセントの色"));
    SetColorButton(decoration, kLightCandidatePalette.selected_border_color);
    decoration->setProperty("selectionColorExplicit", false);
    decoration->setToolTip(StatusUiText(
        "Low contrast colors are automatically adjusted for visibility.",
        "視認性を確保するため、コントラストが低い色は描画時に自動補正します。"));
    auto* decoration_label = qobject_cast<QLabel*>(palette_grid->itemAtPosition(6, 2)->widget());
    CHECK(decoration_label != nullptr);
    decoration_label->setObjectName(prefix + "SelectionColorLabel");
#endif  // _WIN32 || __APPLE__
    palette_grid->setColumnStretch(0, 1);
    palette_grid->setColumnStretch(2, 1);
    QHBoxLayout* load_layout = new QHBoxLayout();
    load_layout->setSpacing(6);
    add_load_button(load_layout, tr("Load light colors"), prefix,
                    SLOT(LoadRendererLightAppearance()));
    add_load_button(load_layout, tr("Load dark colors"), prefix,
                    SLOT(LoadRendererDarkAppearance()));
    if (allow_candidate_load) {
      add_load_button(load_layout, tr("Load candidate colors"), prefix,
                      SLOT(LoadRendererCandidateAppearance()));
    }
    load_layout->addStretch();
    box_layout->addLayout(load_layout);
    body_layout->addWidget(box);
  };

  auto add_ruby_palette_group = [&]() {
    const QString prefix = QStringLiteral("rubyWindow");
    QGroupBox* box = new QGroupBox(tr("Ruby window custom colors"), group);
    box->setObjectName(prefix + QStringLiteral("PaletteGroupBox"));
    box->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    QVBoxLayout* box_layout = new QVBoxLayout(box);
    box_layout->setContentsMargins(8, 8, 8, 8);
    box_layout->setSpacing(8);
    QGridLayout* palette_grid = new QGridLayout();
    palette_grid->setHorizontalSpacing(8);
    palette_grid->setVerticalSpacing(8);
    box_layout->addLayout(palette_grid);
    const QString labels[] = {tr("Background"), tr("Text"), tr("Border")};
    palette_grid->setHorizontalSpacing(5);
    // Ruby has only three colors; preserve the compact original one-row grid.
    for (size_t i = 0; i < std::size(kRubyPaletteButtonNames); ++i) {
      add_palette_button(palette_grid, 0, static_cast<int>(i), prefix,
                         kRubyPaletteButtonNames[i], labels[i]);
    }
    for (int column = 0; column < 6; column += 2) {
      palette_grid->setColumnStretch(column, 1);
    }
    QHBoxLayout* load_layout = new QHBoxLayout();
    load_layout->setSpacing(6);
    add_load_button(load_layout, tr("Load light colors"), prefix,
                    SLOT(LoadRendererLightAppearance()));
    add_load_button(load_layout, tr("Load dark colors"), prefix,
                    SLOT(LoadRendererDarkAppearance()));
    add_load_button(load_layout, tr("Load candidate colors"), prefix,
                    SLOT(LoadRendererCandidateAppearance()));
    load_layout->addStretch();
    box_layout->addLayout(load_layout);
    body_layout->addWidget(box);
  };

  add_candidate_palette_group(tr("Candidate window custom colors"),
                              QStringLiteral("candidateWindow"), false);
  add_candidate_palette_group(tr("Suggestion window custom colors"),
                              QStringLiteral("suggestWindow"), true);
  add_ruby_palette_group();

  // Reorganize the editor by window rather than by property type.  Keep the
  // original objectNames so Convert*Proto and reset handlers stay unchanged.
  auto* window_tabs = new QTabWidget(body);
  window_tabs->setObjectName(QStringLiteral("rendererWindowAppearanceTabs"));
  window_tabs->setDocumentMode(true);
  const char* prefixes[] = {"candidateWindow", "suggestWindow", "rubyWindow"};
  const QString titles[] = {
      StatusUiText("Candidate window", "候補ウィンドウ"),
      StatusUiText("Suggestion window", "サジェストウィンドウ"),
      StatusUiText("Ruby window", "ルビウィンドウ")};
  RendererWindowAppearancePreview* window_previews[3] = {};
  const auto move_from_grid = [](QGridLayout* from, int row, int column,
                                 QWidget* new_parent, QGridLayout* to,
                                 int new_row, int new_column) {
    QLayoutItem* entry = from != nullptr ? from->itemAtPosition(row, column)
                                         : nullptr;
    QWidget* widget = entry != nullptr ? entry->widget() : nullptr;
    CHECK(widget != nullptr) << "Missing renderer editor control";
    from->removeWidget(widget);
    widget->setParent(new_parent);
    to->addWidget(widget, new_row, new_column);
    widget->show();
  };

  for (int index = 0; index < 3; ++index) {
    const int source_row = index + 1;
    const QString prefix = QString::fromLatin1(prefixes[index]);
    auto* page = new QWidget(window_tabs);
    page->setObjectName(prefix + QStringLiteral("AppearanceTab"));
    auto* page_layout = new QVBoxLayout(page);
    // Match the tab page width: do not inset the entire preview and editor
    // another eight pixels inside the already-margined outer appearance tab.
    page_layout->setContentsMargins(0, 10, 0, 8);
    page_layout->setSpacing(9);

    auto* preview = new RendererWindowAppearancePreview(
        this, static_cast<RendererWindowAppearancePreview::Kind>(index), page);
    preview->setObjectName(prefix + QStringLiteral("AppearancePreview"));
    window_previews[index] = preview;
    page_layout->addWidget(preview);

    // Only the controls scroll; the preview stays visible at the top of its
    // tab while editing the lower color and shadow settings.
    auto* editor_scroll = new QScrollArea(page);
    editor_scroll->setObjectName(prefix + QStringLiteral("AppearanceScroll"));
    editor_scroll->setWidgetResizable(true);
    // Keep the editor vertical-only; color labels are permitted to wrap,
    // avoiding a horizontal scrollbar at ordinary dialog widths.
    editor_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    editor_scroll->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    editor_scroll->setFrameShape(QFrame::NoFrame);
    editor_scroll->setFixedHeight(425);
    auto* editor = new QWidget(editor_scroll);
    auto* editor_layout = new QVBoxLayout(editor);
    // Restore visual breathing room inside the scrolling editor while
    // preserving the full-width preview and tab page from v2.4.
    editor_layout->setContentsMargins(10, 7, 10, 12);
    editor_layout->setSpacing(12);

    auto* appearance_box = new QGroupBox(
        StatusUiText("Appearance", "外観"), editor);
    auto* appearance = new QGridLayout(appearance_box);
    appearance->setHorizontalSpacing(10);
    appearance->setVerticalSpacing(7);
    auto add_field = [&](int row, const QString& label, QGridLayout* source,
                         int source_column) {
      appearance->addWidget(new QLabel(label, appearance_box), row, 0);
      move_from_grid(source, source_row, source_column, appearance_box,
                     appearance, row, 1);
    };
    add_field(0, StatusUiText("Color theme", "配色テーマ"), grid, 1);
    add_field(2, StatusUiText("Size", "表示サイズ"), grid, 2);
    add_field(3, StatusUiText("Corner radius", "角丸"), grid, 3);
    add_field(4, StatusUiText("Opacity", "透明度"), grid, 4);
    // Each window has its own font family. The candidate picker originates
    // in the existing .ui; the other two reuse the same font list builder.
    QComboBox* font_combo = nullptr;
    if (index == 0) {
      font_combo = candidateRubyFontComboBox;
      font_combo->setParent(appearance_box);
    } else {
      font_combo = new QComboBox(appearance_box);
      font_combo->setObjectName(QString::fromLatin1(
          index == 1 ? "suggestWindowFontNameComboBox"
                     : "rubyWindowFontNameComboBox"));
      InitializeCandidateRubyFontComboBox(font_combo);
      QObject::connect(font_combo,
                       QOverload<int>::of(&QComboBox::currentIndexChanged),
                       this, [this](int) { EnableApplyButton(); });
    }
    appearance->addWidget(
        new QLabel(StatusUiText("Font family", "フォント"), appearance_box),
        5, 0);
    appearance->addWidget(font_combo, 5, 1);
    font_combo->show();
    appearance->addWidget(
        new QLabel(StatusUiText("Font weight", "フォントの太さ"),
                   appearance_box), 6, 0);
    move_from_grid(font_weight_layout, index, 1, appearance_box,
                   appearance, 6, 1);
#if defined(_WIN32) || defined(__APPLE__)
    auto* preset_picker = new QComboBox(appearance_box);
    preset_picker->setObjectName(prefix + "ColorPresetPicker");
    preset_picker->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    preset_picker->setMinimumContentsLength(12);
    preset_picker->setIconSize(QSize(42, 16));
    preset_picker->addItem(StatusUiText("No preset applied", "プリセット未適用"), kThemePalettePreset);
    preset_picker->addItem(StatusUiText("Custom colors", "カスタム"), kCustomPalettePreset);
    preset_picker->setToolTip(StatusUiText(
        "Loads the preset into editable custom colors. Other appearance settings stay unchanged.",
        "プリセットの配色をカスタム配色に読み込みます。その他の外観設定は変わりません。"));
    const auto& presets = renderer::candidate_appearance::kCandidateColorPresets;
    for (int i = 0; i < static_cast<int>(std::size(presets)); ++i) {
      const auto& preset = presets[i];
      if (i == 13) preset_picker->insertSeparator(preset_picker->count());
      QPixmap swatch(42, 16);
      swatch.fill(RgbHexToQColor(preset.palette.background_color));
      QPainter paint(&swatch);
      paint.fillRect(14, 0, 14, 16,
                     RgbHexToQColor(preset.palette.selected_background_color));
      paint.fillRect(28, 0, 14, 16,
                     RgbHexToQColor(preset.selection_color));
      paint.setPen(RgbHexToQColor(preset.palette.border_color));
      paint.drawRect(0, 0, 41, 15);
      paint.end();
      preset_picker->addItem(QIcon(swatch),
                             StatusUiText(preset.english, preset.japanese), i);
    }
    appearance->addWidget(new QLabel(StatusUiText("Color presets", "配色プリセット"),
                                      appearance_box), 1, 0);
    appearance->addWidget(preset_picker, 1, 1);
    QObject::connect(preset_picker, QOverload<int>::of(&QComboBox::activated),
                     this, [this, prefix, preset_picker, index](int row) {
      const QVariant data = preset_picker->itemData(row);
      if (!data.isValid()) return;
      const int id = data.toInt();
      const auto& presets = renderer::candidate_appearance::kCandidateColorPresets;
      if (id < 0 || id >= static_cast<int>(std::size(presets))) {
        // The status entries are not load commands.
        RefreshColorPresetPicker(this, prefix);
        return;
      }
      const auto& colors = presets[id].palette;
      // Set the entire palette before switching the mode, so repaint and
      // the existing apply-button handlers always see the complete palette.
      if (index == 2) {
        SetRubyPaletteButtons(this, prefix,
            {colors.background_color, colors.text_color, colors.border_color});
      } else {
        SetCandidatePaletteButtons(this, prefix, colors);
        SetSelectionPaletteButton(this, prefix, presets[id].selection_color);
      }
      SetComboCurrentData(findChild<QComboBox*>(prefix + "ColorThemeComboBox"),
                          config::Config::RENDERER_WINDOW_COLOR_CUSTOM);
      UpdateRendererAppearanceControls();
      EnableApplyButton();
    });
#endif  // _WIN32 || __APPLE__
    appearance->setColumnStretch(1, 1);
    editor_layout->addWidget(appearance_box);

#if defined(_WIN32) || defined(__APPLE__)
    if (index < 2) {
      namespace appearance_metrics = renderer::candidate_appearance;
      auto* presentation_box = new QGroupBox(
          StatusUiText("Candidate presentation", "候補の表示スタイル"), editor);
      auto* presentation_layout = new QGridLayout(presentation_box);
      auto* spacing = new QSpinBox(presentation_box);
      spacing->setObjectName(prefix + "SpacingAdjustmentSpinBox");
      spacing->setRange(appearance_metrics::kMinSpacingAdjustment,
                        appearance_metrics::kMaxSpacingAdjustment);
#ifdef __APPLE__
      spacing->setSuffix(QStringLiteral(" pt"));
#else
      spacing->setSuffix(QStringLiteral(" DIP"));
#endif
      spacing->setValue(0);
      spacing->setToolTip(StatusUiText(
          "Adjustment from the standard spacing, per side. Independent of font size.",
          "標準の余白からの増減（片側）。横書きでは上下、縦書きでは左右の余白を調整します。"));
      presentation_layout->addWidget(new QLabel(
          StatusUiText("Spacing adjustment (0 = standard)", "候補間隔（0＝標準）"), presentation_box), 0, 0);
      presentation_layout->addWidget(spacing, 0, 1, 1, 2);
      auto* selection = new QComboBox(presentation_box);
      selection->setObjectName(prefix + "SelectionStyleComboBox");
      selection->addItem(StatusUiText("Background + accent", "背景＋アクセント"), 0);
      selection->addItem(StatusUiText("Background only", "背景のみ"), 1);
      selection->addItem(StatusUiText("Background + outline", "背景＋枠線"), 2);
      presentation_layout->addWidget(new QLabel(
          StatusUiText("Selection style", "選択スタイル"), presentation_box), 1, 0);
      presentation_layout->addWidget(selection, 1, 1, 1, 2);
      if (index == 0) {
        auto* paging = new QComboBox(presentation_box);
        paging->setObjectName(prefix + "PagingComboBox");
        paging->addItem(StatusUiText("Continuous scrolling", "連続スクロール"), 0);
        paging->addItem(StatusUiText("Fixed pages", "固定ページ"), 1);
        paging->setToolTip(StatusUiText(
            "The footer shows the candidate number or, for fixed pages, the page number.",
            "下部に、連続スクロールでは候補番号、固定ページではページ番号を表示します。"));
        auto* paging_label = new QLabel(
            StatusUiText("Navigation", "候補の移動方式"), presentation_box);
        paging_label->setBuddy(paging);
        presentation_layout->addWidget(paging_label, 2, 0);
        presentation_layout->addWidget(paging, 2, 1, 1, 2);

        auto* margin = new QSpinBox(presentation_box);
        margin->setObjectName(prefix + "ScrollMarginSpinBox");
        margin->setRange(0, 4);
        margin->setValue(CandidatePresentation::default_instance().scroll_margin());
        margin->setToolTip(StatusUiText(
            "Keep this many rows ahead of the selection when moving up or down. "
            "At 0, scrolling starts only when the selection crosses the edge.",
            "上下に移動するとき、進む方向に指定した行数の候補を先に表示します。"
            "0 行では、選択が表示範囲を越えるとスクロールします。"));
        auto* margin_label = new QLabel(
            StatusUiText("Scroll margin (rows)", "スクロールマージン（行）"),
            presentation_box);
        margin_label->setBuddy(margin);
        presentation_layout->addWidget(margin_label, 3, 0);
        presentation_layout->addWidget(margin, 3, 1, 1, 2);
        QObject::connect(paging, QOverload<int>::of(&QComboBox::currentIndexChanged),
                         this, [this, paging, margin_label, margin](int) {
          const bool enabled = !paging->currentData().toBool();
          margin_label->setEnabled(enabled);
          margin->setEnabled(enabled);
          EnableApplyButton();
        });
        QObject::connect(margin, QOverload<int>::of(&QSpinBox::valueChanged),
                         this, [this](int) { EnableApplyButton(); });
      }
      presentation_layout->setColumnStretch(1, 1);
      editor_layout->addWidget(presentation_box);
      auto* color_theme = findChild<QComboBox*>(prefix + "ColorThemeComboBox");
      CHECK(color_theme != nullptr);
      QObject::connect(color_theme, QOverload<int>::of(&QComboBox::activated),
                       this, [this, prefix, color_theme](int) {
        if (GetComboCurrentData(color_theme, -1) ==
            config::Config::RENDERER_WINDOW_COLOR_CUSTOM) {
          if (auto* button = FindButton(this, prefix + "SelectionColorButton")) {
            button->setProperty("selectionColorExplicit", true);
          }
        }
      });
      QObject::connect(spacing, QOverload<int>::of(&QSpinBox::valueChanged),
                       this, [this](int) { EnableApplyButton(); });
      const auto changed = [this, prefix](int) {
        UpdateCandidatePresentationControls(this, prefix);
        EnableApplyButton();
      };
      QObject::connect(selection, QOverload<int>::of(&QComboBox::currentIndexChanged), this, changed);
      UpdateCandidatePresentationControls(this, prefix);
    }
#endif  // _WIN32 || __APPLE__

    auto* shadow_box = new QGroupBox(StatusUiText("Shadow", "影"), editor);
    auto* shadow_layout = new QGridLayout(shadow_box);
    shadow_layout->setHorizontalSpacing(10);
    shadow_layout->setVerticalSpacing(6);
    // Compact two-pair layout: spread + opacity, then angle + distance.
    // Direction remains a separate 3x3 pad so it has enough room to operate.
    const auto add_shadow_field = [&](int row, int column,
                                      const QString& label,
                                      int original_column) {
      shadow_layout->addWidget(new QLabel(label, shadow_box), row, column);
      move_from_grid(shadow_grid, source_row, original_column,
                     shadow_box, shadow_layout, row, column + 1);
    };
    add_shadow_field(0, 0, StatusUiText("Spread", "広がり"), 1);
    add_shadow_field(0, 2, StatusUiText("Opacity", "濃さ"), 2);
    add_shadow_field(1, 0, StatusUiText("Angle", "角度"), 4);
    add_shadow_field(1, 2, StatusUiText("Distance", "距離"), 5);
    shadow_layout->addWidget(
        new QLabel(StatusUiText("Direction", "方向"), shadow_box), 2, 0);
    // Move the existing 3x3 direction pad intact.  Each button is 24x24
    // logical pixels with 1 px gaps; constrain its overall width so QGridLayout
    // cannot spread the button columns across the available editor width.
    QLayoutItem* pad_item = shadow_grid->itemAtPosition(source_row, 3);
    QWidget* direction_pad = pad_item != nullptr ? pad_item->widget() : nullptr;
    CHECK(direction_pad != nullptr) << "Missing direction pad";
    shadow_grid->removeWidget(direction_pad);
    direction_pad->setParent(shadow_box);
    direction_pad->setFixedSize(3 * 24 + 2, 3 * 24 + 2);
    shadow_layout->addWidget(direction_pad, 2, 1, 1, 3, Qt::AlignCenter);
    direction_pad->show();
    shadow_layout->setColumnStretch(1, 1);
    shadow_layout->setColumnStretch(3, 1);
    editor_layout->addWidget(shadow_box);

    if (index == 2) {
      body_layout->removeWidget(ruby_spacing_box);
      ruby_spacing_box->setParent(editor);
      editor_layout->addWidget(ruby_spacing_box);
      ruby_spacing_box->show();

      auto* placement_box = new QGroupBox(
          StatusUiText("Ruby placement", "ルビの表示位置"), editor);
      auto* placement_layout = new QGridLayout(placement_box);
      placement_layout->setHorizontalSpacing(9);
      placement_layout->setVerticalSpacing(7);
      auto* mode = new QComboBox(placement_box);
      mode->setObjectName(QStringLiteral("rubyWindowPlacementModeComboBox"));
      mode->addItem(StatusUiText("Follow input text", "入力文字に追従"),
                    static_cast<int>(config::Config::RUBY_WINDOW_FOLLOW_PREEDIT));
      mode->addItem(StatusUiText("Fixed on active screen", "入力中の画面に固定"),
                    static_cast<int>(config::Config::RUBY_WINDOW_FIXED_SCREEN));
      placement_layout->addWidget(
          new QLabel(StatusUiText("Display mode", "表示方式"), placement_box),
          0, 0);
      placement_layout->addWidget(mode, 0, 1, 1, 3);

      auto make_position_spin = [&](const char* object_name, int minimum,
                                    int maximum, int value,
                                    const QString& suffix) {
        auto* spin = new QSpinBox(placement_box);
        spin->setObjectName(QString::fromLatin1(object_name));
        spin->setRange(minimum, maximum);
        spin->setValue(value);
        spin->setSuffix(suffix);
        spin->setMinimumWidth(75);
        QObject::connect(spin, QOverload<int>::of(&QSpinBox::valueChanged),
                         this, [this](int) { EnableApplyButton(); });
        return spin;
      };
      auto* x = make_position_spin("rubyWindowFixedXPercentSpinBox",
                                   0, 100, 50, QStringLiteral(" %"));
      auto* y = make_position_spin("rubyWindowFixedYPercentSpinBox",
                                   0, 100, 50, QStringLiteral(" %"));
      auto* dx = make_position_spin("rubyWindowFixedOffsetXSpinBox",
                                    -400, 400, 0, QStringLiteral(" px"));
      auto* dy = make_position_spin("rubyWindowFixedOffsetYSpinBox",
                                    -400, 400, 0, QStringLiteral(" px"));
      auto* wrap_width = make_position_spin(
          "rubyWindowFixedWrapWidthPercentSpinBox", 40, 100, 90,
          QStringLiteral(" %"));
      wrap_width->setToolTip(StatusUiText(
          "Maximum ruby width relative to the active screen",
          "ルビの最大幅を画面幅の割合で指定します"));
      placement_layout->addWidget(
          new QLabel(StatusUiText("Horizontal center", "横方向の中心"),
                     placement_box), 1, 0);
      placement_layout->addWidget(x, 1, 1);
      placement_layout->addWidget(
          new QLabel(StatusUiText("Vertical center", "縦方向の中心"),
                     placement_box), 1, 2);
      placement_layout->addWidget(y, 1, 3);
      placement_layout->addWidget(
          new QLabel(StatusUiText("Horizontal offset", "横方向の微調整"),
                     placement_box), 2, 0);
      placement_layout->addWidget(dx, 2, 1);
      placement_layout->addWidget(
          new QLabel(StatusUiText("Vertical offset", "縦方向の微調整"),
                     placement_box), 2, 2);
      placement_layout->addWidget(dy, 2, 3);

      auto* presets = new QHBoxLayout();
      presets->addWidget(new QLabel(StatusUiText("Presets", "定位置"),
                                    placement_box));
      auto add_preset = [&](const QString& label, int px, int py) {
        auto* button = new QPushButton(label, placement_box);
        QObject::connect(button, &QPushButton::clicked, this,
                         [x, y, dx, dy, px, py]() {
                           x->setValue(px);
                           y->setValue(py);
                           dx->setValue(0);
                           dy->setValue(0);
                         });
        presets->addWidget(button);
        return button;
      };
      auto* upper = add_preset(StatusUiText("Upper center", "中央上"), 50, 20);
      auto* center = add_preset(StatusUiText("Center", "中央"), 50, 50);
      auto* lower = add_preset(StatusUiText("Lower center", "中央下"), 50, 70);
      placement_layout->addLayout(presets, 3, 0, 1, 4);
      placement_layout->addWidget(
          new QLabel(StatusUiText("Maximum ruby width",
                                "折り返し最大幅"), placement_box),
          4, 0, 1, 2);
      placement_layout->addWidget(wrap_width, 4, 2, 1, 2);
      QObject::connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged),
                       this, [this, mode, x, y, dx, dy, wrap_width,
                              upper, center, lower](int) {
                         const bool fixed = mode->currentData().toInt() ==
                             static_cast<int>(
                                 config::Config::RUBY_WINDOW_FIXED_SCREEN);
                         for (QWidget* widget : {static_cast<QWidget*>(x),
                                                 static_cast<QWidget*>(y),
                                                 static_cast<QWidget*>(dx),
                                                 static_cast<QWidget*>(dy),
                                                 static_cast<QWidget*>(upper),
                                                 static_cast<QWidget*>(center),
                                                 static_cast<QWidget*>(lower)}) {
                         widget->setEnabled(fixed);
                       }
#if defined(_WIN32) || defined(__APPLE__)
                       wrap_width->setEnabled(fixed);
#else
                       wrap_width->setEnabled(false);
#endif
                       EnableApplyButton();
                       });
      for (QWidget* widget : {static_cast<QWidget*>(x),
                              static_cast<QWidget*>(y),
                              static_cast<QWidget*>(dx),
                              static_cast<QWidget*>(dy),
                              static_cast<QWidget*>(wrap_width),
                              static_cast<QWidget*>(upper),
                              static_cast<QWidget*>(center),
                              static_cast<QWidget*>(lower)}) {
        widget->setEnabled(false);
      }
      editor_layout->addWidget(placement_box);
#if !defined(_WIN32) && !defined(__APPLE__)
      // Fixed ruby is not implemented by the Linux renderer.
      placement_box->hide();
#endif
    }

    auto* palette_group = findChild<QGroupBox*>(
        prefix + QStringLiteral("PaletteGroupBox"));
    CHECK(palette_group != nullptr) << "Missing renderer palette group";
    body_layout->removeWidget(palette_group);
    palette_group->setParent(editor);
    editor_layout->addWidget(palette_group);
    palette_group->show();
    editor_layout->addStretch();
    editor_scroll->setWidget(editor);
    page_layout->addWidget(editor_scroll);
    window_tabs->addTab(page, titles[index]);
  }
  // The old table headers and row labels are deleted here; the moved editors
  // have new QWidget parents and remain accessible by their original names.
  body_layout->removeWidget(font_weight_box);
  delete font_weight_box;
  body_layout->removeWidget(color_grid_widget);
  delete color_grid_widget;
  body_layout->removeWidget(shadow_grid_widget);
  delete shadow_grid_widget;
  for (int i = body_layout->count() - 1; i >= 0; --i) {
    if (body_layout->itemAt(i)->spacerItem() != nullptr) {
      delete body_layout->takeAt(i);
    }
  }
  body_layout->addWidget(window_tabs);

  // The same refresh path handles direct edits and programmatic preset loads.
  // Slot connections already installed during control creation execute before
  // these connections, so preview colors reflect the final button value.
  const auto refresh_previews = [window_previews]() {
    for (auto* preview : window_previews) preview->Refresh();
  };
  for (auto* combo : group->findChildren<QComboBox*>()) {
    QObject::connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                     group, [refresh_previews](int) { refresh_previews(); });
  }
  for (auto* spin : group->findChildren<QSpinBox*>()) {
    QObject::connect(spin, QOverload<int>::of(&QSpinBox::valueChanged),
                     group, [refresh_previews](int) { refresh_previews(); });
  }
  for (auto* button : group->findChildren<QPushButton*>()) {
    QObject::connect(button, &QPushButton::clicked, group,
                     [refresh_previews]() { refresh_previews(); });
  }

  // Place candidate/suggestion/ruby first on the Appearance tab.
  // On Windows, keep the input-mode indicator next and the TSF preedit color
  // customization after both sections.
  const int preedit_index =
      inputAppearanceContentLayout->indexOf(preeditDisplayColorGroupBox);
  const int renderer_insert_index =
      preedit_index >= 0 ? preedit_index : inputAppearanceContentLayout->count();
  inputAppearanceContentLayout->insertWidget(renderer_insert_index, group);

#ifdef _WIN32
  const int mode_indicator_insert_index =
      inputAppearanceContentLayout->indexOf(group) + 1;
  inputAppearanceContentLayout->insertWidget(mode_indicator_insert_index,
                                          mode_indicator_group);
#endif  // _WIN32
}


void ConfigDialog::ConvertFromProto(const config::Config &config) {
  // Loading settings is not a user toggle. Resolve conflicting legacy values
  // explicitly, then refresh dependent controls after all values are loaded.
  const QSignalBlocker block_live_conversion(liveConversionCheckBox);
  const QSignalBlocker block_auto_conversion(useAutoConversion);
  const QSignalBlocker block_direct_commit(useDirectCommit);
  base_config_ = config;
  // tab1
  SetComboboxForPreeditMethod(config, inputModeComboBox);
  if (linux_romaji_key_) {
    linux_romaji_key_->setChecked(config.use_keyboard_to_change_preedit_method());
  }
  if (linux_kana_layout_) {
    SetComboCurrentData(linux_kana_layout_,
                        static_cast<int>(config.linux_kana_layout()));
  }
  SET_COMBOBOX(punctuationsSettingComboBox, PunctuationMethod,
               punctuation_method);
  SET_COMBOBOX(symbolsSettingComboBox, SymbolMethod, symbol_method);
  SET_COMBOBOX(spaceCharacterFormComboBox, FundamentalCharacterForm,
               space_character_form);
  SET_COMBOBOX(selectionShortcutModeComboBox, SelectionShortcut,
               selection_shortcut);
  commitOnShortcutComboBox->setCurrentIndex(
      config.commit_on_candidate_shortcut() ? 1 : 0);
  SET_COMBOBOX(numpadCharacterFormComboBox, NumpadCharacterForm,
               numpad_character_form);
  SET_COMBOBOX(keymapSettingComboBox, SessionKeymap, session_keymap);

  custom_keymap_table_ = config.custom_keymap_table();
  custom_roman_table_ = config.custom_roman_table();
  roman_table_preset_id_ = config.roman_table_preset_id();
  RefreshRomanPresetUi();
  RefreshLogicalLayoutUi();

  // tab2
  SET_COMBOBOX(historyLearningLevelComboBox, HistoryLearningLevel,
               history_learning_level);
  // Invert only the UI. The persisted field and its default remain unchanged,
  // so existing user choices retain their semantics without a migration.
  deleteLearningOnCommitUndoCheckBox->setChecked(
      !config.preserve_learning_on_commit_undo());
  SET_CHECKBOX(singleKanjiConversionCheckBox, use_single_kanji_conversion);
  SET_CHECKBOX(symbolConversionCheckBox, use_symbol_conversion);
  SET_CHECKBOX(emoticonConversionCheckBox, use_emoticon_conversion);
  SET_CHECKBOX(dateConversionCheckBox, use_date_conversion);
  SET_CHECKBOX(emojiConversionCheckBox, use_emoji_conversion);
  SET_CHECKBOX(numberConversionCheckBox, use_number_conversion);
  SET_CHECKBOX(calculatorCheckBox, use_calculator);
  SET_CHECKBOX(t13nConversionCheckBox, use_t13n_conversion);
  SET_CHECKBOX(zipcodeConversionCheckBox, use_zip_code_conversion);
  SET_CHECKBOX(spellingCorrectionCheckBox, use_spelling_correction);
  external_dictionary_enabled_->setChecked(config.enable_external_dictionary());
  external_dictionary_sources_ = config::GetExternalDictionarySources(config);
  external_dictionary_summary_->setText(
      QStringLiteral("登録済み：%1 ファイル").arg(
          static_cast<int>(external_dictionary_sources_.size())));

  // InfoListConfig
  localUsageDictionaryCheckBox->setChecked(
      config.information_list_config().use_local_usage_dictionary());

  // tab3
  SET_CHECKBOX(autoSwitchCompositionMode, auto_switch_composition_mode);
  SET_CHECKBOX(enableEnglishExceptionsCheckBox,
               enable_english_input_exceptions);

  liveConversionCheckBox->setChecked(config.use_live_conversion() &&
                                     !config.use_auto_conversion());
  SET_CHECKBOX(showCandidateWindowOnInitialConversionCheckBox,
               show_candidate_window_on_initial_conversion);

  liveConversionDelaySpinBox->setValue(static_cast<int>(std::min<uint32_t>(
      config.live_conversion_delay_msec(), liveConversionDelaySpinBox->maximum())));

  const uint32_t live_conversion_min_key_length =
      config.has_live_conversion_min_key_length()
          ? config.live_conversion_min_key_length()
          : kDefaultLiveConversionMinKeyLength;
  liveConversionMinKeyLengthSpinBox->setValue(
      static_cast<int>(
          std::clamp(live_conversion_min_key_length,
                     kMinLiveConversionMinKeyLength,
                     kMaxLiveConversionMinKeyLength)));

  SET_CHECKBOX(showLiveConversionRubyWindow,
               show_live_conversion_ruby_window);
  SET_CHECKBOX(commitOnShiftAsciiCheckBox,
               commit_live_conversion_on_shift_ascii_input);
  SET_CHECKBOX(liveBackspaceReadingCheckBox, use_live_backspace_reading);
  SET_CHECKBOX(liveBackspaceResumeCheckBox,
               resume_live_conversion_after_backspace);
  liveBackspaceDelaySpinBox->setValue(static_cast<int>(std::min<uint32_t>(
      config.live_backspace_delay_msec(), liveBackspaceDelaySpinBox->maximum())));

#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_OSX) || \
    (defined(__linux__) && !defined(__ANDROID__))
  SET_CHECKBOX(mitsumeRankingCheckBox, use_mitsume_unified_ranking);
#ifdef _WIN32
  const QString directory = QCoreApplication::applicationDirPath();
  const auto available = [&](const QString& model) {
    const QString root = directory + "/mitsume/" + model + "/";
    return QFileInfo::exists(directory + "/mozkey_mitsume_worker.exe") &&
           QFileInfo::exists(root + "model.safetensors") &&
           QFileInfo::exists(root + "config.json") &&
           QFileInfo::exists(root + "vocab.json");
  };
  const bool nano = available("nano");
  const bool medium = available("medium");
#elif defined(__linux__)
  const bool nano = !mitsume::InstalledLinuxRuntime().worker.empty();
  const bool medium =
      !mitsume::InstalledLinuxRuntime(/*medium=*/true).worker.empty();
#else
  const bool nano = !mitsume::InstalledMacRuntime().worker.empty();
  const bool medium = !mitsume::InstalledMacRuntime(/*medium=*/true).worker.empty();
#endif
  // Keep a missing selection visible but disabled. Never silently substitute
  // another installed model for the saved choice.
  const bool selected = config.mitsume_model() == config::Config::MITSUME_MEDIUM;
#if defined(__linux__) && !defined(__ANDROID__)
  // A baseline package deliberately ignores optional files on disk. Preserve
  // the saved selection through a downgrade or a missing optional package.
  mitsumeRankingCheckBox->setVisible(nano || medium);
  mitsumeModelComboBox->setVisible(medium || (nano && selected));
  mitsumeModelComboBox->setItemText(
      0, TrConfigDialog(nano ? "Nano (faster)" : "Nano (not installed)"));
#else
  mitsumeRankingCheckBox->setVisible(nano || config.use_mitsume_unified_ranking());
  mitsumeModelComboBox->setVisible(nano && (medium || selected));
#endif
  mitsumeModelComboBox->setItemText(
      1, TrConfigDialog(medium ? "Medium (higher accuracy)" : "Medium (not installed)"));
  if (auto* model = qobject_cast<QStandardItemModel*>(mitsumeModelComboBox->model())) {
#if defined(__linux__) && !defined(__ANDROID__)
    model->item(0)->setEnabled(nano);
#endif
    model->item(1)->setEnabled(medium);
  }
  mitsumeModelComboBox->setCurrentIndex(selected ? 1 : 0);
#else
  mitsumeRankingCheckBox->hide();
  mitsumeModelComboBox->hide();
#endif
  SET_CHECKBOX(zenzLiveCorrectionCheckBox, use_zenz_live_correction);
  SET_CHECKBOX(zenzStrictReadingPreservationCheckBox,
               use_zenz_strict_reading_preservation);
  // Invert only the UI: the persisted field remains an opt-in for emoji changes.
  zenzSuppressEmojiChangesCheckBox->setChecked(
      !config.allow_zenz_emoji_changes());
  SET_CHECKBOX(zenzDeferLiveConversionDisplayCheckBox,
               defer_live_conversion_display_until_zenz_result);

  const uint32_t zenz_live_correction_delay_msec =
      config.has_zenz_live_correction_delay_msec()
          ? config.zenz_live_correction_delay_msec()
          : kDefaultZenzLiveCorrectionDelayMsec;
  zenzLiveCorrectionDelaySpinBox->setValue(
      static_cast<int>(
          std::clamp(zenz_live_correction_delay_msec,
                     0u,
                     kMaxZenzLiveCorrectionDelayMsec)));

  zenzDeferredPresentationTimeoutSpinBox->setValue(
      static_cast<int>(
          std::clamp(config.zenz_deferred_presentation_timeout_msec(),
                     kMinZenzDeferredPresentationTimeoutMsec,
                     kMaxZenzDeferredPresentationTimeoutMsec)));

  const uint32_t zenz_live_correction_min_key_length =
      config.has_zenz_live_correction_min_key_length()
          ? config.zenz_live_correction_min_key_length()
          : kDefaultZenzLiveCorrectionMinKeyLength;
  zenzLiveCorrectionMinKeyLengthSpinBox->setValue(
      static_cast<int>(
          std::clamp(zenz_live_correction_min_key_length,
                     kMinZenzLiveCorrectionMinKeyLength,
                     kMaxZenzLiveCorrectionMinKeyLength)));

#ifdef MOZKEY_NAGAMOCHI_SETTINGS
  SET_CHECKBOX(nagamochiReferenceCheckBox, use_nagamochi_reference_text);
  nagamochiReferenceEdit->setPlainText(
      ReferenceText(ToQString(config.nagamochi_reference_text())));
  SET_CHECKBOX(nagamochiHistoryCheckBox, use_nagamochi_history);
#else
  zenzLiveCorrectionProfileLineEdit->setText(
      ToQString(config.zenz_live_correction_profile()));
  zenzLiveCorrectionTopicLineEdit->setText(
      ToQString(config.zenz_live_correction_topic()));
  zenzLiveCorrectionStyleLineEdit->setText(
      ToQString(config.zenz_live_correction_style()));
  zenzLiveCorrectionSettingsLineEdit->setText(
      ToQString(config.zenz_live_correction_settings()));
#endif

  SET_CHECKBOX(zenzLiveCorrectionRightContextCheckBox,
               use_zenz_live_correction_right_context);
  zenzLiveCorrectionRightContextLengthSpinBox->setValue(static_cast<int>(
      std::min(config.zenz_live_correction_right_context_length(),
               kMaxRightContextLength)));

  SelectZenzLiveCorrectionSetting(
      static_cast<int>(zenzLiveCorrectionCheckBox->isChecked()));

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  const bool single_scope =
      config.use_linux_session_feedback() != config.use_linux_profile_feedback();
  linux_session_feedback_->setChecked(single_scope && config.use_linux_session_feedback());
  linux_profile_feedback_->setChecked(single_scope && config.use_linux_profile_feedback());
#endif
  SET_CHECKBOX(zenzFeedbackRecordingCheckBox, use_zenz_feedback_recording);
  zenzFeedbackReuseCheckBox->setChecked(ReuseAcceptedCorrections(config));
  zenzFeedbackAutoBlockCheckBox->setChecked(
      AutoBlockRejectedCorrections(config));
  SET_CHECKBOX(zenzMozcHistoryLearningCheckBox,
               use_zenz_mozc_history_learning);
  SET_CHECKBOX(zenzFeedbackMinKeyLengthCheckBox,
               use_zenz_feedback_min_key_length);
  // Config stores the first eligible length (1..20). The dialog shows
  // the last excluded length (0..19), preserving every existing setting.
  zenzFeedbackMinKeyLengthSpinBox->setValue(static_cast<int>(
      std::clamp<uint32_t>(config.zenz_feedback_min_key_length(), 1, 20) - 1));

  const uint32_t zenz_auto_block_minimum_reject_count =
      config.has_zenz_auto_block_reject_threshold()
          ? config.zenz_auto_block_reject_threshold()
          : kDefaultZenzAutoBlockMinimumRejectCount;
  zenzFeedbackAutoBlockRejectThresholdSpinBox->setValue(
      static_cast<int>(
          std::clamp(zenz_auto_block_minimum_reject_count,
                     kMinZenzAutoBlockMinimumRejectCount,
                     kMaxZenzAutoBlockMinimumRejectCount)));
  const uint32_t zenz_auto_block_minimum_reject_percentage =
      config.has_zenz_auto_block_minimum_reject_percentage()
          ? config.zenz_auto_block_minimum_reject_percentage()
          : kDefaultZenzAutoBlockMinimumRejectPercentage;
  zenzFeedbackAutoBlockMinimumRejectPercentageSpinBox->setValue(
      static_cast<int>(
          std::clamp(zenz_auto_block_minimum_reject_percentage,
                     kMinZenzAutoBlockMinimumRejectPercentage,
                     kMaxZenzAutoBlockMinimumRejectPercentage)));
  UpdateZenzFeedbackControls();

  SET_CHECKBOX(useAutoConversion, use_auto_conversion);
  kutenCheckBox->setChecked(config.auto_conversion_key() &
                            config::Config::AUTO_CONVERSION_KUTEN);
  toutenCheckBox->setChecked(config.auto_conversion_key() &
                             config::Config::AUTO_CONVERSION_TOUTEN);
  questionMarkCheckBox->setChecked(
      config.auto_conversion_key() &
      config::Config::AUTO_CONVERSION_QUESTION_MARK);
  exclamationMarkCheckBox->setChecked(
      config.auto_conversion_key() &
      config::Config::AUTO_CONVERSION_EXCLAMATION_MARK);

  useDirectCommit->setChecked(config.use_direct_commit() &&
                              !config.use_auto_conversion());
  directCommitKutenCheckBox->setChecked(
      config.direct_commit_key() &
      config::Config::DIRECT_COMMIT_KUTEN);
  directCommitToutenCheckBox->setChecked(
      config.direct_commit_key() &
      config::Config::DIRECT_COMMIT_TOUTEN);
  directCommitQuestionMarkCheckBox->setChecked(
      config.direct_commit_key() &
      config::Config::DIRECT_COMMIT_QUESTION_MARK);
  directCommitExclamationMarkCheckBox->setChecked(
      config.direct_commit_key() &
      config::Config::DIRECT_COMMIT_EXCLAMATION_MARK);
  directCommitOpenParenthesisCheckBox->setChecked(
      config.direct_commit_key() &
      config::Config::DIRECT_COMMIT_OPEN_PARENTHESIS);
  directCommitCloseParenthesisCheckBox->setChecked(
      config.direct_commit_key() &
      config::Config::DIRECT_COMMIT_CLOSE_PARENTHESIS);
  directCommitOpenBracketCheckBox->setChecked(
      config.direct_commit_key() &
      config::Config::DIRECT_COMMIT_OPEN_BRACKET);
  directCommitCloseBracketCheckBox->setChecked(
      config.direct_commit_key() &
      config::Config::DIRECT_COMMIT_CLOSE_BRACKET);
  directCommitMiddleDotCheckBox->setChecked(
      config.direct_commit_key() &
      config::Config::DIRECT_COMMIT_MIDDLE_DOT);

  SET_COMBOBOX(shiftKeyModeSwitchComboBox, ShiftKeyModeSwitch,
               shift_key_mode_switch);

  SET_CHECKBOX(useJapaneseLayout, use_japanese_layout);

  SET_CHECKBOX(useModeIndicator, use_mode_indicator);
  if (use_mode_indicator_on_focus_) {
    use_mode_indicator_on_focus_->setChecked(
        (!linux_candidate_groups_ || config.has_use_mode_indicator_on_focus()) &&
        config.use_mode_indicator_on_focus());
  }
#ifdef _WIN32
  SetComboCurrentData(
      modeIndicatorThemeComboBox,
      static_cast<int>(config.windows_mode_indicator_theme()));

  const auto& mode_indicator_style =
      config.windows_mode_indicator_custom_style();
  struct ModeIndicatorColorSetting {
    const char* name;
    uint32_t value;
  };
  const ModeIndicatorColorSetting mode_indicator_colors[] = {
      {"modeIndicatorAsciiBackgroundColorButton",
       mode_indicator_style.ascii_background_color()},
      {"modeIndicatorAsciiBorderColorButton",
       mode_indicator_style.ascii_border_color()},
      {"modeIndicatorAsciiTextColorButton",
       mode_indicator_style.ascii_text_color()},
      {"modeIndicatorAsciiShadowColorButton",
       mode_indicator_style.ascii_shadow_color()},
      {"modeIndicatorHiraganaBackgroundColorButton",
       mode_indicator_style.hiragana_background_color()},
      {"modeIndicatorHiraganaBorderColorButton",
       mode_indicator_style.hiragana_border_color()},
      {"modeIndicatorHiraganaTextColorButton",
       mode_indicator_style.hiragana_text_color()},
      {"modeIndicatorHiraganaShadowColorButton",
       mode_indicator_style.hiragana_shadow_color()},
      {"modeIndicatorKatakanaBackgroundColorButton",
       mode_indicator_style.katakana_background_color()},
      {"modeIndicatorKatakanaBorderColorButton",
       mode_indicator_style.katakana_border_color()},
      {"modeIndicatorKatakanaTextColorButton",
       mode_indicator_style.katakana_text_color()},
      {"modeIndicatorKatakanaShadowColorButton",
       mode_indicator_style.katakana_shadow_color()},
  };
  for (const auto& color : mode_indicator_colors) {
    SetColorButton(
        FindButton(this, QString::fromLatin1(color.name)), color.value);
  }

  struct ModeIndicatorValueSetting {
    const char* name;
    int value;
  };
  const ModeIndicatorValueSetting mode_indicator_values[] = {
      {"modeIndicatorWidthSpinBox",
       static_cast<int>(mode_indicator_style.width())},
      {"modeIndicatorHeightSpinBox",
       static_cast<int>(mode_indicator_style.height())},
      {"modeIndicatorCornerRadiusSpinBox",
       static_cast<int>(mode_indicator_style.corner_radius())},
      {"modeIndicatorLabelSizeSpinBox",
       static_cast<int>(mode_indicator_style.label_size())},
      {"modeIndicatorBorderThicknessSpinBox",
       static_cast<int>(mode_indicator_style.border_thickness())},
      {"modeIndicatorShadowBlurSpinBox",
       static_cast<int>(mode_indicator_style.shadow_blur())},
      {"modeIndicatorShadowOpacitySpinBox",
       static_cast<int>(mode_indicator_style.shadow_opacity_percent())},
      {"modeIndicatorShadowOffsetXSpinBox",
       mode_indicator_style.shadow_offset_x()},
      {"modeIndicatorShadowOffsetYSpinBox",
       mode_indicator_style.shadow_offset_y()},
  };
  for (const auto& value : mode_indicator_values) {
    if (QSpinBox* spin = FindSpinBox(this, value.name)) {
      spin->setValue(value.value);
    }
  }
#endif  // _WIN32
  SetComboCurrentData(
      FindComboBox(this, "windowsImeIconStyleComboBox"),
      static_cast<int>(config.windows_ime_icon_style()));

  ConvertRendererAppearanceFromProto(config);

  // New window-specific fonts inherit the original shared font if absent.
  // An explicitly saved empty value selects the system font independently.
  const std::string& legacy_font_name = config.candidate_ruby_font_name();
  SetComboBoxCurrentFontNameOrAdd(
      candidateRubyFontComboBox,
      QString::fromUtf8((config.has_candidate_window_font_name()
                             ? config.candidate_window_font_name()
                             : legacy_font_name).c_str()));
  if (QComboBox* combo = FindComboBox(this, "suggestWindowFontNameComboBox")) {
    SetComboBoxCurrentFontNameOrAdd(
        combo, QString::fromUtf8((config.has_suggest_window_font_name()
                                     ? config.suggest_window_font_name()
                                     : legacy_font_name).c_str()));
  }
  if (QComboBox* combo = FindComboBox(this, "rubyWindowFontNameComboBox")) {
    SetComboBoxCurrentFontNameOrAdd(
        combo, QString::fromUtf8((config.has_ruby_window_font_name()
                                     ? config.ruby_window_font_name()
                                     : legacy_font_name).c_str()));
  }

  SET_CHECKBOX(dimPendingRomanInputCheckBox, dim_pending_roman_input);
  const uint32_t pending_roman_dimness_percent =
      config.has_pending_roman_dimness_percent()
          ? config.pending_roman_dimness_percent()
          : kDefaultPendingRomanDimnessPercent;
  pendingRomanDimnessSpinBox->setValue(
      static_cast<int>(std::clamp(
          pending_roman_dimness_percent,
          kMinPendingRomanDimnessPercent,
          kMaxPendingRomanDimnessPercent)));

  SET_CHECKBOX(inputPreeditTextColorCheckBox, use_custom_preedit_text_color);
  SetColorButton(inputPreeditTextColorButton, config.preedit_text_color());
  inputPreeditTextColorButton->setEnabled(
      config.use_custom_preedit_text_color());

  SET_CHECKBOX(inputPreeditBackgroundColorCheckBox,
              use_custom_preedit_background_color);
  SetColorButton(inputPreeditBackgroundColorButton,
                config.preedit_background_color());
  inputPreeditBackgroundColorButton->setEnabled(
      config.use_custom_preedit_background_color());

  SET_CHECKBOX(inputPreeditUnderlineColorCheckBox,
              use_custom_preedit_underline_color);
  SetColorButton(inputPreeditUnderlineColorButton,
                config.preedit_underline_color());
  inputPreeditUnderlineColorButton->setEnabled(
      config.use_custom_preedit_underline_color());

  SET_CHECKBOX(targetPreeditTextColorCheckBox,
              use_custom_preedit_target_text_color);
  SetColorButton(targetPreeditTextColorButton,
                config.preedit_target_text_color());
  targetPreeditTextColorButton->setEnabled(
      config.use_custom_preedit_target_text_color());

  SET_CHECKBOX(targetPreeditBackgroundColorCheckBox,
              use_custom_preedit_target_background_color);
  SetColorButton(targetPreeditBackgroundColorButton,
                config.preedit_target_background_color());
  targetPreeditBackgroundColorButton->setEnabled(
      config.use_custom_preedit_target_background_color());

  SET_CHECKBOX(targetPreeditUnderlineColorCheckBox,
              use_custom_preedit_target_underline_color);
  SetColorButton(targetPreeditUnderlineColorButton,
                config.preedit_target_underline_color());
  targetPreeditUnderlineColorButton->setEnabled(
      config.use_custom_preedit_target_underline_color());

  SET_CHECKBOX(zenzPreeditTextColorCheckBox,
                use_custom_zenz_live_correction_text_color);
  SetColorButton(zenzPreeditTextColorButton,
                 config.zenz_live_correction_text_color());
  zenzPreeditTextColorButton->setEnabled(
      config.use_custom_zenz_live_correction_text_color());

  SET_CHECKBOX(zenzPreeditBackgroundColorCheckBox,
                use_custom_zenz_live_correction_background_color);
  SetColorButton(zenzPreeditBackgroundColorButton,
                 config.zenz_live_correction_background_color());
  zenzPreeditBackgroundColorButton->setEnabled(
      config.use_custom_zenz_live_correction_background_color());

  SET_CHECKBOX(zenzPreeditUnderlineColorCheckBox,
                use_custom_zenz_live_correction_underline_color);
  SetColorButton(zenzPreeditUnderlineColorButton,
                 config.zenz_live_correction_underline_color());
  zenzPreeditUnderlineColorButton->setEnabled(
      config.use_custom_zenz_live_correction_underline_color());

  // tab4
  SET_CHECKBOX(historySuggestCheckBox, use_history_suggest);
  SET_CHECKBOX(dictionarySuggestCheckBox, use_dictionary_suggest);
  SET_CHECKBOX(realtimeConversionCheckBox, use_realtime_conversion);

  suggestionsSizeSpinBox->setValue(
      std::clamp<int>(config.suggestions_size(), 1, 9));

  // tab5
  SET_CHECKBOX(incognitoModeCheckBox, incognito_mode);
  SET_CHECKBOX(presentationModeCheckBox, presentation_mode);

  // tab6
  SET_COMBOBOX(verboseLevelComboBox, int, verbose_level);
  SET_COMBOBOX(yenSignComboBox, YenSignCharacter, yen_sign_character);

  characterFormEditor->Load(config);

#ifdef __APPLE__
  startupCheckBox->setChecked(MacUtil::CheckPrelauncherLoginItemStatus());
#endif  // __APPLE__
}

void ConfigDialog::ConvertToProto(config::Config *config) const {
  *config = base_config_;

  // tab1
  GetComboboxForPreeditMethod(inputModeComboBox, config);
  if (linux_romaji_key_ && linux_romaji_key_->isChecked() !=
                               config->use_keyboard_to_change_preedit_method()) {
    config->set_use_keyboard_to_change_preedit_method(linux_romaji_key_->isChecked());
  }
  if (linux_kana_layout_ && linux_kana_layout_->currentIndex() >= 0) {
    const int layout = linux_kana_layout_->currentData().toInt();
    if (layout != config->linux_kana_layout() &&
        config::Config::LinuxKanaLayout_IsValid(layout)) {
      config->set_linux_kana_layout(
          static_cast<config::Config::LinuxKanaLayout>(layout));
    }
  }
  GET_COMBOBOX(punctuationsSettingComboBox, PunctuationMethod,
               punctuation_method);
  GET_COMBOBOX(symbolsSettingComboBox, SymbolMethod, symbol_method);
  GET_COMBOBOX(spaceCharacterFormComboBox, FundamentalCharacterForm,
               space_character_form);
  GET_COMBOBOX(selectionShortcutModeComboBox, SelectionShortcut,
               selection_shortcut);
  config->set_commit_on_candidate_shortcut(
      commitOnShortcutComboBox->currentIndex() == 1);
  GET_COMBOBOX(numpadCharacterFormComboBox, NumpadCharacterForm,
               numpad_character_form);
  GET_COMBOBOX(keymapSettingComboBox, SessionKeymap, session_keymap);

  config->set_custom_keymap_table(custom_keymap_table_);

  config->clear_custom_roman_table();
  if (!custom_roman_table_.empty()) {
    config->set_custom_roman_table(custom_roman_table_);
  }
  config->clear_roman_table_preset_id();
  config->clear_roman_table_preset_snapshot_hash();
  if (!roman_table_preset_id_.empty() && !custom_roman_table_.empty()) {
    config->set_roman_table_preset_id(roman_table_preset_id_);
    config->set_roman_table_preset_snapshot_hash(
        CityFingerprint(custom_roman_table_));
  }

  // tab2
  GET_COMBOBOX(historyLearningLevelComboBox, HistoryLearningLevel,
               history_learning_level);
  // Keep the original protocol field; the checkbox expresses deletion.
  config->set_preserve_learning_on_commit_undo(
      !deleteLearningOnCommitUndoCheckBox->isChecked());
  GET_CHECKBOX(singleKanjiConversionCheckBox, use_single_kanji_conversion);
  GET_CHECKBOX(symbolConversionCheckBox, use_symbol_conversion);
  GET_CHECKBOX(emoticonConversionCheckBox, use_emoticon_conversion);
  GET_CHECKBOX(dateConversionCheckBox, use_date_conversion);
  GET_CHECKBOX(emojiConversionCheckBox, use_emoji_conversion);
  GET_CHECKBOX(numberConversionCheckBox, use_number_conversion);
  GET_CHECKBOX(calculatorCheckBox, use_calculator);
  GET_CHECKBOX(t13nConversionCheckBox, use_t13n_conversion);
  GET_CHECKBOX(zipcodeConversionCheckBox, use_zip_code_conversion);
  GET_CHECKBOX(spellingCorrectionCheckBox, use_spelling_correction);
  config->set_enable_external_dictionary(
      external_dictionary_enabled_->isChecked());
  config::SetExternalDictionarySources(external_dictionary_sources_, config);

  // InformationListConfig
  config->mutable_information_list_config()->set_use_local_usage_dictionary(
      localUsageDictionaryCheckBox->isChecked());

  // tab3
  GET_CHECKBOX(autoSwitchCompositionMode, auto_switch_composition_mode);
  GET_CHECKBOX(enableEnglishExceptionsCheckBox,
               enable_english_input_exceptions);

  GET_CHECKBOX(liveConversionCheckBox, use_live_conversion);
  GET_CHECKBOX(showCandidateWindowOnInitialConversionCheckBox,
               show_candidate_window_on_initial_conversion);
  config->set_live_conversion_delay_msec(
      static_cast<uint32_t>(liveConversionDelaySpinBox->value()));
  config->set_live_conversion_min_key_length(
      static_cast<uint32_t>(liveConversionMinKeyLengthSpinBox->value()));
  GET_CHECKBOX(showLiveConversionRubyWindow,
               show_live_conversion_ruby_window);
  GET_CHECKBOX(commitOnShiftAsciiCheckBox,
               commit_live_conversion_on_shift_ascii_input);
  GET_CHECKBOX(liveBackspaceReadingCheckBox, use_live_backspace_reading);
  GET_CHECKBOX(liveBackspaceResumeCheckBox,
               resume_live_conversion_after_backspace);
  config->set_live_backspace_delay_msec(
      static_cast<uint32_t>(liveBackspaceDelaySpinBox->value()));

#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_OSX) || \
    (defined(__linux__) && !defined(__ANDROID__))
  // Off is an explicit preference. A hidden control in a normal build
  // must leave the original field (including absence) alone.
  if (!mitsumeRankingCheckBox->isHidden()) {
    GET_CHECKBOX(mitsumeRankingCheckBox, use_mitsume_unified_ranking);
    if (!mitsumeModelComboBox->isHidden()) {
      config->set_mitsume_model(mitsumeModelComboBox->currentIndex() == 1
                                    ? config::Config::MITSUME_MEDIUM
                                    : config::Config::MITSUME_NANO);
    }
  }
#endif
  GET_CHECKBOX(zenzLiveCorrectionCheckBox, use_zenz_live_correction);
  GET_CHECKBOX(zenzStrictReadingPreservationCheckBox,
               use_zenz_strict_reading_preservation);
  config->set_allow_zenz_emoji_changes(
      !zenzSuppressEmojiChangesCheckBox->isChecked());
  GET_CHECKBOX(zenzDeferLiveConversionDisplayCheckBox,
               defer_live_conversion_display_until_zenz_result);
  config->set_zenz_live_correction_delay_msec(
      static_cast<uint32_t>(zenzLiveCorrectionDelaySpinBox->value()));
  config->set_zenz_deferred_presentation_timeout_msec(
      static_cast<uint32_t>(
          zenzDeferredPresentationTimeoutSpinBox->value()));
  config->set_zenz_live_correction_min_key_length(
      static_cast<uint32_t>(
          zenzLiveCorrectionMinKeyLengthSpinBox->value()));
#ifdef MOZKEY_NAGAMOCHI_SETTINGS
  // ConvertToProto starts from base_config_. Keep the legacy fields intact.
  GET_CHECKBOX(nagamochiReferenceCheckBox, use_nagamochi_reference_text);
  config->set_nagamochi_reference_text(
      nagamochiReferenceEdit->toPlainText().toStdString());
  GET_CHECKBOX(nagamochiHistoryCheckBox, use_nagamochi_history);
#else
  config->set_zenz_live_correction_profile(
      zenzLiveCorrectionProfileLineEdit->text().toUtf8().constData());
  config->set_zenz_live_correction_topic(
      zenzLiveCorrectionTopicLineEdit->text().toUtf8().constData());
  config->set_zenz_live_correction_style(
      zenzLiveCorrectionStyleLineEdit->text().toUtf8().constData());
  config->set_zenz_live_correction_settings(
      zenzLiveCorrectionSettingsLineEdit->text().toUtf8().constData());
#endif
  GET_CHECKBOX(zenzLiveCorrectionRightContextCheckBox,
               use_zenz_live_correction_right_context);
  // Preserve a larger legacy limit when the displayed value is unchanged.
  const uint32_t right_context_length =
      zenzLiveCorrectionRightContextLengthSpinBox->value();
  if (right_context_length !=
      std::min(config->zenz_live_correction_right_context_length(),
               kMaxRightContextLength)) {
    config->set_zenz_live_correction_right_context_length(right_context_length);
  }

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  if (linux_session_feedback_->isChecked() != config->use_linux_session_feedback()) {
    config->set_use_linux_session_feedback(linux_session_feedback_->isChecked());
  }
  if (linux_profile_feedback_->isChecked() != config->use_linux_profile_feedback()) {
    // Record the explicit choice of scope even if session was absent.
    config->set_use_linux_session_feedback(linux_session_feedback_->isChecked());
    config->set_use_linux_profile_feedback(linux_profile_feedback_->isChecked());
  }
#endif
  GET_CHECKBOX(zenzFeedbackRecordingCheckBox, use_zenz_feedback_recording);
  const bool reuse = zenzFeedbackReuseCheckBox->isChecked();
  const bool block = zenzFeedbackAutoBlockCheckBox->isChecked();
  // Keep dormant settings and absent legacy fields on unrelated edits.
  if (reuse != ReuseAcceptedCorrections(*config) ||
      block != AutoBlockRejectedCorrections(*config)) {
    config->set_use_zenz_feedback_reuse(reuse || block);
    config->set_use_zenz_feedback_promotion(reuse);
    config->set_use_zenz_auto_block_rejected_correction(block);
  }
  GET_CHECKBOX(zenzMozcHistoryLearningCheckBox,
               use_zenz_mozc_history_learning);
  GET_CHECKBOX(zenzFeedbackMinKeyLengthCheckBox,
               use_zenz_feedback_min_key_length);
  config->set_zenz_feedback_min_key_length(
      static_cast<uint32_t>(zenzFeedbackMinKeyLengthSpinBox->value() + 1));
  config->set_zenz_auto_block_reject_threshold(
      static_cast<uint32_t>(
          zenzFeedbackAutoBlockRejectThresholdSpinBox->value()));
  config->set_zenz_auto_block_minimum_reject_percentage(
      static_cast<uint32_t>(
          zenzFeedbackAutoBlockMinimumRejectPercentageSpinBox->value()));

  GET_CHECKBOX(useAutoConversion, use_auto_conversion);
  GET_CHECKBOX(useDirectCommit, use_direct_commit);
#if !defined(__linux__) || defined(__ANDROID__)
  GET_CHECKBOX(useJapaneseLayout, use_japanese_layout);
#endif

  GET_CHECKBOX(useModeIndicator, use_mode_indicator);
  if (use_mode_indicator_on_focus_ &&
      (!linux_candidate_groups_ || config->has_use_mode_indicator_on_focus() ||
       use_mode_indicator_on_focus_->isChecked())) {
    GET_CHECKBOX(use_mode_indicator_on_focus_, use_mode_indicator_on_focus);
  }
#ifdef _WIN32
  config->set_windows_mode_indicator_theme(
      static_cast<config::Config::WindowsModeIndicatorTheme>(
          GetComboCurrentData(
              modeIndicatorThemeComboBox,
              static_cast<int>(
                  config::Config::WINDOWS_MODE_INDICATOR_THEME_SYSTEM))));

  auto* mode_indicator_style =
      config->mutable_windows_mode_indicator_custom_style();
  mode_indicator_style->set_ascii_background_color(
      GetColorButtonRgb(
          FindButton(this,
                     QStringLiteral("modeIndicatorAsciiBackgroundColorButton")),
          GetDefaultModeIndicatorCustomStyle().ascii_background_color()));
  mode_indicator_style->set_ascii_border_color(
      GetColorButtonRgb(
          FindButton(this,
                     QStringLiteral("modeIndicatorAsciiBorderColorButton")),
          GetDefaultModeIndicatorCustomStyle().ascii_border_color()));
  mode_indicator_style->set_ascii_text_color(
      GetColorButtonRgb(
          FindButton(this,
                     QStringLiteral("modeIndicatorAsciiTextColorButton")),
          GetDefaultModeIndicatorCustomStyle().ascii_text_color()));
  mode_indicator_style->set_ascii_shadow_color(
      GetColorButtonRgb(
          FindButton(this,
                     QStringLiteral("modeIndicatorAsciiShadowColorButton")),
          GetDefaultModeIndicatorCustomStyle().ascii_shadow_color()));

  mode_indicator_style->set_hiragana_background_color(
      GetColorButtonRgb(
          FindButton(
              this,
              QStringLiteral("modeIndicatorHiraganaBackgroundColorButton")),
          GetDefaultModeIndicatorCustomStyle().hiragana_background_color()));
  mode_indicator_style->set_hiragana_border_color(
      GetColorButtonRgb(
          FindButton(this,
                     QStringLiteral("modeIndicatorHiraganaBorderColorButton")),
          GetDefaultModeIndicatorCustomStyle().hiragana_border_color()));
  mode_indicator_style->set_hiragana_text_color(
      GetColorButtonRgb(
          FindButton(this,
                     QStringLiteral("modeIndicatorHiraganaTextColorButton")),
          GetDefaultModeIndicatorCustomStyle().hiragana_text_color()));
  mode_indicator_style->set_hiragana_shadow_color(
      GetColorButtonRgb(
          FindButton(this,
                     QStringLiteral("modeIndicatorHiraganaShadowColorButton")),
          GetDefaultModeIndicatorCustomStyle().hiragana_shadow_color()));

  mode_indicator_style->set_katakana_background_color(
      GetColorButtonRgb(
          FindButton(
              this,
              QStringLiteral("modeIndicatorKatakanaBackgroundColorButton")),
          GetDefaultModeIndicatorCustomStyle().katakana_background_color()));
  mode_indicator_style->set_katakana_border_color(
      GetColorButtonRgb(
          FindButton(this,
                     QStringLiteral("modeIndicatorKatakanaBorderColorButton")),
          GetDefaultModeIndicatorCustomStyle().katakana_border_color()));
  mode_indicator_style->set_katakana_text_color(
      GetColorButtonRgb(
          FindButton(this,
                     QStringLiteral("modeIndicatorKatakanaTextColorButton")),
          GetDefaultModeIndicatorCustomStyle().katakana_text_color()));
  mode_indicator_style->set_katakana_shadow_color(
      GetColorButtonRgb(
          FindButton(this,
                     QStringLiteral("modeIndicatorKatakanaShadowColorButton")),
          GetDefaultModeIndicatorCustomStyle().katakana_shadow_color()));

  const auto spin_value = [&](const char* name, int default_value) {
    const QSpinBox* spin = FindSpinBox(this, name);
    return spin != nullptr ? spin->value() : default_value;
  };
  const auto& default_mode_indicator_style =
      GetDefaultModeIndicatorCustomStyle();
  mode_indicator_style->set_width(static_cast<uint32_t>(spin_value(
      "modeIndicatorWidthSpinBox",
      static_cast<int>(default_mode_indicator_style.width()))));
  mode_indicator_style->set_height(static_cast<uint32_t>(spin_value(
      "modeIndicatorHeightSpinBox",
      static_cast<int>(default_mode_indicator_style.height()))));
  mode_indicator_style->set_corner_radius(static_cast<uint32_t>(spin_value(
      "modeIndicatorCornerRadiusSpinBox",
      static_cast<int>(default_mode_indicator_style.corner_radius()))));
  mode_indicator_style->set_label_size(static_cast<uint32_t>(spin_value(
      "modeIndicatorLabelSizeSpinBox",
      static_cast<int>(default_mode_indicator_style.label_size()))));
  mode_indicator_style->set_border_thickness(static_cast<uint32_t>(spin_value(
      "modeIndicatorBorderThicknessSpinBox",
      static_cast<int>(default_mode_indicator_style.border_thickness()))));
  mode_indicator_style->set_shadow_blur(static_cast<uint32_t>(spin_value(
      "modeIndicatorShadowBlurSpinBox",
      static_cast<int>(default_mode_indicator_style.shadow_blur()))));
  mode_indicator_style->set_shadow_opacity_percent(
      static_cast<uint32_t>(spin_value(
          "modeIndicatorShadowOpacitySpinBox",
          static_cast<int>(
              default_mode_indicator_style.shadow_opacity_percent()))));
  mode_indicator_style->set_shadow_offset_x(
      spin_value("modeIndicatorShadowOffsetXSpinBox",
                 default_mode_indicator_style.shadow_offset_x()));
  mode_indicator_style->set_shadow_offset_y(
      spin_value("modeIndicatorShadowOffsetYSpinBox",
                 default_mode_indicator_style.shadow_offset_y()));
#endif  // _WIN32
  if (const QComboBox* combo =
          FindComboBox(this, "windowsImeIconStyleComboBox")) {
    config->set_windows_ime_icon_style(
        static_cast<config::Config::WindowsImeIconStyle>(
            GetComboCurrentData(
                combo,
                static_cast<int>(
                    config::Config::WINDOWS_IME_ICON_DEFAULT))));
  }

  ConvertRendererAppearanceToProto(config);

#if defined(_WIN32) || defined(__APPLE__)
  // Linux uses the dedicated candidate/suggestion font selectors in
  // ConvertRendererAppearanceToProto().  The hidden legacy widgets are not
  // initialized there and would overwrite the selected fonts with "Default".
  const auto selected_font = [](const QComboBox* combo) -> std::string {
    return combo == nullptr ? std::string()
                            : combo->currentData().toString().trimmed()
                                  .toUtf8().toStdString();
  };
  const std::string candidate_font =
      selected_font(candidateRubyFontComboBox);
  const std::string suggest_font = selected_font(
      FindComboBox(this, "suggestWindowFontNameComboBox"));
  const std::string ruby_font = selected_font(
      FindComboBox(this, "rubyWindowFontNameComboBox"));
  // Retain the historical shared field for older Mozkey versions, with the
  // candidate font as its compatibility value.
  if (!candidate_font.empty()) {
    config->set_candidate_ruby_font_name(candidate_font);
  } else {
    config->clear_candidate_ruby_font_name();
  }
  config->set_candidate_window_font_name(candidate_font);
  config->set_suggest_window_font_name(suggest_font);
  config->set_ruby_window_font_name(ruby_font);
#endif  // _WIN32 || __APPLE__

  GET_CHECKBOX(dimPendingRomanInputCheckBox, dim_pending_roman_input);
  config->set_pending_roman_dimness_percent(
      static_cast<uint32_t>(pendingRomanDimnessSpinBox->value()));

  GET_CHECKBOX(inputPreeditTextColorCheckBox,
              use_custom_preedit_text_color);
  config->set_preedit_text_color(
      GetColorButtonRgb(inputPreeditTextColorButton,
                        kDefaultInputPreeditTextColor));

  GET_CHECKBOX(inputPreeditBackgroundColorCheckBox,
              use_custom_preedit_background_color);
  config->set_preedit_background_color(
      GetColorButtonRgb(inputPreeditBackgroundColorButton,
                        kDefaultInputPreeditBackgroundColor));

  GET_CHECKBOX(targetPreeditTextColorCheckBox,
              use_custom_preedit_target_text_color);
  config->set_preedit_target_text_color(
      GetColorButtonRgb(targetPreeditTextColorButton,
                        kDefaultTargetPreeditTextColor));

  GET_CHECKBOX(targetPreeditBackgroundColorCheckBox,
              use_custom_preedit_target_background_color);
  config->set_preedit_target_background_color(
      GetColorButtonRgb(targetPreeditBackgroundColorButton,
                        kDefaultTargetPreeditBackgroundColor));

  GET_CHECKBOX(zenzPreeditTextColorCheckBox,
                use_custom_zenz_live_correction_text_color);
  config->set_zenz_live_correction_text_color(
      GetColorButtonRgb(zenzPreeditTextColorButton,
                        kDefaultZenzPreeditTextColor));

  GET_CHECKBOX(zenzPreeditBackgroundColorCheckBox,
                use_custom_zenz_live_correction_background_color);
  config->set_zenz_live_correction_background_color(
      GetColorButtonRgb(zenzPreeditBackgroundColorButton,
                        kDefaultZenzPreeditBackgroundColor));

#if !defined(__linux__) || defined(__ANDROID__)
  // Linux panels accept underline styles, not underline colors. Keep the
  // original values and field presence from base_config_ on Linux.
  GET_CHECKBOX(inputPreeditUnderlineColorCheckBox,
              use_custom_preedit_underline_color);
  config->set_preedit_underline_color(
      GetColorButtonRgb(inputPreeditUnderlineColorButton,
                        kDefaultInputPreeditUnderlineColor));

  GET_CHECKBOX(targetPreeditUnderlineColorCheckBox,
              use_custom_preedit_target_underline_color);
  config->set_preedit_target_underline_color(
      GetColorButtonRgb(targetPreeditUnderlineColorButton,
                        kDefaultTargetPreeditUnderlineColor));

  GET_CHECKBOX(zenzPreeditUnderlineColorCheckBox,
                use_custom_zenz_live_correction_underline_color);
  config->set_zenz_live_correction_underline_color(
      GetColorButtonRgb(zenzPreeditUnderlineColorButton,
                        kDefaultZenzPreeditUnderlineColor));
#endif

  uint32_t auto_conversion_key = 0;
  if (kutenCheckBox->isChecked()) {
    auto_conversion_key |= config::Config::AUTO_CONVERSION_KUTEN;
  }
  if (toutenCheckBox->isChecked()) {
    auto_conversion_key |= config::Config::AUTO_CONVERSION_TOUTEN;
  }
  if (questionMarkCheckBox->isChecked()) {
    auto_conversion_key |= config::Config::AUTO_CONVERSION_QUESTION_MARK;
  }
  if (exclamationMarkCheckBox->isChecked()) {
    auto_conversion_key |= config::Config::AUTO_CONVERSION_EXCLAMATION_MARK;
  }
  config->set_auto_conversion_key(auto_conversion_key);

  uint32_t direct_commit_key = 0;
  if (directCommitKutenCheckBox->isChecked()) {
    direct_commit_key |= config::Config::DIRECT_COMMIT_KUTEN;
  }
  if (directCommitToutenCheckBox->isChecked()) {
    direct_commit_key |= config::Config::DIRECT_COMMIT_TOUTEN;
  }
  if (directCommitQuestionMarkCheckBox->isChecked()) {
    direct_commit_key |= config::Config::DIRECT_COMMIT_QUESTION_MARK;
  }
  if (directCommitExclamationMarkCheckBox->isChecked()) {
    direct_commit_key |= config::Config::DIRECT_COMMIT_EXCLAMATION_MARK;
  }
  if (directCommitOpenParenthesisCheckBox->isChecked()) {
    direct_commit_key |= config::Config::DIRECT_COMMIT_OPEN_PARENTHESIS;
  }
  if (directCommitCloseParenthesisCheckBox->isChecked()) {
    direct_commit_key |= config::Config::DIRECT_COMMIT_CLOSE_PARENTHESIS;
  }
  if (directCommitOpenBracketCheckBox->isChecked()) {
    direct_commit_key |= config::Config::DIRECT_COMMIT_OPEN_BRACKET;
  }
  if (directCommitCloseBracketCheckBox->isChecked()) {
    direct_commit_key |= config::Config::DIRECT_COMMIT_CLOSE_BRACKET;
  }
  if (directCommitMiddleDotCheckBox->isChecked()) {
    direct_commit_key |= config::Config::DIRECT_COMMIT_MIDDLE_DOT;
  }
  config->set_direct_commit_key(direct_commit_key);

  // Mutual exclusion normalization. Keep the Zenz live correction preference
  // intact: it is only effective when live conversion itself is enabled.
  if (config->use_auto_conversion()) {
    config->set_use_live_conversion(false);
    config->set_use_direct_commit(false);
    config->set_direct_commit_key(0);
  } else if (config->use_direct_commit()) {
    config->set_use_auto_conversion(false);
    config->set_auto_conversion_key(0);
  }

  GET_COMBOBOX(shiftKeyModeSwitchComboBox, ShiftKeyModeSwitch,
               shift_key_mode_switch);

  // tab4
  GET_CHECKBOX(historySuggestCheckBox, use_history_suggest);
  GET_CHECKBOX(dictionarySuggestCheckBox, use_dictionary_suggest);
  GET_CHECKBOX(realtimeConversionCheckBox, use_realtime_conversion);

  config->set_suggestions_size(
      static_cast<uint32_t>(suggestionsSizeSpinBox->value()));

  // tab5
  GET_CHECKBOX(incognitoModeCheckBox, incognito_mode);
  GET_CHECKBOX(presentationModeCheckBox, presentation_mode);

  // tab6
  config->set_verbose_level(verboseLevelComboBox->currentIndex());
#if defined(__linux__) && !defined(__ANDROID__)
  // Do not materialize an absent field merely by saving another setting.
  const int yen = yenSignComboBox->currentIndex();
  if (config::Config::YenSignCharacter_IsValid(yen) &&
      config->yen_sign_character() != yen) {
    config->set_yen_sign_character(static_cast<config::Config::YenSignCharacter>(yen));
  }
#else
  GET_COMBOBOX(yenSignComboBox, YenSignCharacter, yen_sign_character);
#endif

  characterFormEditor->Save(config);
}

#undef SET_COMBOBOX
#undef SET_CHECKBOX
#undef GET_COMBOBOX
#undef GET_CHECKBOX


void ConfigDialog::ConvertRendererAppearanceFromProto(
    const config::Config &config) {
  if (QCheckBox* check = findChild<QCheckBox*>("conversionStatusEnabledCheckBox"))
    check->setChecked(config.show_conversion_status_indicator());
  const auto& status = config.conversion_status_indicator_style();
  SetComboCurrentData(FindComboBox(this, "conversionStatusShapeComboBox"),
                      static_cast<int>(status.shape()));
  SetComboCurrentData(FindComboBox(this, "conversionStatusLabelComboBox"),
                      static_cast<int>(status.label()));
  SetComboCurrentData(FindComboBox(this, "conversionStatusPlacementComboBox"),
                      static_cast<int>(status.placement()));
  SetComboBoxCurrentFontNameOrAdd(
      FindComboBox(this, "conversionStatusFontComboBox"),
      QString::fromStdString(status.font_family()));
  if (QPushButton* button = findChild<QPushButton*>("conversionStatusMozcColorButton"))
    SetColorButton(button, status.mozc_color());
  if (QPushButton* button = findChild<QPushButton*>("conversionStatusPendingColorButton"))
    SetColorButton(button, status.zenz_pending_color());
  if (QPushButton* button = findChild<QPushButton*>("conversionStatusZenzColorButton"))
    SetColorButton(button, status.zenz_color());
  if (QPushButton* button = findChild<QPushButton*>("conversionStatusReadingColorButton"))
    SetColorButton(button, status.reading_color());
  if (QPushButton* button = findChild<QPushButton*>("conversionStatusTextColorButton"))
    SetColorButton(button, status.text_color());
  if (QPushButton* button = findChild<QPushButton*>("conversionStatusBorderColorButton"))
    SetColorButton(button, status.border_color());
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusWidthSpinBox"))
    spin->setValue(static_cast<int>(status.width()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusHeightSpinBox"))
    spin->setValue(static_cast<int>(status.height()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusFontSizeSpinBox"))
    spin->setValue(static_cast<int>(status.font_size()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusCornerSpinBox"))
    spin->setValue(static_cast<int>(status.corner_radius()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusBorderWidthSpinBox"))
    spin->setValue(static_cast<int>(status.border_width()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusOpacitySpinBox"))
    spin->setValue(static_cast<int>(status.opacity_percent()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusShadowSizeSpinBox"))
    spin->setValue(static_cast<int>(status.shadow_size()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusShadowOpacitySpinBox"))
    spin->setValue(static_cast<int>(status.shadow_opacity_percent()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusShadowAngleSpinBox"))
    spin->setValue(static_cast<int>(status.shadow_angle_degrees()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusShadowDistanceSpinBox"))
    spin->setValue(static_cast<int>(status.shadow_distance()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusOffsetXSpinBox"))
    spin->setValue(static_cast<int>(status.offset_x()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusOffsetYSpinBox"))
    spin->setValue(static_cast<int>(status.offset_y()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusGapSpinBox"))
    spin->setValue(static_cast<int>(status.gap()));
  UpdateConversionStatusPreview();

  if (linux_candidate_groups_) {
    linux_focused_reading_->setChecked(config.linux_show_focused_reading());
#if defined(__linux__) && !defined(__ANDROID__)
    linux_reading_editor_->Load(config);
#endif
    linux_usage_preview_->setChecked(config.linux_show_usage_preview());
    linux_disable_reconversion_keys_->setChecked(
        config::LinuxReconversionKeysDisabled(config));
    UpdateLinuxReconversionBindings();
    linux_preedit_placement_->setCurrentIndex(linux_preedit_placement_->findData(
        static_cast<int>(config::LinuxPreeditMode(config))));
    linux_candidate_groups_->setChecked(config.has_use_cascading_window() &&
                                        config.use_cascading_window());
    const auto& options = config.candidate_window_presentation();
    SetComboCurrentData(linux_candidate_menu_,
                        static_cast<int>(config.linux_candidate_menu_key()));
    linux_candidate_paging_->setCurrentIndex(options.fixed_pages() ? 1 : 0);
    linux_candidate_margin_->setValue(std::min<uint32_t>(options.scroll_margin(), 4));
    linux_candidate_margin_->setEnabled(!options.fixed_pages());
  }
#if !defined(_WIN32) && !defined(__APPLE__)
  const int candidate_theme = config.has_candidate_window_color_theme()
      ? static_cast<int>(config.candidate_window_color_theme())
      : config.has_use_dark_mode_candidate_window()
            ? static_cast<int>(config.use_dark_mode_candidate_window()
                                   ? config::Config::RENDERER_WINDOW_COLOR_DARK
                                   : config::Config::RENDERER_WINDOW_COLOR_LIGHT)
            : static_cast<int>(config::Config::RENDERER_WINDOW_COLOR_AUTO);
  SetComboCurrentData(FindComboBox(this, "candidateWindowColorThemeComboBox"),
                      candidate_theme);
  SetComboCurrentData(FindComboBox(this, "suggestWindowColorThemeComboBox"),
                      static_cast<int>(config.suggest_window_color_theme()));
  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowSizePercentSpinBox")) {
    spin->setValue(static_cast<int>(config.candidate_window_size_percent()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowSizePercentSpinBox")) {
    spin->setValue(static_cast<int>(config.suggest_window_size_percent()));
  }
  const std::string& legacy_font = config.candidate_ruby_font_name();
  SetComboBoxCurrentFontNameOrAdd(
      FindComboBox(this, "linuxCandidateWindowFontComboBox"),
      QString::fromStdString(config.has_candidate_window_font_name()
                               ? config.candidate_window_font_name()
                               : legacy_font));
  SetComboBoxCurrentFontNameOrAdd(
      FindComboBox(this, "linuxSuggestWindowFontComboBox"),
      QString::fromStdString(config.has_suggest_window_font_name()
                               ? config.suggest_window_font_name()
                               : legacy_font));
  SetComboCurrentData(
      FindComboBox(this, "linuxCandidateWindowFontWeightComboBox"),
      NormalizeRendererFontWeight(config.candidate_window_font_weight()));
  SetComboCurrentData(
      FindComboBox(this, "linuxSuggestWindowFontWeightComboBox"),
      NormalizeRendererFontWeight(config.suggest_window_font_weight()));
  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowCornerRadiusSpinBox")) {
    spin->setValue(static_cast<int>(config.candidate_window_custom_corner_radius()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowCornerRadiusSpinBox")) {
    spin->setValue(static_cast<int>(config.suggest_window_custom_corner_radius()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowOpacityPercentSpinBox")) {
    spin->setValue(static_cast<int>(config.candidate_window_opacity_percent()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowOpacityPercentSpinBox")) {
    spin->setValue(static_cast<int>(config.suggest_window_opacity_percent()));
  }
  const auto load_shadow = [this](const char* name, uint32_t value) {
    if (QSpinBox* spin = FindSpinBox(this, name)) {
      spin->setValue(static_cast<int>(value));
    }
  };
  load_shadow("candidateWindowShadowSizeSpinBox",
              config.candidate_window_shadow_size());
  load_shadow("candidateWindowShadowOpacityPercentSpinBox",
              config.candidate_window_shadow_opacity_percent());
  load_shadow("candidateWindowShadowAngleDegreesSpinBox",
              config.candidate_window_shadow_angle_degrees() % 360u);
  load_shadow("candidateWindowShadowDistanceSpinBox",
              config.candidate_window_shadow_distance());
  load_shadow("suggestWindowShadowSizeSpinBox",
              config.suggest_window_shadow_size());
  load_shadow("suggestWindowShadowOpacityPercentSpinBox",
              config.suggest_window_shadow_opacity_percent());
  load_shadow("suggestWindowShadowAngleDegreesSpinBox",
              config.suggest_window_shadow_angle_degrees() % 360u);
  load_shadow("suggestWindowShadowDistanceSpinBox",
              config.suggest_window_shadow_distance());
  SetCandidatePaletteButtonsFromProto(
      this, QStringLiteral("candidateWindow"),
      config.candidate_window_custom_color_palette());
  SetCandidatePaletteButtonsFromProto(
      this, QStringLiteral("suggestWindow"),
      config.suggest_window_custom_color_palette());
  UpdateRendererAppearanceControls();
  RefreshLinuxAppearancePreviews(this, config);
  return;
#endif  // !defined(_WIN32) && !defined(__APPLE__)

  const int candidate_color_theme =
      config.has_candidate_window_color_theme()
          ? static_cast<int>(config.candidate_window_color_theme())
      : config.has_use_dark_mode_candidate_window()
          ? static_cast<int>(config.use_dark_mode_candidate_window()
                                 ? config::Config::RENDERER_WINDOW_COLOR_DARK
                                 : config::Config::RENDERER_WINDOW_COLOR_LIGHT)
          : static_cast<int>(config::Config::RENDERER_WINDOW_COLOR_AUTO);
  SetComboCurrentData(FindComboBox(this, "candidateWindowColorThemeComboBox"),
                      candidate_color_theme);
  SetComboCurrentData(FindComboBox(this, "suggestWindowColorThemeComboBox"),
                      static_cast<int>(config.suggest_window_color_theme()));
  SetComboCurrentData(FindComboBox(this, "rubyWindowColorThemeComboBox"),
                      static_cast<int>(config.ruby_window_color_theme()));

  SetCandidatePaletteButtonsFromProto(
      this, QStringLiteral("candidateWindow"),
      config.candidate_window_custom_color_palette());
  SetCandidatePaletteButtonsFromProto(
      this, QStringLiteral("suggestWindow"),
      config.suggest_window_custom_color_palette());
  SetRubyPaletteButtonsFromProto(this, QStringLiteral("rubyWindow"),
                                 config.ruby_window_custom_color_palette());
#if defined(_WIN32) || defined(__APPLE__)
  LoadCandidatePresentation(this, QStringLiteral("candidateWindow"),
                            config.candidate_window_presentation());
  LoadCandidatePresentation(this, QStringLiteral("suggestWindow"),
                            config.suggest_window_presentation());
#endif  // _WIN32 || __APPLE__

  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowSizePercentSpinBox")) {
    spin->setValue(static_cast<int>(
        config.has_candidate_window_size_percent()
            ? config.candidate_window_size_percent()
            : 100));
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowSizePercentSpinBox")) {
    spin->setValue(static_cast<int>(
        config.has_suggest_window_size_percent()
            ? config.suggest_window_size_percent()
            : 100));
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowSizePercentSpinBox")) {
    spin->setValue(static_cast<int>(
        config.has_ruby_window_size_percent()
            ? config.ruby_window_size_percent()
            : 100));
  }

  SetComboCurrentData(
      FindComboBox(this, "candidateWindowFontWeightComboBox"),
      NormalizeRendererFontWeight(config.candidate_window_font_weight()));
  SetComboCurrentData(
      FindComboBox(this, "suggestWindowFontWeightComboBox"),
      NormalizeRendererFontWeight(config.suggest_window_font_weight()));
  SetComboCurrentData(
      FindComboBox(this, "rubyWindowFontWeightComboBox"),
      NormalizeRendererFontWeight(config.ruby_window_font_weight()));

  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowCornerRadiusSpinBox")) {
    spin->setValue(static_cast<int>(config.candidate_window_custom_corner_radius()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowCornerRadiusSpinBox")) {
    spin->setValue(static_cast<int>(config.suggest_window_custom_corner_radius()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowCornerRadiusSpinBox")) {
    spin->setValue(static_cast<int>(config.ruby_window_custom_corner_radius()));
  }

  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowOpacityPercentSpinBox")) {
    spin->setValue(static_cast<int>(config.candidate_window_opacity_percent()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowOpacityPercentSpinBox")) {
    spin->setValue(static_cast<int>(config.suggest_window_opacity_percent()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowOpacityPercentSpinBox")) {
    spin->setValue(static_cast<int>(config.ruby_window_opacity_percent()));
  }
  if (QSpinBox* spin =
          FindSpinBox(this, "rubyWindowHorizontalPaddingSpinBox")) {
    spin->setValue(static_cast<int>(config.ruby_window_horizontal_padding()));
  }
  if (QSpinBox* spin =
          FindSpinBox(this, "rubyWindowVerticalPaddingSpinBox")) {
    spin->setValue(static_cast<int>(config.ruby_window_vertical_padding()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowCompositionGapSpinBox")) {
    spin->setValue(static_cast<int>(config.ruby_window_composition_gap()));
  }
  SetComboCurrentData(FindComboBox(this, "rubyWindowPlacementModeComboBox"),
                      static_cast<int>(config.ruby_window_placement_mode()));
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowFixedXPercentSpinBox")) {
    spin->setValue(static_cast<int>(config.ruby_window_fixed_x_percent()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowFixedYPercentSpinBox")) {
    spin->setValue(static_cast<int>(config.ruby_window_fixed_y_percent()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowFixedOffsetXSpinBox")) {
    spin->setValue(config.ruby_window_fixed_offset_x());
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowFixedOffsetYSpinBox")) {
    spin->setValue(config.ruby_window_fixed_offset_y());
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowFixedWrapWidthPercentSpinBox")) {
    spin->setValue(static_cast<int>(
        config.ruby_window_fixed_wrap_width_percent()));
  }

  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowShadowSizeSpinBox")) {
    spin->setValue(static_cast<int>(config.candidate_window_shadow_size()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowShadowOpacityPercentSpinBox")) {
    spin->setValue(static_cast<int>(config.candidate_window_shadow_opacity_percent()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowShadowAngleDegreesSpinBox")) {
    spin->setValue(static_cast<int>(config.candidate_window_shadow_angle_degrees() % 360));
  }
  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowShadowDistanceSpinBox")) {
    spin->setValue(static_cast<int>(config.candidate_window_shadow_distance()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowShadowSizeSpinBox")) {
    spin->setValue(static_cast<int>(config.suggest_window_shadow_size()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowShadowOpacityPercentSpinBox")) {
    spin->setValue(static_cast<int>(config.suggest_window_shadow_opacity_percent()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowShadowAngleDegreesSpinBox")) {
    spin->setValue(static_cast<int>(config.suggest_window_shadow_angle_degrees() % 360));
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowShadowDistanceSpinBox")) {
    spin->setValue(static_cast<int>(config.suggest_window_shadow_distance()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowShadowSizeSpinBox")) {
    spin->setValue(static_cast<int>(config.ruby_window_shadow_size()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowShadowOpacityPercentSpinBox")) {
    spin->setValue(static_cast<int>(config.ruby_window_shadow_opacity_percent()));
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowShadowAngleDegreesSpinBox")) {
    spin->setValue(static_cast<int>(config.ruby_window_shadow_angle_degrees() % 360));
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowShadowDistanceSpinBox")) {
    spin->setValue(static_cast<int>(config.ruby_window_shadow_distance()));
  }

  if (useDarkModeCandidateWindow != nullptr) {
    useDarkModeCandidateWindow->setChecked(
        candidate_color_theme ==
        static_cast<int>(config::Config::RENDERER_WINDOW_COLOR_DARK));
  }
  UpdateRendererAppearanceControls();
}

void ConfigDialog::ReadConversionStatus(config::Config* config) const {
  const auto* check = findChild<QCheckBox*>("conversionStatusEnabledCheckBox");
  if (!check) return;
  if (check->isChecked() != config->show_conversion_status_indicator()) {
    config->set_show_conversion_status_indicator(check->isChecked());
  }
  // Applying unrelated settings must not materialize an absent style.
  auto values = config->conversion_status_indicator_style();
  auto* status = &values;
  status->set_shape(static_cast<config::Config::ConversionStatusIndicatorShape>(
      GetComboCurrentData(FindComboBox(this, "conversionStatusShapeComboBox"), 0)));
  status->set_label(static_cast<config::Config::ConversionStatusIndicatorLabel>(
      GetComboCurrentData(FindComboBox(this, "conversionStatusLabelComboBox"), 0)));
  status->set_placement(static_cast<config::Config::ConversionStatusIndicatorPlacement>(
      GetComboCurrentData(FindComboBox(this, "conversionStatusPlacementComboBox"), 0)));
  if (const QComboBox* font = FindComboBox(this, "conversionStatusFontComboBox")) {
    status->set_font_family(font->currentData().toString().toStdString());
  }
  if (QPushButton* button = findChild<QPushButton*>("conversionStatusMozcColorButton"))
    status->set_mozc_color(GetColorButtonRgb(button, status->mozc_color()));
  if (QPushButton* button = findChild<QPushButton*>("conversionStatusPendingColorButton"))
    status->set_zenz_pending_color(GetColorButtonRgb(button, status->zenz_pending_color()));
  if (QPushButton* button = findChild<QPushButton*>("conversionStatusZenzColorButton"))
    status->set_zenz_color(GetColorButtonRgb(button, status->zenz_color()));
  if (QPushButton* button = findChild<QPushButton*>("conversionStatusReadingColorButton"))
    status->set_reading_color(GetColorButtonRgb(button, status->reading_color()));
  if (QPushButton* button = findChild<QPushButton*>("conversionStatusTextColorButton"))
    status->set_text_color(GetColorButtonRgb(button, status->text_color()));
  if (QPushButton* button = findChild<QPushButton*>("conversionStatusBorderColorButton"))
    status->set_border_color(GetColorButtonRgb(button, status->border_color()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusWidthSpinBox"))
    status->set_width(static_cast<uint32_t>(spin->value()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusHeightSpinBox"))
    status->set_height(static_cast<uint32_t>(spin->value()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusFontSizeSpinBox"))
    status->set_font_size(static_cast<uint32_t>(spin->value()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusCornerSpinBox"))
    status->set_corner_radius(static_cast<uint32_t>(spin->value()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusBorderWidthSpinBox"))
    status->set_border_width(static_cast<uint32_t>(spin->value()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusOpacitySpinBox"))
    status->set_opacity_percent(static_cast<uint32_t>(spin->value()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusShadowSizeSpinBox"))
    status->set_shadow_size(static_cast<uint32_t>(spin->value()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusShadowOpacitySpinBox"))
    status->set_shadow_opacity_percent(static_cast<uint32_t>(spin->value()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusShadowAngleSpinBox"))
    status->set_shadow_angle_degrees(static_cast<uint32_t>(spin->value()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusShadowDistanceSpinBox"))
    status->set_shadow_distance(static_cast<uint32_t>(spin->value()));
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusOffsetXSpinBox"))
    status->set_offset_x(spin->value());
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusOffsetYSpinBox"))
    status->set_offset_y(spin->value());
  if (QSpinBox* spin = FindSpinBox(this, "conversionStatusGapSpinBox"))
    status->set_gap(static_cast<uint32_t>(spin->value()));

  if (!SameConversionStatusStyle(values, config->conversion_status_indicator_style())) {
    *config->mutable_conversion_status_indicator_style() = std::move(values);
  }
}

void ConfigDialog::ConvertRendererAppearanceToProto(
    config::Config *config) const {
  ReadConversionStatus(config);
  if (linux_candidate_groups_) {
    // Keep absence, legacy values and unrelated presentation fields intact
    // when another part of the dialog is applied.
    const bool enabled = linux_candidate_groups_->isChecked();
    if (enabled != (config->has_use_cascading_window() &&
                    config->use_cascading_window())) {
      config->set_use_cascading_window(enabled);
    }
#if defined(__linux__) && !defined(__ANDROID__)
    linux_reading_editor_->Save(config);
#endif
    if (linux_focused_reading_->isChecked() !=
        config->linux_show_focused_reading()) {
      config->set_linux_show_focused_reading(linux_focused_reading_->isChecked());
    }
    if (linux_usage_preview_->isChecked() != config->linux_show_usage_preview()) {
      config->set_linux_show_usage_preview(linux_usage_preview_->isChecked());
    }
    config::SetLinuxReconversionEnabled(
        *config, !linux_disable_reconversion_keys_->isChecked());
    config::SetLinuxPreeditMode(
        *config, linux_preedit_placement_->currentData().toInt());
    const int key = linux_candidate_menu_->currentData().toInt();
    if (key != config->linux_candidate_menu_key() &&
        config::Config::LinuxCandidateMenuKey_IsValid(key)) {
      config->set_linux_candidate_menu_key(
          static_cast<config::Config::LinuxCandidateMenuKey>(key));
    }
    const bool fixed = linux_candidate_paging_->currentData().toBool();
    const uint32_t margin = linux_candidate_margin_->value();
    const auto& options = config->candidate_window_presentation();
    if (fixed != options.fixed_pages()) {
      config->mutable_candidate_window_presentation()->set_fixed_pages(fixed);
    }
    if (margin != std::min<uint32_t>(options.scroll_margin(), 4)) {
      config->mutable_candidate_window_presentation()->set_scroll_margin(margin);
    }
  }
#if defined(_WIN32) || defined(__APPLE__)
  const auto candidate = ReadCandidatePresentation(this, QStringLiteral("candidateWindow"));
  const auto suggestion = ReadCandidatePresentation(this, QStringLiteral("suggestWindow"));
  if (config->has_candidate_window_presentation() || candidate.ByteSizeLong() != 0) {
    SaveCandidatePresentation(candidate, config->mutable_candidate_window_presentation());
  }
  if (config->has_suggest_window_presentation() || suggestion.ByteSizeLong() != 0) {
    SaveCandidatePresentation(suggestion, config->mutable_suggest_window_presentation());
  }
#endif  // _WIN32 || __APPLE__
#if !defined(_WIN32) && !defined(__APPLE__)
  const int candidate_theme = GetComboCurrentData(
      FindComboBox(this, "candidateWindowColorThemeComboBox"),
      config::Config::RENDERER_WINDOW_COLOR_AUTO);
  config->set_candidate_window_color_theme(
      static_cast<config::Config::RendererWindowColorTheme>(candidate_theme));
  config->set_use_dark_mode_candidate_window(
      candidate_theme == config::Config::RENDERER_WINDOW_COLOR_DARK);
  config->set_suggest_window_color_theme(
      static_cast<config::Config::RendererWindowColorTheme>(
          GetComboCurrentData(
              FindComboBox(this, "suggestWindowColorThemeComboBox"),
              config::Config::RENDERER_WINDOW_COLOR_AUTO)));
  if (const QSpinBox* spin = FindSpinBox(this, "candidateWindowSizePercentSpinBox")) {
    config->set_candidate_window_size_percent(static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "suggestWindowSizePercentSpinBox")) {
    config->set_suggest_window_size_percent(static_cast<uint32_t>(spin->value()));
  }
  if (const QComboBox* font =
          FindComboBox(this, "linuxCandidateWindowFontComboBox")) {
    config->set_candidate_window_font_name(
        font->currentData().toString().toStdString());
  }
  if (const QComboBox* font =
          FindComboBox(this, "linuxSuggestWindowFontComboBox")) {
    config->set_suggest_window_font_name(
        font->currentData().toString().toStdString());
  }
  config->set_candidate_window_font_weight(static_cast<uint32_t>(
      GetComboCurrentData(
          FindComboBox(this, "linuxCandidateWindowFontWeightComboBox"), 400)));
  config->set_suggest_window_font_weight(static_cast<uint32_t>(
      GetComboCurrentData(
          FindComboBox(this, "linuxSuggestWindowFontWeightComboBox"), 400)));
  if (const QSpinBox* spin = FindSpinBox(this, "candidateWindowCornerRadiusSpinBox")) {
    config->set_candidate_window_custom_corner_radius(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "suggestWindowCornerRadiusSpinBox")) {
    config->set_suggest_window_custom_corner_radius(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "candidateWindowOpacityPercentSpinBox")) {
    config->set_candidate_window_opacity_percent(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "suggestWindowOpacityPercentSpinBox")) {
    config->set_suggest_window_opacity_percent(
        static_cast<uint32_t>(spin->value()));
  }
  const auto save_shadow = [this](const char* name, auto set_value) {
    if (const QSpinBox* spin = FindSpinBox(this, name)) {
      set_value(static_cast<uint32_t>(spin->value()));
    }
  };
  save_shadow("candidateWindowShadowSizeSpinBox",
              [config](uint32_t v) { config->set_candidate_window_shadow_size(v); });
  save_shadow("candidateWindowShadowOpacityPercentSpinBox",
              [config](uint32_t v) {
                config->set_candidate_window_shadow_opacity_percent(v);
              });
  save_shadow("candidateWindowShadowAngleDegreesSpinBox",
              [config](uint32_t v) {
                config->set_candidate_window_shadow_angle_degrees(v);
              });
  save_shadow("candidateWindowShadowDistanceSpinBox",
              [config](uint32_t v) { config->set_candidate_window_shadow_distance(v); });
  save_shadow("suggestWindowShadowSizeSpinBox",
              [config](uint32_t v) { config->set_suggest_window_shadow_size(v); });
  save_shadow("suggestWindowShadowOpacityPercentSpinBox",
              [config](uint32_t v) {
                config->set_suggest_window_shadow_opacity_percent(v);
              });
  save_shadow("suggestWindowShadowAngleDegreesSpinBox",
              [config](uint32_t v) {
                config->set_suggest_window_shadow_angle_degrees(v);
              });
  save_shadow("suggestWindowShadowDistanceSpinBox",
              [config](uint32_t v) { config->set_suggest_window_shadow_distance(v); });
  // Inspect the const field before calling mutable_*(): absent palettes must
  // remain absent when no color chip has been edited.
  const bool candidate_changed = !CandidatePaletteMatchesProto(
      GetCandidatePaletteButtons(this, QStringLiteral("candidateWindow"),
                                 kLightCandidatePalette),
      config->candidate_window_custom_color_palette());
  if (candidate_changed) {
    SaveCandidatePaletteToProto(
        this, QStringLiteral("candidateWindow"),
        config->mutable_candidate_window_custom_color_palette());
  }
  const bool suggestion_changed = !CandidatePaletteMatchesProto(
      GetCandidatePaletteButtons(this, QStringLiteral("suggestWindow"),
                                 kLightCandidatePalette),
      config->suggest_window_custom_color_palette());
  if (suggestion_changed) {
    SaveCandidatePaletteToProto(
        this, QStringLiteral("suggestWindow"),
        config->mutable_suggest_window_custom_color_palette());
  }
  return;
#endif  // !defined(_WIN32) && !defined(__APPLE__)

  const int candidate_color_theme = GetComboCurrentData(
      FindComboBox(this, "candidateWindowColorThemeComboBox"),
      static_cast<int>(config::Config::RENDERER_WINDOW_COLOR_AUTO));
  config->set_candidate_window_color_theme(
      static_cast<config::Config::RendererWindowColorTheme>(
          candidate_color_theme));
  config->set_use_dark_mode_candidate_window(
      candidate_color_theme ==
      static_cast<int>(config::Config::RENDERER_WINDOW_COLOR_DARK));

  config->set_suggest_window_color_theme(
      static_cast<config::Config::RendererWindowColorTheme>(
          GetComboCurrentData(
              FindComboBox(this, "suggestWindowColorThemeComboBox"),
              static_cast<int>(config::Config::RENDERER_WINDOW_COLOR_AUTO))));
  config->set_ruby_window_color_theme(
      static_cast<config::Config::RendererWindowColorTheme>(
          GetComboCurrentData(
              FindComboBox(this, "rubyWindowColorThemeComboBox"),
              static_cast<int>(config::Config::RENDERER_WINDOW_COLOR_AUTO))));

  SaveCandidatePaletteToProto(this, QStringLiteral("candidateWindow"),
                              config->mutable_candidate_window_custom_color_palette());
  SaveCandidatePaletteToProto(this, QStringLiteral("suggestWindow"),
                              config->mutable_suggest_window_custom_color_palette());
  SaveRubyPaletteToProto(this, QStringLiteral("rubyWindow"),
                         config->mutable_ruby_window_custom_color_palette());

  if (const QSpinBox* spin = FindSpinBox(this, "candidateWindowSizePercentSpinBox")) {
    config->set_candidate_window_size_percent(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "suggestWindowSizePercentSpinBox")) {
    config->set_suggest_window_size_percent(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "rubyWindowSizePercentSpinBox")) {
    config->set_ruby_window_size_percent(
        static_cast<uint32_t>(spin->value()));
  }

  config->set_candidate_window_font_weight(static_cast<uint32_t>(
      GetComboCurrentData(FindComboBox(this,
                                       "candidateWindowFontWeightComboBox"),
                          kDefaultRendererFontWeight)));
  config->set_suggest_window_font_weight(static_cast<uint32_t>(
      GetComboCurrentData(FindComboBox(this,
                                       "suggestWindowFontWeightComboBox"),
                          kDefaultRendererFontWeight)));
  config->set_ruby_window_font_weight(static_cast<uint32_t>(
      GetComboCurrentData(FindComboBox(this, "rubyWindowFontWeightComboBox"),
                          config::Config::default_instance().ruby_window_font_weight())));

  if (const QSpinBox* spin = FindSpinBox(this, "candidateWindowCornerRadiusSpinBox")) {
    config->set_candidate_window_custom_corner_radius(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "suggestWindowCornerRadiusSpinBox")) {
    config->set_suggest_window_custom_corner_radius(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "rubyWindowCornerRadiusSpinBox")) {
    config->set_ruby_window_custom_corner_radius(
        static_cast<uint32_t>(spin->value()));
  }

  if (const QSpinBox* spin = FindSpinBox(this, "candidateWindowOpacityPercentSpinBox")) {
    config->set_candidate_window_opacity_percent(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "suggestWindowOpacityPercentSpinBox")) {
    config->set_suggest_window_opacity_percent(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "rubyWindowOpacityPercentSpinBox")) {
    config->set_ruby_window_opacity_percent(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin =
          FindSpinBox(this, "rubyWindowHorizontalPaddingSpinBox")) {
    config->set_ruby_window_horizontal_padding(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin =
          FindSpinBox(this, "rubyWindowVerticalPaddingSpinBox")) {
    config->set_ruby_window_vertical_padding(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin =
          FindSpinBox(this, "rubyWindowCompositionGapSpinBox")) {
    config->set_ruby_window_composition_gap(
        static_cast<uint32_t>(spin->value()));
  }
  config->set_ruby_window_placement_mode(
      static_cast<config::Config::RubyWindowPlacementMode>(
          GetComboCurrentData(FindComboBox(this, "rubyWindowPlacementModeComboBox"),
                              config::Config::RUBY_WINDOW_FOLLOW_PREEDIT)));
  if (const QSpinBox* spin = FindSpinBox(this, "rubyWindowFixedXPercentSpinBox")) {
    config->set_ruby_window_fixed_x_percent(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "rubyWindowFixedYPercentSpinBox")) {
    config->set_ruby_window_fixed_y_percent(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "rubyWindowFixedOffsetXSpinBox")) {
    config->set_ruby_window_fixed_offset_x(spin->value());
  }
  if (const QSpinBox* spin = FindSpinBox(this, "rubyWindowFixedOffsetYSpinBox")) {
    config->set_ruby_window_fixed_offset_y(spin->value());
  }
  if (const QSpinBox* spin =
          FindSpinBox(this, "rubyWindowFixedWrapWidthPercentSpinBox")) {
    config->set_ruby_window_fixed_wrap_width_percent(
        static_cast<uint32_t>(spin->value()));
  }

  if (const QSpinBox* spin = FindSpinBox(this, "candidateWindowShadowSizeSpinBox")) {
    config->set_candidate_window_shadow_size(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "candidateWindowShadowOpacityPercentSpinBox")) {
    config->set_candidate_window_shadow_opacity_percent(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "candidateWindowShadowAngleDegreesSpinBox")) {
    config->set_candidate_window_shadow_angle_degrees(
        static_cast<uint32_t>(spin->value()) % 360u);
  }
  if (const QSpinBox* spin = FindSpinBox(this, "candidateWindowShadowDistanceSpinBox")) {
    config->set_candidate_window_shadow_distance(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "suggestWindowShadowSizeSpinBox")) {
    config->set_suggest_window_shadow_size(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "suggestWindowShadowOpacityPercentSpinBox")) {
    config->set_suggest_window_shadow_opacity_percent(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "suggestWindowShadowAngleDegreesSpinBox")) {
    config->set_suggest_window_shadow_angle_degrees(
        static_cast<uint32_t>(spin->value()) % 360u);
  }
  if (const QSpinBox* spin = FindSpinBox(this, "suggestWindowShadowDistanceSpinBox")) {
    config->set_suggest_window_shadow_distance(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "rubyWindowShadowSizeSpinBox")) {
    config->set_ruby_window_shadow_size(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "rubyWindowShadowOpacityPercentSpinBox")) {
    config->set_ruby_window_shadow_opacity_percent(
        static_cast<uint32_t>(spin->value()));
  }
  if (const QSpinBox* spin = FindSpinBox(this, "rubyWindowShadowAngleDegreesSpinBox")) {
    config->set_ruby_window_shadow_angle_degrees(
        static_cast<uint32_t>(spin->value()) % 360u);
  }
  if (const QSpinBox* spin = FindSpinBox(this, "rubyWindowShadowDistanceSpinBox")) {
    config->set_ruby_window_shadow_distance(
        static_cast<uint32_t>(spin->value()));
  }
}

void ConfigDialog::ResetRendererAppearanceControls() {
  if (linux_candidate_groups_) {
    // Resetting appearance must not change where composition edits the
    // document, enable fallback spaces, or remap a candidate command.
#if defined(__linux__) && !defined(__ANDROID__)
    linux_reading_editor_->Load(config::Config::default_instance());
#endif
    linux_candidate_groups_->setChecked(false);
    linux_candidate_paging_->setCurrentIndex(0);
    linux_candidate_margin_->setValue(
        config::Config::CandidatePresentation::default_instance().scroll_margin());
  }
  SetComboCurrentData(FindComboBox(this, "candidateWindowColorThemeComboBox"),
                      static_cast<int>(
                          config::Config::RENDERER_WINDOW_COLOR_AUTO));
  SetComboCurrentData(FindComboBox(this, "suggestWindowColorThemeComboBox"),
                      static_cast<int>(
                          config::Config::RENDERER_WINDOW_COLOR_AUTO));
  SetComboCurrentData(FindComboBox(this, "rubyWindowColorThemeComboBox"),
                      static_cast<int>(
                          config::Config::RENDERER_WINDOW_COLOR_AUTO));

  SetCandidatePaletteButtons(this, QStringLiteral("candidateWindow"),
                             kLightCandidatePalette);
  SetCandidatePaletteButtons(this, QStringLiteral("suggestWindow"),
                             kLightCandidatePalette);
  SetRubyPaletteButtons(this, QStringLiteral("rubyWindow"), kLightRubyPalette);
#if defined(_WIN32) || defined(__APPLE__)
  LoadCandidatePresentation(this, QStringLiteral("candidateWindow"), CandidatePresentation());
  LoadCandidatePresentation(this, QStringLiteral("suggestWindow"), CandidatePresentation());
#endif  // _WIN32 || __APPLE__

  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowSizePercentSpinBox")) {
    spin->setValue(100);
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowSizePercentSpinBox")) {
    spin->setValue(100);
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowSizePercentSpinBox")) {
    spin->setValue(100);
  }

  SetComboCurrentData(FindComboBox(this, "candidateWindowFontWeightComboBox"),
                      kDefaultRendererFontWeight);
  SetComboCurrentData(FindComboBox(this, "suggestWindowFontWeightComboBox"),
                      kDefaultRendererFontWeight);
  SetComboCurrentData(FindComboBox(this, "rubyWindowFontWeightComboBox"),
                      config::Config::default_instance().ruby_window_font_weight());

  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowCornerRadiusSpinBox")) {
    spin->setValue(config::Config::default_instance().candidate_window_custom_corner_radius());
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowCornerRadiusSpinBox")) {
    spin->setValue(config::Config::default_instance().suggest_window_custom_corner_radius());
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowCornerRadiusSpinBox")) {
    spin->setValue(config::Config::default_instance().ruby_window_custom_corner_radius());
  }

  if (QSpinBox* spin = FindSpinBox(this, "candidateWindowOpacityPercentSpinBox")) {
    spin->setValue(100);
  }
  if (QSpinBox* spin = FindSpinBox(this, "suggestWindowOpacityPercentSpinBox")) {
    spin->setValue(100);
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowOpacityPercentSpinBox")) {
    spin->setValue(90);
  }
  if (QSpinBox* spin =
          FindSpinBox(this, "rubyWindowHorizontalPaddingSpinBox")) {
    spin->setValue(config::Config::default_instance().ruby_window_horizontal_padding());
  }
  if (QSpinBox* spin =
          FindSpinBox(this, "rubyWindowVerticalPaddingSpinBox")) {
    spin->setValue(config::Config::default_instance().ruby_window_vertical_padding());
  }
  if (QSpinBox* spin = FindSpinBox(this, "rubyWindowCompositionGapSpinBox")) {
    spin->setValue(config::Config::default_instance().ruby_window_composition_gap());
  }
  SetComboCurrentData(FindComboBox(this, "rubyWindowPlacementModeComboBox"),
                      static_cast<int>(config::Config::RUBY_WINDOW_FOLLOW_PREEDIT));
  const struct { const char* name; int value; } ruby_placement_defaults[] = {
      {"rubyWindowFixedXPercentSpinBox", 50},
      {"rubyWindowFixedYPercentSpinBox", 50},
      {"rubyWindowFixedOffsetXSpinBox", 0},
      {"rubyWindowFixedOffsetYSpinBox", 0},
      {"rubyWindowFixedWrapWidthPercentSpinBox", 90},
  };
  for (const auto& field : ruby_placement_defaults) {
    if (QSpinBox* spin = FindSpinBox(this, field.name)) {
      spin->setValue(field.value);
    }
  }

  struct ShadowDefault {
    const char* size_name;
    const char* opacity_name;
    const char* angle_name;
    const char* distance_name;
    int size;
    int opacity;
    int angle;
    int distance;
  };
  const ShadowDefault shadow_defaults[] = {
      {"candidateWindowShadowSizeSpinBox",
       "candidateWindowShadowOpacityPercentSpinBox",
       "candidateWindowShadowAngleDegreesSpinBox",
       "candidateWindowShadowDistanceSpinBox", 5, 10, 45, 6},
      {"suggestWindowShadowSizeSpinBox",
       "suggestWindowShadowOpacityPercentSpinBox",
       "suggestWindowShadowAngleDegreesSpinBox",
       "suggestWindowShadowDistanceSpinBox", 5, 10, 45, 6},
      {"rubyWindowShadowSizeSpinBox",
       "rubyWindowShadowOpacityPercentSpinBox",
       "rubyWindowShadowAngleDegreesSpinBox",
       "rubyWindowShadowDistanceSpinBox", 5, 8, 45, 3},
  };
  for (const ShadowDefault& shadow_default : shadow_defaults) {
    if (QSpinBox* spin = FindSpinBox(this, shadow_default.size_name)) {
      spin->setValue(shadow_default.size);
    }
    if (QSpinBox* spin = FindSpinBox(this, shadow_default.opacity_name)) {
      spin->setValue(shadow_default.opacity);
    }
    if (QSpinBox* spin = FindSpinBox(this, shadow_default.angle_name)) {
      spin->setValue(shadow_default.angle);
    }
    if (QSpinBox* spin = FindSpinBox(this, shadow_default.distance_name)) {
      spin->setValue(shadow_default.distance);
    }
  }

  SetComboBoxCurrentFontNameOrAdd(candidateRubyFontComboBox, QString());
  SetComboBoxCurrentFontNameOrAdd(
      FindComboBox(this, "suggestWindowFontNameComboBox"), QString());
  SetComboBoxCurrentFontNameOrAdd(
      FindComboBox(this, "rubyWindowFontNameComboBox"), QString());
#if !defined(_WIN32) && !defined(__APPLE__)
  // Linux uses dedicated font selectors, not the legacy desktop widgets.
  SetComboBoxCurrentFontNameOrAdd(
      FindComboBox(this, "linuxCandidateWindowFontComboBox"), QString());
  SetComboBoxCurrentFontNameOrAdd(
      FindComboBox(this, "linuxSuggestWindowFontComboBox"), QString());
  SetComboCurrentData(
      FindComboBox(this, "linuxCandidateWindowFontWeightComboBox"),
      kDefaultRendererFontWeight);
  SetComboCurrentData(
      FindComboBox(this, "linuxSuggestWindowFontWeightComboBox"),
      kDefaultRendererFontWeight);
#endif  // !defined(_WIN32) && !defined(__APPLE__)
  if (useDarkModeCandidateWindow != nullptr) {
    useDarkModeCandidateWindow->setChecked(false);
  }

  UpdateRendererAppearanceControls();
  EnableApplyButton();
}

void ConfigDialog::SelectRendererShadowDirectionPreset() {
  QPushButton* button = qobject_cast<QPushButton*>(sender());
  if (button == nullptr) {
    return;
  }

  const QByteArray angle_spin_name =
      button->property("angleSpinBox").toString().toLatin1();
  const QByteArray distance_spin_name =
      button->property("distanceSpinBox").toString().toLatin1();
  QSpinBox* angle_spin = FindSpinBox(this, angle_spin_name.constData());
  QSpinBox* distance_spin =
      FindSpinBox(this, distance_spin_name.constData());
  if (angle_spin == nullptr || distance_spin == nullptr) {
    return;
  }

  const bool center = button->property("center").toBool();
  if (center) {
    distance_spin->setValue(0);
  } else {
    angle_spin->setValue(button->property("angle").toInt());
    if (distance_spin->value() == 0) {
      distance_spin->setValue(button->property("defaultDistance").toInt());
    }
  }
  UpdateRendererAppearanceControls();
  EnableApplyButton();
}

void ConfigDialog::SelectRendererAppearanceColor() {
  QPushButton *button = qobject_cast<QPushButton *>(sender());
  if (button == nullptr) {
    return;
  }
  const uint32_t current_rgb = GetColorButtonRgb(button, 0x000000);
  const QColor selected_color = QColorDialog::getColor(
      RgbHexToQColor(current_rgb), this, tr("Choose window color"));
  if (!selected_color.isValid()) {
    return;
  }
  SetColorButton(button, QColorToRgbHex(selected_color));
#if defined(_WIN32) || defined(__APPLE__)
  if (button->objectName().endsWith(QStringLiteral("SelectionColorButton"))) {
    button->setProperty("selectionColorExplicit", true);
  }
#endif  // _WIN32 || __APPLE__
  UpdateRendererAppearanceControls();
  UpdateConversionStatusPreview();
  if (QWidget* preview = findChild<QWidget*>("modeIndicatorLivePreview")) {
    preview->repaint();
  }
  EnableApplyButton();
}

void ConfigDialog::LoadRendererLightAppearance() {
  QPushButton* button = qobject_cast<QPushButton*>(sender());
  if (button == nullptr) {
    return;
  }
  const QString target = button->property("target").toString();
  if (target == QStringLiteral("rubyWindow")) {
    SetRubyPaletteButtons(this, target, kLightRubyPalette);
  } else {
    SetCandidatePaletteButtons(this, target, kLightCandidatePalette);
#if defined(_WIN32) || defined(__APPLE__)
    SetSelectionPaletteButton(this, target, kLightCandidatePalette.selected_border_color);
#endif  // _WIN32 || __APPLE__
  }
  UpdateRendererAppearanceControls();
  EnableApplyButton();
}

void ConfigDialog::LoadRendererDarkAppearance() {
  QPushButton* button = qobject_cast<QPushButton*>(sender());
  if (button == nullptr) {
    return;
  }
  const QString target = button->property("target").toString();
  if (target == QStringLiteral("rubyWindow")) {
    SetRubyPaletteButtons(this, target, kDarkRubyPalette);
  } else {
    SetCandidatePaletteButtons(this, target, kDarkCandidatePalette);
#if defined(_WIN32) || defined(__APPLE__)
    SetSelectionPaletteButton(this, target, kDarkCandidatePalette.selected_border_color);
#endif  // _WIN32 || __APPLE__
  }
  UpdateRendererAppearanceControls();
  EnableApplyButton();
}

void ConfigDialog::LoadRendererCandidateAppearance() {
  QPushButton* button = qobject_cast<QPushButton*>(sender());
  if (button == nullptr) {
    return;
  }
  const QString target = button->property("target").toString();
  const CandidateWindowPaletteDefaults candidate_palette =
      GetCandidatePaletteButtons(this, QStringLiteral("candidateWindow"),
                                 kLightCandidatePalette);
  if (target == QStringLiteral("rubyWindow")) {
    SetRubyPaletteButtons(
        this, target,
        {candidate_palette.background_color, candidate_palette.text_color,
         candidate_palette.border_color});
  } else {
    SetCandidatePaletteButtons(this, target, candidate_palette);
#if defined(_WIN32) || defined(__APPLE__)
    SetSelectionPaletteButton(this, target, GetColorButtonRgb(
        FindButton(this, QStringLiteral("candidateWindowSelectionColorButton")),
        candidate_palette.selected_border_color));
#endif  // _WIN32 || __APPLE__
  }
  UpdateRendererAppearanceControls();
  EnableApplyButton();
}

void ConfigDialog::UpdateRendererAppearanceControls() {
#ifdef _WIN32
  if (QWidget* custom_box =
          findChild<QWidget*>(QStringLiteral("modeIndicatorCustomGroupBox"))) {
    const int custom_theme =
        static_cast<int>(
            config::Config::WINDOWS_MODE_INDICATOR_THEME_CUSTOM);
    custom_box->setEnabled(
        useModeIndicator->isChecked() &&
        GetComboCurrentData(modeIndicatorThemeComboBox, custom_theme) ==
            custom_theme);
  }
#endif  // _WIN32

  auto enable_candidate_palette = [&](const QString& prefix, bool enabled) {
    if (QWidget* box = findChild<QWidget*>(prefix + QStringLiteral("PaletteGroupBox"))) {
      box->setEnabled(enabled);
    }
  };
  const int custom_color =
      static_cast<int>(config::Config::RENDERER_WINDOW_COLOR_CUSTOM);
  enable_candidate_palette(
      QStringLiteral("candidateWindow"),
      GetComboCurrentData(FindComboBox(this, "candidateWindowColorThemeComboBox"),
                          custom_color) == custom_color);
  enable_candidate_palette(
      QStringLiteral("suggestWindow"),
      GetComboCurrentData(FindComboBox(this, "suggestWindowColorThemeComboBox"),
                          custom_color) == custom_color);
  enable_candidate_palette(
      QStringLiteral("rubyWindow"),
      GetComboCurrentData(FindComboBox(this, "rubyWindowColorThemeComboBox"),
                          custom_color) == custom_color);

#if defined(_WIN32) || defined(__APPLE__)
  UpdateCandidatePresentationControls(this, QStringLiteral("candidateWindow"));
  UpdateCandidatePresentationControls(this, QStringLiteral("suggestWindow"));
#endif  // _WIN32 || __APPLE__
#if defined(_WIN32) || defined(__APPLE__)
  RefreshColorPresetPicker(this, QStringLiteral("candidateWindow"));
  RefreshColorPresetPicker(this, QStringLiteral("suggestWindow"));
  RefreshColorPresetPicker(this, QStringLiteral("rubyWindow"));
#endif  // _WIN32 || __APPLE__

  auto update_shadow_angle_enabled = [&](const char* distance_name,
                                         const char* angle_name) {
    QSpinBox* distance_spin = FindSpinBox(this, distance_name);
    QSpinBox* angle_spin = FindSpinBox(this, angle_name);
    if (distance_spin == nullptr || angle_spin == nullptr) {
      return;
    }
    angle_spin->setEnabled(distance_spin->value() > 0);
  };
  update_shadow_angle_enabled("candidateWindowShadowDistanceSpinBox",
                              "candidateWindowShadowAngleDegreesSpinBox");
  update_shadow_angle_enabled("suggestWindowShadowDistanceSpinBox",
                              "suggestWindowShadowAngleDegreesSpinBox");
  update_shadow_angle_enabled("rubyWindowShadowDistanceSpinBox",
                              "rubyWindowShadowAngleDegreesSpinBox");
  // QWidget has Q_OBJECT; the settings-only preview subclass does not.
  // Look up previews by their stable object names and schedule a repaint.
  constexpr const char* kPreviewNames[] = {
      "candidateWindowAppearancePreview",
      "suggestWindowAppearancePreview",
      "rubyWindowAppearancePreview"};
  for (const char* name : kPreviewNames) {
    if (QWidget* preview = findChild<QWidget*>(QString::fromLatin1(name))) {
      preview->update();
    }
  }
}

void ConfigDialog::SelectPreeditColor() {
  QPushButton *button = qobject_cast<QPushButton *>(sender());
  if (button == nullptr) {
    return;
  }

  const uint32_t current_rgb = GetColorButtonRgb(button, 0x000000);
  const QColor selected_color =
      QColorDialog::getColor(RgbHexToQColor(current_rgb), this,
                            QString::fromUtf8("未確定文字の色を選択"));

  if (!selected_color.isValid()) {
    return;
  }

  SetColorButton(button, QColorToRgbHex(selected_color));
  EnableApplyButton();
}

void ConfigDialog::clicked(QAbstractButton *button) {
  switch (configDialogButtonBox->buttonRole(button)) {
    case QDialogButtonBox::AcceptRole:
      if (Update()) {
        QWidget::close();
      }
      break;
    case QDialogButtonBox::ApplyRole:
      Update();
      break;
    case QDialogButtonBox::RejectRole:
#if defined(_WIN32) || defined(__APPLE__)
      if (typing_sound_discard_) typing_sound_discard_();
#endif  // _WIN32 || __APPLE__
      QWidget::close();
      break;
    default:
      break;
  }
}

void ConfigDialog::ClearNagamochiHistory() {
  if (QMessageBox::question(
          this, windowTitle(),
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
          StatusUiText(
              "Clear recent nagamochi choices in all input sessions? "
              "Conversion learning, feedback and reference text will be kept.",
              "すべての入力セッションで nagamochi の直近の選択を消去しますか？ "
              "変換学習、補正の一時記憶、参考テキストは残ります。"),
#else
          tr("Clear temporary nagamochi history for all input sessions now? "
             "Mozc learning, saved feedback and reference text will be kept."),
#endif
          QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel) !=
      QMessageBox::Ok) {
    return;
  }
  if (!client_->CheckVersionOrRestartServer() ||
      !client_->ClearNagamochiHistory()) {
    QMessageBox::critical(
        this, windowTitle(),
        tr("Could not confirm that temporary nagamochi history was cleared."));
  }
}

void ConfigDialog::ClearUserHistory() {
  if (QMessageBox::Ok !=
      QMessageBox::question(
          this, windowTitle(),
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
          StatusUiText(
              "Clear Mozc conversion learning and temporary AI history, "
              "including feedback and manual blocks? Suggestions will be kept.",
              "Mozc の変換学習と AI の一時記憶（採用・却下と手動ブロックを含む）を"
              "消去しますか？ サジェスト履歴は残ります。"),
#else
          tr("Clear Mozc conversion learning and any temporary AI history? "
             "This includes AI corrections learned by Mozc. Suggestion "
             "history and saved correction feedback are kept. Manage them "
             "under Suggestion and Advanced, respectively."),
#endif
          QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel)) {
    return;
  }

  client_->CheckVersionOrRestartServer();

  if (!client_->ClearUserHistory()) {
    QMessageBox::critical(this, windowTitle(),
                          tr("%1 Converter is not running. "
                             "Settings were not saved.")
                              .arg(GuiUtil::ProductName()));
  }
}

void ConfigDialog::ClearUserPrediction() {
  if (QMessageBox::Ok !=
      QMessageBox::question(
          this, windowTitle(),
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
          StatusUiText(
              "Clear suggestion history and temporary AI history, including "
              "feedback and manual blocks?",
              "サジェスト履歴と AI の一時記憶（採用・却下と手動ブロックを含む）を"
              "消去しますか？"),
#else
          tr("Clear suggestion history and any temporary AI history? "
             "Saved correction feedback is kept."),
#endif
          QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel)) {
    return;
  }

  client_->CheckVersionOrRestartServer();

  if (!client_->ClearUserPrediction()) {
    QMessageBox::critical(
        this, windowTitle(),
        tr("%1 Converter is not running. Settings were not saved.")
            .arg(GuiUtil::ProductName()));
  }
}

void ConfigDialog::ClearUnusedUserPrediction() {
  if (QMessageBox::Ok !=
      QMessageBox::question(
          this, windowTitle(), tr("Do you want to clear unused history data?"),
          QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel)) {
    return;
  }

  client_->CheckVersionOrRestartServer();

  if (!client_->ClearUnusedUserPrediction()) {
    QMessageBox::critical(
        this, windowTitle(),
        tr("%1 Converter is not running. Operation was not executed.")
            .arg(GuiUtil::ProductName()));
  }
}

void ConfigDialog::EditZenzFeedback() {
  if (!linux_session_feedback_) {
    ShowZenzFeedbackManagementDialog(this, base_config_);
    return;
  }
  QMessageBox confirm(QMessageBox::Question, windowTitle(),
      StatusUiText(
          "Clear temporary accepted and rejected corrections in all input sessions? "
          "Recent choices and conversion history will be kept.",
          "すべての入力セッションで補正の採用・却下の一時記憶を消去しますか？ "
          "直近の選択と変換学習は残ります。"),
      QMessageBox::Ok | QMessageBox::Cancel, this);
  auto* blocks = new QCheckBox(
      StatusUiText("Also clear manual blocks", "手動ブロックも消去する"),
      &confirm);
  confirm.setCheckBox(blocks);
  confirm.setDefaultButton(QMessageBox::Cancel);
  if (confirm.exec() != QMessageBox::Ok) return;
  if (!client_->CheckVersionOrRestartServer() ||
      !(blocks->isChecked() ? client_->ClearZenzSessionFeedback()
                            : client_->ClearZenzSessionObservations())) {
    QMessageBox::critical(
        this, windowTitle(),
        StatusUiText("Could not confirm that temporary feedback was cleared.",
                     "補正の一時記憶が消去されたことを確認できませんでした。"));
  }
}

void ConfigDialog::EditUserDictionary() {
  client_->LaunchTool("dictionary_tool", "");
}

void ConfigDialog::InspectDictionaryCosts() {
#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_OSX) || \
    (defined(__linux__) && !defined(__ANDROID__) && \
    !defined(OS_CHROMEOS) && !defined(GOOGLE_JAPANESE_INPUT_BUILD))
  // Launch only. No config mutation, server start, or dictionary write.
  // QueryRunningMozkey() runs in the tool only after explicit user search.
  if (!client_->LaunchTool("dictionary_cost_inspector", "")) {
    QMessageBox::warning(
        this, windowTitle(),
        tr("Could not open the dictionary cost inspector."));
  }
#endif
}

void ConfigDialog::UpdateLinuxReconversionBindings() {
  if (!linux_reconversion_bindings_) return;
  // Let the same parser as the server resolve duplicate and overlay rules.
  // Keep this a preview, including while a custom table is being edited.
  config::Config prefs;
  const auto it =
      keymapname_sessionkeymap_map_.find(keymapSettingComboBox->currentText());
  if (it == keymapname_sessionkeymap_map_.end()) {
    prefs.set_session_keymap(config::Config::CUSTOM);
    prefs.set_custom_keymap_table(custom_keymap_table_);
  } else {
    prefs.set_session_keymap(it->second);
  }
  *prefs.mutable_overlay_keymaps() = base_config_.overlay_keymaps();
  const keymap::KeyMapManager manager(prefs);
  using P = keymap::PrecompositionState;
  const auto describe = [&](bool zero_query) {
    auto preview = manager.InspectPrecompositionBindings(zero_query);
    QStringList lines;
    const auto append = [&](const auto& names, const QString& label) {
      if (names.empty()) return;
      QStringList keys;
      for (const auto& name : names) {
        if (keys.size() == 3) {
          keys << QStringLiteral("…");
          break;
        }
        keys << QString::fromStdString(name);
      }
      lines << label + QStringLiteral("  ") + keys.join(QStringLiteral(", "));
    };
    append(preview.singles[P::RECONVERT], StatusUiText("Reconvert", "再変換"));
    append(preview.singles[P::RECONVERT_SELECTION_OR_INSERT_SPACE],
           StatusUiText("Combined key", "兼用キー"));
    append(preview.reconversion_macros,
           StatusUiText("Macros containing reconversion", "再変換を含むマクロ"));
    const auto before_spaces = lines.size();
    append(preview.singles[P::INSERT_SPACE], StatusUiText("Space", "空白"));
    append(preview.singles[P::INSERT_ALTERNATE_SPACE],
           StatusUiText("Alternate width", "逆の幅の空白"));
    append(preview.singles[P::INSERT_FULL_SPACE],
           StatusUiText("Full-width space", "全角空白"));
    append(preview.singles[P::INSERT_HALF_SPACE],
           StatusUiText("Half-width space", "半角空白"));
    if (lines.size() == before_spaces) {
      lines << StatusUiText("No separate space key assigned.",
                            "空白専用のキーがありません。");
    }
    return lines;
  };
  const auto idle = describe(false);
  const auto suggesting = describe(true);
  QStringList lines;
  lines << StatusUiText("Before typing (IME on)", "入力前の割り当て（IMEオン）")
        << idle;
  if (suggesting != idle) {
    lines << StatusUiText("While showing suggestions before typing",
                          "入力前のサジェスト表示中の割り当て")
          << suggesting;
  }
  linux_reconversion_bindings_->setText(lines.join(QLatin1Char('\n')));
}

void ConfigDialog::EditKeymap() {
  std::string current_keymap_table = "";
  const QString keymap_name = keymapSettingComboBox->currentText();
  const std::map<QString, config::Config::SessionKeymap>::const_iterator itr =
      keymapname_sessionkeymap_map_.find(keymap_name);
  if (itr != keymapname_sessionkeymap_map_.end()) {
    // Load from predefined mapping file.
    const char *keymap_file =
        keymap::KeyMapManager::GetKeyMapFileName(itr->second);
    std::unique_ptr<std::istream> ifs(
        ConfigFileStream::LegacyOpen(keymap_file));
    CHECK(ifs.get() != nullptr);  // should never happen
    std::stringstream buffer;
    buffer << ifs->rdbuf();
    current_keymap_table = buffer.str();
  } else {
    current_keymap_table = custom_keymap_table_;
  }
  std::string output;
  if (gui::KeyMapEditorDialog::Show(this, current_keymap_table, &output)) {
    custom_keymap_table_ = output;
    // set keymapSettingComboBox to "Custom keymap"
    keymapSettingComboBox->setCurrentIndex(0);
    // Editing an already custom table does not change the combo index.
    UpdateLinuxReconversionBindings();
    EnableApplyButton();
  }
}

void ConfigDialog::EditEnglishInputExceptions() {
  if (!client_->LaunchTool("english_spelling_dictionary", "")) {
    QMessageBox::warning(this, windowTitle(),
                         QStringLiteral("英字表記辞書を起動できませんでした。"));
  }
}

void ConfigDialog::RefreshRomanPresetUi() {
  QSignalBlocker block(romanTablePresetComboBox);
  romanTablePresetComboBox->clear();
  romanTablePresetComboBox->addItem(tr("Standard"), QStringLiteral("default"));
  romanTablePresetComboBox->addItem(QStringLiteral("Simplified-AZIK"),
                                   QStringLiteral("simplified_azik"));
  romanTablePresetComboBox->addItem(QString::fromUtf8("新月配列"),
                                   QStringLiteral("shingetsu"));
  romanTablePresetComboBox->addItem(QString::fromUtf8("せおと配列"),
                                   QStringLiteral("seoto"));
  romanTablePresetComboBox->addItem(QString::fromUtf8("せおと配列 Plus"),
                                   QStringLiteral("seoto_plus"));
  romanTablePresetComboBox->insertSeparator(romanTablePresetComboBox->count());
  romanTablePresetComboBox->addItem(tr("Custom"), QStringLiteral("custom"));
  if (base_config_.user_roman_table_presets_size() != 0) {
    romanTablePresetComboBox->insertSeparator(romanTablePresetComboBox->count());
  }
  for (const auto &entry : base_config_.user_roman_table_presets()) {
    romanTablePresetComboBox->addItem(QString::fromStdString(entry.name()),
                                     QString::fromStdString("user:" + entry.id()));
  }
  const QString selected = roman_table_preset_id_.empty()
      ? (custom_roman_table_.empty() ? QStringLiteral("default")
                                     : QStringLiteral("custom"))
      : QString::fromStdString(roman_table_preset_id_);
  const int index = romanTablePresetComboBox->findData(selected);
  romanTablePresetComboBox->setCurrentIndex(index >= 0 ? index :
                            romanTablePresetComboBox->findData(QStringLiteral("custom")));

}

void ConfigDialog::SelectRomanPreset(int index) {
  if (index < 0) return;
  const QString selected = romanTablePresetComboBox->itemData(index).toString();
  if (selected == QStringLiteral("custom") && !roman_table_preset_id_.empty()) {
    roman_table_preset_id_.clear();  // Detach, retaining the current snapshot.
  } else if (selected == QStringLiteral("default")) {
    if (roman_table_preset_id_.empty() && custom_roman_table_.empty()) return;
    if (roman_table_preset_id_.empty() && !custom_roman_table_.empty() &&
        QMessageBox::Cancel == QMessageBox::question(
            this, windowTitle(), tr("Replace your custom romaji rules?"),
            QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel)) {
      RefreshRomanPresetUi();
      return;
    }
    roman_table_preset_id_.clear();
    custom_roman_table_.clear();
  } else if (selected != QStringLiteral("custom")) {
    const std::string id = selected.toStdString();
    if (roman_table_preset_id_ == id) return;
    const absl::string_view next =
        config::ResolveRomanTablePreset(base_config_, id);
    if (next.empty()) {
      QMessageBox::warning(this, windowTitle(), tr("Preset is unavailable."));
      RefreshRomanPresetUi();
      return;
    }
    if (roman_table_preset_id_.empty() && !custom_roman_table_.empty() &&
        QMessageBox::Cancel == QMessageBox::question(
            this, windowTitle(), tr("Replace your custom romaji rules?"),
            QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel)) {
      RefreshRomanPresetUi();
      return;
    }
    roman_table_preset_id_ = id;
    custom_roman_table_.assign(next.data(), next.size());
  } else {
    RefreshRomanPresetUi();
    return;
  }
  RefreshRomanPresetUi();
  EnableApplyButton();
}

void ConfigDialog::EditRomanTable() {
  std::string output;
  std::string preset_id;
  // Personal preset edits are staged inside the modal editor.  Cancel leaves
  // both the input rules and personal library completely unchanged.
  config::Config staged_library = base_config_;
  if (gui::RomanTableEditorDialog::Show(
          this, custom_roman_table_, roman_table_preset_id_, &staged_library,
          &output, &preset_id)) {
    base_config_.mutable_user_roman_table_presets()->CopyFrom(
        staged_library.user_roman_table_presets());
    custom_roman_table_ = output;
    roman_table_preset_id_ = preset_id;
    RefreshRomanPresetUi();
    EnableApplyButton();
  }
}

void ConfigDialog::SelectInputModeSetting(int index) {
  // Enable Roman-table-specific controls only for Roman input.
  const bool roman_input = (index == 0 || index == 2);
  if (linux_kana_layout_) {
    linux_kana_layout_->setEnabled(!roman_input ||
        (linux_romaji_key_ && linux_romaji_key_->isChecked()));
  }
  editRomanTableButton->setEnabled(roman_input);
  romanTablePresetComboBox->setEnabled(roman_input);
  logicalLayoutPresetComboBox->setEnabled(roman_input);
  editLogicalLayoutButton->setEnabled(roman_input);
  dimPendingRomanInputCheckBox->setEnabled(roman_input);

  const bool dimness_enabled =
      roman_input && dimPendingRomanInputCheckBox->isChecked();
  pendingRomanDimnessLabel->setEnabled(dimness_enabled);
  pendingRomanDimnessSpinBox->setEnabled(dimness_enabled);
}

void ConfigDialog::UpdateLiveEditingControls() {
  const bool live = liveConversionCheckBox->isChecked();
  commitOnShiftAsciiCheckBox->setEnabled(
      live && shiftKeyModeSwitchComboBox->currentIndex() ==
                  config::Config::ASCII_INPUT_MODE);
  const bool editing = live && liveBackspaceReadingCheckBox->isChecked();
  liveBackspaceReadingCheckBox->setEnabled(live);
  liveBackspaceResumeCheckBox->setEnabled(editing);
  liveBackspaceDelaySpinBox->setEnabled(
      editing && liveBackspaceResumeCheckBox->isChecked());
}

void ConfigDialog::SelectLiveConversionSetting(int state) {
  const bool enabled = static_cast<bool>(state);

  if (enabled && useAutoConversion->isChecked()) {
    useAutoConversion->setChecked(false);
  }

  liveConversionDelayLabel->setEnabled(enabled);
  liveConversionDelaySpinBox->setEnabled(enabled);
  liveConversionMinKeyLengthLabel->setEnabled(enabled);
  liveConversionMinKeyLengthSpinBox->setEnabled(enabled);
  showLiveConversionRubyWindow->setEnabled(enabled);
  UpdateLiveEditingControls();
  showCandidateWindowOnInitialConversionCheckBox->setEnabled(!enabled);

  zenzLiveCorrectionCheckBox->setEnabled(enabled);
  SelectZenzLiveCorrectionSetting(
      enabled ? static_cast<int>(zenzLiveCorrectionCheckBox->isChecked()) : 0);
}

void ConfigDialog::SelectZenzLiveCorrectionSetting(int state) {
  const bool enabled =
      liveConversionCheckBox->isChecked() && static_cast<bool>(state);

  zenzLiveCorrectionDelayLabel->setEnabled(enabled);
  zenzLiveCorrectionDelaySpinBox->setEnabled(enabled);
  zenzDeferLiveConversionDisplayCheckBox->setEnabled(enabled);
  SelectZenzDeferredPresentationSetting(
      enabled ? static_cast<int>(
                    zenzDeferLiveConversionDisplayCheckBox->isChecked())
              : 0);
  zenzLiveCorrectionMinKeyLengthLabel->setEnabled(enabled);
  zenzLiveCorrectionMinKeyLengthSpinBox->setEnabled(enabled);
  // Right context and learning also apply to manual AI correction.
  SelectZenzRightContextSetting(
      static_cast<int>(zenzLiveCorrectionRightContextCheckBox->isChecked()));
}

void ConfigDialog::SelectZenzDeferredPresentationSetting(int state) {
  const bool enabled =
      liveConversionCheckBox->isChecked() &&
      zenzLiveCorrectionCheckBox->isChecked() &&
      static_cast<bool>(state);

  zenzDeferredPresentationTimeoutLabel->setEnabled(enabled);
  zenzDeferredPresentationTimeoutSpinBox->setEnabled(enabled);
}

void ConfigDialog::UpdateZenzFeedbackControls() {
  const bool enabled =
      !linux_session_feedback_ || linux_session_feedback_->isChecked() ||
      (linux_profile_feedback_ && linux_profile_feedback_->isChecked());
  if (linux_session_feedback_) {
    zenzFeedbackRecordingCheckBox->setEnabled(enabled);
    zenzFeedbackReuseCheckBox->setEnabled(enabled);
    zenzFeedbackAutoBlockCheckBox->setEnabled(enabled);
  }
  const bool block = enabled && zenzFeedbackAutoBlockCheckBox->isChecked();
  zenzFeedbackAutoBlockRejectThresholdLabel->setEnabled(block);
  zenzFeedbackAutoBlockRejectThresholdSpinBox->setEnabled(block);
  zenzFeedbackAutoBlockMinimumRejectPercentageLabel->setEnabled(block);
  zenzFeedbackAutoBlockMinimumRejectPercentageSpinBox->setEnabled(block);

  const bool automatic = enabled && (zenzFeedbackReuseCheckBox->isChecked() || block);
  zenzFeedbackMinKeyLengthCheckBox->setEnabled(automatic);
  const bool min_key = automatic && zenzFeedbackMinKeyLengthCheckBox->isChecked();
  zenzFeedbackMinKeyLengthSpinBox->setEnabled(min_key);
}

void ConfigDialog::SelectZenzRightContextSetting(int state) {
  const bool enabled = static_cast<bool>(state);

  zenzLiveCorrectionRightContextLengthLabel->setEnabled(enabled);
  zenzLiveCorrectionRightContextLengthSpinBox->setEnabled(enabled);
}

void ConfigDialog::SelectAutoConversionSetting(int state) {
  const bool enabled = static_cast<bool>(state);

  mitsumeRankingCheckBox->setEnabled(!enabled);
  mitsumeModelComboBox->setEnabled(!enabled && mitsumeRankingCheckBox->isChecked());
  kutenCheckBox->setEnabled(enabled);
  toutenCheckBox->setEnabled(enabled);
  questionMarkCheckBox->setEnabled(enabled);
  exclamationMarkCheckBox->setEnabled(enabled);

  if (enabled && liveConversionCheckBox->isChecked()) {
    liveConversionCheckBox->setChecked(false);
  }
  if (enabled && useDirectCommit->isChecked()) {
    useDirectCommit->setChecked(false);
  }
}

void ConfigDialog::SelectDirectCommitSetting(int state) {
  const bool enabled = static_cast<bool>(state);

  directCommitKutenCheckBox->setEnabled(enabled);
  directCommitToutenCheckBox->setEnabled(enabled);
  directCommitQuestionMarkCheckBox->setEnabled(enabled);
  directCommitExclamationMarkCheckBox->setEnabled(enabled);
  directCommitOpenParenthesisCheckBox->setEnabled(enabled);
  directCommitCloseParenthesisCheckBox->setEnabled(enabled);
  directCommitOpenBracketCheckBox->setEnabled(enabled);
  directCommitCloseBracketCheckBox->setEnabled(enabled);
  directCommitMiddleDotCheckBox->setEnabled(enabled);

  if (enabled && useAutoConversion->isChecked()) {
    useAutoConversion->setChecked(false);
  }
}

void ConfigDialog::SelectSuggestionSetting(int state) {
  if (historySuggestCheckBox->isChecked() ||
      dictionarySuggestCheckBox->isChecked() ||
      realtimeConversionCheckBox->isChecked()) {
    presentationModeCheckBox->setEnabled(true);
  } else {
    presentationModeCheckBox->setEnabled(false);
  }
}

void ConfigDialog::ResetToDefaults() {
  QString message =
      tr("When you reset %1 settings, any changes "
         "you've made will be reverted to the default settings. "
         "Do you want to reset settings? "
         "The following items are not reset with this operation.\n"
         " - Personalization data\n"
         " - Input history\n"
         " - Administrator settings")
          .arg(GuiUtil::ProductName());
#if defined(_WIN32) || defined(__APPLE__)
  message += QLocale().language() == QLocale::Japanese
      ? QString::fromUtf8("\n\n打鍵音の設定も初期値に戻ります。登録音源は保持されます。")
      : QStringLiteral("\n\nTyping sound settings will also reset. Registered sounds are kept.");
#endif  // _WIN32 || __APPLE__
  message += QLocale().language() == QLocale::Japanese
      ? QStringLiteral("\n英字表記辞書の登録内容は保持されます。")
      : QStringLiteral("\nEnglish spelling dictionary entries will be kept.");
  message += QLocale::system().language() == QLocale::Japanese
      ? QStringLiteral("\n外部ファイルは登録を残して無効にします。")
      : QStringLiteral("\nLinked files stay registered but disabled.");
  if (QMessageBox::Ok ==
      QMessageBox::question(this, windowTitle(), message,
                            QMessageBox::Ok | QMessageBox::Cancel,
                            QMessageBox::Cancel)) {
    // TODO(taku): remove the dependency to config::ConfigHandler
    // nice to have GET_DEFAULT_CONFIG command
    const bool was_suppressed = suppress_apply_button_update_;
    suppress_apply_button_update_ = true;
    config::Config defaults = config::ConfigHandler::GetProductDefaultConfig();
    for (const auto &item : base_config_.user_roman_table_presets()) {
      *defaults.add_user_roman_table_presets() = item;
    }
    config::ResetLocalLexicons(base_config_, &defaults);
    english_dictionary::CopyDictionary(base_config_, &defaults);
    ConvertFromProto(defaults);
    UpdateDependentControls();
#if defined(_WIN32) || defined(__APPLE__)
    if (typing_sound_reset_) typing_sound_reset_();
#endif  // _WIN32 || __APPLE__
    suppress_apply_button_update_ = was_suppressed;
    EnableApplyButton();
  }
}

void ConfigDialog::LaunchAdministrationDialog() {
#ifdef _WIN32
  client_->LaunchTool("administration_dialog", "");
#endif  // _WIN32
}

void ConfigDialog::SetMozkeyAsDefaultIme() {
#ifdef _WIN32
  const std::wstring mozkey_input_tip = mozc::win32::ImeUtil::GetInputTip();
  if (mozkey_input_tip.empty()) {
    QMessageBox::critical(
        this, windowTitle(),
        tr("Failed to get %1 InputTip.").arg(GuiUtil::ProductName()));
    return;
  }

  const QMessageBox::StandardButton result = QMessageBox::question(
      this, windowTitle(),
      tr("Set %1 as the Windows default IME?\n\n"
         "The current Windows default IME override will be saved so it can "
         "be restored later.")
          .arg(GuiUtil::ProductName()),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::No);

  if (result != QMessageBox::Yes) {
    return;
  }

  // Validate current-session activation before writing any restore point.
  // This may change the active TSF profile, but not the persistent override.
  if (!mozc::win32::ImeUtil::Activate()) {
    QMessageBox::critical(
        this, windowTitle(),
        tr("Failed to activate %1 in the current session. "
           "No Windows default-input settings were changed.")
            .arg(GuiUtil::ProductName()));
    return;
  }

  // Save the historical restore point and apply/verify the persistent
  // settings in one PowerShell process. Do not call ImeUtil::SetDefault:
  // its native default changes are not covered by our restore point.
  const int persist_exit_code =
      RunPowerShellScript(BuildSafeSetDefaultImeScript(mozkey_input_tip));
  if (persist_exit_code != 0) {
    QMessageBox::critical(
        this, windowTitle(),
        tr("Failed to set %1 as the Windows default IME. "
           "Persistent changes were rolled back where possible. "
           "A restore point may remain; inspect your input settings "
           "before trying again.")
            .arg(GuiUtil::ProductName()));
    return;
  }

  // The default override and language order are already verified. A TSF
  // activation failure now is a session warning, not a persistent failure.
  if (!mozc::win32::ImeUtil::Activate()) {
    QMessageBox::warning(
        this, windowTitle(),
        tr("%1 was saved as the Windows default IME, but the current "
           "session could not be activated. Sign out or restart Windows "
           "for the change to take effect.")
            .arg(GuiUtil::ProductName()));
    return;
  }

  QMessageBox::information(
      this, windowTitle(),
      tr("%1 has been set as the Windows default IME.")
          .arg(GuiUtil::ProductName()));
#endif  // _WIN32
}

void ConfigDialog::RestorePreviousDefaultImeSetting() {
#ifdef _WIN32
  const QMessageBox::StandardButton result = QMessageBox::question(
      this, windowTitle(),
      tr("Restore the previous Windows default IME setting?"),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::No);

  if (result != QMessageBox::Yes) {
    return;
  }

  const int exit_code = RunPowerShellScript(BuildRestoreDefaultImeScript());

  if (exit_code == 0) {
    QMessageBox::information(
        this, windowTitle(),
        tr("The previous Windows default IME setting has been restored."
           "\nThe active input method may require a sign-out or restart to update."));
  } else if (exit_code == 2) {
    QMessageBox::warning(
        this, windowTitle(),
        tr("No previous Windows default IME setting has been saved."));
  } else if (exit_code == 3) {
    QMessageBox::warning(
        this, windowTitle(),
        tr("The previous Windows default IME settings were restored and verified,"
           " but the saved restore point could not be cleared."));
  } else {
    QMessageBox::critical(
        this, windowTitle(),
        tr("Failed to restore the previous Windows default IME setting."
           " The saved restore point has not been intentionally consumed."
           " Some settings may have changed."));
  }
#endif  // _WIN32
}

void ConfigDialog::UpdateDependentControls() {
#ifdef _WIN32
  modeIndicatorThemeComboBox->setEnabled(useModeIndicator->isChecked());
#endif  // _WIN32
  if (use_mode_indicator_on_focus_) {
    use_mode_indicator_on_focus_->setEnabled(useModeIndicator->isChecked());
  }
  UpdateRendererAppearanceControls();
  SelectInputModeSetting(inputModeComboBox->currentIndex());
  SelectLiveConversionSetting(
      static_cast<int>(liveConversionCheckBox->isChecked()));
  SelectAutoConversionSetting(static_cast<int>(useAutoConversion->isChecked()));
  SelectDirectCommitSetting(static_cast<int>(useDirectCommit->isChecked()));
  SelectSuggestionSetting(
      static_cast<int>(historySuggestCheckBox->isChecked() ||
                       dictionarySuggestCheckBox->isChecked() ||
                       realtimeConversionCheckBox->isChecked()));
}

void ConfigDialog::RecordCurrentStateAsApplied() {
  ConvertToProto(&last_applied_config_);

#ifdef _WIN32
  initial_ime_hot_key_disabled_ = IMEHotKeyDisabledCheckBox->isChecked();
#endif  // _WIN32

#ifdef __APPLE__
  initial_startup_enabled_ = startupCheckBox->isChecked();
#endif  // __APPLE__
}

bool ConfigDialog::IsModified() const {
#if defined(_WIN32) || defined(__APPLE__)
  if (typing_sound_modified_ && typing_sound_modified_()) return true;
#endif  // _WIN32 || __APPLE__
  config::Config current_config;
  ConvertToProto(&current_config);

  if (current_config.SerializeAsString() !=
      last_applied_config_.SerializeAsString()) {
    return true;
  }

#ifdef _WIN32
  if (!IsTsfProfileIconCurrent(current_config.windows_ime_icon_style())) {
    return true;
  }

  if (IMEHotKeyDisabledCheckBox->isChecked() !=
      initial_ime_hot_key_disabled_) {
    return true;
  }
#endif  // _WIN32

#ifdef __APPLE__
  if (startupCheckBox->isChecked() != initial_startup_enabled_) {
    return true;
  }
#endif  // __APPLE__

  return false;
}

void ConfigDialog::EnableApplyButton() {
  if (suppress_apply_button_update_) {
    return;
  }

  configDialogButtonBox->button(QDialogButtonBox::Apply)
      ->setEnabled(IsModified());
}

// Catch MouseButtonRelease event to toggle the CheckBoxes
bool ConfigDialog::eventFilter(QObject *obj, QEvent *event) {
  if (event->type() == QEvent::Wheel) {
    QWidget *widget = qobject_cast<QWidget *>(obj);
    if (widget != nullptr && isAncestorOf(widget) &&
        (qobject_cast<QComboBox *>(widget) != nullptr ||
         qobject_cast<QAbstractSpinBox *>(widget) != nullptr)) {
      // QComboBox and QAbstractSpinBox normally consume wheel gestures to
      // change their value.  In a settings dialog this is easy to trigger
      // accidentally while scrolling.  Keep the setting unchanged and, when
      // the control lives in a scroll area, forward the same gesture to that
      // scroll area instead.
      ForwardWheelEventToScrollArea(widget,
                                    static_cast<QWheelEvent *>(event));
      return true;
    }
  }

  if (event->type() == QEvent::MouseButtonRelease) {
    if (obj == incognitoModeMessage) {
      incognitoModeCheckBox->toggle();
    }
  }
  return QObject::eventFilter(obj, event);
}

}  // namespace gui
}  // namespace mozc

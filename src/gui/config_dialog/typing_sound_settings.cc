// Copyright 2026 The Mozkey Authors.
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

#include "gui/config_dialog/typing_sound_settings.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QListView>
#include <QFile>
#include <QFileDialog>
#include <QCheckBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QString>
#include <QTimer>
#include <QVariant>
#include <QVBoxLayout>
#include <algorithm>
#include <cstdint>
#include <string>
#include <memory>

#include "typing_sound/typing_sound.h"

namespace mozc::gui {
namespace {
// A custom view keeps the combo on Qt's widget popup path on macOS, where
// native menu activation alone does not expose every highlighted row.
class PresetComboBox final : public QComboBox {
 public:
  explicit PresetComboBox(QWidget* parent) : QComboBox(parent) {
    popup_ = new QListView(this);
    setView(popup_);
    popup_->setMouseTracking(true);
    popup_->viewport()->setMouseTracking(true);
    popup_->installEventFilter(this);
    popup_->viewport()->installEventFilter(this);
    timer_.setSingleShot(true);
    timer_.setInterval(80);
    connect(&timer_, &QTimer::timeout, this, [this] {
      const int id = pending_id_;
      pending_id_ = 0;
      if (preview_allowed_ && isEnabled() && popup_->isVisible() && id > 0) {
        Play(id);
      }
    });
    connect(this, &QComboBox::highlighted, this,
            [this](int row) { Schedule(row); });
    connect(popup_, &QAbstractItemView::entered, this,
            [this](const QModelIndex& index) { Schedule(index.row()); });
  }

  void CancelPending() {
    timer_.stop();
    pending_id_ = 0;
    highlighted_id_ = 0;
  }
  void SetPreviewAllowed(bool allowed) {
    preview_allowed_ = allowed;
    if (!allowed) CancelPending();
  }
  void PreviewConfirmed(int id) {
    CancelPending();
    // Qt closes the popup before emitting activated(). Retain the last
    // audition across the close, so clicking the same row does not echo it.
    if (last_preview_id_ == id && last_preview_.isValid() &&
        last_preview_.elapsed() < 300) return;
    Play(id);
  }
  void SetPreview(std::function<bool(int)> preview) { preview_ = std::move(preview); }
  void InvalidatePreview() {
    CancelPending();
    last_preview_id_ = 0;
    last_preview_.invalidate();
  }
  void PreviewCurrent() {
    CancelPending();
    Play(currentData().toInt());  // Explicit button always plays again.
  }

  void showPopup() override {
    CancelPending();
    last_preview_id_ = 0;
    last_preview_.invalidate();
    opening_ = true;
    QComboBox::showPopup();
    opening_ = false;
  }
  void hidePopup() override {
    CancelPending();
    QComboBox::hidePopup();
  }

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if ((watched == popup_ && event->type() == QEvent::Hide) ||
        (watched == popup_->viewport() && event->type() == QEvent::Leave)) {
      CancelPending();
    }
    return QComboBox::eventFilter(watched, event);
  }

 private:
  void Schedule(int row) {
    if (opening_ || !preview_allowed_ || !isEnabled() ||
        !popup_->isVisible() || row < 0 || row >= count()) return;
    const int id = itemData(row).toInt();
    if (id <= 0 || id == highlighted_id_) return;
    highlighted_id_ = id;
    pending_id_ = id;
    timer_.start();
  }
  void Play(int id) {
    if (!preview_allowed_ || !isEnabled() || id <= 0) return;
    if (preview_ && preview_(id)) {
      last_preview_id_ = id;
      last_preview_.start();
    }
  }
  std::function<bool(int)> preview_;
  QListView* popup_ = nullptr;
  QTimer timer_;
  QElapsedTimer last_preview_;
  int pending_id_ = 0;
  int highlighted_id_ = 0;
  int last_preview_id_ = 0;
  bool opening_ = false;
  bool preview_allowed_ = false;
};
}  // namespace
// The edit state belongs exclusively to this dialog until Apply or OK.
TypingSoundControls AddTypingSoundControls(QVBoxLayout* layout, QWidget* parent,
                                          std::function<void()> changed) {
  namespace sound = mozc::typing_sound;
  const auto applied = std::make_shared<sound::EditState>(sound::ReadEditState());
  const auto draft = std::make_shared<sound::EditState>(*applied);
  const bool ja = QLocale().language() == QLocale::Japanese;
  const auto label = [ja](const char* japanese, const char* english) {
    return QString::fromUtf8(ja ? japanese : english);
  };
  // Match the existing characterFormHeader / characterFormGroup in the .ui:
  // a plain frame, label + native horizontal line, and indented contents.
  auto* header = new QFrame(parent);
  header->setObjectName(QStringLiteral("typingSoundHeader"));
  header->setFrameShape(QFrame::NoFrame);
  auto* heading = new QHBoxLayout(header);
  heading->setContentsMargins(9, 9, 9, 9);
  heading->setSpacing(6);
  heading->addWidget(new QLabel(label("打鍵音（IME ON時のみ）", "Typing sound (IME on only)"), header));
  auto* line = new QFrame(header);
  line->setFrameShape(QFrame::HLine);
  line->setFrameShadow(QFrame::Sunken);
  line->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);
  heading->addWidget(line);

  auto* group = new QFrame(parent);
  group->setObjectName(QStringLiteral("typingSoundGroup"));
  group->setFrameShape(QFrame::NoFrame);
  auto* form = new QVBoxLayout(group);
  form->setContentsMargins(24, 9, 24, 9);
  form->setSpacing(6);
  auto* enabled = new QCheckBox(label("打鍵音を有効にする", "Enable typing sound"), group);
  enabled->setObjectName(QStringLiteral("typingSoundEnabledCheckBox"));
  form->addWidget(enabled);
  auto* details = new QWidget(group);
  auto* detail_layout = new QVBoxLayout(details);
  detail_layout->setContentsMargins(0, 0, 0, 0);
  detail_layout->setSpacing(6);
  auto* controls = new QHBoxLayout;
  controls->setSpacing(8);
  auto* preset = new PresetComboBox(details);
  preset->SetPreview([draft](int id) { return sound::PreviewDraft(*draft, id); });
  preset->setObjectName(QStringLiteral("typingSoundPresetComboBox"));
  preset->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  auto* volume = new QSpinBox(details);
  volume->setObjectName(QStringLiteral("typingSoundVolumeSpinBox"));
  volume->setRange(0, 100);
  volume->setSuffix(QStringLiteral(" %"));
  volume->setKeyboardTracking(false);
  volume->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  auto* preset_label = new QLabel(label("プリセット", "Preset"), details);
  preset_label->setBuddy(preset);
  auto* volume_label = new QLabel(label("音量", "Volume"), details);
  volume_label->setBuddy(volume);
  controls->addWidget(preset_label);
  controls->addWidget(preset, 1);
  controls->addWidget(volume_label);
  controls->addWidget(volume);
  detail_layout->addLayout(controls);
  auto* preview = new QPushButton(label("試聴", "Preview"), details);
  auto* import_button = new QPushButton(label("音源を登録…", "Import sound…"), details);
  auto* remove = new QPushButton(label("登録を削除", "Remove sound"), details);
  for (auto* button : {preview, import_button, remove}) button->setAutoDefault(false);
  auto* buttons = new QHBoxLayout;
  buttons->setSpacing(8);
  buttons->addWidget(preview);
  buttons->addWidget(import_button);
  buttons->addWidget(remove);
  buttons->addStretch();
  detail_layout->addLayout(buttons);
  form->addWidget(details);
  auto* note = new QLabel(label(
      "音源は最大8個。"
      "16-bit PCM WAV、モノラル／ステレオ、44.1／48 kHz、5〜250 msのみ。",
      "Up to 8 custom sounds. "
      "16-bit PCM WAV, mono/stereo, 44.1/48 kHz, 5–250 ms only."), group);
  note->setWordWrap(true);
  note->setTextFormat(Qt::PlainText);
  form->addWidget(note);

  const auto update_buttons = [=](const sound::Settings& settings) {
    details->setEnabled(settings.enabled);
    preview->setEnabled(settings.volume > 0);
    preset->SetPreviewAllowed(settings.enabled && settings.volume > 0);
    remove->setEnabled(settings.preset >= sound::kFirstCustom);
    import_button->setEnabled(settings.custom_mask != ((uint32_t(1) << sound::kCustomCount) - 1));
  };
  const auto notify_failure = [=](sound::SaveResult result) {
    if (result == sound::SaveResult::kSavedNotificationFailed) {
      QMessageBox::warning(group, label("打鍵音", "Typing sound"),
          label("設定は保存されましたが、変更通知に失敗しました。ABCなどに切り替えてからMozkeyに戻してください。",
                "Settings were saved, but notification failed. Switch to another input source and back to Mozkey."));
    }
  };
  const auto refresh = [=]() {
    preset->CancelPending();
    const QSignalBlocker block_enabled(enabled);
    const QSignalBlocker block_preset(preset);
    const QSignalBlocker block_volume(volume);
    const sound::Settings& settings = draft->settings;
    // Avoid clearing the combo during a user selection signal unless its
    // available sounds actually changed (e.g. import or deletion).
    if (preset->count() == 0 ||
        preset->property("typingSoundCustomMask").toUInt() != settings.custom_mask) {
      preset->clear();
      for (int i = 1; i <= sound::kBuiltinCount; ++i)
        preset->addItem(QString::fromLatin1(sound::PresetName(i)), i);
      for (int slot = 0; slot < sound::kCustomCount; ++slot) {
        if (settings.custom_mask & (uint32_t(1) << slot)) {
          preset->addItem(label("ユーザー音源 %1", "Custom sound %1").arg(slot + 1),
                          sound::kFirstCustom + slot);
        }
      }
      preset->setProperty("typingSoundCustomMask", QVariant::fromValue(settings.custom_mask));
    }
    preset->setCurrentIndex(std::max(0, preset->findData(settings.preset)));
    enabled->setChecked(settings.enabled);
    volume->setValue(settings.volume);
    update_buttons(settings);
  };
  const auto edit = [=](sound::SettingChange change, int value) {
    preset->CancelPending();
    if (!sound::EditSetting(*draft, change, value)) {
      QMessageBox::warning(group, label("打鍵音", "Typing sound"),
                           label("設定を変更できませんでした。初期化してください。", "Could not edit settings. Reset settings to recover."));
      refresh();
      return false;
    }
    if (change != sound::SettingChange::kPreset || !draft->settings.enabled || draft->settings.volume == 0) {
      preset->InvalidatePreview();
      sound::StopPreview();
    }
    refresh();
    changed();
    return true;
  };
  QObject::connect(preset, &QComboBox::activated, group, [=](int row) {
    const int id = preset->itemData(row).toInt();
    if (edit(sound::SettingChange::kPreset, id) &&
        preset->currentData().toInt() == id) {
      preset->PreviewConfirmed(id);
    }
  });
  QObject::connect(volume, QOverload<int>::of(&QSpinBox::valueChanged),
                   group, [=](int value) { edit(sound::SettingChange::kVolume, value); });
  QObject::connect(preview, &QPushButton::clicked, group,
                   [=] { preset->PreviewCurrent(); });
  QObject::connect(enabled, &QCheckBox::toggled, group, [=](bool on) {
    edit(sound::SettingChange::kEnabled, on ? 1 : 0);
  });
  QObject::connect(import_button, &QPushButton::clicked, group, [=] {
    preset->CancelPending();
    const QString path = QFileDialog::getOpenFileName(
        group, label("打鍵音を登録", "Import typing sound"), QString(),
        label("WAV音源 (*.wav *.WAV)", "WAV audio (*.wav *.WAV)"));
    if (path.isEmpty()) return;
    const auto& settings = draft->settings;
    int slot = 0;
    while (slot < sound::kCustomCount && (settings.custom_mask & (uint32_t(1) << slot))) ++slot;
    std::string error;
    // Windows store expects UTF-8 before converting to a native UTF-16 path.
#ifdef _WIN32
    const auto encoded_path = path.toUtf8();
#else
    const auto encoded_path = QFile::encodeName(path);
#endif  // _WIN32
    const bool ok = slot < sound::kCustomCount &&
        sound::ImportDraftSound(*draft, slot, encoded_path.toStdString(), &error);
    if (!ok) {
      QMessageBox::warning(group, label("登録できません", "Cannot import"),
          label("短い非圧縮PCM WAVを選択してください。空き枠と形式も確認してください。",
                "Choose a short uncompressed PCM WAV and check the available slots.") +
          (error.empty() ? QString() : QStringLiteral("\n") + QString::fromStdString(error)));
    }
    sound::StopPreview();
    refresh();
    changed();
  });
  QObject::connect(remove, &QPushButton::clicked, group, [=] {
    preset->CancelPending();
    const int slot = preset->currentData().toInt() - sound::kFirstCustom;
    if (slot < 0 || slot >= sound::kCustomCount) return;
    if (QMessageBox::question(group, label("登録を削除", "Remove sound"),
        label("選択したユーザー音源を削除しますか？", "Remove the selected custom sound?")) != QMessageBox::Yes) return;
    if (!sound::EditRemove(*draft, slot)) {
      QMessageBox::warning(group, label("打鍵音", "Typing sound"),
                           label("削除できませんでした。", "Could not remove sound."));
    }
    sound::StopPreview();
    refresh();
    changed();
  });
  refresh();
  // Keep the existing bottom stretch at the end of the scrollable tab.
  int index = layout->count();
  while (index > 0 && layout->itemAt(index - 1)->spacerItem()) --index;
  layout->insertWidget(index, header);
  layout->insertWidget(index + 1, group);
  QObject::connect(group, &QObject::destroyed, [] { sound::StopPreview(); });
  return {
      [=]() { sound::StopPreview(); edit(sound::SettingChange::kReset, 0); },
      [=]() { return !(*draft == *applied); },
      [=]() {
        if (*draft == *applied) return true;
        preset->CancelPending();
        sound::StopPreview();
        const auto result = sound::SaveEditState(*applied, *draft);
        if (result == sound::SaveResult::kFailed) {
          QMessageBox::warning(group, label("打鍵音", "Typing sound"),
              label("打鍵音の設定を保存できませんでした。他の設定は適用済みです。別の設定画面で変更された場合は開き直してください。",
                    "Typing sound settings could not be saved. Other settings have been applied. Reopen this dialog if settings were changed elsewhere."));
          return false;
        }
        *applied = *draft;
        notify_failure(result);
        return true;
      },
      [=]() { preset->CancelPending(); sound::StopPreview(); *draft = *applied; refresh(); changed(); },
  };
}

}  // namespace mozc::gui

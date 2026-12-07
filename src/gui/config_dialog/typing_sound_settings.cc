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

#include "mac/typing_sound.h"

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
    if (mozc::mac::typing_sound::Preview(id)) {
      last_preview_id_ = id;
      last_preview_.start();
    }
  }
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
// The typing-sound settings are intentionally immediate and independent of
// the conversion configuration's Apply/Cancel transaction.
std::function<void()> AddTypingSoundControls(QVBoxLayout* layout, QWidget* parent) {
  namespace sound = mozc::mac::typing_sound;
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
  heading->addWidget(new QLabel(label("打鍵音", "Typing sound"), header));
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
      "変更は即時保存されます（適用・キャンセルの対象外）。音源は最大8個。"
      "16-bit PCM WAV、モノラル／ステレオ、44.1／48 kHz、5〜250 msのみ。",
      "Changes are saved immediately, independently of Apply/Cancel. Up to 8 custom sounds. "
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
    const sound::Settings settings = sound::ReadSettings();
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
  const auto save = [=](sound::SettingChange change, int value) {
    preset->CancelPending();
    const auto result = sound::ChangeSetting(change, value);
    if (result == sound::SaveResult::kFailed) {
      QMessageBox::warning(group, label("打鍵音", "Typing sound"),
                           label("設定を保存できませんでした。", "Could not save settings."));
    }
    // Reflect the latest snapshot, including changes made by another tool.
    refresh();
    notify_failure(result);
    return result;
  };
  QObject::connect(preset, &QComboBox::activated, group, [=](int row) {
    const int id = preset->itemData(row).toInt();
    if (save(sound::SettingChange::kPreset, id) == sound::SaveResult::kSaved &&
        preset->currentData().toInt() == id) {
      preset->PreviewConfirmed(id);
    }
  });
  QObject::connect(volume, QOverload<int>::of(&QSpinBox::valueChanged),
                   group, [=](int value) { save(sound::SettingChange::kVolume, value); });
  QObject::connect(preview, &QPushButton::clicked, group,
                   [=] { preset->PreviewCurrent(); });
  QObject::connect(enabled, &QCheckBox::toggled, group, [=](bool on) {
    save(sound::SettingChange::kEnabled, on ? 1 : 0);
  });
  QObject::connect(import_button, &QPushButton::clicked, group, [=] {
    preset->CancelPending();
    const QString path = QFileDialog::getOpenFileName(
        group, label("打鍵音を登録", "Import typing sound"), QString(),
        label("WAV音源 (*.wav *.WAV)", "WAV audio (*.wav *.WAV)"));
    if (path.isEmpty()) return;
    const auto settings = sound::ReadSettings();
    int slot = 0;
    while (slot < sound::kCustomCount && (settings.custom_mask & (uint32_t(1) << slot))) ++slot;
    std::string error;
    const auto result = slot == sound::kCustomCount ? sound::SaveResult::kFailed :
        sound::ImportSound(slot, QFile::encodeName(path).toStdString(), &error);
    if (result == sound::SaveResult::kFailed) {
      QMessageBox::warning(group, label("登録できません", "Cannot import"),
          label("短い非圧縮PCM WAVを選択してください。空き枠と形式も確認してください。",
                "Choose a short uncompressed PCM WAV and check the available slots.") +
          (error.empty() ? QString() : QStringLiteral("\n") + QString::fromStdString(error)));
    }
    refresh();
    notify_failure(result);
  });
  QObject::connect(remove, &QPushButton::clicked, group, [=] {
    preset->CancelPending();
    const int slot = preset->currentData().toInt() - sound::kFirstCustom;
    if (slot < 0 || slot >= sound::kCustomCount) return;
    if (QMessageBox::question(group, label("登録を削除", "Remove sound"),
        label("選択したユーザー音源を削除しますか？", "Remove the selected custom sound?")) != QMessageBox::Yes) return;
    const auto result = sound::RemoveSound(slot);
    if (result == sound::SaveResult::kFailed) {
      QMessageBox::warning(group, label("打鍵音", "Typing sound"),
                           label("削除できませんでした。", "Could not remove sound."));
    }
    refresh();
    notify_failure(result);
  });
  refresh();
  // Keep the existing bottom stretch at the end of the scrollable tab.
  int index = layout->count();
  while (index > 0 && layout->itemAt(index - 1)->spacerItem()) --index;
  layout->insertWidget(index, header);
  layout->insertWidget(index + 1, group);
  return [=]() { save(sound::SettingChange::kReset, 0); };
}

}  // namespace mozc::gui

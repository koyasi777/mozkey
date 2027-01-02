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

#ifndef MOZC_GUI_CONFIG_DIALOG_CONFIG_DIALOG_H_
#define MOZC_GUI_CONFIG_DIALOG_CONFIG_DIALOG_H_

#include <QObject>
#include <QByteArray>
#include <QTimer>

class QCheckBox;
class QComboBox;
class QSpinBox;
class QLabel;
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <cstdint>

#include "client/client_interface.h"
#include "gui/config_dialog/ui_config_dialog.h"
#include "protocol/config.pb.h"

namespace mozc {
namespace gui {

class LinuxRubyEditor;

class ConfigDialog : public QDialog, private Ui::ConfigDialog {
  Q_OBJECT;

 public:
  ConfigDialog();

  // Methods defined in the 'slots' section (Qt's extension) will be processed
  // by Qt's moc tool (moc.exe on Windows). Unfortunately, preprocessor macros
  // defined for C/C++ are not automatically passed into the moc tool.
  // For example, you need to call the moc tool with '-D' option as
  // 'moc -DENABLE_FOOBER ...' to make the moc tool aware of the ENABLE_FOOBER
  // macro. http://developer.qt.nokia.com/doc/qt-4.8/moc.html
  // So basically we must not use any #ifdef macro in slot declarations.
  // Otherwise, methods enclosed by "ifdef ENABLE_FOOBER" will be simply ignored
  // by the moc tool and |QObject::connect| against these methods results in
  // failure. See b/5935351 about how we found this issue.
 protected slots:
  virtual void clicked(QAbstractButton *button);
  virtual void ClearNagamochiHistory();
  virtual void ClearUserHistory();
  virtual void ClearUserPrediction();
  virtual void ClearUnusedUserPrediction();
  virtual void EditZenzFeedback();
  virtual void EditUserDictionary();
  virtual void InspectDictionaryCosts();
  virtual void EditKeymap();
  virtual void EditRomanTable();
  virtual void EditEnglishInputExceptions();
  virtual void ResetToDefaults();
  virtual void SelectInputModeSetting(int index);
  virtual void SelectLiveConversionSetting(int state);
  virtual void SelectZenzLiveCorrectionSetting(int state);
  virtual void SelectZenzDeferredPresentationSetting(int state);
  virtual void SelectZenzRightContextSetting(int state);
  virtual void SelectAutoConversionSetting(int state);
  virtual void SelectDirectCommitSetting(int state);
  virtual void SelectSuggestionSetting(int state);
  virtual void SelectPreeditColor();
  virtual void SelectRendererAppearanceColor();
  virtual void SelectRendererShadowDirectionPreset();
  virtual void LoadRendererLightAppearance();
  virtual void LoadRendererDarkAppearance();
  virtual void LoadRendererCandidateAppearance();
  virtual void ResetRendererAppearanceControls();
  virtual void UpdateRendererAppearanceControls();
  virtual void LaunchAdministrationDialog();
  virtual void SetMozkeyAsDefaultIme();
  virtual void RestorePreviousDefaultImeSetting();
  virtual void EnableApplyButton();

 protected:
  bool eventFilter(QObject *obj, QEvent *event) override;

 private:
  void UpdateLiveBackspaceControls();
  bool GetConfig(config::Config *config);
  commands::Output::ConfigUpdateResult SetConfig(
      const config::Config& config, config::Config* committed);
  void ConvertToProto(config::Config *config) const;
  void InitializeRendererAppearanceControls();
  QWidget* CreateConversionStatusEditor(QWidget* parent);
  void ReadConversionStatus(config::Config* config) const;
  void UpdateConversionStatusPreview();
  void InitializeWindowsImeIconStyleControls();
  void ConvertRendererAppearanceFromProto(const config::Config &config);
  void ConvertRendererAppearanceToProto(config::Config *config) const;
  void ConvertFromProto(const config::Config &config);
  bool Update();
  void Reload();
  void UpdateDependentControls();
  void RecordCurrentStateAsApplied();
  bool IsModified() const;

#if defined(_WIN32) || defined(__APPLE__)
  std::function<void()> typing_sound_reset_;
  std::function<bool()> typing_sound_modified_;
  std::function<bool()> typing_sound_apply_;
  std::function<void()> typing_sound_discard_;
#endif  // _WIN32 || __APPLE__
  QWidget* conversion_status_preview_ = nullptr;
  // The settings-only controls are added to the existing Dictionary tab.
  QCheckBox* external_dictionary_enabled_ = nullptr;
  QLabel* external_dictionary_summary_ = nullptr;
  std::vector<config::Config::ExternalDictionarySourceOptions>
      external_dictionary_sources_;
  std::unique_ptr<client::ClientInterface> client_;
  std::string custom_keymap_table_;
  std::string custom_roman_table_;
  std::string roman_table_preset_id_;
  void UpdateZenzFeedbackControls();
  void RefreshLogicalLayoutUi();
  void SelectLogicalLayoutPreset(int index);
  void EditLogicalLayout();
  void RefreshRomanPresetUi();
  void SelectRomanPreset(int index);
  // Only populated by a successful GET_CONFIG or conditional save response.
  // Never modified by editors, defaults, or UI conversion.
  std::optional<config::Config> server_config_snapshot_;
  // Editable base, including fields not represented by GUI controls.
  config::Config base_config_;
  config::Config last_applied_config_;
  bool initial_ime_hot_key_disabled_;
  bool initial_startup_enabled_;
  bool suppress_apply_button_update_;
  int initial_preedit_method_;
  bool initial_use_keyboard_to_change_preedit_method_;
  bool initial_use_mode_indicator_;
  bool initial_use_mode_indicator_on_focus_ = true;
  QCheckBox* use_mode_indicator_on_focus_ = nullptr;
  QCheckBox* linux_session_feedback_ = nullptr;
  QCheckBox* linux_profile_feedback_ = nullptr;
  QCheckBox* linux_focused_reading_ = nullptr;
  LinuxRubyEditor* linux_reading_editor_ = nullptr;
  QCheckBox* linux_usage_preview_ = nullptr;
  QCheckBox* linux_candidate_groups_ = nullptr;
  QComboBox* linux_preedit_placement_ = nullptr;
  QCheckBox* linux_disable_reconversion_keys_ = nullptr;
  QLabel* linux_reconversion_bindings_ = nullptr;
  void UpdateLinuxReconversionBindings();
  QComboBox* linux_kana_layout_ = nullptr;
  QCheckBox* linux_romaji_key_ = nullptr;
  QComboBox* linux_candidate_menu_ = nullptr;
  QComboBox* linux_candidate_paging_ = nullptr;
  QSpinBox* linux_candidate_margin_ = nullptr;
  int initial_windows_ime_icon_style_;

  bool initial_use_custom_preedit_text_color_;
  uint32_t initial_preedit_text_color_;
  bool initial_use_custom_preedit_background_color_;
  uint32_t initial_preedit_background_color_;
  bool initial_use_custom_preedit_underline_color_;
  uint32_t initial_preedit_underline_color_;

  bool initial_use_custom_preedit_target_text_color_;
  uint32_t initial_preedit_target_text_color_;
  bool initial_use_custom_preedit_target_background_color_;
  uint32_t initial_preedit_target_background_color_;
  bool initial_use_custom_preedit_target_underline_color_;
  uint32_t initial_preedit_target_underline_color_;

  bool initial_use_custom_zenz_live_correction_text_color_;
  uint32_t initial_zenz_live_correction_text_color_;
  bool initial_use_custom_zenz_live_correction_background_color_;
  uint32_t initial_zenz_live_correction_background_color_;
  bool initial_use_custom_zenz_live_correction_underline_color_;
  uint32_t initial_zenz_live_correction_underline_color_;

  std::map<QString, config::Config::SessionKeymap>
      keymapname_sessionkeymap_map_;
};

}  // namespace gui
}  // namespace mozc
#endif  // MOZC_GUI_CONFIG_DIALOG_CONFIG_DIALOG_H_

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

// Handler of mozc configuration.
#include "config/config_handler.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <set>
#include <istream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/thread_annotations.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "absl/time/time.h"
#include "base/clock.h"
#include "base/config_file_stream.h"
#include "base/file_util.h"
#include "base/hash.h"
#include "base/port.h"
#include "base/strings/assign.h"
#include "base/system_util.h"
#include "base/thread.h"
#include "base/version.h"
#include "config/roman_table_presets.h"
#include "base/vlog.h"
#include "config/english_source_config.h"
#include "config/local_lexicon_config.h"
#include "google/protobuf/unknown_field_set.h"
#include "protocol/config.pb.h"

#ifdef _WIN32
#include "base/win32/wide_char.h"
#include "base/win32/win_sandbox.h"
#endif  // _WIN32

namespace mozc {
namespace config {
namespace {

// Development profiles through Phase 16 encoded the two ID lists at the
// numbers now used for Backspace booleans. Only strings have the old meaning.
// Run at the profile boundary, never on an IPC request or an input event.
void RestoreLegacyLexiconIds(Config* config) {
  // 0 and 1 were also persisted as a retired boolean. Neither is a valid
  // delay (100..10000 ms). Leave every valid main preference untouched.
  if (config->has_live_backspace_delay_msec() &&
      config->live_backspace_delay_msec() <= 1) {
    config->clear_live_backspace_delay_msec();
  }
  const auto& fields = config->unknown_fields();
  const auto legacy = [](const google::protobuf::UnknownField& field) {
    return (field.number() == 1450 || field.number() == 1451) &&
           field.type() == google::protobuf::UnknownField::TYPE_LENGTH_DELIMITED;
  };
  const bool current = config->local_lexicon_ids_size() != 0 ||
                       config->disabled_local_lexicon_ids_size() != 0;
  Config recovered;
  int count = 0;
  for (int i = 0; i < fields.field_count(); ++i) {
    const auto& field = fields.field(i);
    if (!legacy(field)) continue;
    ++count;
    if (current) continue;
    if (count > kMaxLocalLexicons || !ValidLocalLexiconId(field.length_delimited()))
      return;  // Keep the entire malformed record opaque, never a partial list.
    if (field.number() == 1450) {
      recovered.add_local_lexicon_ids(std::string(field.length_delimited()));
    } else {
      recovered.add_disabled_local_lexicon_ids(std::string(field.length_delimited()));
    }
  }
  if (!count) return;
  if (!current) {
    recovered.mutable_local_lexicon_defaults()->CopyFrom(
        config->local_lexicon_defaults());
    if (!ValidLocalLexicons(recovered)) return;
    CopyLocalLexicons(recovered, config);
  }
  // A subsequent save must not resurrect removed registrations. Preserve
  // every other unknown tag and avoid writing anything just to migrate IDs.
  auto* unknown = config->mutable_unknown_fields();
  for (int i = unknown->field_count() - 1; i >= 0; --i) {
    if (legacy(unknown->field(i))) unknown->DeleteSubrange(i, 1);
  }
}


constexpr absl::string_view kFileNamePrefix = "user://config";

constexpr uint32_t kMozkeyDefaultDirectCommitKey =
    Config::DIRECT_COMMIT_KUTEN |
    Config::DIRECT_COMMIT_TOUTEN |
    Config::DIRECT_COMMIT_QUESTION_MARK |
    Config::DIRECT_COMMIT_EXCLAMATION_MARK |
    Config::DIRECT_COMMIT_OPEN_BRACKET |
    Config::DIRECT_COMMIT_CLOSE_BRACKET;

constexpr absl::string_view kCandidateHideConversionRow =
    "Conversion\tCtrl Delete\tDeleteSelectedCandidate";

bool MaybeMigrateCandidateHideCustomKeymap(Config* config) {
  if (config->session_keymap() != Config::CUSTOM ||
      config->custom_keymap_table().empty()) {
    return false;
  }

  bool has_conversion_delete_selected_candidate = false;
  bool conversion_ctrl_delete_is_occupied = false;

  for (absl::string_view line :
       absl::StrSplit(config->custom_keymap_table(), '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.front() == '#') {
      continue;
    }

    const std::vector<absl::string_view> columns =
        absl::StrSplit(line, '\t');
    if (columns.size() != 3) {
      continue;
    }

    const absl::string_view state = absl::StripAsciiWhitespace(columns[0]);
    const absl::string_view key = absl::StripAsciiWhitespace(columns[1]);
    const absl::string_view command_sequence =
        absl::StripAsciiWhitespace(columns[2]);

    if (state != "Conversion") {
      continue;
    }

    if (key == "Ctrl Delete") {
      conversion_ctrl_delete_is_occupied = true;
    }

    for (absl::string_view command :
         absl::StrSplit(command_sequence, '|', absl::SkipEmpty())) {
      if (absl::StripAsciiWhitespace(command) ==
          "DeleteSelectedCandidate") {
        has_conversion_delete_selected_candidate = true;
        break;
      }
    }
  }

  if (has_conversion_delete_selected_candidate ||
      conversion_ctrl_delete_is_occupied) {
    return false;
  }

  std::string table = config->custom_keymap_table();
  if (!table.empty() && table.back() != '\n') {
    table.push_back('\n');
  }
  table.append(kCandidateHideConversionRow.data(),
               kCandidateHideConversionRow.size());
  table.push_back('\n');
  config->set_custom_keymap_table(std::move(table));
  return true;
}

// Persist an explicit Zenz Space action only for CUSTOM tables which still
// use the original single-step Conversion Space behavior. Never overwrite
// a user's Zenz-specific binding or reinterpret a customized Space key.
constexpr absl::string_view kZenzRevertSpaceRow =
    "ZenzConversion\tSpace\tRevertZenzToMozc";

bool MaybeMigrateZenzRevertCustomKeymap(Config* config) {
  if (config->session_keymap() != Config::CUSTOM ||
      config->custom_keymap_table().empty()) {
    return false;
  }

  int conversion_space_rows = 0;
  bool conversion_space_is_convert_next = false;
  for (absl::string_view line :
       absl::StrSplit(config->custom_keymap_table(), '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.front() == '#') {
      continue;
    }
    const std::vector<absl::string_view> columns =
        absl::StrSplit(line, '\t');
    if (columns.size() != 3) {
      continue;
    }
    const absl::string_view state = absl::StripAsciiWhitespace(columns[0]);
    const absl::string_view key = absl::StripAsciiWhitespace(columns[1]);
    const absl::string_view value = absl::StripAsciiWhitespace(columns[2]);
    // An existing Zenz-specific Space binding is owned by the user.
    if (state == "ZenzConversion" && key == "Space") {
      return false;
    }
    if (state == "Conversion" && key == "Space") {
      ++conversion_space_rows;
      conversion_space_is_convert_next = (value == "ConvertNext");
    }
  }
  // No Space rule, duplicate Space rules, or a customized macro: do not alter.
  if (conversion_space_rows != 1 || !conversion_space_is_convert_next) {
    return false;
  }
  std::string table = config->custom_keymap_table();
  if (!table.empty() && table.back() != '\n') {
    table.push_back('\n');
  }
  table.append(kZenzRevertSpaceRow.data(), kZenzRevertSpaceRow.size());
  table.push_back('\n');
  config->set_custom_keymap_table(std::move(table));
  return true;
}

constexpr absl::string_view kZenzBlockCtrlDeleteRow =
    "ZenzConversion\tCtrl Delete\tBlockVisibleZenzCorrection";

bool MaybeMigrateZenzBlockCustomKeymap(Config* config) {
  if (config->session_keymap() != Config::CUSTOM ||
      config->custom_keymap_table().empty()) {
    return false;
  }

  int conversion_ctrl_delete_rows = 0;
  bool base_is_default_delete = false;
  for (absl::string_view line :
       absl::StrSplit(config->custom_keymap_table(), '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.front() == '#') continue;
    const std::vector<absl::string_view> columns = absl::StrSplit(line, '\t');
    if (columns.size() != 3) continue;
    const absl::string_view state = absl::StripAsciiWhitespace(columns[0]);
    const absl::string_view key = absl::StripAsciiWhitespace(columns[1]);
    const absl::string_view action = absl::StripAsciiWhitespace(columns[2]);
    // The generic Ctrl Delete key overlaps side-specific and Caps-qualified
    // bindings. A ZenzConversion rule also shadows LiveConversion fallback.
    // Never inject a generic binding if the user has any specialized Delete
    // assignment. The user can explicitly bind the new command in the editor.
    if ((state == "ZenzConversion" || state == "LiveConversion") &&
        key.find("Delete") != absl::string_view::npos) {
      return false;
    }
    if (state == "Conversion" && key == "Ctrl Delete") {
      ++conversion_ctrl_delete_rows;
      base_is_default_delete = action == "DeleteSelectedCandidate";
    }
  }
  if (conversion_ctrl_delete_rows != 1 || !base_is_default_delete) {
    return false;
  }

  std::string table = config->custom_keymap_table();
  if (!table.empty() && table.back() != '\n') table.push_back('\n');
  table.append(kZenzBlockCtrlDeleteRow.data(), kZenzBlockCtrlDeleteRow.size());
  table.push_back('\n');
  config->set_custom_keymap_table(std::move(table));
  return true;
}

// Preserve physical-Backspace editing when a legacy CUSTOM map inherits
// Conversion+Backspace=Cancel in live mode. Manual Zenz must instead inherit
// ordinary Conversion+Backspace; never create a ZenzConversion override.
// Preserve any explicit user specialized binding.
bool MaybeMigrateLiveBackspaceCustomKeymap(Config* config) {
  if (config->session_keymap() != Config::CUSTOM ||
      config->custom_keymap_table().empty()) {
    return false;
  }

  int conversion_backspace_rows = 0;
  bool is_single_cancel = false;
  bool has_live_backspace = false;
  for (absl::string_view line :
       absl::StrSplit(config->custom_keymap_table(), '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.front() == '#') continue;
    const std::vector<absl::string_view> columns = absl::StrSplit(line, '\t');
    if (columns.size() != 3) continue;
    const absl::string_view state = absl::StripAsciiWhitespace(columns[0]);
    const absl::string_view key = absl::StripAsciiWhitespace(columns[1]);
    const absl::string_view value = absl::StripAsciiWhitespace(columns[2]);
    if (key != "Backspace") continue;
    if (state == "Conversion") {
      ++conversion_backspace_rows;
      is_single_cancel = (value == "Cancel");
    } else if (state == "LiveConversion") {
      has_live_backspace = true;
    }
  }
  if (conversion_backspace_rows != 1 || !is_single_cancel ||
      has_live_backspace) {
    return false;
  }

  std::string table = config->custom_keymap_table();
  if (!table.empty() && table.back() != '\n') table.push_back('\n');
  table.append("LiveConversion\tBackspace\tBackspace\n");
  config->set_custom_keymap_table(std::move(table));
  return true;
}

// Run all migrations even when an earlier one changes the table.
bool MaybeMigrateMozkeyCustomKeymap(Config* config) {
  bool changed = MaybeMigrateCandidateHideCustomKeymap(config);
  if (MaybeMigrateZenzRevertCustomKeymap(config)) {
    changed = true;
  }
  if (MaybeMigrateZenzBlockCustomKeymap(config)) {
    changed = true;
  }
  if (MaybeMigrateLiveBackspaceCustomKeymap(config)) {
    changed = true;
  }
  return changed;
}

// Reconcile only untouched system-managed rows. Custom rows always win.
// This is deterministic and idempotent; the catalog is embedded and offline.
void SyncEnglishPresetCatalog(Config* config) {
  if (!config->auto_update_english_presets()) return;
  using Entry = Config::EnglishInputException;
  const auto& catalog = ConfigHandler::RecommendedEnglishInputExceptions();
  std::map<std::string, const Entry*> official;
  for (const auto& item : catalog) {
    official.emplace(item.system_preset_id(), &item);
  }
  const std::set<std::string> suppressed(
      config->suppressed_english_preset_ids().begin(),
      config->suppressed_english_preset_ids().end());
  // An input tombstone also covers words added in a later catalog.
  // Do not resurrect them if an external source is subsequently removed.
  if (config->suppressed_english_inputs_size() > kMaxEnglishSuppressions) return;
  std::set<std::string> custom_inputs(config->suppressed_english_inputs().begin(),
                                      config->suppressed_english_inputs().end());
  for (const auto& rule : config->english_input_exceptions()) {
    if (rule.system_preset_id().empty()) custom_inputs.insert(rule.input());
  }
  auto* entries = config->mutable_english_input_exceptions();
  std::set<std::string> present;
  for (int i = entries->size() - 1; i >= 0; --i) {
    Entry* entry = entries->Mutable(i);
    const std::string id = entry->system_preset_id();
    if (id.empty()) continue;
    const auto it = official.find(id);
    if (it == official.end() || suppressed.count(id) != 0 ||
        custom_inputs.count(it->second->input()) != 0 ||
        !present.insert(id).second) {
      entries->DeleteSubrange(i, 1);
      continue;
    }
    // A managed row follows the packaged catalog's spelling and behavior.
    // User edits are converted to custom rows in the UI before being saved.
    *entry = *it->second;
  }
  for (const auto& preset : catalog) {
    if (entries->size() >= 4096) break;
    const std::string& id = preset.system_preset_id();
    if (present.count(id) != 0 || suppressed.count(id) != 0 ||
        custom_inputs.count(preset.input()) != 0) continue;
    *entries->Add() = preset;
  }
}

// Only startup without a valid profile and an explicit reset opt out of
// promotion. An old config without field 1073 keeps the original reuse policy,
// even if it predates all feedback settings.
void SetFreshFeedbackDefaults(Config* config) {
  if constexpr (port::IsWindows() || port::IsMacos() || port::IsLinux()) {
    config->set_use_zenz_feedback_promotion(false);
  }
}

// Shared by normalization and the user-facing product-default accessor.
void ApplyMozkeyProductDefaults(Config* config) {
  if (!config->has_use_live_conversion()) {
    config->set_use_live_conversion(true);
  }
  if (!config->has_use_live_backspace_reading()) {
    config->set_use_live_backspace_reading(true);
  }
  if (!config->has_resume_live_conversion_after_backspace()) {
    config->set_resume_live_conversion_after_backspace(true);
  }
  if (!config->has_show_candidate_window_on_initial_conversion()) {
    config->set_show_candidate_window_on_initial_conversion(true);
  }
  if (!config->has_use_direct_commit()) {
    config->set_use_direct_commit(false);
  }
  if (!config->has_direct_commit_key()) {
    config->set_direct_commit_key(kMozkeyDefaultDirectCommitKey);
  }
#ifdef MOZKEY_MITSUME_DEFAULT_ON
  if (!config->has_use_mitsume_unified_ranking()) {
    config->set_use_mitsume_unified_ranking(true);
  }
#ifdef MOZKEY_MITSUME_DEFAULT_MEDIUM
  // Only the product supplies a default. An explicit Nano is enum value 0.
  if (!config->has_mitsume_model()) {
    config->set_mitsume_model(Config::MITSUME_MEDIUM);
  }
#endif  // MOZKEY_MITSUME_DEFAULT_MEDIUM
#endif  // MOZKEY_MITSUME_DEFAULT_ON
  if (!config->has_use_zenz_live_correction()) {
    config->set_use_zenz_live_correction(true);
  }
  if (!config->has_use_zenz_strict_reading_preservation()) {
    config->set_use_zenz_strict_reading_preservation(false);
  }
  if (!config->has_allow_zenz_emoji_changes()) {
    config->set_allow_zenz_emoji_changes(false);
  }
  if (!config->has_use_zenz_feedback_learning()) {
    config->set_use_zenz_feedback_learning(true);
  }
  // Inherit the original combined preference independently for each field.
  // Respect explicitly saved new values, even when they disagree with 1011.
  // A missing legacy preference has just received the Mozkey ON default.
  const bool legacy_zenz_feedback_learning =
      config->use_zenz_feedback_learning();
  if (!config->has_use_zenz_feedback_recording()) {
    config->set_use_zenz_feedback_recording(legacy_zenz_feedback_learning);
  }
  if (!config->has_use_zenz_feedback_reuse()) {
    config->set_use_zenz_feedback_reuse(legacy_zenz_feedback_learning);
  }
  if (!config->has_use_zenz_mozc_history_learning()) {
    config->set_use_zenz_mozc_history_learning(legacy_zenz_feedback_learning);
  }
  if (!config->has_use_zenz_feedback_min_key_length()) {
    config->set_use_zenz_feedback_min_key_length(true);
  }
  if (!config->has_zenz_feedback_min_key_length()) {
    config->set_zenz_feedback_min_key_length(7);
  }
  if (!config->has_use_zenz_auto_block_rejected_correction()) {
    config->set_use_zenz_auto_block_rejected_correction(true);
  }
  if (!config->has_use_zenz_live_correction_right_context()) {
    config->set_use_zenz_live_correction_right_context(true);
  }
  if (!config->has_use_realtime_conversion()) {
    config->set_use_realtime_conversion(false);
  }

#ifdef _WIN32
  // Pending-Roman presentation is a Windows TSF feature. Keep it disabled
  // by default so users opt in explicitly. Presence checks still preserve any
  // stored user choice, including an older explicit ON value.
  if (!config->has_dim_pending_roman_input()) {
    config->set_dim_pending_roman_input(false);
  }
  if (!config->has_pending_roman_dimness_percent()) {
    config->set_pending_roman_dimness_percent(85);
  }

  // Default Windows TSF preedit underlines for Mozkey. Presence checks are
  // deliberate: older/fresh profiles get the product defaults, while any
  // explicitly stored user choice (including OFF or a custom color) is kept.
  if (!config->has_use_custom_preedit_underline_color()) {
    config->set_use_custom_preedit_underline_color(true);
  }
  if (!config->has_preedit_underline_color()) {
    config->set_preedit_underline_color(0x30dcc8);
  }
  if (!config->has_use_custom_preedit_target_underline_color()) {
    config->set_use_custom_preedit_target_underline_color(true);
  }
  if (!config->has_preedit_target_underline_color()) {
    config->set_preedit_target_underline_color(0xc1a5ab);
  }
#endif  // _WIN32
  if (!config->has_enable_english_input_exceptions()) {
    config->set_enable_english_input_exceptions(true);
  }
  if (!config->has_auto_update_english_presets()) {
    config->set_auto_update_english_presets(true);
  }
  SyncEnglishPresetCatalog(config);
}

void AddCharacterFormRule(const absl::string_view group,
                          const Config::CharacterForm preedit_form,
                          const Config::CharacterForm conversion_form,
                          Config* config) {
  Config::CharacterFormRule* rule = config->add_character_form_rules();
  rule->set_group(group);
  rule->set_preedit_character_form(preedit_form);
  rule->set_conversion_character_form(conversion_form);
}

bool GetPlatformSpecificDefaultEmojiSetting() {
  // Disable Unicode emoji conversion by default on specific platforms.
  bool use_emoji_conversion_default = true;
  if constexpr (port::IsAndroid()) {
    use_emoji_conversion_default = false;
  }
  return use_emoji_conversion_default;
}

Config CreateDefaultConfig() {
  Config config;
  config.set_session_keymap(ConfigHandler::GetDefaultKeyMap());

  constexpr Config::CharacterForm kFullWidth = Config::FULL_WIDTH;
  constexpr Config::CharacterForm kLastForm = Config::LAST_FORM;
  // "ア"
  AddCharacterFormRule("ア", kFullWidth, kFullWidth, &config);
  AddCharacterFormRule("A", kFullWidth, kLastForm, &config);
  AddCharacterFormRule("0", kLastForm, kLastForm, &config);
  AddCharacterFormRule("(){}[]", kFullWidth, kLastForm, &config);
  AddCharacterFormRule(".,", kFullWidth, kLastForm, &config);
  // "。、",
  AddCharacterFormRule("。、", kFullWidth, kFullWidth, &config);
  // "・「」"
  AddCharacterFormRule("・「」", kFullWidth, kFullWidth, &config);
  AddCharacterFormRule("\"'", kFullWidth, kLastForm, &config);
  AddCharacterFormRule(":;", kFullWidth, kLastForm, &config);
  AddCharacterFormRule("#%&@$^_|`\\", kFullWidth, kLastForm, &config);
  AddCharacterFormRule("~", kFullWidth, kLastForm, &config);
  AddCharacterFormRule("<>=+-/*", kFullWidth, kLastForm, &config);
  AddCharacterFormRule("?!", kFullWidth, kLastForm, &config);

  if (GetPlatformSpecificDefaultEmojiSetting()) {
    config.set_use_emoji_conversion(true);
  }

  return config;
}

void SetMetaData(Config* config) {
  GeneralConfig* general_config = config->mutable_general_config();
  general_config->set_config_version(kConfigVersion);
  general_config->set_last_modified_time(
      absl::ToUnixSeconds(Clock::GetAbslTime()));
  general_config->set_last_modified_product_version(Version::GetMozcVersion());
  general_config->set_platform(SystemUtil::GetOSVersionString());
}

// These fields are assigned by SetMetaData, not by the user. Keep all other
// GeneralConfig fields (including unknown fields) intact.
void ClearGeneratedMetadata(Config* config) {
  if (!config->has_general_config()) return;
  auto* general = config->mutable_general_config();
  general->clear_config_version();
  general->clear_last_modified_time();
  general->clear_last_modified_product_version();
  general->clear_platform();
  if (general->ByteSizeLong() == 0) {
    config->clear_general_config();
  }
}

// Development profiles with both scopes set were previously inert. Do
// not turn such a conflict into profile persistence when moving the session
// flag. Preserve field 1460 itself for Shift-ASCII, known or unknown.
void NormalizeLegacyFeedbackScope(Config* config) {
  if (config->has_use_linux_session_feedback() ||
      !config->use_linux_profile_feedback()) {
    return;
  }
  constexpr int kAmbiguousField = 1460;
  const auto* field = Config::descriptor()->FindFieldByNumber(kAmbiguousField);
  bool ambiguous =
      field != nullptr && !field->is_repeated() &&
      field->cpp_type() == google::protobuf::FieldDescriptor::CPPTYPE_BOOL &&
      config->GetReflection()->GetBool(*config, field);
  const auto& fields = config->unknown_fields();
  for (int i = 0; i < fields.field_count(); ++i) {
    const auto& unknown = fields.field(i);
    if (unknown.number() == kAmbiguousField &&
        unknown.type() == google::protobuf::UnknownField::TYPE_VARINT &&
        unknown.varint() != 0) {
      ambiguous = true;
    }
  }
  if (ambiguous) {
    config->clear_use_linux_profile_feedback();
    config->set_use_linux_session_feedback(false);
  }
}

void NormalizeConfig(Config* config) {
  NormalizeLegacyFeedbackScope(config);
#ifdef NDEBUG
  // Delete the optional field from the config.
  config->clear_verbose_level();
  // Fall back if the default value is not the expected value.
  if (config->verbose_level() != 0) {
    config->set_verbose_level(0);
  }
#endif  // NDEBUG

  mozc::internal::SetConfigVLogLevel(config->verbose_level());

  // Initialize platform specific configuration.
  if (config->session_keymap() == Config::NONE) {
    config->set_session_keymap(ConfigHandler::GetDefaultKeyMap());
  }

  if (GetPlatformSpecificDefaultEmojiSetting() &&
      !config->has_use_emoji_conversion()) {
    config->set_use_emoji_conversion(true);
  }

  ApplyMozkeyProductDefaults(config);

  // Punctuation-triggered conversion is an alternative to automatic live
  // conversion. Prefer the explicit punctuation mode in legacy conflicts,
  // including configs whose live-conversion field was absent.
  if (config->use_auto_conversion()) {
    config->set_use_live_conversion(false);
  }

  // Follows bundled preset revisions only while the saved snapshot is intact.
  NormalizeRomanTablePreset(config);
}

class ConfigHandlerImpl final {
 public:
  ConfigHandlerImpl()
      :  // <user_profile>/config1.db
        filename_(absl::StrFormat("%s%d.db", kFileNamePrefix, kConfigVersion)),
        default_config_(std::make_shared<Config>(CreateDefaultConfig())) {
    Reload();
  }

  std::shared_ptr<const Config> GetSharedConfig() const;
  std::shared_ptr<const Config> GetSharedDefaultConfig() const;

  bool SetConfig(Config config);
  ConfigHandler::UpdateResult CompareAndSetConfig(
      const Config& expected, Config config, Config* committed);
  void Reload();

  void SetConfigFileName(absl::string_view filename)
      ABSL_LOCKS_EXCLUDED(mutex_);

  std::string GetConfigFileName() const ABSL_LOCKS_EXCLUDED(mutex_);

 private:
  void SetConfigInternal(std::shared_ptr<Config> config);
  bool SetConfigLocked(Config config, bool require_persistence)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  void ReloadLocked() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);

  std::string filename_ ABSL_GUARDED_BY(mutex_);
  std::atomic<uint64_t> config_hash_ = 0;   // hash of final config.
  std::atomic<uint64_t> content_hash_ = 0;  // hash w/o metadata.
  AtomicSharedPtr<Config> config_;
  std::shared_ptr<const Config> default_config_;
  mutable absl::Mutex mutex_;
};

ConfigHandlerImpl* GetConfigHandlerImpl() {
  static absl::NoDestructor<ConfigHandlerImpl> impl;
  return impl.get();
}

std::shared_ptr<const Config> ConfigHandlerImpl::GetSharedConfig() const {
  // TODO(all): use std::atomic<std::shared_ptr<T>> once it is fully supported.
  return config_.load();
}

std::shared_ptr<const Config> ConfigHandlerImpl::GetSharedDefaultConfig()
    const {
  return default_config_;
}

// update internal data
void ConfigHandlerImpl::SetConfigInternal(std::shared_ptr<Config> config) {
  config_.store(std::move(config));
}

bool ConfigHandlerImpl::SetConfig(Config config) {
  absl::WriterMutexLock lock(mutex_);
  return SetConfigLocked(std::move(config), /*require_persistence=*/false);
}

ConfigHandler::UpdateResult ConfigHandlerImpl::CompareAndSetConfig(
    const Config& expected, Config config, Config* committed) {
  if (committed == nullptr) {
    return ConfigHandler::UpdateResult::kFailure;
  }
  absl::WriterMutexLock lock(mutex_);
  if (GetSharedConfig()->SerializeAsString() != expected.SerializeAsString()) {
    return ConfigHandler::UpdateResult::kConflict;
  }
  if (!SetConfigLocked(std::move(config), /*require_persistence=*/true)) {
    return ConfigHandler::UpdateResult::kFailure;
  }
  *committed = *GetSharedConfig();
  return ConfigHandler::UpdateResult::kSuccess;
}

bool ConfigHandlerImpl::SetConfigLocked(Config config,
                                        bool require_persistence) {
  if (!ValidEnglishSources(config)) return false;
  MaybeMigrateMozkeyCustomKeymap(&config);

  const uint64_t config_hash = CityFingerprint(config.SerializeAsString());

  // If the wire format of config is identical to the one of the previously
  // stored config, skip updating.
  if (config_hash_ == config_hash) {
    return true;
  }

  auto output_config = std::make_shared<Config>(std::move(config));

  // Fix config because `config` may be broken.
  NormalizeConfig(output_config.get());

  // Compare the same metadata-free representation after every normalization,
  // including the first save from a profile without server metadata.
  ClearGeneratedMetadata(output_config.get());
  const uint64_t content_hash =
      CityFingerprint(output_config->SerializeAsString());
  if (content_hash_ == content_hash) {
    return true;
  }

  SetMetaData(output_config.get());
  const std::string serialized = output_config->SerializeAsString();
  const std::string& filename = filename_;

  MOZC_VLOG(1) << "Setting new config: " << filename;
  if (!ConfigFileStream::AtomicUpdate(filename, serialized)) {
    LOG(ERROR) << "Failed to persist config";
    if (require_persistence) {
      // NormalizeConfig also changes the process-local logging level.
      mozc::internal::SetConfigVLogLevel(GetSharedConfig()->verbose_level());
    } else {
      // Preserve the legacy runtime behavior, including incognito commands.
      // The published config is not persisted; a subsequent save must retry.
      config_hash_ = 0;
      content_hash_ = 0;
      SetConfigInternal(std::move(output_config));
    }
    return false;
  }
  content_hash_ = content_hash;
  config_hash_ = CityFingerprint(serialized);

#ifdef _WIN32
  ConfigFileStream::FixupFilePermission(filename);
#endif  // _WIN32

#ifdef DEBUG
  const std::string debug_content = absl::StrCat(
      "# This is a text-based config file for debugging.\n"
      "# Nothing happens when you edit this file manually.\n",
      *output_config);
  ConfigFileStream::AtomicUpdate(absl::StrCat(filename, ".txt"), debug_content);
#endif  // DEBUG

  SetConfigInternal(output_config);
  return true;
}

// Reload from file
void ConfigHandlerImpl::Reload() {
  absl::WriterMutexLock lock(mutex_);
  ReloadLocked();
}

void ConfigHandlerImpl::ReloadLocked() {
  const std::string& filename = filename_;

  MOZC_VLOG(1) << "Reloading config file: " << filename;
  std::unique_ptr<std::istream> is(ConfigFileStream::OpenReadBinary(filename));
  auto input_config = std::make_shared<Config>();
  bool loaded_from_file = false;

  if (is == nullptr) {
    // Do not treat a read error as a new profile. Recovery must not enable
    // history for an existing, inaccessible or corrupt configuration.
    if constexpr (port::IsWindows() || port::IsMacos()) {
      const std::string path = ConfigFileStream::GetFileName(filename);
      if (!path.empty() && absl::IsNotFound(FileUtil::FileExists(path))) {
        input_config->set_use_nagamochi_history(true);
      }
    }
    LOG(ERROR) << filename << " could not be opened";
  } else if (!input_config->ParseFromIstream(is.get())) {
    LOG(ERROR) << filename << " is broken";
    input_config->Clear();  // revert to default setting
  } else {
    loaded_from_file = true;
  }

  // Close the input stream before AtomicUpdate() replaces the same file.
  // Windows can reject the atomic rename while the old config file is open.
  is.reset();
  if (loaded_from_file) RestoreLegacyLexiconIds(input_config.get());

  // Persist only the CUSTOM-keymap migration before normalization so
  // unrelated product defaults remain represented by field absence.
  if (MaybeMigrateMozkeyCustomKeymap(input_config.get())) {
    SetMetaData(input_config.get());
    if (!ConfigFileStream::AtomicUpdate(filename,
                                        input_config->SerializeAsString())) {
      LOG(ERROR) << "Failed to persist CUSTOM keymap migration: " << filename;
    } else {
#ifdef _WIN32
      ConfigFileStream::FixupFilePermission(filename);
#endif  // _WIN32
    }
  }

  if (!loaded_from_file) {
    SetFreshFeedbackDefaults(input_config.get());
  }
  NormalizeConfig(input_config.get());

  // Keep SetConfig()'s deduplication fingerprints synchronized with the config
  // installed by Reload().  Otherwise an identical value from a previous
  // config file (or before an external reload) can suppress a necessary write.
  // A missing or broken file has no persisted config to deduplicate against.
  if (loaded_from_file) {
    config_hash_ = CityFingerprint(input_config->SerializeAsString());
    Config without_metadata = *input_config;
    ClearGeneratedMetadata(&without_metadata);
    content_hash_ = CityFingerprint(without_metadata.SerializeAsString());
  } else {
    config_hash_ = 0;
    content_hash_ = 0;
  }

  SetConfigInternal(input_config);
}

void ConfigHandlerImpl::SetConfigFileName(const absl::string_view filename) {
  absl::WriterMutexLock lock(mutex_);
  MOZC_VLOG(1) << "set new config file name: " << filename;
  strings::Assign(filename_, filename);
  ReloadLocked();
}

std::string ConfigHandlerImpl::GetConfigFileName() const {
  absl::ReaderMutexLock lock(mutex_);
  return filename_;
}
}  // namespace

Config ConfigHandler::GetCopiedConfig() { return *GetSharedConfig(); }

std::shared_ptr<const Config> ConfigHandler::GetSharedConfig() {
  return GetConfigHandlerImpl()->GetSharedConfig();
}

bool ConfigHandler::SetConfig(Config config) {
  return GetConfigHandlerImpl()->SetConfig(std::move(config));
}

ConfigHandler::UpdateResult ConfigHandler::CompareAndSetConfig(
    const Config& expected, Config config, Config* committed) {
  return GetConfigHandlerImpl()->CompareAndSetConfig(
      expected, std::move(config), committed);
}

bool ConfigHandler::RequiresDisplayRefresh(const Config& requested,
                                          const Config& committed) {
  const auto without_generated_metadata = [](Config config) {
    ClearGeneratedMetadata(&config);
    // Release builds normalize an explicitly set zero to an absent field.
    // Both represent the same value in the settings UI.
    if (config.verbose_level() == 0) {
      config.clear_verbose_level();
    }
    return config.SerializeAsString();
  };
  return without_generated_metadata(requested) !=
         without_generated_metadata(committed);
}

// static
void ConfigHandler::GetDefaultConfig(Config* config) {
  *config = DefaultConfig();
}

Config ConfigHandler::GetProductDefaultConfig() {
  Config config = DefaultConfig();
  SetFreshFeedbackDefaults(&config);
  if constexpr (port::IsWindows() || port::IsMacos()) {
    config.set_use_nagamochi_history(true);
  }
  ApplyMozkeyProductDefaults(&config);
  return config;
}

const std::vector<Config::EnglishInputException>&
ConfigHandler::RecommendedEnglishInputExceptions() {
  static const std::vector<Config::EnglishInputException> presets = [] {
    struct Row {
      const char* input;
      const char* preferred;
      bool automatic;
    };
    static constexpr Row kCatalog[] = {
#include "config/english_preset_catalog.inc"
    };
    std::vector<Config::EnglishInputException> result;
    result.reserve(sizeof(kCatalog) / sizeof(kCatalog[0]));
    for (const auto& r : kCatalog) {
      Config::EnglishInputException preset;
      preset.set_input(r.input);
      preset.set_preferred(r.preferred);
      preset.set_behavior(r.automatic
          ? Config::EnglishInputException::AUTO_ASCII
          : Config::EnglishInputException::CANDIDATE_ONLY);
      preset.set_enabled(true);
      preset.set_system_preset_id(r.input);
      result.push_back(std::move(preset));
    }
    return result;
  }();
  return presets;
}

std::shared_ptr<const Config> ConfigHandler::GetSharedDefaultConfig() {
  return GetConfigHandlerImpl()->GetSharedDefaultConfig();
}

// static
const Config& ConfigHandler::DefaultConfig() {
  return *GetSharedDefaultConfig();  // NOLINT: The referenced object has static
                                     // lifetime.
}

// Reload from file
void ConfigHandler::Reload() { GetConfigHandlerImpl()->Reload(); }

void ConfigHandler::SetConfigFileNameForTesting(
    const absl::string_view filename) {
  GetConfigHandlerImpl()->SetConfigFileName(filename);
}

std::string ConfigHandler::GetConfigFileNameForTesting() {
  return GetConfigHandlerImpl()->GetConfigFileName();
}

Config::SessionKeymap ConfigHandler::GetDefaultKeyMap() {
  if constexpr (port::IsMacos()) {
    return Config::KOTOERI;
  } else if constexpr (port::IsChromeos()) {
    return Config::CHROMEOS;
  } else {
    return Config::MSIME;
  }
}

#ifdef _WIN32
// static
void ConfigHandler::FixupFilePermission() {
  ConfigFileStream::FixupFilePermission(GetConfigFileNameForTesting());
}
#endif  // _WIN32

}  // namespace config
}  // namespace mozc

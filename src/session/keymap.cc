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

// Keymap utils of Mozc interface.

#include "session/keymap.h"

#include <algorithm>
#include <cstdint>
#include <istream>
#include <memory>
#include <ostream>
#include <sstream>
#include <string>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "base/config_file_stream.h"
#include "base/container/flat_map.h"
#include "base/file_stream.h"
#include "base/util.h"
#include "composer/key_parser.h"
#include "config/config_handler.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"

namespace mozc {
namespace keymap {
namespace {
static constexpr char kMSIMEKeyMapFile[] = "system://ms-ime.tsv";
static constexpr char kATOKKeyMapFile[] = "system://atok.tsv";
static constexpr char kKotoeriKeyMapFile[] = "system://kotoeri.tsv";
// keymap.tsv is a write-only file for debugging purposes.
static constexpr char kCustomKeyMapFile[] = "user://keymap.tsv";
static constexpr char kMobileKeyMapFile[] = "system://mobile.tsv";
static constexpr char kChromeOsKeyMapFile[] = "system://chromeos.tsv";
static constexpr char kOverlayHenkanMuhenkanToImeOnOffKeyMapFile[] =
    "system://overlay_henkan_muhenkan_to_ime_on_off.tsv";

static constexpr char kCommandStringCompositionModeHiragana[] =
    "CompositionModeHiragana";
static constexpr char kCommandStringCompositionModeFullKatakana[] =
    "CompositionModeFullKatakana";
static constexpr char kCommandStringCompositionModeHalfKatakana[] =
    "CompositionModeHalfKatakana";
static constexpr char kCommandStringCompositionModeFullAlphanumeric[] =
    "CompositionModeFullAlphanumeric";
static constexpr char kCommandStringCompositionModeHalfAlphanumeric[] =
    "CompositionModeHalfAlphanumeric";
static constexpr char kCommandStringCompositionModeSwitchKanaType[] =
    "CompositionModeSwitchKanaType";

static constexpr char kLegacyCommandStringInputModeHiragana[] =
    "InputModeHiragana";
static constexpr char kLegacyCommandStringInputModeFullKatakana[] =
    "InputModeFullKatakana";
static constexpr char kLegacyCommandStringInputModeHalfKatakana[] =
    "InputModeHalfKatakana";
static constexpr char kLegacyCommandStringInputModeFullAlphanumeric[] =
    "InputModeFullAlphanumeric";
static constexpr char kLegacyCommandStringInputModeHalfAlphanumeric[] =
    "InputModeHalfAlphanumeric";
static constexpr char kLegacyCommandStringInputModeSwitchKanaType[] =
    "InputModeSwitchKanaType";

static constexpr auto kLegacyCommandStringsToCommandStrings =
    CreateFlatMap<absl::string_view, absl::string_view>({
        {kLegacyCommandStringInputModeHiragana,
         kCommandStringCompositionModeHiragana},
        {kLegacyCommandStringInputModeFullKatakana,
         kCommandStringCompositionModeFullKatakana},
        {kLegacyCommandStringInputModeHalfKatakana,
         kCommandStringCompositionModeHalfKatakana},
        {kLegacyCommandStringInputModeFullAlphanumeric,
         kCommandStringCompositionModeFullAlphanumeric},
        {kLegacyCommandStringInputModeHalfAlphanumeric,
         kCommandStringCompositionModeHalfAlphanumeric},
        {kLegacyCommandStringInputModeSwitchKanaType,
         kCommandStringCompositionModeSwitchKanaType},
    });

constexpr absl::string_view NormalizeCommand(absl::string_view command_string) {
  if (const absl::string_view* const normalized =
          kLegacyCommandStringsToCommandStrings.FindOrNull(command_string);
      normalized != nullptr) {
    return *normalized;
  }
  return command_string;
}

// Delay commands are parsed separately from state-specific commands. The
// syntax is intentionally bounded and independent from locale/UI translation.
bool ParseSequenceDelay(absl::string_view name, uint32_t* delay_msec) {
  if (!name.starts_with("Delay(") || !name.ends_with(")")) return false;
  const absl::string_view digits = name.substr(6, name.size() - 7);
  if (digits.empty() || digits.size() > 4 ||
      !std::all_of(digits.begin(), digits.end(),
                   [](char c) { return c >= '0' && c <= '9'; })) return false;
  uint32_t value = 0;
  if (!absl::SimpleAtoi(digits, &value) || value > 5000) return false;
  if (delay_msec) *delay_msec = value;
  return true;
}

CommandSequence ParseCommandSequenceString(
    const std::string& command_sequence_string) {
  CommandSequence sequence;
  for (absl::string_view token :
       absl::StrSplit(command_sequence_string, '|', absl::SkipEmpty())) {
    token = absl::StripAsciiWhitespace(token);
    if (!token.empty()) {
      sequence.push_back(std::string(token));
    }
  }
  return sequence;
}
}  // namespace

// static
bool KeyMapManager::IsSameKeyMapManagerApplicable(
    const config::Config& old_config, const config::Config& new_config) {
  if (&old_config == &new_config) {
    return true;
  }
  if (old_config.session_keymap() != new_config.session_keymap()) {
    return false;
  }
  if (!std::equal(old_config.overlay_keymaps().begin(),
                  old_config.overlay_keymaps().end(),
                  new_config.overlay_keymaps().begin(),
                  new_config.overlay_keymaps().end())) {
    return false;
  }
  if (old_config.session_keymap() == config::Config::CUSTOM &&
      old_config.custom_keymap_table() != new_config.custom_keymap_table()) {
    return false;
  }
  return true;
}

KeyMapManager::KeyMapManager() {
  InitCommandData();
  ApplyPrimarySessionKeymap(config::ConfigHandler::GetDefaultKeyMap(), "");
  // No overlay keymap is set.
}

KeyMapManager::KeyMapManager(const config::Config& config) {
  InitCommandData();
  ApplyPrimarySessionKeymap(config.session_keymap(),
                            config.custom_keymap_table());
  ApplyOverlaySessionKeymap(config.overlay_keymaps());
}

void KeyMapManager::Reset() {
  mac_command_bindings_.clear();
  keymap_direct_.Clear();
  keymap_precomposition_.Clear();
  keymap_composition_.Clear();
  keymap_conversion_.Clear();
  keymap_live_conversion_.Clear();
  keymap_zenz_conversion_.Clear();
  keymap_zero_query_suggestion_.Clear();
  keymap_suggestion_.Clear();
  keymap_prediction_.Clear();
}

bool KeyMapManager::ApplyPrimarySessionKeymap(
    const config::Config::SessionKeymap keymap,
    const std::string& custom_keymap_table) {
  const char* keymap_file = GetKeyMapFileName(keymap);
  if ((keymap == config::Config::CUSTOM && custom_keymap_table.empty()) ||
      keymap_file == nullptr) {
    // Exceptional case; fallback to default key map.
    LOG(WARNING) << "custom_keymap_table is empty. use default setting";
    return LoadFile(
        GetKeyMapFileName(config::ConfigHandler::GetDefaultKeyMap()));
  } else if (keymap != config::Config::CUSTOM) {
    // For non-custom keymap, load and apply an embedded keymap tsv file.
    return LoadFile(keymap_file);
  } else {
    // For custom keymap, apply keymap in the config message.
    // On desktop Linux the settings dialog also parses unsaved edits.
    // Neither parsing nor inspection may persist the user's draft.
#if !defined(NDEBUG) && \
    (!defined(__linux__) || defined(__ANDROID__) || defined(GOOGLE_JAPANESE_INPUT_BUILD))
    // Make a copy of the keymap file for debugging.
    const char* keymap_file = GetKeyMapFileName(keymap);
    const std::string filename = ConfigFileStream::GetFileName(keymap_file);
    OutputFileStream ofs(filename);
    if (ofs) {
      ofs << "# This is a copy of keymap table for debugging." << std::endl;
      ofs << "# Nothing happens when you edit this file manually." << std::endl;
      ofs << custom_keymap_table;
    }
#endif  // Debug copy outside desktop Linux.

    std::istringstream ifs(custom_keymap_table);
    // ConfigHandler persists any candidate-hide CUSTOM migration into the
    // table itself. KeyMapManager therefore reflects the stored table exactly.
    return LoadStream(&ifs);
  }
}

void KeyMapManager::ApplyOverlaySessionKeymap(
    const ::mozc::protobuf::RepeatedField<int>& overlay_keymaps) {
  for (const auto& overlay : overlay_keymaps) {
    const char* overlay_keymap_file =
        GetKeyMapFileName(static_cast<config::Config::SessionKeymap>(overlay));
    DLOG(INFO) << "Overlay keymap " << overlay_keymap_file;
    if (overlay_keymap_file != nullptr) {
      LoadFile(overlay_keymap_file);
    }
  }
}

// static
const char* KeyMapManager::GetKeyMapFileName(
    const config::Config::SessionKeymap keymap) {
  switch (keymap) {
    case config::Config::ATOK:
      return kATOKKeyMapFile;
    case config::Config::MOBILE:
      return kMobileKeyMapFile;
    case config::Config::MSIME:
      return kMSIMEKeyMapFile;
    case config::Config::KOTOERI:
      return kKotoeriKeyMapFile;
    case config::Config::CHROMEOS:
      return kChromeOsKeyMapFile;
    case config::Config::CUSTOM:
      return kCustomKeyMapFile;
    case config::Config::OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF:
      return kOverlayHenkanMuhenkanToImeOnOffKeyMapFile;
    case config::Config::OVERLAY_FOR_TEST:
    case config::Config::NONE:
    default:
      // should not appear here.
      LOG(ERROR) << "Keymap type: " << keymap
                 << " appeared at key map initialization.";
      const config::Config::SessionKeymap default_keymap =
          config::ConfigHandler::GetDefaultKeyMap();
      DCHECK(default_keymap == config::Config::ATOK ||
             default_keymap == config::Config::MOBILE ||
             default_keymap == config::Config::MSIME ||
             default_keymap == config::Config::KOTOERI ||
             default_keymap == config::Config::CHROMEOS ||
             default_keymap == config::Config::CUSTOM);
      // should never make loop.
      return GetKeyMapFileName(default_keymap);
  }
}

bool KeyMapManager::LoadFile(const char* filename) {
  std::unique_ptr<std::istream> ifs(ConfigFileStream::LegacyOpen(filename));
  if (ifs == nullptr) {
    LOG(WARNING) << "cannot load keymap table: " << filename;
    return false;
  }
  return LoadStream(ifs.get());
}

bool KeyMapManager::LoadStream(std::istream* ifs) {
  std::vector<std::string> errors;
  return LoadStreamWithErrors(ifs, &errors);
}

bool KeyMapManager::LoadStreamWithErrors(std::istream* ifs,
                                         std::vector<std::string>* errors) {
  std::string line;
  std::getline(*ifs, line);  // Skip the first line.
  while (!ifs->eof()) {
    std::getline(*ifs, line);
    Util::ChopReturns(&line);

    if (line.empty() || line[0] == '#') {  // Skip empty or comment line.
      continue;
    }

    std::vector<std::string> rules =
        absl::StrSplit(line, '\t', absl::SkipEmpty());
    if (rules.size() != 3) {
      LOG(ERROR) << "Invalid format: " << line;
      continue;
    }

    if (!AddCommand(rules[0], rules[1], rules[2])) {
      errors->push_back(line);
      LOG(ERROR) << "Unknown command: " << line;
    }
  }

  commands::KeyEvent key_event;
  KeyParser::ParseKey("TextInput", &key_event);
  keymap_precomposition_.AddRule(
      key_event, PrecompositionState::INSERT_CHARACTER,
      CommandSequence{"InsertCharacter"});
  keymap_composition_.AddRule(
      key_event, CompositionState::INSERT_CHARACTER,
      CommandSequence{"InsertCharacter"});
  keymap_conversion_.AddRule(
      key_event, ConversionState::INSERT_CHARACTER,
      CommandSequence{"InsertCharacter"});

  key_event.Clear();
  KeyParser::ParseKey("Shift", &key_event);
  KeyInformation shift_key = 0;
  if (KeyEventUtil::GetKeyInformation(key_event, &shift_key) &&
      !keymap_composition_.HasBinding(shift_key)) {
    // Preserve the historical fallback unless the active keymap explicitly
    // assigns Composition Shift to a different command or sequence.
    keymap_composition_.AddRule(
        key_event, CompositionState::INSERT_CHARACTER,
        CommandSequence{"InsertCharacter"});
  }

  key_event.Clear();
  key_event.set_special_key(commands::KeyEvent::IME_ACTION);
  keymap_precomposition_.AddRule(
      key_event, PrecompositionState::IME_ACTION,
      CommandSequence{"IMEAction"});

  return true;
}

bool KeyMapManager::AddCommand(const std::string& state_name,
                               const std::string& key_event_name,
                               const std::string& command_name) {
  const CommandSequence command_sequence =
      ParseCommandSequenceString(command_name);
  if (command_sequence.empty()) {
    return false;
  }

#ifdef NDEBUG  // means RELEASE BUILD
  // On the release build, we do not support the ReportBug command.
  // Preserve the existing behavior: accept the line syntactically but do not
  // install the rule.
  for (const std::string& command : command_sequence) {
    if (command == "ReportBug") {
      return true;
    }
  }
#endif  // NDEBUG

  for (size_t i = 0; i < command_sequence.size(); ++i) {
    const std::string& command = command_sequence[i];
    if (!IsKnownCommandNameForAnyState(command)) {
      return false;
    }
    // Output::Callback carries only one SessionCommand. Starting Zenz and
    // then continuing with Delay/another command would replace its async poll
    // callback. Until callback chaining is explicitly supported, make manual
    // Zenz correction a terminal command instead of silently losing results.
    if ((command == "ForceZenzLiveCorrection" ||
         command == "ForceZenzLiveCorrectionWithoutFeedback") &&
        i + 1 != command_sequence.size()) {
      return false;
    }
    // Switching the visible presentation to ordinary conversion is a
    // stand-alone action. Do not silently discard later macro steps from
    // SendKeyConversionState's special-case dispatch.
    if ((command == "RevertZenzToMozc" ||
         command == "BlockVisibleZenzCorrection") &&
        command_sequence.size() != 1) {
      return false;
    }
  }

  commands::KeyEvent key_event;
  if (!KeyParser::ParseKey(key_event_name, &key_event)) {
    return false;
  }

  const bool mac_command =
      KeyEventUtil::HasMacCommand(KeyEventUtil::GetModifiers(key_event));
  if (mac_command) {
    if (!KeyEventUtil::IsMacCommandChord(key_event) ||
        state_name == "Direct" || state_name == "DirectInput" ||
        state_name == "Precomposition" || state_name == "ZeroQuerySuggestion") {
      return false;
    }
    for (const auto& step : command_sequence) {
      if (step == "InsertCharacter" || step == "EditInsert") return false;
    }
  }
  const auto add_rule = [&](auto& map, auto command) {
    const bool added =
        map.AddRule(key_event, command, command_sequence, key_event_name);
    if (added && mac_command) {
      KeyInformation info;
      if (KeyEventUtil::GetKeyInformation(key_event, &info)) {
        mac_command_bindings_.try_emplace(info, key_event);
      }
    }
    // Preserve existing handling of non-Command rules.
    return !mac_command || added;
  };

  const std::string& first_command_name = command_sequence.front();

  if (state_name == "DirectInput" || state_name == "Direct") {
    DirectInputState::Commands command;
    if (!ParseCommandDirect(first_command_name, &command)) {
      return false;
    }

    return add_rule(keymap_direct_, command);
  }

  if (state_name == "Precomposition") {
    PrecompositionState::Commands command;
    if (!ParseCommandPrecomposition(first_command_name, &command)) {
      return false;
    }

    return add_rule(keymap_precomposition_, command);
  }

  if (state_name == "Composition") {
    CompositionState::Commands command;
    if (!ParseCommandComposition(first_command_name, &command)) {
      return false;
    }

    return add_rule(keymap_composition_, command);
  }

  if (state_name == "Conversion") {
    ConversionState::Commands command;
    if (!ParseCommandConversion(first_command_name, &command)) {
      return false;
    }

    return add_rule(keymap_conversion_, command);
  }

  if (state_name == "LiveConversion") {
    ConversionState::Commands command;
    if (!ParseCommandConversion(first_command_name, &command)) {
      return false;
    }

    return add_rule(keymap_live_conversion_, command);
  }

  if (state_name == "ZenzConversion") {
    ConversionState::Commands command;
    if (!ParseCommandConversion(first_command_name, &command)) {
      return false;
    }

    return add_rule(keymap_zenz_conversion_, command);
  }

  if (state_name == "ZeroQuerySuggestion") {
    PrecompositionState::Commands command;
    if (!ParseCommandPrecomposition(first_command_name, &command)) {
      return false;
    }

    return add_rule(keymap_zero_query_suggestion_, command);
  }

  if (state_name == "Suggestion") {
    CompositionState::Commands command;
    if (!ParseCommandComposition(first_command_name, &command)) {
      return false;
    }

    return add_rule(keymap_suggestion_, command);
  }

  if (state_name == "Prediction") {
    ConversionState::Commands command;
    if (!ParseCommandConversion(first_command_name, &command)) {
      return false;
    }

    return add_rule(keymap_prediction_, command);
  }

  return false;
}

bool KeyMapManager::IsKnownCommandNameForAnyState(
    const std::string& command_string) const {
  if (ParseSequenceDelay(command_string, nullptr)) return true;
  DirectInputState::Commands direct_command;
  if (ParseCommandDirect(command_string, &direct_command)) {
    return true;
  }

  PrecompositionState::Commands precomposition_command;
  if (ParseCommandPrecomposition(command_string, &precomposition_command)) {
    return true;
  }

  CompositionState::Commands composition_command;
  if (ParseCommandComposition(command_string, &composition_command)) {
    return true;
  }

  ConversionState::Commands conversion_command;
  if (ParseCommandConversion(command_string, &conversion_command)) {
    return true;
  }

  return false;
}

namespace {
template <typename T>
bool GetNameInternal(
    const absl::flat_hash_map<T, std::string>& reverse_command_map, T command,
    std::string* name) {
  DCHECK(name);
  const auto iter = reverse_command_map.find(command);
  if (iter == reverse_command_map.end()) {
    return false;
  } else {
    *name = iter->second;
    return true;
  }
}
}  // namespace

bool KeyMapManager::GetNameFromCommandDirect(DirectInputState::Commands command,
                                             std::string* name) const {
  return GetNameInternal<DirectInputState::Commands>(
      reverse_command_direct_map_, command, name);
}

bool KeyMapManager::GetNameFromCommandPrecomposition(
    PrecompositionState::Commands command, std::string* name) const {
  return GetNameInternal<PrecompositionState::Commands>(
      reverse_command_precomposition_map_, command, name);
}

bool KeyMapManager::GetNameFromCommandComposition(
    CompositionState::Commands command, std::string* name) const {
  return GetNameInternal<CompositionState::Commands>(
      reverse_command_composition_map_, command, name);
}

bool KeyMapManager::GetNameFromCommandConversion(
    ConversionState::Commands command, std::string* name) const {
  return GetNameInternal<ConversionState::Commands>(
      reverse_command_conversion_map_, command, name);
}

void KeyMapManager::RegisterDirectCommand(const std::string& command_string,
                                          DirectInputState::Commands command) {
  command_direct_map_[command_string] = command;
  reverse_command_direct_map_[command] = command_string;
}

void KeyMapManager::RegisterPrecompositionCommand(
    const std::string& command_string, PrecompositionState::Commands command) {
  command_precomposition_map_[command_string] = command;
  reverse_command_precomposition_map_[command] = command_string;
}

void KeyMapManager::RegisterCompositionCommand(
    const std::string& command_string, CompositionState::Commands command) {
  command_composition_map_[command_string] = command;
  reverse_command_composition_map_[command] = command_string;
}

void KeyMapManager::RegisterConversionCommand(
    const std::string& command_string, ConversionState::Commands command) {
  command_conversion_map_[command_string] = command;
  reverse_command_conversion_map_[command] = command_string;
}

void KeyMapManager::InitCommandData() {
  RegisterDirectCommand("IMEOn", DirectInputState::IME_ON);
  if (kCompositionModeXCommandSupported) {
    RegisterDirectCommand(kCommandStringCompositionModeHiragana,
                          DirectInputState::COMPOSITION_MODE_HIRAGANA);
    RegisterDirectCommand(kCommandStringCompositionModeFullKatakana,
                          DirectInputState::COMPOSITION_MODE_FULL_KATAKANA);
    RegisterDirectCommand(kCommandStringCompositionModeHalfKatakana,
                          DirectInputState::COMPOSITION_MODE_HALF_KATAKANA);
    RegisterDirectCommand(kCommandStringCompositionModeFullAlphanumeric,
                          DirectInputState::COMPOSITION_MODE_FULL_ALPHANUMERIC);
    RegisterDirectCommand(kCommandStringCompositionModeHalfAlphanumeric,
                          DirectInputState::COMPOSITION_MODE_HALF_ALPHANUMERIC);
  } else {
    RegisterDirectCommand(kCommandStringCompositionModeHiragana,
                          DirectInputState::NONE);
    RegisterDirectCommand(kCommandStringCompositionModeFullKatakana,
                          DirectInputState::NONE);
    RegisterDirectCommand(kCommandStringCompositionModeHalfKatakana,
                          DirectInputState::NONE);
    RegisterDirectCommand(kCommandStringCompositionModeFullAlphanumeric,
                          DirectInputState::NONE);
    RegisterDirectCommand(kCommandStringCompositionModeHalfAlphanumeric,
                          DirectInputState::NONE);
  }
  RegisterDirectCommand("Reconvert", DirectInputState::RECONVERT);

  // Precomposition
  RegisterPrecompositionCommand("IMEOff", PrecompositionState::IME_OFF);
  RegisterPrecompositionCommand("IMEOn", PrecompositionState::IME_ON);
  RegisterPrecompositionCommand("InsertCharacter",
                                PrecompositionState::INSERT_CHARACTER);
  RegisterPrecompositionCommand("InsertSpace",
                                PrecompositionState::INSERT_SPACE);
  RegisterPrecompositionCommand("InsertAlternateSpace",
                                PrecompositionState::INSERT_ALTERNATE_SPACE);
  RegisterPrecompositionCommand("InsertHalfSpace",
                                PrecompositionState::INSERT_HALF_SPACE);
  RegisterPrecompositionCommand("InsertFullSpace",
                                PrecompositionState::INSERT_FULL_SPACE);
  RegisterPrecompositionCommand("ToggleAlphanumericMode",
                                PrecompositionState::TOGGLE_ALPHANUMERIC_MODE);
  if (kCompositionModeXCommandSupported) {
    RegisterPrecompositionCommand(
        kCommandStringCompositionModeHiragana,
        PrecompositionState::COMPOSITION_MODE_HIRAGANA);
    RegisterPrecompositionCommand(
        kCommandStringCompositionModeFullKatakana,
        PrecompositionState::COMPOSITION_MODE_FULL_KATAKANA);
    RegisterPrecompositionCommand(
        kCommandStringCompositionModeHalfKatakana,
        PrecompositionState::COMPOSITION_MODE_HALF_KATAKANA);
    RegisterPrecompositionCommand(
        kCommandStringCompositionModeFullAlphanumeric,
        PrecompositionState::COMPOSITION_MODE_FULL_ALPHANUMERIC);
    RegisterPrecompositionCommand(
        kCommandStringCompositionModeHalfAlphanumeric,
        PrecompositionState::COMPOSITION_MODE_HALF_ALPHANUMERIC);
    RegisterPrecompositionCommand(
        kCommandStringCompositionModeSwitchKanaType,
        PrecompositionState::COMPOSITION_MODE_SWITCH_KANA_TYPE);
  } else {
    RegisterPrecompositionCommand(kCommandStringCompositionModeHiragana,
                                  PrecompositionState::NONE);
    RegisterPrecompositionCommand(kCommandStringCompositionModeFullKatakana,
                                  PrecompositionState::NONE);
    RegisterPrecompositionCommand(kCommandStringCompositionModeHalfKatakana,
                                  PrecompositionState::NONE);
    RegisterPrecompositionCommand(kCommandStringCompositionModeFullAlphanumeric,
                                  PrecompositionState::NONE);
    RegisterPrecompositionCommand(kCommandStringCompositionModeHalfAlphanumeric,
                                  PrecompositionState::NONE);
    RegisterPrecompositionCommand(kCommandStringCompositionModeSwitchKanaType,
                                  PrecompositionState::NONE);
  }

  RegisterPrecompositionCommand("LaunchConfigDialog",
                                PrecompositionState::LAUNCH_CONFIG_DIALOG);
  RegisterPrecompositionCommand("LaunchDictionaryTool",
                                PrecompositionState::LAUNCH_DICTIONARY_TOOL);
  RegisterPrecompositionCommand(
      "LaunchWordRegisterDialog",
      PrecompositionState::LAUNCH_WORD_REGISTER_DIALOG);

  RegisterPrecompositionCommand("Revert", PrecompositionState::REVERT);
  RegisterPrecompositionCommand("CancelLastLearning",
                                PrecompositionState::CANCEL_LAST_LEARNING);
  RegisterPrecompositionCommand("Undo", PrecompositionState::UNDO);
  RegisterPrecompositionCommand("Reconvert", PrecompositionState::RECONVERT);
  RegisterPrecompositionCommand(
      "ReconvertSelectionOrInsertSpace",
      PrecompositionState::RECONVERT_SELECTION_OR_INSERT_SPACE);

  RegisterPrecompositionCommand("Cancel", PrecompositionState::CANCEL);
  RegisterPrecompositionCommand("CancelAndIMEOff",
                                PrecompositionState::CANCEL_AND_IME_OFF);
  RegisterPrecompositionCommand("CommitFirstSuggestion",
                                PrecompositionState::COMMIT_FIRST_SUGGESTION);
  RegisterPrecompositionCommand("PredictAndConvert",
                                PrecompositionState::PREDICT_AND_CONVERT);

  // Composition
  RegisterCompositionCommand("ForceZenzLiveCorrection",
                             CompositionState::FORCE_ZENZ_LIVE_CORRECTION);
  RegisterCompositionCommand(
      "ForceZenzLiveCorrectionWithoutFeedback",
      CompositionState::FORCE_ZENZ_LIVE_CORRECTION_WITHOUT_FEEDBACK);
  RegisterCompositionCommand("IMEOff", CompositionState::IME_OFF);
  RegisterCompositionCommand("IMEOn", CompositionState::IME_ON);
  RegisterCompositionCommand("InsertCharacter",
                             CompositionState::INSERT_CHARACTER);
  RegisterCompositionCommand("Delete", CompositionState::DEL);
  RegisterCompositionCommand("Backspace", CompositionState::BACKSPACE);
  RegisterCompositionCommand("InsertSpace", CompositionState::INSERT_SPACE);
  RegisterCompositionCommand("InsertAlternateSpace",
                             CompositionState::INSERT_ALTERNATE_SPACE);
  RegisterCompositionCommand("InsertHalfSpace",
                             CompositionState::INSERT_HALF_SPACE);
  RegisterCompositionCommand("InsertFullSpace",
                             CompositionState::INSERT_FULL_SPACE);
  RegisterCompositionCommand("Cancel", CompositionState::CANCEL);
  RegisterCompositionCommand("CancelAndIMEOff",
                             CompositionState::CANCEL_AND_IME_OFF);
  RegisterCompositionCommand("Undo", CompositionState::UNDO);
  RegisterCompositionCommand("MoveCursorLeft",
                             CompositionState::MOVE_CURSOR_LEFT);
  RegisterCompositionCommand("MoveCursorRight",
                             CompositionState::MOVE_CURSOR_RIGHT);
  RegisterCompositionCommand("MoveCursorToBeginning",
                             CompositionState::MOVE_CURSOR_TO_BEGINNING);
  RegisterCompositionCommand("MoveCursorToEnd",
                             CompositionState::MOVE_MOVE_CURSOR_TO_END);
  RegisterCompositionCommand("Commit", CompositionState::COMMIT);
  RegisterCompositionCommand("CommitFirstSuggestion",
                             CompositionState::COMMIT_FIRST_SUGGESTION);
  RegisterCompositionCommand("Convert", CompositionState::CONVERT);
  RegisterCompositionCommand("ConvertWithoutHistory",
                             CompositionState::CONVERT_WITHOUT_HISTORY);
  RegisterCompositionCommand("PredictAndConvert",
                             CompositionState::PREDICT_AND_CONVERT);
  RegisterCompositionCommand("ConvertToHiragana",
                             CompositionState::CONVERT_TO_HIRAGANA);
  RegisterCompositionCommand("ConvertToFullKatakana",
                             CompositionState::CONVERT_TO_FULL_KATAKANA);
  RegisterCompositionCommand("ConvertToHalfKatakana",
                             CompositionState::CONVERT_TO_HALF_KATAKANA);
  RegisterCompositionCommand("ConvertToHalfWidth",
                             CompositionState::CONVERT_TO_HALF_WIDTH);
  RegisterCompositionCommand("ConvertToFullAlphanumeric",
                             CompositionState::CONVERT_TO_FULL_ALPHANUMERIC);
  RegisterCompositionCommand("ConvertToHalfAlphanumeric",
                             CompositionState::CONVERT_TO_HALF_ALPHANUMERIC);
  RegisterCompositionCommand("SwitchKanaType",
                             CompositionState::SWITCH_KANA_TYPE);
  RegisterCompositionCommand("DisplayAsHiragana",
                             CompositionState::DISPLAY_AS_HIRAGANA);
  RegisterCompositionCommand("DisplayAsFullKatakana",
                             CompositionState::DISPLAY_AS_FULL_KATAKANA);
  RegisterCompositionCommand("DisplayAsHalfKatakana",
                             CompositionState::DISPLAY_AS_HALF_KATAKANA);
  RegisterCompositionCommand("DisplayAsHalfWidth",
                             CompositionState::TRANSLATE_HALF_WIDTH);
  RegisterCompositionCommand("DisplayAsFullAlphanumeric",
                             CompositionState::TRANSLATE_FULL_ASCII);
  RegisterCompositionCommand("DisplayAsHalfAlphanumeric",
                             CompositionState::TRANSLATE_HALF_ASCII);
  RegisterCompositionCommand("ToggleAlphanumericMode",
                             CompositionState::TOGGLE_ALPHANUMERIC_MODE);
  if (kCompositionModeXCommandSupported) {
    RegisterCompositionCommand(kCommandStringCompositionModeHiragana,
                               CompositionState::COMPOSITION_MODE_HIRAGANA);
    RegisterCompositionCommand(
        kCommandStringCompositionModeFullKatakana,
        CompositionState::COMPOSITION_MODE_FULL_KATAKANA);
    RegisterCompositionCommand(
        kCommandStringCompositionModeHalfKatakana,
        CompositionState::COMPOSITION_MODE_HALF_KATAKANA);
    RegisterCompositionCommand(
        kCommandStringCompositionModeFullAlphanumeric,
        CompositionState::COMPOSITION_MODE_FULL_ALPHANUMERIC);
    RegisterCompositionCommand(
        kCommandStringCompositionModeHalfAlphanumeric,
        CompositionState::COMPOSITION_MODE_HALF_ALPHANUMERIC);
  } else {
    RegisterCompositionCommand(kCommandStringCompositionModeHiragana,
                               CompositionState::NONE);
    RegisterCompositionCommand(kCommandStringCompositionModeFullKatakana,
                               CompositionState::NONE);
    RegisterCompositionCommand(kCommandStringCompositionModeHalfKatakana,
                               CompositionState::NONE);
    RegisterCompositionCommand(kCommandStringCompositionModeFullAlphanumeric,
                               CompositionState::NONE);
    RegisterCompositionCommand(kCommandStringCompositionModeHalfAlphanumeric,
                               CompositionState::NONE);
  }

  // Conversion
  RegisterConversionCommand("ForceZenzLiveCorrection",
                            ConversionState::FORCE_ZENZ_LIVE_CORRECTION);
  RegisterConversionCommand(
      "ForceZenzLiveCorrectionWithoutFeedback",
      ConversionState::FORCE_ZENZ_LIVE_CORRECTION_WITHOUT_FEEDBACK);
  RegisterConversionCommand("RevertZenzToMozc",
                            ConversionState::REVERT_ZENZ_TO_MOZC);
  RegisterConversionCommand("BlockVisibleZenzCorrection",
                            ConversionState::BLOCK_VISIBLE_ZENZ_CORRECTION);
  RegisterConversionCommand("Backspace", ConversionState::BACKSPACE);
  RegisterConversionCommand("IMEOff", ConversionState::IME_OFF);
  RegisterConversionCommand("IMEOn", ConversionState::IME_ON);
  RegisterConversionCommand("InsertCharacter",
                            ConversionState::INSERT_CHARACTER);
  RegisterConversionCommand("InsertSpace", ConversionState::INSERT_SPACE);
  RegisterConversionCommand("InsertAlternateSpace",
                            ConversionState::INSERT_ALTERNATE_SPACE);
  RegisterConversionCommand("InsertHalfSpace",
                            ConversionState::INSERT_HALF_SPACE);
  RegisterConversionCommand("InsertFullSpace",
                            ConversionState::INSERT_FULL_SPACE);
  RegisterConversionCommand("Cancel", ConversionState::CANCEL);
  RegisterConversionCommand("CancelAndIMEOff",
                            ConversionState::CANCEL_AND_IME_OFF);
  RegisterConversionCommand("Undo", ConversionState::UNDO);
  RegisterConversionCommand("SegmentFocusLeft",
                            ConversionState::SEGMENT_FOCUS_LEFT);
  RegisterConversionCommand("SegmentFocusRight",
                            ConversionState::SEGMENT_FOCUS_RIGHT);
  RegisterConversionCommand("SegmentFocusFirst",
                            ConversionState::SEGMENT_FOCUS_FIRST);
  RegisterConversionCommand("SegmentFocusLast",
                            ConversionState::SEGMENT_FOCUS_LAST);
  RegisterConversionCommand("SegmentWidthExpand",
                            ConversionState::SEGMENT_WIDTH_EXPAND);
  RegisterConversionCommand("SegmentWidthShrink",
                            ConversionState::SEGMENT_WIDTH_SHRINK);
  RegisterConversionCommand("ConvertNext", ConversionState::CONVERT_NEXT);
  RegisterConversionCommand("ConvertPrev", ConversionState::CONVERT_PREV);
  RegisterConversionCommand("ConvertNextPage",
                            ConversionState::CONVERT_NEXT_PAGE);
  RegisterConversionCommand("ConvertPrevPage",
                            ConversionState::CONVERT_PREV_PAGE);
  RegisterConversionCommand("PredictAndConvert",
                            ConversionState::PREDICT_AND_CONVERT);
  RegisterConversionCommand("Commit", ConversionState::COMMIT);
  RegisterConversionCommand("CommitFirstSuggestion",
                            ConversionState::COMMIT_FIRST_SUGGESTION);
  RegisterConversionCommand("CommitOnlyFirstSegment",
                            ConversionState::COMMIT_SEGMENT);
  RegisterConversionCommand("ConvertToHiragana",
                            ConversionState::CONVERT_TO_HIRAGANA);
  RegisterConversionCommand("ConvertToFullKatakana",
                            ConversionState::CONVERT_TO_FULL_KATAKANA);
  RegisterConversionCommand("ConvertToHalfKatakana",
                            ConversionState::CONVERT_TO_HALF_KATAKANA);
  RegisterConversionCommand("ConvertToHalfWidth",
                            ConversionState::CONVERT_TO_HALF_WIDTH);
  RegisterConversionCommand("ConvertToFullAlphanumeric",
                            ConversionState::CONVERT_TO_FULL_ALPHANUMERIC);
  RegisterConversionCommand("ConvertToHalfAlphanumeric",
                            ConversionState::CONVERT_TO_HALF_ALPHANUMERIC);
  RegisterConversionCommand("SwitchKanaType",
                            ConversionState::SWITCH_KANA_TYPE);
  RegisterConversionCommand("ToggleAlphanumericMode",
                            ConversionState::TOGGLE_ALPHANUMERIC_MODE);
  RegisterConversionCommand("DisplayAsHiragana",
                            ConversionState::DISPLAY_AS_HIRAGANA);
  RegisterConversionCommand("DisplayAsFullKatakana",
                            ConversionState::DISPLAY_AS_FULL_KATAKANA);
  RegisterConversionCommand("DisplayAsHalfKatakana",
                            ConversionState::DISPLAY_AS_HALF_KATAKANA);
  RegisterConversionCommand("DisplayAsHalfWidth",
                            ConversionState::TRANSLATE_HALF_WIDTH);
  RegisterConversionCommand("DisplayAsFullAlphanumeric",
                            ConversionState::TRANSLATE_FULL_ASCII);
  RegisterConversionCommand("DisplayAsHalfAlphanumeric",
                            ConversionState::TRANSLATE_HALF_ASCII);
  RegisterConversionCommand("DeleteSelectedCandidate",
                            ConversionState::DELETE_SELECTED_CANDIDATE);
  if (kCompositionModeXCommandSupported) {
    RegisterConversionCommand(kCommandStringCompositionModeHiragana,
                              ConversionState::COMPOSITION_MODE_HIRAGANA);
    RegisterConversionCommand(kCommandStringCompositionModeFullKatakana,
                              ConversionState::COMPOSITION_MODE_FULL_KATAKANA);
    RegisterConversionCommand(kCommandStringCompositionModeHalfKatakana,
                              ConversionState::COMPOSITION_MODE_HALF_KATAKANA);
    RegisterConversionCommand(
        kCommandStringCompositionModeFullAlphanumeric,
        ConversionState::COMPOSITION_MODE_FULL_ALPHANUMERIC);
    RegisterConversionCommand(
        kCommandStringCompositionModeHalfAlphanumeric,
        ConversionState::COMPOSITION_MODE_HALF_ALPHANUMERIC);
  } else {
    RegisterConversionCommand(kCommandStringCompositionModeHiragana,
                              ConversionState::NONE);
    RegisterConversionCommand(kCommandStringCompositionModeFullKatakana,
                              ConversionState::NONE);
    RegisterConversionCommand(kCommandStringCompositionModeHalfKatakana,
                              ConversionState::NONE);
    RegisterConversionCommand(kCommandStringCompositionModeFullAlphanumeric,
                              ConversionState::NONE);
    RegisterConversionCommand(kCommandStringCompositionModeHalfAlphanumeric,
                              ConversionState::NONE);
  }
#ifndef NDEBUG  // means NOT RELEASE build
  RegisterConversionCommand("ReportBug", ConversionState::REPORT_BUG);
#endif  // NDEBUG
}

bool KeyMapManager::GetCommandDirect(
    const commands::KeyEvent& key_event,
    DirectInputState::Commands* command) const {
  return keymap_direct_.GetCommand(key_event, command);
}

bool KeyMapManager::GetCommandPrecomposition(
    const commands::KeyEvent& key_event,
    PrecompositionState::Commands* command) const {
  return keymap_precomposition_.GetCommand(key_event, command);
}

bool KeyMapManager::GetCommandComposition(
    const commands::KeyEvent& key_event,
    CompositionState::Commands* command) const {
  return keymap_composition_.GetCommand(key_event, command);
}

bool KeyMapManager::GetCommandZeroQuerySuggestion(
    const commands::KeyEvent& key_event,
    PrecompositionState::Commands* command) const {
  // try zero query suggestion rule first
  if (keymap_zero_query_suggestion_.GetCommand(key_event, command)) {
    return true;
  }
  // use precomposition rule
  return keymap_precomposition_.GetCommand(key_event, command);
}

bool KeyMapManager::GetCommandSuggestion(
    const commands::KeyEvent& key_event,
    CompositionState::Commands* command) const {
  // try suggestion rule first
  if (keymap_suggestion_.GetCommand(key_event, command)) {
    return true;
  }
  // use composition rule
  return keymap_composition_.GetCommand(key_event, command);
}

bool KeyMapManager::GetCommandConversion(
    const commands::KeyEvent& key_event,
    ConversionState::Commands* command) const {
  return keymap_conversion_.GetCommand(key_event, command);
}

bool KeyMapManager::GetCommandPrediction(
    const commands::KeyEvent& key_event,
    ConversionState::Commands* command) const {
  // try prediction rule first
  if (keymap_prediction_.GetCommand(key_event, command)) {
    return true;
  }
  // use conversion rule
  return keymap_conversion_.GetCommand(key_event, command);
}

namespace {
template <typename Binding>
std::vector<std::string> SortedKeyNames(const std::vector<Binding>& bindings) {
  std::vector<std::string> result;
  result.reserve(bindings.size());
  for (const auto& [key, name] : bindings) {
    result.push_back(name);
  }
  std::sort(result.begin(), result.end(),
            [](const std::string& lhs, const std::string& rhs) {
              if (lhs.size() != rhs.size()) {
                return lhs.size() < rhs.size();
              }
              return lhs < rhs;
            });
  result.erase(std::unique(result.begin(), result.end()), result.end());
  return result;
}

}  // namespace

bool ContainsReconversion(const CommandSequence& sequence) {
  return std::any_of(sequence.begin(), sequence.end(),
                     [](const std::string& name) {
                       return name == "Reconvert" ||
                              name == "ReconvertSelectionOrInsertSpace";
                     });
}

KeyMapManager::PrecompositionBindings
KeyMapManager::InspectPrecompositionBindings(bool zero_query) const {
  using Binding = KeyMap<PrecompositionState>::NamedBinding;
  std::map<PrecompositionState::Commands, std::vector<Binding>> single;
  std::vector<Binding> macros;
  const auto collect = [&](const auto& layer, bool fallback) {
    layer.VisitNamedSequences(
        [&](KeyInformation key, const std::string& name,
            PrecompositionState::Commands command, const CommandSequence& seq) {
          // Match GetCommandSequenceZeroQuerySuggestion: any explicit rule
          // shadows the same key, even if that rule is not displayed.
          if (fallback && keymap_zero_query_suggestion_.HasBinding(key)) return;
          if (seq.size() == 1) {
            single[command].emplace_back(key, name);
          } else if (seq.size() > 1 && ContainsReconversion(seq)) {
            macros.emplace_back(key, name);
          }
        });
  };
  collect(keymap_precomposition_, zero_query);
  if (zero_query) collect(keymap_zero_query_suggestion_, false);
  PrecompositionBindings result;
  for (const auto& [command, bindings] : single) {
    result.singles.emplace(command, SortedKeyNames(bindings));
  }
  result.reconversion_macros = SortedKeyNames(macros);
  return result;
}

std::vector<std::string> KeyMapManager::GetKeyBindingsForConversionCommand(
    ConversionState::Commands command) const {
  std::vector<KeyMap<ConversionState>::NamedBinding> bindings;
  keymap_conversion_.AppendNamedBindings(command, &bindings);
  return SortedKeyNames(bindings);
}

std::vector<std::string> KeyMapManager::GetKeyBindingsForPredictionCommand(
    ConversionState::Commands command) const {
  std::vector<KeyMap<ConversionState>::NamedBinding> prediction_bindings;
  keymap_prediction_.AppendNamedBindings(command, &prediction_bindings);
  std::sort(prediction_bindings.begin(), prediction_bindings.end(),
            [](const auto& lhs, const auto& rhs) {
              if (lhs.second.size() != rhs.second.size()) {
                return lhs.second.size() < rhs.second.size();
              }
              return lhs.second < rhs.second;
            });

  std::vector<std::string> result;
  result.reserve(prediction_bindings.size());
  for (const auto& [key, name] : prediction_bindings) {
    result.push_back(name);
  }

  std::vector<KeyMap<ConversionState>::NamedBinding> conversion_bindings;
  keymap_conversion_.AppendNamedBindings(command, &conversion_bindings);
  std::sort(conversion_bindings.begin(), conversion_bindings.end(),
            [](const auto& lhs, const auto& rhs) {
              if (lhs.second.size() != rhs.second.size()) {
                return lhs.second.size() < rhs.second.size();
              }
              return lhs.second < rhs.second;
            });

  for (const auto& [key, name] : conversion_bindings) {
    if (!keymap_prediction_.HasBinding(key)) {
      result.push_back(name);
    }
  }

  result.erase(std::unique(result.begin(), result.end()), result.end());
  return result;
}

bool KeyMapManager::GetCommandSequenceDirect(
    const commands::KeyEvent& key_event,
    CommandSequence* commands) const {
  return keymap_direct_.GetCommandSequence(key_event, commands);
}

bool KeyMapManager::GetCommandSequencePrecomposition(
    const commands::KeyEvent& key_event,
    CommandSequence* commands) const {
  return keymap_precomposition_.GetCommandSequence(key_event, commands);
}

bool KeyMapManager::GetCommandSequenceComposition(
    const commands::KeyEvent& key_event,
    CommandSequence* commands) const {
  return keymap_composition_.GetCommandSequence(key_event, commands);
}

bool KeyMapManager::GetCommandSequenceConversion(
    const commands::KeyEvent& key_event,
    CommandSequence* commands) const {
  return keymap_conversion_.GetCommandSequence(key_event, commands);
}

bool KeyMapManager::GetCommandSequenceLiveConversion(
    const commands::KeyEvent& key_event, CommandSequence* commands,
    bool* specialized_override) const {
  if (specialized_override != nullptr) {
    *specialized_override = false;
  }
  if (keymap_live_conversion_.GetCommandSequence(key_event, commands)) {
    if (specialized_override != nullptr) {
      *specialized_override = true;
    }
    return true;
  }
  return keymap_conversion_.GetCommandSequence(key_event, commands);
}

bool KeyMapManager::GetCommandSequenceZenzLiveConversion(
    const commands::KeyEvent& key_event, CommandSequence* commands,
    bool* specialized_override) const {
  if (specialized_override != nullptr) {
    *specialized_override = false;
  }
  if (keymap_zenz_conversion_.GetCommandSequence(key_event, commands)) {
    if (specialized_override != nullptr) {
      *specialized_override = true;
    }
    return true;
  }
  return GetCommandSequenceLiveConversion(key_event, commands,
                                          specialized_override);
}

bool KeyMapManager::GetCommandSequenceZenzConversion(
    const commands::KeyEvent& key_event, CommandSequence* commands,
    bool* zenz_override) const {
  if (zenz_override != nullptr) {
    *zenz_override = false;
  }
  if (keymap_zenz_conversion_.GetCommandSequence(key_event, commands)) {
    if (zenz_override != nullptr) {
      *zenz_override = true;
    }
    return true;
  }
  return keymap_conversion_.GetCommandSequence(key_event, commands);
}

bool KeyMapManager::GetCommandSequenceZeroQuerySuggestion(
    const commands::KeyEvent& key_event,
    CommandSequence* commands) const {
  if (keymap_zero_query_suggestion_.GetCommandSequence(key_event, commands)) {
    return true;
  }
  return keymap_precomposition_.GetCommandSequence(key_event, commands);
}

bool KeyMapManager::GetCommandSequenceSuggestion(
    const commands::KeyEvent& key_event,
    CommandSequence* commands) const {
  if (keymap_suggestion_.GetCommandSequence(key_event, commands)) {
    return true;
  }
  return keymap_composition_.GetCommandSequence(key_event, commands);
}

bool KeyMapManager::GetCommandSequenceExplicitSuggestion(
    const commands::KeyEvent& key_event,
    CommandSequence* commands) const {
  return keymap_suggestion_.GetCommandSequence(key_event, commands);
}

bool KeyMapManager::GetCommandSequencePrediction(
    const commands::KeyEvent& key_event,
    CommandSequence* commands) const {
  if (keymap_prediction_.GetCommandSequence(key_event, commands)) {
    return true;
  }
  return keymap_conversion_.GetCommandSequence(key_event, commands);
}

bool KeyMapManager::ResolveDirectCommandName(
    const std::string& command_string,
    DirectInputState::Commands* command) const {
  return ParseCommandDirect(command_string, command);
}

bool KeyMapManager::ResolvePrecompositionCommandName(
    const std::string& command_string,
    PrecompositionState::Commands* command) const {
  return ParseCommandPrecomposition(command_string, command);
}

bool KeyMapManager::ResolveCompositionCommandName(
    const std::string& command_string,
    CompositionState::Commands* command) const {
  return ParseCommandComposition(command_string, command);
}

bool KeyMapManager::ResolveConversionCommandName(
    const std::string& command_string,
    ConversionState::Commands* command) const {
  return ParseCommandConversion(command_string, command);
}

bool KeyMapManager::ParseCommandDirect(
    const std::string& command_string,
    DirectInputState::Commands* command) const {
  const auto it = command_direct_map_.find(NormalizeCommand(command_string));
  if (it == command_direct_map_.end()) {
    return false;
  }
  *command = it->second;
  return true;
}

// This should be in KeyMap instead of KeyMapManager.
bool KeyMapManager::ParseCommandPrecomposition(
    const std::string& command_string,
    PrecompositionState::Commands* command) const {
  const auto it =
      command_precomposition_map_.find(NormalizeCommand(command_string));
  if (it == command_precomposition_map_.end()) {
    return false;
  }
  *command = it->second;
  return true;
}

bool KeyMapManager::ParseCommandComposition(
    const std::string& command_string,
    CompositionState::Commands* command) const {
  const auto it =
      command_composition_map_.find(NormalizeCommand(command_string));
  if (it == command_composition_map_.end()) {
    return false;
  }
  *command = it->second;
  return true;
}

bool KeyMapManager::ParseCommandConversion(
    const std::string& command_string,
    ConversionState::Commands* command) const {
  const auto it =
      command_conversion_map_.find(NormalizeCommand(command_string));
  if (it == command_conversion_map_.end()) {
    return false;
  }
  *command = it->second;
  return true;
}

void KeyMapManager::AppendAvailableCommandNameDirect(
    absl::flat_hash_set<std::string>& command_names) const {
  for (const auto& [key, value] : command_direct_map_) {
    command_names.insert(key);
  }
}

void KeyMapManager::AppendAvailableCommandNamePrecomposition(
    absl::flat_hash_set<std::string>& command_names) const {
  for (const auto& [key, value] : command_precomposition_map_) {
    command_names.insert(key);
  }
}

void KeyMapManager::AppendAvailableCommandNameComposition(
    absl::flat_hash_set<std::string>& command_names) const {
  for (const auto& [key, value] : command_composition_map_) {
    command_names.insert(key);
  }
}

void KeyMapManager::AppendAvailableCommandNameConversion(
    absl::flat_hash_set<std::string>& command_names) const {
  for (const auto& [key, value] : command_conversion_map_) {
    command_names.insert(key);
  }
}

void KeyMapManager::AppendAvailableCommandNameZeroQuerySuggestion(
    absl::flat_hash_set<std::string>& command_names) const {
  AppendAvailableCommandNamePrecomposition(command_names);
}

void KeyMapManager::AppendAvailableCommandNameSuggestion(
    absl::flat_hash_set<std::string>& command_names) const {
  AppendAvailableCommandNameComposition(command_names);
}

void KeyMapManager::AppendAvailableCommandNamePrediction(
    absl::flat_hash_set<std::string>& command_names) const {
  AppendAvailableCommandNameConversion(command_names);
}

}  // namespace keymap
}  // namespace mozc

// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_GUI_CONFIG_DIALOG_ENGLISH_DICTIONARY_CONFIG_H_
#define MOZC_GUI_CONFIG_DIALOG_ENGLISH_DICTIONARY_CONFIG_H_

#include <set>
#include <string>
#include <vector>

#include "config/config_handler.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"

namespace mozc::gui::english_dictionary {

using Config = config::Config;
using Output = commands::Output;
enum class Editor { kDictionary, kPreferences };

// Edits made in subdialogs are discarded if the main editor is cancelled.
// Recompute missing keys from the original rows even when the table has
// been sorted or replaced via import.
struct DictionaryChanges {
  explicit DictionaryChanges(const Config& initial)
      : sources(initial.english_dictionary_sources().begin(),
                initial.english_dictionary_sources().end()) {}

  std::vector<Config::EnglishDictionarySource> sources;
  std::set<std::string> restored_inputs;
  bool reset_presets = false;
  bool reset_all = false;
};

Config BuildDraft(const Config& initial,
                  std::vector<Config::EnglishInputException> entries,
                  bool auto_update, const DictionaryChanges& changes);

// The master switch belongs to Preferences. Keep the catalog, tombstones
// and synchronization policy together, including proto2 field presence.
inline void CopyDictionary(const Config& source, Config* target) {
  target->mutable_english_input_exceptions()->CopyFrom(
      source.english_input_exceptions());
  target->mutable_suppressed_english_preset_ids()->CopyFrom(
      source.suppressed_english_preset_ids());
  target->mutable_english_dictionary_sources()->CopyFrom(
      source.english_dictionary_sources());
  target->mutable_suppressed_english_inputs()->CopyFrom(
      source.suppressed_english_inputs());
  if (source.has_auto_update_english_presets()) {
    target->set_auto_update_english_presets(source.auto_update_english_presets());
  } else {
    target->clear_auto_update_english_presets();
  }
}

inline bool SameDictionary(const Config& left, const Config& right) {
  Config a, b;
  CopyDictionary(left, &a);
  CopyDictionary(right, &b);
  return a.SerializeAsString() == b.SerializeAsString();
}

// Client has the GetConfig and CompareAndSetConfig APIs of ClientInterface.
// Never use a normalized projection as the expected CAS snapshot.
template <class Client>
Output::ConfigUpdateResult Save(Client& client, Editor editor,
                                const Config& initial, const Config& draft,
                                Config* committed) {
  Config pending;
  if (editor == Editor::kDictionary) {
    if (SameDictionary(initial, draft)) {
      *committed = initial;
      return Output::CONFIG_UPDATE_SUCCESS;
    }
    pending = initial;
    CopyDictionary(draft, &pending);
  } else {
    pending = draft;
    CopyDictionary(initial, &pending);
  }
  const auto result = client.CompareAndSetConfig(initial, pending, committed);
  if (result != Output::CONFIG_UPDATE_CONFLICT) return result;

  Config latest;
  if (!client.GetConfig(&latest)) return Output::CONFIG_UPDATE_FAILED;
  if (editor == Editor::kDictionary) {
    if (!SameDictionary(initial, latest)) return Output::CONFIG_UPDATE_CONFLICT;
    pending = latest;
    CopyDictionary(draft, &pending);
  } else {
    Config projected = initial;
    CopyDictionary(latest, &projected);
    if (config::ConfigHandler::RequiresDisplayRefresh(projected, latest)) {
      return Output::CONFIG_UPDATE_CONFLICT;
    }
    CopyDictionary(latest, &pending);
  }
  // Retry once only. A concurrent change during the read is still protected.
  return client.CompareAndSetConfig(latest, pending, committed);
}

}  // namespace mozc::gui::english_dictionary
#endif  // MOZC_GUI_CONFIG_DIALOG_ENGLISH_DICTIONARY_CONFIG_H_

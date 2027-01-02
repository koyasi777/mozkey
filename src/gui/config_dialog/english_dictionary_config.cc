// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "gui/config_dialog/english_dictionary_config.h"

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "composer/english_input_exceptions.h"
#include "config/config_handler.h"

namespace mozc::gui::english_dictionary {
namespace {

using EnglishEntry = Config::EnglishInputException;

bool SameEnglishRuleContent(const EnglishEntry& a, const EnglishEntry& b) {
  return a.input() == b.input() && a.preferred() == b.preferred() &&
         a.behavior() == b.behavior() && a.enabled() == b.enabled();
}

}  // namespace

Config BuildDraft(const Config& initial, std::vector<EnglishEntry> entries,
                  bool auto_update, const DictionaryChanges& changes) {
  const auto& original_entries = initial.english_input_exceptions();
  const auto& catalog =
      config::ConfigHandler::RecommendedEnglishInputExceptions();
  std::map<std::string, const EnglishEntry*> originals;
  std::map<std::string, const EnglishEntry*> official;
  for (const auto& old : original_entries) {
    if (!old.system_preset_id().empty()) {
      originals.emplace(old.system_preset_id(), &old);
    }
  }
  for (const auto& preset : catalog) {
    official.emplace(preset.system_preset_id(), &preset);
  }
  std::set<std::string> remaining_inputs;
  std::set<std::string> kept_ids;
  for (auto& row : entries) {
    remaining_inputs.insert(row.input());
    const std::string& id = row.system_preset_id();
    if (id.empty()) continue;
    const auto original = originals.find(id);
    const auto preset = official.find(id);
    if ((original != originals.end() &&
         SameEnglishRuleContent(row, *original->second)) ||
        (preset != official.end() &&
         SameEnglishRuleContent(row, *preset->second))) {
      kept_ids.insert(id);
    } else {
      row.clear_system_preset_id();
    }
  }

  // A catalog ID tracks management, while a key also protects arbitrary
  // user rows from future additions to the catalog or an external file.
  const std::set<std::string> old_ids(
      initial.suppressed_english_preset_ids().begin(),
      initial.suppressed_english_preset_ids().end());
  const std::set<std::string> old_keys(
      initial.suppressed_english_inputs().begin(),
      initial.suppressed_english_inputs().end());
  std::set<std::string> ids, keys;
  if (!changes.reset_all) {
    ids = old_ids;
    keys = old_keys;
    for (const auto& old : original_entries) {
      if (!remaining_inputs.contains(old.input()) &&
          composer::EnglishInputExceptions::IsValidInput(old.input())) {
        keys.insert(old.input());
        if (official.contains(old.input())) ids.insert(old.input());
      }
      if (!old.system_preset_id().empty() && !changes.reset_presets) {
        ids.insert(old.system_preset_id());
      }
    }
  }
  if (changes.reset_all || changes.reset_presets) {
    for (const auto& preset : catalog) {
      // Preserve a deletion made after the reset but before OK.
      ids.insert(preset.system_preset_id());
    }
  }
  for (const auto& id : kept_ids) ids.erase(id);
  for (const auto& key : remaining_inputs) keys.erase(key);
  // Legacy catalog IDs are also trigger strings. An explicit restore
  // releases both forms, but editing another field never releases either.
  for (const auto& key : changes.restored_inputs) {
    ids.erase(key);
    keys.erase(key);
  }

  // A legacy row may omit proto2 defaults. Preserve its wire representation
  // when the editable fields have not changed.
  if (entries.size() == static_cast<size_t>(original_entries.size())) {
    for (int i = 0; i < original_entries.size(); ++i) {
      if (entries[i].system_preset_id() ==
              original_entries[i].system_preset_id() &&
          SameEnglishRuleContent(entries[i], original_entries[i])) {
        entries[i] = original_entries[i];
      }
    }
  }
  Config draft = initial;
  if (ids != old_ids) {
    draft.clear_suppressed_english_preset_ids();
    for (const auto& id : ids) draft.add_suppressed_english_preset_ids(id);
  }
  if (keys != old_keys) {
    draft.clear_suppressed_english_inputs();
    for (const auto& key : keys) draft.add_suppressed_english_inputs(key);
  }
  if (initial.auto_update_english_presets() != auto_update) {
    draft.set_auto_update_english_presets(auto_update);
  }
  draft.clear_english_input_exceptions();
  for (auto& entry : entries) {
    *draft.add_english_input_exceptions() = std::move(entry);
  }
  draft.clear_english_dictionary_sources();
  for (const auto& source : changes.sources) {
    *draft.add_english_dictionary_sources() = source;
  }
  return draft;
}

}  // namespace mozc::gui::english_dictionary

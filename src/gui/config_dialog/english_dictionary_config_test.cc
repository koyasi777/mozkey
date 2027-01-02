// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "gui/config_dialog/english_dictionary_config.h"

#include <string>
#include <utility>
#include <vector>

#include "testing/gunit.h"

namespace mozc::gui::english_dictionary {
namespace {

struct Store {
  Config current;
  int writes = 0;
  int reads = 0;
  bool readable = true;
  bool race = false;
  Output::ConfigUpdateResult result = Output::CONFIG_UPDATE_SUCCESS;

  bool GetConfig(Config* value) {
    ++reads;
    *value = current;
    if (race) current.set_use_auto_conversion(true);
    return readable;
  }

  Output::ConfigUpdateResult CompareAndSetConfig(
      const Config& expected, const Config& pending, Config* committed) {
    ++writes;
    if (current.SerializeAsString() != expected.SerializeAsString()) {
      return Output::CONFIG_UPDATE_CONFLICT;
    }
    if (result == Output::CONFIG_UPDATE_SUCCESS) {
      current = pending;
      *committed = current;
    }
    return result;
  }
};

Config Dictionary() {
  Config value;
  value.set_auto_update_english_presets(false);
  value.add_suppressed_english_preset_ids("github");
  auto* row = value.add_english_input_exceptions();
  row->set_input("github");
  row->set_preferred("GitHub");
  return value;
}

TEST(EnglishDictionaryConfigTest, DictionaryPreservesOtherSettings) {
  Store store;
  store.current.set_enable_english_input_exceptions(false);
  store.current.set_use_live_conversion(true);
  Config draft = Dictionary();
  draft.set_enable_english_input_exceptions(true);
  Config saved;
  ASSERT_EQ(Save(store, Editor::kDictionary, Config(), draft, &saved),
            Output::CONFIG_UPDATE_SUCCESS);
  EXPECT_TRUE(SameDictionary(saved, draft));
  EXPECT_TRUE(saved.use_live_conversion());
  EXPECT_FALSE(saved.enable_english_input_exceptions());
  EXPECT_EQ(store.writes, 2);
}

TEST(EnglishDictionaryConfigTest, LexiconDraftSurvivesEnglishOnlyRace) {
  Store store;
  store.current = Dictionary();
  Config draft, saved;
  draft.add_local_lexicon_ids("medical");
  draft.add_disabled_local_lexicon_ids("other");
  ASSERT_EQ(Save(store, Editor::kPreferences, Config(), draft, &saved),
            Output::CONFIG_UPDATE_SUCCESS);
  EXPECT_TRUE(SameDictionary(saved, Dictionary()));
  ASSERT_EQ(saved.local_lexicon_ids_size(), 1);
  ASSERT_EQ(saved.disabled_local_lexicon_ids_size(), 1);
  EXPECT_EQ(saved.local_lexicon_ids(0), "medical");
  EXPECT_EQ(saved.disabled_local_lexicon_ids(0), "other");
}

TEST(EnglishDictionaryConfigTest, Phase11DefaultsSurviveUnrelatedEdits) {
  Store store;
  store.current = Dictionary();
  Config draft, saved;
  draft.add_local_lexicon_ids("medical");
  auto* mode = draft.add_local_lexicon_defaults();
  mode->set_id("medical");
  mode->set_mode("pin");
  ASSERT_EQ(Save(store, Editor::kPreferences, Config(), draft, &saved),
            Output::CONFIG_UPDATE_SUCCESS);
  ASSERT_EQ(saved.local_lexicon_defaults_size(), 1);
  EXPECT_EQ(saved.local_lexicon_defaults(0).mode(), "pin");
  EXPECT_TRUE(SameDictionary(saved, Dictionary()));
  const auto original = saved;
  store.current.mutable_local_lexicon_defaults(0)->set_mode("suppress");
  draft = original;
  draft.clear_local_lexicon_defaults();
  EXPECT_EQ(Save(store, Editor::kPreferences, original, draft, &saved),
            Output::CONFIG_UPDATE_CONFLICT);
  EXPECT_EQ(store.current.local_lexicon_defaults(0).mode(), "suppress");
}

TEST(EnglishDictionaryConfigTest, LexiconSaveCannotOverwriteSuggestionChange) {
  Store store;
  Config original, draft, saved;
  original.set_use_dictionary_suggest(true);
  store.current.set_use_dictionary_suggest(false);
  draft = original;
  draft.add_local_lexicon_ids("sample");
  EXPECT_EQ(Save(store, Editor::kPreferences, original, draft, &saved),
            Output::CONFIG_UPDATE_CONFLICT);
  EXPECT_FALSE(store.current.use_dictionary_suggest());
  EXPECT_EQ(store.current.local_lexicon_ids_size(), 0);
}

TEST(EnglishDictionaryConfigTest, LexiconConcurrentChangeIsNotOverwritten) {
  Store store;
  store.current.add_local_lexicon_ids("other");
  Config draft, saved;
  draft.add_disabled_local_lexicon_ids("other");
  EXPECT_EQ(Save(store, Editor::kPreferences, Config(), draft, &saved),
            Output::CONFIG_UPDATE_CONFLICT);
  EXPECT_EQ(store.writes, 1);
  EXPECT_EQ(store.current.local_lexicon_ids_size(), 1);
}

TEST(EnglishDictionaryConfigTest, PreferencesKeepConcurrentDictionary) {
  Store store;
  store.current = Dictionary();
  store.current.mutable_general_config()->set_last_modified_time(123);
  Config draft, saved;
  draft.set_use_live_conversion(true);
  ASSERT_EQ(Save(store, Editor::kPreferences, Config(), draft, &saved),
            Output::CONFIG_UPDATE_SUCCESS);
  EXPECT_TRUE(saved.use_live_conversion());
  EXPECT_TRUE(SameDictionary(saved, Dictionary()));
  EXPECT_EQ(store.writes, 2);
}

TEST(EnglishDictionaryConfigTest, PreferencesResetKeepsDictionary) {
  Store store;
  Config initial = Dictionary();
  initial.set_use_live_conversion(true);
  store.current = initial;
  Config saved;
  ASSERT_EQ(Save(store, Editor::kPreferences, initial, Config(), &saved),
            Output::CONFIG_UPDATE_SUCCESS);
  EXPECT_FALSE(saved.use_live_conversion());
  EXPECT_TRUE(SameDictionary(saved, initial));
}

TEST(EnglishDictionaryConfigTest, DictionaryResetKeepsMasterSwitch) {
  Store store;
  Config initial = Dictionary();
  initial.set_enable_english_input_exceptions(false);
  store.current = initial;
  Config draft, saved;
  draft.set_enable_english_input_exceptions(true);
  ASSERT_EQ(Save(store, Editor::kDictionary, initial, draft, &saved),
            Output::CONFIG_UPDATE_SUCCESS);
  EXPECT_TRUE(saved.has_enable_english_input_exceptions());
  EXPECT_FALSE(saved.enable_english_input_exceptions());
  EXPECT_FALSE(saved.has_auto_update_english_presets());
  EXPECT_TRUE(SameDictionary(saved, Config()));
}

TEST(EnglishDictionaryConfigTest, IndependentDictionaryFieldsConflictTogether) {
  for (int i = 0; i < 5; ++i) {
    Store store;
    if (i == 0) store.current.add_english_input_exceptions()->set_input("go");
    if (i == 1) store.current.set_auto_update_english_presets(false);
    if (i == 2) store.current.add_suppressed_english_preset_ids("go");
    if (i == 3) store.current.add_suppressed_english_inputs("oldword");
    if (i == 4) store.current.add_english_dictionary_sources()->set_path("one.tsv");
    const auto before = store.current.SerializeAsString();
    Config saved;
    EXPECT_EQ(Save(store, Editor::kDictionary, Config(), Dictionary(), &saved),
              Output::CONFIG_UPDATE_CONFLICT);
    EXPECT_EQ(store.current.SerializeAsString(), before);
    EXPECT_EQ(store.writes, 1);
  }
}

TEST(EnglishDictionaryConfigTest, ConcurrentPreferencesRemainProtected) {
  Store store;
  store.current = Dictionary();
  store.current.set_use_live_conversion(true);
  Config saved;
  EXPECT_EQ(Save(store, Editor::kPreferences, Config(), Config(), &saved),
            Output::CONFIG_UPDATE_CONFLICT);
  EXPECT_EQ(store.writes, 1);
}

TEST(EnglishDictionaryConfigTest, NoOpDoesNotWrite) {
  Store store;
  Config saved;
  EXPECT_EQ(Save(store, Editor::kDictionary, Dictionary(), Dictionary(), &saved),
            Output::CONFIG_UPDATE_SUCCESS);
  EXPECT_EQ(store.writes, 0);
  EXPECT_EQ(store.reads, 0);
}

TEST(EnglishDictionaryConfigTest, NeverReplayFailureOrLostReply) {
  for (auto result : {Output::CONFIG_UPDATE_FAILED, Output::CONFIG_UPDATE_UNKNOWN}) {
    Store store;
    store.result = result;
    Config saved;
    EXPECT_EQ(Save(store, Editor::kDictionary, Config(), Dictionary(), &saved),
              result);
    EXPECT_EQ(store.writes, 1);
    EXPECT_EQ(store.reads, 0);
  }
}

TEST(EnglishDictionaryConfigTest, ConflictReadFailureDoesNotOverwrite) {
  Store store;
  store.current.set_use_live_conversion(true);
  store.readable = false;
  Config saved;
  EXPECT_EQ(Save(store, Editor::kDictionary, Config(), Dictionary(), &saved),
            Output::CONFIG_UPDATE_FAILED);
  EXPECT_EQ(store.writes, 1);
}

TEST(EnglishDictionaryConfigTest, SecondRaceStops) {
  Store store;
  store.current.set_use_live_conversion(true);
  store.race = true;
  Config saved;
  EXPECT_EQ(Save(store, Editor::kDictionary, Config(), Dictionary(), &saved),
            Output::CONFIG_UPDATE_CONFLICT);
  EXPECT_EQ(store.writes, 2);
  EXPECT_EQ(store.reads, 1);
  EXPECT_TRUE(store.current.use_auto_conversion());
}

TEST(EnglishDictionaryConfigTest, ReferencesStaySeparateAndSurvivePreferences) {
  Store store;
  const Config initial = Dictionary();
  store.current = initial;
  DictionaryChanges changes(initial);
  changes.sources.emplace_back().set_path("first.tsv");
  changes.sources.emplace_back().set_path("second.json");
  changes.sources.back().set_enabled(false);
  std::swap(changes.sources[0], changes.sources[1]);
  auto draft = BuildDraft(initial, {initial.english_input_exceptions(0)},
                          false, changes);
  draft.add_suppressed_english_inputs("oldword");
  Config committed;
  ASSERT_EQ(Save(store, Editor::kDictionary, initial, draft, &committed),
            Output::CONFIG_UPDATE_SUCCESS);
  Config preferences;
  preferences.set_use_live_conversion(true);
  ASSERT_EQ(Save(store, Editor::kPreferences, initial, preferences, &committed),
            Output::CONFIG_UPDATE_SUCCESS);
  EXPECT_TRUE(committed.use_live_conversion());
  EXPECT_TRUE(SameDictionary(committed, draft));
  ASSERT_EQ(committed.english_dictionary_sources_size(), 2);
  EXPECT_EQ(committed.english_dictionary_sources(0).path(), "second.json");
  EXPECT_FALSE(committed.english_dictionary_sources(0).enabled());
  EXPECT_TRUE(committed.english_dictionary_sources(1).enabled());
  EXPECT_FALSE(committed.english_dictionary_sources(1).has_enabled());
  EXPECT_EQ(committed.english_input_exceptions_size(), 1);
  ASSERT_EQ(committed.suppressed_english_inputs_size(), 1);
  EXPECT_EQ(committed.suppressed_english_inputs(0), "oldword");
}

TEST(EnglishDictionaryConfigTest, SourceOrderAndActivationAreCasProtected) {
  Config initial;
  initial.add_english_dictionary_sources()->set_path("first.tsv");
  initial.add_english_dictionary_sources()->set_path("second.json");
  for (int i = 0; i < 3; ++i) {
    Store store;
    store.current = initial;
    auto* list = store.current.mutable_english_dictionary_sources();
    if (i == 0) list->SwapElements(0, 1);
    if (i == 1) list->Mutable(0)->set_enabled(false);
    if (i == 2) list->RemoveLast();
    Config committed;
    EXPECT_EQ(Save(store, Editor::kDictionary, initial, Dictionary(), &committed),
              Output::CONFIG_UPDATE_CONFLICT);
    EXPECT_EQ(store.writes, 1);
  }
}

TEST(EnglishDictionaryConfigTest, RenameAndDeleteProtectCustomTriggers) {
  Config initial;
  auto* row = initial.add_english_input_exceptions();
  row->set_input("customtrigger");
  row->set_preferred("Custom Trigger");
  row->set_enabled(false);
  initial.add_english_dictionary_sources()->set_path("first.tsv");
  DictionaryChanges changes(initial);
  auto renamed = *row;
  renamed.set_input("renamedtrigger");
  const auto draft = BuildDraft(initial, {renamed}, true, changes);
  ASSERT_EQ(draft.suppressed_english_inputs_size(), 1);
  EXPECT_EQ(draft.suppressed_english_inputs(0), "customtrigger");
  EXPECT_EQ(draft.suppressed_english_preset_ids_size(), 0);
  EXPECT_FALSE(draft.english_input_exceptions(0).enabled());
  const auto deleted = BuildDraft(draft, {}, true, DictionaryChanges(draft));
  ASSERT_EQ(deleted.suppressed_english_inputs_size(), 2);
  EXPECT_EQ(deleted.suppressed_english_inputs(1), "renamedtrigger");
  EXPECT_EQ(deleted.english_dictionary_sources_size(), 1);
  EXPECT_EQ(deleted.english_input_exceptions_size(), 0);
  changes = DictionaryChanges(deleted);
  changes.restored_inputs.insert("customtrigger");
  const auto restored = BuildDraft(deleted, {}, true, changes);
  ASSERT_EQ(restored.suppressed_english_inputs_size(), 1);
  EXPECT_EQ(restored.suppressed_english_inputs(0), "renamedtrigger");
}

TEST(EnglishDictionaryConfigTest, ManagedDisableAndExplicitRestore) {
  Config initial;
  const auto& presets = config::ConfigHandler::RecommendedEnglishInputExceptions();
  ASSERT_FALSE(presets.empty());
  *initial.add_english_input_exceptions() = presets.front();
  const auto& preset = initial.english_input_exceptions(0);
  auto disabled = preset;
  disabled.set_enabled(false);
  const auto custom = BuildDraft(initial, {disabled}, true, DictionaryChanges(initial));
  ASSERT_EQ(custom.english_input_exceptions_size(), 1);
  EXPECT_TRUE(custom.english_input_exceptions(0).system_preset_id().empty());
  EXPECT_FALSE(custom.english_input_exceptions(0).enabled());
  ASSERT_EQ(custom.suppressed_english_preset_ids_size(), 1);
  EXPECT_EQ(custom.suppressed_english_preset_ids(0), preset.system_preset_id());
  const auto deleted = BuildDraft(custom, {}, true, DictionaryChanges(custom));
  EXPECT_EQ(deleted.suppressed_english_inputs_size(), 1);
  EXPECT_EQ(deleted.suppressed_english_preset_ids_size(), 1);
  DictionaryChanges changes(deleted);
  changes.restored_inputs.insert(preset.input());
  const auto restored = BuildDraft(deleted, {}, true, changes);
  EXPECT_EQ(restored.suppressed_english_inputs_size(), 0);
  EXPECT_EQ(restored.suppressed_english_preset_ids_size(), 0);
}

TEST(EnglishDictionaryConfigTest, InternalResetKeepsLinksAndLaterDeletions) {
  Config initial;
  initial.add_english_dictionary_sources()->set_path("first.tsv");
  initial.add_suppressed_english_inputs("customtrigger");
  DictionaryChanges changes(initial);
  changes.reset_all = true;
  auto presets = config::ConfigHandler::RecommendedEnglishInputExceptions();
  ASSERT_FALSE(presets.empty());
  const std::string removed = presets.back().system_preset_id();
  presets.pop_back();
  const auto draft = BuildDraft(initial, std::move(presets), true, changes);
  EXPECT_EQ(draft.english_dictionary_sources_size(), 1);
  EXPECT_EQ(draft.suppressed_english_inputs_size(), 0);
  ASSERT_EQ(draft.suppressed_english_preset_ids_size(), 1);
  EXPECT_EQ(draft.suppressed_english_preset_ids(0), removed);
}

TEST(EnglishDictionaryConfigTest, NoOpWithDefaultsAndExistingLinks) {
  Config initial;
  initial.add_english_dictionary_sources()->set_path("first.tsv");
  initial.add_suppressed_english_inputs("unused");
  auto* row = initial.add_english_input_exceptions();
  row->set_input("myname");
  row->set_preferred("MyName");
  auto read = *row;
  read.set_enabled(true);
  read.set_behavior(Config::EnglishInputException::AUTO_ASCII);
  const auto unchanged = BuildDraft(initial, {read}, true, DictionaryChanges(initial));
  EXPECT_TRUE(SameDictionary(initial, unchanged));
}

TEST(EnglishDictionaryConfigTest, RepairInvalidLegacyRowWithoutInvalidTombstone) {
  Config initial;
  initial.add_english_input_exceptions()->set_input("Bad input");
  const auto repaired = BuildDraft(initial, {}, true, DictionaryChanges(initial));
  EXPECT_EQ(repaired.english_input_exceptions_size(), 0);
  EXPECT_EQ(repaired.suppressed_english_inputs_size(), 0);
}

TEST(EnglishDictionaryConfigTest, FullDictionaryKeepsOrder) {
  Config source, copy;
  for (int i = 0; i < 4096; ++i) {
    auto* row = source.add_english_input_exceptions();
    std::string key = "aaaa";
    int n = i;
    for (char& ch : key) {
      ch = static_cast<char>('a' + n % 26);
      n /= 26;
    }
    row->set_input(key);
    row->set_preferred("Example");
  }
  CopyDictionary(source, &copy);
  ASSERT_TRUE(SameDictionary(source, copy));
  copy.mutable_english_input_exceptions()->SwapElements(0, 4095);
  EXPECT_FALSE(SameDictionary(source, copy));
}

}  // namespace
}  // namespace mozc::gui::english_dictionary

// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "gui/config_dialog/english_dictionary_config.h"

#include <string>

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
  for (int i = 0; i < 3; ++i) {
    Store store;
    if (i == 0) store.current.add_english_input_exceptions()->set_input("go");
    if (i == 1) store.current.set_auto_update_english_presets(false);
    if (i == 2) store.current.add_suppressed_english_preset_ids("go");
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

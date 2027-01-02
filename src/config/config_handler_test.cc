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

#include "config/config_handler.h"
#include "config/linux_kana_layout.h"
#include "config/linux_preedit.h"

#include <array>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif  // __APPLE__

#include "absl/container/flat_hash_set.h"
#include "absl/random/random.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/notification.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "base/clock.h"
#include "base/clock_mock.h"
#include "base/file/temp_dir.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "base/thread.h"
#include "config/local_lexicon_config.h"
#include "config/external_dictionary_config.h"
#include "protocol/config.pb.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace config {
namespace {

class ConfigHandlerTest : public testing::TestWithTempUserProfile {
 protected:
  ConfigHandlerTest()
      : default_config_filename_(ConfigHandler::GetConfigFileNameForTesting()) {
  }
  ~ConfigHandlerTest() override {
    ConfigHandler::SetConfigFileNameForTesting(default_config_filename_);
  }

 private:
  std::string default_config_filename_;
};

TEST(LinuxKanaLayoutTest, ResolvesReportedLayoutAndExplicitOverride) {
  for (const auto layout : {"", "default", "jp", "jp-106", "jp(kana)"}) {
    EXPECT_TRUE(IsJapaneseKanaLayout(layout)) << layout;
  }
  for (const auto layout : {"us", "us-intl", "us(dvorak)", "jp2", "de"}) {
    EXPECT_FALSE(IsJapaneseKanaLayout(layout)) << layout;
  }
  for (bool platform : {false, true}) {
    Config prefs;
    EXPECT_FALSE(prefs.has_linux_kana_layout());
    prefs.set_use_japanese_layout(!platform);
    EXPECT_EQ(UseJapaneseKanaLayout(prefs.linux_kana_layout(), platform),
              platform);
    for (auto choice : {Config::LINUX_KANA_US, Config::LINUX_KANA_JP,
                        Config::LINUX_KANA_AUTO}) {
      prefs.set_linux_kana_layout(choice);
      Config restored;
      ASSERT_TRUE(restored.ParseFromString(prefs.SerializeAsString()));
      EXPECT_EQ(restored.use_japanese_layout(), !platform);
      EXPECT_EQ(UseJapaneseKanaLayout(restored.linux_kana_layout(), platform),
                choice == Config::LINUX_KANA_AUTO ? platform
                                                  : choice == Config::LINUX_KANA_JP);
    }
  }
}

TEST(LinuxKanaLayoutTest, PositionSelectionIsExplicit) {
  for (bool platform : {false, true}) {
    EXPECT_TRUE(UseJapaneseKanaLayout(Config::LINUX_KANA_POSITION_JP, platform));
    EXPECT_FALSE(UseJapaneseKanaLayout(Config::LINUX_KANA_POSITION_US, platform));
  }
  EXPECT_FALSE(UseKanaPositions(Config::LINUX_KANA_AUTO));
  EXPECT_FALSE(UseKanaPositions(Config::LINUX_KANA_JP));
  EXPECT_FALSE(UseKanaPositions(Config::LINUX_KANA_US));
  EXPECT_TRUE(UseKanaPositions(Config::LINUX_KANA_POSITION_JP));
  EXPECT_TRUE(UseKanaPositions(Config::LINUX_KANA_POSITION_US));
}

TEST(LinuxReconversionKeysTest, ResolveStoredPolicyAfterRoundTrip) {
  for (bool panel : {false, true}) {
    for (bool selection_only : {false, true}) {
      Config prefs;
      prefs.set_linux_panel_reconversion(panel);
      prefs.set_linux_reconversion_only(selection_only);
      EXPECT_FALSE(prefs.has_linux_disable_reconversion_keys());
      EXPECT_EQ(LinuxReconversionKeysDisabled(prefs),
                !(panel && selection_only));
      for (bool disabled : {false, true}) {
        prefs.set_linux_disable_reconversion_keys(disabled);
        Config restored;
        ASSERT_TRUE(restored.ParseFromString(prefs.SerializeAsString()));
        EXPECT_TRUE(restored.has_linux_disable_reconversion_keys());
        const bool blocked = disabled || !panel || !selection_only;
        EXPECT_EQ(LinuxReconversionKeysDisabled(restored), blocked);
        SetLinuxReconversionEnabled(restored, !blocked);
        EXPECT_EQ(restored.SerializeAsString(), prefs.SerializeAsString());
        SetLinuxReconversionEnabled(restored, true);
        EXPECT_FALSE(LinuxReconversionKeysDisabled(restored));
        EXPECT_TRUE(LinuxReconversionOnly(restored));
        SetLinuxReconversionEnabled(restored, false);
        EXPECT_TRUE(LinuxReconversionKeysDisabled(restored));
      }
    }
  }
}

TEST(LinuxPreeditTest, ReconversionOnlyNeedsBothOptions) {
  Config prefs;
  EXPECT_FALSE(LinuxReconversionOnly(prefs));
  prefs.set_linux_reconversion_only(true);
  EXPECT_FALSE(LinuxReconversionOnly(prefs));
  prefs.set_linux_panel_reconversion(true);
  Config restored;
  ASSERT_TRUE(restored.ParseFromString(prefs.SerializeAsString()));
  EXPECT_TRUE(LinuxReconversionOnly(restored));
  EXPECT_EQ(LinuxPreeditMode(restored), Config::LINUX_PREEDIT_INLINE);
  restored.clear_linux_reconversion_only();
  EXPECT_FALSE(LinuxReconversionOnly(restored));
}

TEST(LinuxPreeditTest, AbsentLegacyAndExplicitValues) {
  Config prefs;
  EXPECT_EQ(LinuxPreeditMode(prefs), Config::LINUX_PREEDIT_INLINE);
  SetLinuxPreeditMode(prefs, Config::LINUX_PREEDIT_INLINE);
  EXPECT_FALSE(prefs.has_linux_preedit_placement());
  prefs.set_linux_panel_over_selection(true);
  EXPECT_EQ(LinuxPreeditMode(prefs), Config::LINUX_PREEDIT_SELECTION);
  SetLinuxPreeditMode(prefs, Config::LINUX_PREEDIT_SELECTION);
  EXPECT_FALSE(prefs.has_linux_preedit_placement());
  SetLinuxPreeditMode(prefs, Config::LINUX_PREEDIT_PANEL);
  EXPECT_FALSE(prefs.has_linux_panel_over_selection());
  EXPECT_TRUE(PreferPanel(LinuxPreeditMode(prefs), false));
  SetLinuxPreeditMode(prefs, -1);
  EXPECT_EQ(LinuxPreeditMode(prefs), Config::LINUX_PREEDIT_PANEL);
  prefs.set_linux_panel_over_selection(true);
  SetLinuxPreeditMode(prefs, Config::LINUX_PREEDIT_INLINE);
  EXPECT_FALSE(PreferPanel(LinuxPreeditMode(prefs), true));
}

TEST_F(ConfigHandlerTest, Phase17LegacyIdsKeepOrderAndMainPreferences) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "old.db");
  Config stored;
  stored.set_use_live_backspace_reading(true);
  stored.set_resume_live_conversion_after_backspace(false);
  stored.set_live_backspace_delay_msec(450);
  auto* rule = stored.add_local_lexicon_defaults();
  rule->set_id("beta");
  rule->set_mode("prefer");
  rule->set_file_path("synthetic.tsv");
  rule->set_text_format("mozc");
  rule->set_missing_pos("名詞");
  rule->set_display_name("テスト");
  rule->set_charset("sjis");
  std::string wire = stored.SerializeAsString();
  wire.append("\xd2\x5a\x05" "gamma" "\xda\x5a\x04" "beta" "\xd2\x5a\x05" "alpha");
  ASSERT_OK(FileUtil::SetContents(path, wire));
  ConfigHandler::SetConfigFileNameForTesting(path);
  ConfigHandler::Reload();
  auto cfg = ConfigHandler::GetCopiedConfig();
  ASSERT_EQ(cfg.local_lexicon_ids_size(), 2);
  EXPECT_EQ(cfg.local_lexicon_ids(0), "gamma");
  EXPECT_EQ(cfg.local_lexicon_ids(1), "alpha");
  ASSERT_EQ(cfg.disabled_local_lexicon_ids_size(), 1);
  EXPECT_EQ(cfg.disabled_local_lexicon_ids(0), "beta");
  ASSERT_EQ(cfg.local_lexicon_defaults_size(), 1);
  EXPECT_EQ(cfg.local_lexicon_defaults(0).SerializeAsString(),
            rule->SerializeAsString());
  EXPECT_TRUE(cfg.use_live_backspace_reading());
  EXPECT_TRUE(cfg.has_resume_live_conversion_after_backspace());
  EXPECT_FALSE(cfg.resume_live_conversion_after_backspace());
  EXPECT_EQ(cfg.live_backspace_delay_msec(), 450);
  cfg.clear_local_lexicon_ids();
  cfg.clear_disabled_local_lexicon_ids();
  cfg.clear_local_lexicon_defaults();
  ConfigHandler::SetConfig(cfg);
  ConfigHandler::Reload();
  const auto empty = ConfigHandler::GetCopiedConfig();
  EXPECT_EQ(empty.local_lexicon_ids_size(), 0);
  EXPECT_EQ(empty.disabled_local_lexicon_ids_size(), 0);
  EXPECT_EQ(empty.live_backspace_delay_msec(), 450);
}

TEST_F(ConfigHandlerTest, Phase17DisabledOnlyRemainsDisabled) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "disabled.db");
  // Old profile: only one disabled registration and a retired scope bit.
  ASSERT_OK(FileUtil::SetContents(path, "\xda\x5a\x04" "beta" "\xe0\x5a\x01"));
  ConfigHandler::SetConfigFileNameForTesting(path);
  for (int i = 0; i < 2; ++i) {
    ConfigHandler::Reload();
    auto cfg = ConfigHandler::GetCopiedConfig();
    EXPECT_EQ(cfg.local_lexicon_ids_size(), 0);
    ASSERT_EQ(cfg.disabled_local_lexicon_ids_size(), 1);
    EXPECT_EQ(cfg.disabled_local_lexicon_ids(0), "beta");
    EXPECT_TRUE(cfg.use_live_backspace_reading());
    EXPECT_TRUE(cfg.resume_live_conversion_after_backspace());
    EXPECT_EQ(cfg.live_backspace_delay_msec(), 600);
    cfg.set_use_live_conversion(!cfg.use_live_conversion());
    ConfigHandler::SetConfig(cfg);
  }
}

TEST_F(ConfigHandlerTest, ShiftAsciiCommitDefaultsOffAndRoundTrips) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "shift_ascii.db");
  ConfigHandler::SetConfigFileNameForTesting(path);
  ConfigHandler::Reload();
  EXPECT_FALSE(Config().commit_live_conversion_on_shift_ascii_input());
  EXPECT_FALSE(ConfigHandler::GetCopiedConfig()
                   .commit_live_conversion_on_shift_ascii_input());
  EXPECT_FALSE(ConfigHandler::GetProductDefaultConfig()
                   .commit_live_conversion_on_shift_ascii_input());

  // Field 1044 in existing profiles is a Zenz preference. It must not
  // opt users into committing a live conversion on a Shift transition.
  Config legacy;
  legacy.set_use_zenz_strict_reading_preservation(true);
  // A Shift preference change must preserve saved values even when the
  // product defaults for live editing have changed.
  legacy.set_live_conversion_delay_msec(300);
  legacy.set_live_backspace_delay_msec(700);
  legacy.set_show_live_conversion_ruby_window(false);
  ASSERT_OK(FileUtil::SetContents(path, legacy.SerializeAsString()));
  ConfigHandler::Reload();
  const Config loaded = ConfigHandler::GetCopiedConfig();
  EXPECT_FALSE(loaded.has_commit_live_conversion_on_shift_ascii_input());
  EXPECT_FALSE(loaded.commit_live_conversion_on_shift_ascii_input());
  EXPECT_TRUE(loaded.use_zenz_strict_reading_preservation());

  for (bool live : {false, true}) {
    for (bool commit : {false, true}) {
      const Config current = ConfigHandler::GetCopiedConfig();
      Config next = current;
      next.set_use_live_conversion(live);
      next.set_commit_live_conversion_on_shift_ascii_input(commit);
      Config saved;
      ASSERT_EQ(ConfigHandler::CompareAndSetConfig(current, next, &saved),
                ConfigHandler::UpdateResult::kSuccess);
      ConfigHandler::Reload();
      const Config restored = ConfigHandler::GetCopiedConfig();
      EXPECT_TRUE(restored.has_commit_live_conversion_on_shift_ascii_input());
      EXPECT_EQ(restored.commit_live_conversion_on_shift_ascii_input(), commit);
      EXPECT_EQ(restored.use_live_conversion(), live);
      EXPECT_TRUE(restored.use_zenz_strict_reading_preservation());
      EXPECT_FALSE(restored.has_use_nagamochi_history());
      EXPECT_EQ(restored.live_conversion_delay_msec(), 300u);
      EXPECT_EQ(restored.live_backspace_delay_msec(), 700u);
      EXPECT_FALSE(restored.show_live_conversion_ruby_window());
    }
  }
}

TEST_F(ConfigHandlerTest, Phase17NoPartialMigrationOrReactivation) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "mixed.db");
  ConfigHandler::SetConfigFileNameForTesting(path);
  for (bool current : {false, true}) {
    Config stored;
    if (current) stored.add_disabled_local_lexicon_ids("alpha");
    std::string wire = stored.SerializeAsString();
    wire.append("\xd2\x5a\x05" "alpha" "\xe0\x5a\x01");
    if (!current) wire.append("\xda\x5a\x05" "alpha");
    ASSERT_OK(FileUtil::SetContents(path, wire));
    ConfigHandler::Reload();
    const auto cfg = ConfigHandler::GetCopiedConfig();
    EXPECT_EQ(cfg.local_lexicon_ids_size(), 0);
    EXPECT_EQ(cfg.disabled_local_lexicon_ids_size(), current ? 1 : 0);
    EXPECT_EQ(cfg.live_backspace_delay_msec(), 600);
  }
}

#if defined(MOZKEY_MITSUME_DEFAULT_ON) && defined(MOZKEY_MITSUME_DEFAULT_MEDIUM)
constexpr auto kDefaultMitsumeModel = Config::MITSUME_MEDIUM;
#else
constexpr auto kDefaultMitsumeModel = Config::MITSUME_NANO;
#endif

TEST_F(ConfigHandlerTest, MitsumeModelIsIndependentOfOptInAndZenz) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "mitsume.db");
  ConfigHandler::SetConfigFileNameForTesting(path);
  ConfigHandler::Reload();
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().mitsume_model(), kDefaultMitsumeModel);
  EXPECT_EQ(ConfigHandler::GetProductDefaultConfig().mitsume_model(),
            kDefaultMitsumeModel);
  EXPECT_FALSE(ConfigHandler::DefaultConfig().has_mitsume_model());

  Config stored;
  stored.set_use_mitsume_unified_ranking(false);
  stored.set_use_zenz_live_correction(true);
  const auto reload = [&](Config::MitsumeModel expected) {
    ASSERT_OK(FileUtil::SetContents(path, stored.SerializeAsString()));
    ConfigHandler::Reload();
    const auto loaded = ConfigHandler::GetCopiedConfig();
    EXPECT_EQ(loaded.mitsume_model(), expected);
    EXPECT_FALSE(loaded.use_mitsume_unified_ranking());
    EXPECT_TRUE(loaded.use_zenz_live_correction());
  };
  reload(kDefaultMitsumeModel);
  for (auto model : {Config::MITSUME_NANO, Config::MITSUME_MEDIUM}) {
    stored.set_mitsume_model(model);
    reload(model);
    EXPECT_TRUE(ConfigHandler::GetCopiedConfig().has_mitsume_model());
  }
}

TEST_F(ConfigHandlerTest, Phase13FreshProfileHasEmptyCatalog) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  ConfigHandler::SetConfigFileNameForTesting(FileUtil::JoinPath(dir.path(), "new.db"));
  ConfigHandler::Reload();
  for (const auto& cfg : {ConfigHandler::GetCopiedConfig(),
                          ConfigHandler::GetProductDefaultConfig()}) {
    EXPECT_EQ(cfg.local_lexicon_ids_size(), 0);
    EXPECT_EQ(cfg.disabled_local_lexicon_ids_size(), 0);
    EXPECT_EQ(cfg.local_lexicon_defaults_size(), 0);
  }
}

TEST_F(ConfigHandlerTest, Phase13OldFlagsCannotOverrideMainSettings) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "old.db");
  Config stored;
  stored.add_disabled_local_lexicon_ids("existing");
  stored.set_use_live_conversion(true);
  stored.set_use_dictionary_suggest(true);
  stored.set_use_mitsume_unified_ranking(false);
  stored.set_use_zenz_live_correction(false);
  // Append the five pre-15 bool tags (1452..1456), opposing main settings.
  std::string wire = stored.SerializeAsString();
  wire.append("\xe0\x5a\x00\xe8\x5a\x00\xf0\x5a\x00\xf8\x5a\x01\x80\x5b\x01", 15);
  ASSERT_OK(FileUtil::SetContents(path, wire));
  ConfigHandler::SetConfigFileNameForTesting(path);
  ConfigHandler::Reload();
  const auto cfg = ConfigHandler::GetCopiedConfig();
  EXPECT_TRUE(cfg.use_live_backspace_reading());
  EXPECT_TRUE(cfg.resume_live_conversion_after_backspace());
  EXPECT_FALSE(cfg.has_live_backspace_delay_msec());
  EXPECT_EQ(cfg.live_backspace_delay_msec(), 600);
  EXPECT_TRUE(cfg.use_live_conversion());
  EXPECT_TRUE(cfg.use_dictionary_suggest());
  EXPECT_FALSE(cfg.use_mitsume_unified_ranking());
  EXPECT_FALSE(cfg.use_zenz_live_correction());
  EXPECT_EQ(cfg.local_lexicon_ids_size(), 0);
  EXPECT_EQ(cfg.disabled_local_lexicon_ids_size(), 1);
}

TEST_F(ConfigHandlerTest, Phase13BrokenProfileHasNoLinks) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "invalid.db");
  ASSERT_OK(FileUtil::SetContents(path, std::string(1, '\x80')));
  ConfigHandler::SetConfigFileNameForTesting(path);
  ConfigHandler::Reload();
  const Config cfg = ConfigHandler::GetCopiedConfig();
  EXPECT_EQ(cfg.local_lexicon_ids_size(), 0);
  EXPECT_EQ(cfg.disabled_local_lexicon_ids_size(), 0);
  EXPECT_EQ(cfg.local_lexicon_defaults_size(), 0);
}

Config::LocalLexiconDefault ExampleLink() {
  Config::LocalLexiconDefault rule;
  rule.set_id("alpha");
  rule.set_file_path("C:\\folder\\sample.txt");
  rule.set_mode("normal");
  rule.set_text_format("msime");
  rule.set_charset("sjis");
  rule.set_display_name("例");
  return rule;
}

TEST_F(ConfigHandlerTest, Phase13RegisterActiveAndRejectDuplicates) {
  Config cfg;
  ASSERT_TRUE(RegisterLinkedLexicon(&cfg, ExampleLink()));
  ASSERT_EQ(cfg.local_lexicon_ids_size(), 1);
  EXPECT_EQ(cfg.local_lexicon_ids(0), "alpha");
  EXPECT_EQ(cfg.disabled_local_lexicon_ids_size(), 0);
  const auto saved = cfg.SerializeAsString();
  EXPECT_FALSE(RegisterLinkedLexicon(&cfg, ExampleLink()));
  EXPECT_EQ(cfg.SerializeAsString(), saved);
  EXPECT_FALSE(ChangeLexicon(&cfg, "alpha", LexiconChange::kEnable));
  EXPECT_FALSE(ChangeLexicon(&cfg, "missing", LexiconChange::kUnlink));
  EXPECT_EQ(cfg.SerializeAsString(), saved);
}

TEST_F(ConfigHandlerTest, Phase13RegistrationLimitIsAtomic) {
  Config cfg;
  for (int i = 0; i < kMaxLocalLexicons; ++i)
    cfg.add_disabled_local_lexicon_ids(std::to_string(i));
  const auto saved = cfg.SerializeAsString();
  EXPECT_FALSE(RegisterLinkedLexicon(&cfg, ExampleLink()));
  EXPECT_EQ(cfg.SerializeAsString(), saved);
}

TEST_F(ConfigHandlerTest, Phase13ToggleRetainsMetadataAndModels) {
  Config cfg;
  cfg.set_use_mitsume_unified_ranking(true);
  cfg.set_use_zenz_live_correction(false);
  cfg.add_local_lexicon_ids("beta");
  const auto rule = ExampleLink();
  ASSERT_TRUE(RegisterLinkedLexicon(&cfg, rule));
  ASSERT_TRUE(ChangeLexicon(&cfg, "alpha", LexiconChange::kDisable));
  ASSERT_EQ(cfg.disabled_local_lexicon_ids_size(), 1);
  EXPECT_EQ(cfg.disabled_local_lexicon_ids(0), "alpha");
  ASSERT_EQ(cfg.local_lexicon_ids_size(), 1);
  EXPECT_EQ(cfg.local_lexicon_ids(0), "beta");
  ASSERT_TRUE(ChangeLexicon(&cfg, "alpha", LexiconChange::kEnable));
  ASSERT_NE(LexiconRule(cfg, "alpha"), nullptr);
  EXPECT_EQ(LexiconRule(cfg, "alpha")->SerializeAsString(), rule.SerializeAsString());
  EXPECT_TRUE(cfg.use_mitsume_unified_ranking());
  EXPECT_FALSE(cfg.use_zenz_live_correction());
}

TEST_F(ConfigHandlerTest, Phase13ChangeAllDefaultsWithoutRewritingSource) {
  Config cfg;
  ASSERT_TRUE(RegisterLinkedLexicon(&cfg, ExampleLink()));
  ASSERT_TRUE(ChangeLexicon(&cfg, "alpha", LexiconChange::kDisable));
  for (const auto mode : kLexiconModes) {
    ASSERT_TRUE(ChangeLexicon(&cfg, "alpha", LexiconChange::kDefault, mode));
    EXPECT_EQ(LexiconMode(cfg, "alpha"), mode);
    ASSERT_TRUE(ValidLocalLexicons(cfg));
    ASSERT_NE(LexiconRule(cfg, "alpha"), nullptr);
    EXPECT_EQ(LexiconRule(cfg, "alpha")->file_path(), ExampleLink().file_path());
    EXPECT_EQ(LexiconRule(cfg, "alpha")->charset(), "sjis");
    EXPECT_EQ(cfg.local_lexicon_ids_size(), 0);
  }
  const auto saved = cfg.SerializeAsString();
  EXPECT_FALSE(ChangeLexicon(&cfg, "alpha", LexiconChange::kDefault, "unknown"));
  EXPECT_EQ(cfg.SerializeAsString(), saved);
}

TEST_F(ConfigHandlerTest, Phase13UnlinkOnlySelectedRuleAndId) {
  Config cfg;
  cfg.add_local_lexicon_ids("legacy");
  ASSERT_TRUE(RegisterLinkedLexicon(&cfg, ExampleLink()));
  ASSERT_TRUE(ChangeLexicon(&cfg, "legacy", LexiconChange::kDefault, "suppress"));
  ASSERT_TRUE(ChangeLexicon(&cfg, "alpha", LexiconChange::kDisable));
  ASSERT_TRUE(ChangeLexicon(&cfg, "alpha", LexiconChange::kUnlink));
  EXPECT_EQ(LexiconRule(cfg, "alpha"), nullptr);
  EXPECT_EQ(LexiconMode(cfg, "legacy"), "suppress");
  EXPECT_EQ(cfg.disabled_local_lexicon_ids_size(), 0);
  ASSERT_TRUE(ChangeLexicon(&cfg, "legacy", LexiconChange::kUnlink));
  EXPECT_EQ(cfg.local_lexicon_ids_size(), 0);
  EXPECT_EQ(cfg.local_lexicon_defaults_size(), 0);
  EXPECT_TRUE(ValidLocalLexicons(cfg));
}

TEST_F(ConfigHandlerTest, Phase14LinkMetadata) {
  Config cfg;
  auto rule = ExampleLink();
  rule.set_text_format("mozc");
  rule.set_missing_pos("固有名詞");
  ASSERT_TRUE(RegisterLinkedLexicon(&cfg, rule));
  ASSERT_TRUE(ChangeLexicon(&cfg, rule.id(), LexiconChange::kDisable));
  ASSERT_TRUE(ChangeLexicon(&cfg, rule.id(), LexiconChange::kEnable));
  Config copy;
  ASSERT_TRUE(copy.ParseFromString(cfg.SerializeAsString()));
  ASSERT_NE(LexiconRule(copy, rule.id()), nullptr);
  EXPECT_EQ(LexiconRule(copy, rule.id())->missing_pos(), "固有名詞");
  copy.mutable_local_lexicon_defaults(0)->set_text_format("atok");
  EXPECT_FALSE(ValidLocalLexicons(copy));
}

TEST_F(ConfigHandlerTest, Phase14ExistingCharset) {
  Config cfg;
  auto* option = cfg.add_external_dictionary_source_options();
  EXPECT_FALSE(option->has_charset());
  EXPECT_EQ(option->charset(), "utf8");
  option->set_charset("auto");
  Config copy;
  ASSERT_TRUE(copy.ParseFromString(cfg.SerializeAsString()));
  EXPECT_EQ(copy.external_dictionary_source_options(0).charset(), "auto");
}

TEST_F(ConfigHandlerTest, Phase12FileRegistrationRoundTrip) {
  Config cfg, copy, reset;
  cfg.add_local_lexicon_ids("example");
  auto* rule = cfg.add_local_lexicon_defaults();
  rule->set_id("example");
  rule->set_mode("normal");
  rule->set_file_path("C:\\folder\\辞書.txt");
  rule->set_text_format("mozc");
  EXPECT_FALSE(ValidLocalLexicons(cfg));
  rule->set_charset("utf8");
  ASSERT_TRUE(ValidLocalLexicons(cfg));
  CopyLocalLexicons(cfg, &copy);
  ResetLocalLexicons(copy, &reset);
  ASSERT_TRUE(ValidLocalLexicons(reset));
  EXPECT_EQ(reset.local_lexicon_ids_size(), 0);
  ASSERT_EQ(reset.disabled_local_lexicon_ids_size(), 1);
  ASSERT_NE(LexiconRule(reset, "example"), nullptr);
  EXPECT_EQ(LexiconRule(reset, "example")->file_path(), rule->file_path());
  rule->set_charset("unknown");
  EXPECT_FALSE(ValidLocalLexicons(cfg));
  rule->clear_file_path();
  EXPECT_FALSE(ValidLocalLexicons(cfg));
}

TEST_F(ConfigHandlerTest, Phase11DefaultValidationAndReset) {
  Config cfg, copy, reset;
  cfg.add_local_lexicon_ids("one");
  cfg.add_disabled_local_lexicon_ids("two");
  EXPECT_EQ(LexiconMode(cfg, "one"), "normal");
  auto* first = cfg.add_local_lexicon_defaults();
  first->set_id("one");
  first->set_mode("pin");
  auto* second = cfg.add_local_lexicon_defaults();
  second->set_id("two");
  second->set_mode("suppress");
  ASSERT_TRUE(ValidLocalLexicons(cfg));
  CopyLocalLexicons(cfg, &copy);
  ResetLocalLexicons(copy, &reset);
  ASSERT_TRUE(ValidLocalLexicons(reset));
  EXPECT_EQ(reset.local_lexicon_ids_size(), 0);
  EXPECT_EQ(LexiconMode(reset, "one"), "pin");
  EXPECT_EQ(LexiconMode(reset, "two"), "suppress");
  second->set_id("one");
  EXPECT_FALSE(ValidLocalLexicons(cfg));
  second->set_id("orphan");
  EXPECT_FALSE(ValidLocalLexicons(cfg));
  second->set_id("two");
  second->set_mode("other");
  EXPECT_FALSE(ValidLocalLexicons(cfg));
}

TEST_F(ConfigHandlerTest, Phase11CatalogCopyAndResetDoNotEnableModels) {
  Config cfg, copy;
  cfg.add_local_lexicon_ids("sample");
  cfg.set_use_live_conversion(true);
  cfg.set_use_mitsume_unified_ranking(true);
  cfg.set_use_zenz_live_correction(true);
  copy.set_use_live_conversion(false);
  copy.set_use_mitsume_unified_ranking(false);
  copy.set_use_zenz_live_correction(false);
  CopyLocalLexicons(cfg, &copy);
  EXPECT_EQ(copy.local_lexicon_ids_size(), 1);
  EXPECT_FALSE(copy.use_live_conversion());
  EXPECT_FALSE(copy.use_mitsume_unified_ranking());
  EXPECT_FALSE(copy.use_zenz_live_correction());
  ResetLocalLexicons(cfg, &copy);
  EXPECT_EQ(copy.disabled_local_lexicon_ids_size(), 1);
  EXPECT_FALSE(copy.use_live_conversion());
  EXPECT_FALSE(copy.use_mitsume_unified_ranking());
  EXPECT_FALSE(copy.use_zenz_live_correction());
}

TEST_F(ConfigHandlerTest, LexiconSplitCatalogAndLimits) {
  Config cfg;
  for (int i = 0; i < 16; ++i) {
    if (i < 8) cfg.add_local_lexicon_ids(std::to_string(i));
    else cfg.add_disabled_local_lexicon_ids(std::to_string(i));
  }
  EXPECT_TRUE(ValidLocalLexicons(cfg));
  cfg.add_disabled_local_lexicon_ids("extra");
  EXPECT_FALSE(ValidLocalLexicons(cfg));
  cfg.clear_disabled_local_lexicon_ids();
  cfg.add_disabled_local_lexicon_ids("0");
  EXPECT_FALSE(ValidLocalLexicons(cfg));
  cfg.set_disabled_local_lexicon_ids(0, "../other");
  EXPECT_FALSE(ValidLocalLexicons(cfg));
}

TEST_F(ConfigHandlerTest, LexiconCatalogIsIndependentOfPrivacyAndSuggest) {
  Config cfg, draft;
  cfg.set_use_dictionary_suggest(false);
  draft.set_use_dictionary_suggest(true);
  CopyLocalLexicons(cfg, &draft);
  EXPECT_TRUE(draft.use_dictionary_suggest());
  ResetLocalLexicons(draft, &cfg);
  EXPECT_FALSE(cfg.use_dictionary_suggest());
  cfg.set_presentation_mode(true);
  EXPECT_TRUE(LocalLexiconsPaused(cfg));
  cfg.set_presentation_mode(false);
  cfg.set_use_live_conversion(true);
  cfg.set_use_mitsume_unified_ranking(true);
  cfg.set_use_zenz_live_correction(true);
  EXPECT_FALSE(LocalLexiconsPaused(cfg));
  cfg.set_incognito_mode(true);
  EXPECT_TRUE(LocalLexiconsPaused(cfg));
}

TEST_F(ConfigHandlerTest, LexiconResetKeepsRegistrationsInactive) {
  Config cfg, restored;
  cfg.add_local_lexicon_ids("medical");
  cfg.add_disabled_local_lexicon_ids("it");
  restored.set_external_dictionary_path("independent.tsv");
  ResetLocalLexicons(cfg, &restored);
  EXPECT_EQ(restored.local_lexicon_ids_size(), 0);
  ASSERT_EQ(restored.disabled_local_lexicon_ids_size(), 2);
  EXPECT_EQ(restored.disabled_local_lexicon_ids(1), "medical");
  EXPECT_EQ(restored.external_dictionary_path(), "independent.tsv");
  Config loaded;
  ASSERT_TRUE(loaded.ParseFromString(restored.SerializeAsString()));
  EXPECT_TRUE(ValidLocalLexicons(loaded));
  EXPECT_EQ(loaded.disabled_local_lexicon_ids(0), "it");
}

constexpr uint32_t kExpectedMozkeyDirectCommitKey =
    Config::DIRECT_COMMIT_KUTEN |
    Config::DIRECT_COMMIT_TOUTEN |
    Config::DIRECT_COMMIT_QUESTION_MARK |
    Config::DIRECT_COMMIT_EXCLAMATION_MARK |
    Config::DIRECT_COMMIT_OPEN_BRACKET |
    Config::DIRECT_COMMIT_CLOSE_BRACKET;

#ifdef MOZKEY_MITSUME_DEFAULT_ON
constexpr bool kExpectMitsume = true;
#else
constexpr bool kExpectMitsume = false;
#endif

void SetMozkeyProductDefaultsForTesting(Config* config) {
  if (kDefaultMitsumeModel == Config::MITSUME_MEDIUM) {
    config->set_mitsume_model(kDefaultMitsumeModel);
  }
  if (kExpectMitsume) {
    config->set_use_mitsume_unified_ranking(true);
  }
  config->set_use_live_conversion(true);
  config->set_use_live_backspace_reading(true);
  config->set_resume_live_conversion_after_backspace(true);
  config->set_show_candidate_window_on_initial_conversion(true);
  config->set_use_direct_commit(false);
  config->set_direct_commit_key(kExpectedMozkeyDirectCommitKey);
  config->set_use_zenz_live_correction(true);
  config->set_use_zenz_feedback_learning(true);
  config->set_use_zenz_feedback_recording(true);
  config->set_use_zenz_feedback_reuse(true);
  config->set_use_zenz_mozc_history_learning(true);
  config->set_use_zenz_strict_reading_preservation(false);
  config->set_allow_zenz_emoji_changes(false);
  config->set_use_zenz_feedback_min_key_length(true);
  config->set_zenz_feedback_min_key_length(7);
  config->set_use_zenz_auto_block_rejected_correction(true);
  config->set_use_zenz_live_correction_right_context(true);
  config->set_use_realtime_conversion(false);
#ifdef _WIN32
  config->set_dim_pending_roman_input(false);
  config->set_pending_roman_dimness_percent(85);
  config->set_use_custom_preedit_underline_color(true);
  config->set_preedit_underline_color(0x30dcc8);
  config->set_use_custom_preedit_target_underline_color(true);
  config->set_preedit_target_underline_color(0xc1a5ab);
#endif  // _WIN32
  // English preset values are product defaults resolved by normalization.
  // Use the same source of truth when checking SetConfig() round-tripping.
  const Config english_defaults = ConfigHandler::GetProductDefaultConfig();
  config->set_enable_english_input_exceptions(
      english_defaults.enable_english_input_exceptions());
  config->set_auto_update_english_presets(
      english_defaults.auto_update_english_presets());
  config->mutable_english_input_exceptions()->CopyFrom(
      english_defaults.english_input_exceptions());
}

void ExpectMozkeyProductDefaults(const Config& config) {
  EXPECT_EQ(config.mitsume_model(), kDefaultMitsumeModel);
  EXPECT_EQ(config.has_use_mitsume_unified_ranking(), kExpectMitsume);
  EXPECT_EQ(config.use_mitsume_unified_ranking(), kExpectMitsume);
  EXPECT_TRUE(config.use_live_conversion());
  EXPECT_EQ(config.live_conversion_delay_msec(), 200);
  EXPECT_FALSE(config.candidate_window_presentation().fixed_pages());
  EXPECT_EQ(config.candidate_window_presentation().scroll_margin(), 1u);
  EXPECT_EQ(config.live_conversion_min_key_length(), 2);
  EXPECT_TRUE(config.use_live_backspace_reading());
  EXPECT_TRUE(config.resume_live_conversion_after_backspace());
  EXPECT_EQ(config.live_backspace_delay_msec(), 600u);
  EXPECT_TRUE(config.show_live_conversion_ruby_window());
  EXPECT_EQ(config.ruby_window_horizontal_padding(), 16u);
  EXPECT_EQ(config.ruby_window_vertical_padding(), 3u);
  EXPECT_EQ(config.ruby_window_composition_gap(), 8u);
  EXPECT_EQ(config.ruby_window_font_weight(), 600u);
  EXPECT_TRUE(config.show_candidate_window_on_initial_conversion());

  EXPECT_TRUE(config.has_use_direct_commit());
  EXPECT_FALSE(config.use_direct_commit());
  EXPECT_EQ(config.direct_commit_key(), kExpectedMozkeyDirectCommitKey);

  EXPECT_TRUE(config.use_zenz_live_correction());
  EXPECT_FALSE(config.use_zenz_strict_reading_preservation());
  EXPECT_FALSE(config.allow_zenz_emoji_changes());
  EXPECT_FALSE(config.defer_live_conversion_display_until_zenz_result());
  EXPECT_EQ(config.zenz_live_correction_delay_msec(), 700);
  EXPECT_EQ(config.zenz_deferred_presentation_timeout_msec(), 250);
  EXPECT_EQ(config.zenz_live_correction_timeout_msec(), 180);
  EXPECT_EQ(config.zenz_live_correction_min_key_length(), 2);
  EXPECT_EQ(config.zenz_live_correction_left_context_length(), 24);
  EXPECT_TRUE(config.use_zenz_synthetic_candidate());
  EXPECT_TRUE(config.use_zenz_feedback_learning());
  EXPECT_TRUE(config.use_zenz_feedback_recording());
  EXPECT_TRUE(config.use_zenz_feedback_reuse());
#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_OSX)
  EXPECT_TRUE(config.use_nagamochi_history());
#else
  EXPECT_FALSE(config.use_nagamochi_history());
#endif
  EXPECT_FALSE(config.use_linux_session_feedback());
#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_OSX) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
  EXPECT_TRUE(config.has_use_zenz_feedback_promotion());
  EXPECT_FALSE(config.use_zenz_feedback_promotion());
#else
  EXPECT_TRUE(config.use_zenz_feedback_promotion());
#endif
  EXPECT_TRUE(config.use_zenz_mozc_history_learning());
  EXPECT_TRUE(config.use_zenz_feedback_min_key_length());
  EXPECT_EQ(config.zenz_feedback_min_key_length(), 7);
  EXPECT_TRUE(config.use_zenz_auto_block_rejected_correction());
  EXPECT_EQ(config.zenz_auto_block_reject_threshold(), 1);
  EXPECT_EQ(config.zenz_auto_block_minimum_reject_percentage(), 50);
  EXPECT_TRUE(config.use_zenz_live_correction_right_context());
  EXPECT_EQ(config.zenz_live_correction_right_context_length(), 6);

  EXPECT_EQ(config.history_learning_level(), Config::DEFAULT_HISTORY);
  EXPECT_FALSE(config.preserve_learning_on_commit_undo());
  EXPECT_TRUE(config.use_history_suggest());
  EXPECT_TRUE(config.use_dictionary_suggest());
  EXPECT_FALSE(config.use_realtime_conversion());
#ifdef _WIN32
  EXPECT_FALSE(config.dim_pending_roman_input());
  EXPECT_EQ(config.pending_roman_dimness_percent(), 85);
  EXPECT_TRUE(config.use_custom_preedit_underline_color());
  EXPECT_EQ(config.preedit_underline_color(), 0x30dcc8);
  EXPECT_TRUE(config.use_custom_preedit_target_underline_color());
  EXPECT_EQ(config.preedit_target_underline_color(), 0xc1a5ab);
  EXPECT_TRUE(config.use_custom_zenz_live_correction_underline_color());
  EXPECT_EQ(config.zenz_live_correction_underline_color(), 0xc4dc6c);
#endif  // _WIN32
  EXPECT_EQ(config.suggestions_size(), 3);
}

TEST_F(ConfigHandlerTest, DisplayRefreshIgnoresOnlyGeneratedMetadata) {
  Config requested;
  requested.set_verbose_level(0);
  Config committed;
  auto* general = committed.mutable_general_config();
  general->set_config_version(1);
  general->set_last_modified_time(123);
  general->set_last_modified_product_version("1.1.0");
  general->set_platform("Windows");
  EXPECT_FALSE(ConfigHandler::RequiresDisplayRefresh(requested, committed));

  general->set_ui_locale("ja");
  EXPECT_TRUE(ConfigHandler::RequiresDisplayRefresh(requested, committed));
  general->clear_ui_locale();
  committed.set_verbose_level(1);
  EXPECT_TRUE(ConfigHandler::RequiresDisplayRefresh(requested, committed));
  committed.clear_verbose_level();
  committed.set_use_emoji_conversion(!requested.use_emoji_conversion());
  EXPECT_TRUE(ConfigHandler::RequiresDisplayRefresh(requested, committed));
  committed.clear_use_emoji_conversion();
  committed.set_custom_roman_table("a\tあ\n");
  EXPECT_TRUE(ConfigHandler::RequiresDisplayRefresh(requested, committed));
}

TEST_F(ConfigHandlerTest, CommitOnCandidateShortcutRoundTrip) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  ConfigHandler::SetConfigFileNameForTesting(
      FileUtil::JoinPath(temp_dir.path(), "candidate_shortcut.db"));
  ConfigHandler::Reload();
  Config config = ConfigHandler::GetCopiedConfig();
  EXPECT_FALSE(config.commit_on_candidate_shortcut());
  for (bool enabled : {true, false}) {
    config.set_commit_on_candidate_shortcut(enabled);
    ConfigHandler::SetConfig(config);
    ConfigHandler::Reload();
    EXPECT_EQ(ConfigHandler::GetCopiedConfig().commit_on_candidate_shortcut(),
              enabled);
  }
}

TEST_F(ConfigHandlerTest, PreserveLearningOnCommitUndoRoundTrip) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "preserve_commit_learning.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);
  ConfigHandler::Reload();

  Config config = ConfigHandler::GetCopiedConfig();
  EXPECT_FALSE(config.preserve_learning_on_commit_undo());
  config.set_preserve_learning_on_commit_undo(true);
  ConfigHandler::SetConfig(config);
  EXPECT_TRUE(ConfigHandler::GetCopiedConfig()
                  .preserve_learning_on_commit_undo());
  config.set_preserve_learning_on_commit_undo(false);
  ConfigHandler::SetConfig(config);
  EXPECT_FALSE(ConfigHandler::GetCopiedConfig()
                   .preserve_learning_on_commit_undo());
}

TEST_F(ConfigHandlerTest, ExternalDictionaryMultiplePathsRoundTrip) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "external_dictionary_multi.db");
  ConfigHandler::SetConfigFileNameForTesting(config_file);
  ConfigHandler::Reload();
  Config config = ConfigHandler::GetCopiedConfig();
  config.set_enable_external_dictionary(true);
  config.set_external_dictionary_path("/tmp/first.tsv");
  config.add_external_dictionary_paths("/tmp/first.tsv");
  config.add_external_dictionary_paths("/tmp/second.tsv");
  ConfigHandler::SetConfig(config);
  ConfigHandler::Reload();
  const Config persisted = ConfigHandler::GetCopiedConfig();
  ASSERT_EQ(persisted.external_dictionary_paths_size(), 2);
  EXPECT_EQ(persisted.external_dictionary_paths(0), "/tmp/first.tsv");
  EXPECT_EQ(persisted.external_dictionary_paths(1), "/tmp/second.tsv");
  EXPECT_EQ(persisted.external_dictionary_path(), "/tmp/first.tsv");
  EXPECT_TRUE(persisted.enable_external_dictionary());
}

TEST_F(ConfigHandlerTest, ExternalDictionarySettingsRoundTrip) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "external_dictionary_settings.db");
  ConfigHandler::SetConfigFileNameForTesting(config_file);
  ConfigHandler::Reload();

  Config config = ConfigHandler::GetCopiedConfig();
  EXPECT_FALSE(config.enable_external_dictionary());
  EXPECT_TRUE(config.external_dictionary_path().empty());
  config.set_enable_external_dictionary(true);
  config.set_external_dictionary_path("/tmp/社員名簿.tsv");
  ConfigHandler::SetConfig(config);
  ConfigHandler::Reload();
  const Config persisted = ConfigHandler::GetCopiedConfig();
  EXPECT_TRUE(persisted.enable_external_dictionary());
  EXPECT_EQ(persisted.external_dictionary_path(), "/tmp/社員名簿.tsv");
}

TEST_F(ConfigHandlerTest, ExternalDictionaryLegacySettingsDefaultToExact) {
  Config config;
  config.set_external_dictionary_path("legacy.tsv");
  auto sources = GetExternalDictionarySources(config);
  ASSERT_EQ(sources.size(), 1);
  EXPECT_EQ(sources[0].path(), "legacy.tsv");
  EXPECT_TRUE(sources[0].display_name().empty());
  EXPECT_EQ(sources[0].match_mode(), ExternalDictionarySourceOptions::EXACT);

  config.add_external_dictionary_paths("first.tsv");
  config.add_external_dictionary_paths("second.tsv");
  sources = GetExternalDictionarySources(config);
  ASSERT_EQ(sources.size(), 2);
  EXPECT_EQ(sources[0].path(), "first.tsv");
  EXPECT_EQ(sources[1].path(), "second.tsv");
  EXPECT_EQ(sources[1].match_mode(), ExternalDictionarySourceOptions::EXACT);
}

TEST_F(ConfigHandlerTest, ExternalDictionaryMetadataIsKeyedByRegisteredPath) {
  Config config;
  config.add_external_dictionary_paths("first.tsv");
  config.add_external_dictionary_paths("");
  config.add_external_dictionary_paths("second.tsv");
  config.add_external_dictionary_paths("first.tsv");
  auto* second = config.add_external_dictionary_source_options();
  second->set_path("second.tsv");
  second->set_display_name("製品一覧");
  second->set_match_mode(ExternalDictionarySourceOptions::EXACT_AND_PREFIX);
  auto* stale = config.add_external_dictionary_source_options();
  stale->set_path("removed.tsv");
  stale->set_match_mode(ExternalDictionarySourceOptions::EXACT_AND_PREFIX);
  auto* duplicate = config.add_external_dictionary_source_options();
  duplicate->set_path("second.tsv");
  duplicate->set_display_name("duplicate");

  const auto sources = GetExternalDictionarySources(config);
  ASSERT_EQ(sources.size(), 2);
  EXPECT_EQ(sources[0].path(), "first.tsv");
  EXPECT_TRUE(sources[0].display_name().empty());
  EXPECT_EQ(sources[0].match_mode(), ExternalDictionarySourceOptions::EXACT);
  EXPECT_EQ(sources[1].path(), "second.tsv");
  EXPECT_EQ(sources[1].display_name(), "製品一覧");
  EXPECT_EQ(sources[1].match_mode(),
            ExternalDictionarySourceOptions::EXACT_AND_PREFIX);
}

TEST_F(ConfigHandlerTest, ExternalDictionaryMetadataRoundTripAndRemoval) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "external_dictionary_options.db");
  ConfigHandler::SetConfigFileNameForTesting(config_file);
  ConfigHandler::Reload();
  Config config = ConfigHandler::GetCopiedConfig();
  config.set_enable_external_dictionary(false);
  std::vector<ExternalDictionarySourceOptions> sources(2);
  sources[0].set_path("/tmp/商品.tsv");
  sources[0].set_display_name("商品マスター");
  sources[0].set_match_mode(ExternalDictionarySourceOptions::EXACT_AND_PREFIX);
  sources[1].set_path("/tmp/customers.tsv");
  sources[1].set_display_name("顧客番号");
  SetExternalDictionarySources(sources, &config);
  ConfigHandler::SetConfig(config);
  ConfigHandler::Reload();
  config = ConfigHandler::GetCopiedConfig();
  EXPECT_FALSE(config.enable_external_dictionary());
  EXPECT_EQ(config.external_dictionary_path(), sources[0].path());
  auto persisted = GetExternalDictionarySources(config);
  ASSERT_EQ(persisted.size(), 2);
  EXPECT_EQ(persisted[0].display_name(), "商品マスター");
  EXPECT_EQ(persisted[0].match_mode(),
            ExternalDictionarySourceOptions::EXACT_AND_PREFIX);
  EXPECT_EQ(persisted[1].display_name(), "顧客番号");
  EXPECT_EQ(persisted[1].match_mode(), ExternalDictionarySourceOptions::EXACT);

  SetExternalDictionarySources({persisted[1], persisted[0]}, &config);
  ConfigHandler::SetConfig(config);
  ConfigHandler::Reload();
  config = ConfigHandler::GetCopiedConfig();
  persisted = GetExternalDictionarySources(config);
  ASSERT_EQ(persisted.size(), 2);
  EXPECT_EQ(config.external_dictionary_path(), "/tmp/customers.tsv");
  EXPECT_EQ(persisted[0].display_name(), "顧客番号");
  EXPECT_EQ(persisted[1].match_mode(),
            ExternalDictionarySourceOptions::EXACT_AND_PREFIX);

  SetExternalDictionarySources({persisted[0]}, &config);
  ConfigHandler::SetConfig(config);
  ConfigHandler::Reload();
  config = ConfigHandler::GetCopiedConfig();
  ASSERT_EQ(config.external_dictionary_source_options_size(), 1);
  ASSERT_EQ(config.external_dictionary_paths_size(), 1);
  EXPECT_EQ(config.external_dictionary_source_options(0).path(),
            "/tmp/customers.tsv");
  SetExternalDictionarySources({}, &config);
  EXPECT_TRUE(config.external_dictionary_path().empty());
  EXPECT_EQ(config.external_dictionary_paths_size(), 0);
  EXPECT_EQ(config.external_dictionary_source_options_size(), 0);
}

TEST_F(ConfigHandlerTest, ExternalDictionarySourceCountIsBounded) {
  Config config;
  std::vector<ExternalDictionarySourceOptions> sources;
  for (int i = 0; i < 33; ++i) {
    const std::string path = absl::StrCat(i, ".tsv");
    sources.emplace_back().set_path(path);
    config.add_external_dictionary_paths(path);
  }
  EXPECT_EQ(GetExternalDictionarySources(config).size(), 32);
  SetExternalDictionarySources(sources, &config);
  EXPECT_EQ(config.external_dictionary_paths_size(), 32);
  EXPECT_EQ(config.external_dictionary_source_options_size(), 32);
}

TEST_F(ConfigHandlerTest, SetConfig) {
  Config input;
  Config output;

  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "mozc_config_test_tmp");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);
  EXPECT_EQ(ConfigHandler::GetConfigFileNameForTesting(), config_file);
  ConfigHandler::Reload();

  ConfigHandler::GetDefaultConfig(&input);
  input.set_incognito_mode(true);
#ifndef NDEBUG
  input.set_verbose_level(2);
#endif  // NDEBUG
  Config expected = input;
  SetMozkeyProductDefaultsForTesting(&expected);

  ConfigHandler::SetConfig(input);
  output = ConfigHandler::GetCopiedConfig();
  config::Config output2 = ConfigHandler::GetCopiedConfig();
  expected.clear_general_config();
  output.clear_general_config();
  output2.clear_general_config();
  EXPECT_EQ(absl::StrCat(output), absl::StrCat(expected));
  EXPECT_EQ(absl::StrCat(output2), absl::StrCat(expected));

  ConfigHandler::GetDefaultConfig(&input);
  input.set_incognito_mode(false);
#ifndef NDEBUG
  input.set_verbose_level(0);
#endif  // NDEBUG
  expected = input;
  SetMozkeyProductDefaultsForTesting(&expected);

  ConfigHandler::SetConfig(input);
  output = ConfigHandler::GetCopiedConfig();
  output2 = ConfigHandler::GetCopiedConfig();

  expected.clear_general_config();
  output.clear_general_config();
  output2.clear_general_config();
  EXPECT_EQ(absl::StrCat(output), absl::StrCat(expected));
  EXPECT_EQ(absl::StrCat(output2), absl::StrCat(expected));
}

TEST_F(ConfigHandlerTest, CustomKeymapAddsCandidateHideBindingWhenFree) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "custom_keymap_migration.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config input;
  input.set_session_keymap(Config::CUSTOM);
  input.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Prediction\tCtrl Delete\tDeleteSelectedCandidate\n");

  ConfigHandler::SetConfig(input);
  const Config output = ConfigHandler::GetCopiedConfig();
  constexpr absl::string_view kMigrationRow =
      "Conversion\tCtrl Delete\tDeleteSelectedCandidate";
  const size_t first = output.custom_keymap_table().find(kMigrationRow);
  ASSERT_NE(first, std::string::npos);
  EXPECT_EQ(output.custom_keymap_table().find(kMigrationRow, first + 1),
            std::string::npos);

  // Applying the already-migrated config again must not duplicate the row.
  ConfigHandler::SetConfig(output);
  const Config output2 = ConfigHandler::GetCopiedConfig();
  const size_t first2 = output2.custom_keymap_table().find(kMigrationRow);
  ASSERT_NE(first2, std::string::npos);
  EXPECT_EQ(output2.custom_keymap_table().find(kMigrationRow, first2 + 1),
            std::string::npos);

  std::ifstream ifs(config_file, std::ios::binary);
  ASSERT_TRUE(ifs);
  const std::string stored((std::istreambuf_iterator<char>(ifs)),
                           std::istreambuf_iterator<char>());
  EXPECT_NE(stored.find("Conversion\tCtrl Delete\tDeleteSelectedCandidate"),
            std::string::npos);
}

TEST_F(ConfigHandlerTest, CustomKeymapMigrationPersistsOnReload) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "custom_keymap_reload_migration.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config legacy;
  legacy.set_session_keymap(Config::CUSTOM);
  legacy.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Prediction\tCtrl Delete\tDeleteSelectedCandidate\n");

  {
    std::ofstream ofs(config_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(ofs);
    const std::string serialized = legacy.SerializeAsString();
    ofs.write(serialized.data(), serialized.size());
    ASSERT_TRUE(ofs);
  }

  ConfigHandler::Reload();
  const Config output = ConfigHandler::GetCopiedConfig();
  EXPECT_NE(output.custom_keymap_table().find(
                "Conversion\tCtrl Delete\tDeleteSelectedCandidate"),
            std::string::npos);

  std::ifstream ifs(config_file, std::ios::binary);
  ASSERT_TRUE(ifs);
  Config stored;
  ASSERT_TRUE(stored.ParseFromIstream(&ifs));
  EXPECT_NE(stored.custom_keymap_table().find(
                "Conversion\tCtrl Delete\tDeleteSelectedCandidate"),
            std::string::npos);
}

TEST_F(ConfigHandlerTest,
       CustomKeymapMigrationPreservesExistingAlternateDeleteBinding) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "custom_keymap_alternate.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config input;
  input.set_session_keymap(Config::CUSTOM);
  input.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tAlt Delete\tDeleteSelectedCandidate\n");

  ConfigHandler::SetConfig(input);
  const Config output = ConfigHandler::GetCopiedConfig();
  EXPECT_NE(output.custom_keymap_table().find(
                "Conversion\tAlt Delete\tDeleteSelectedCandidate"),
            std::string::npos);
  EXPECT_EQ(output.custom_keymap_table().find(
                "Conversion\tCtrl Delete\tDeleteSelectedCandidate"),
            std::string::npos);
}

TEST_F(
    ConfigHandlerTest,
    CustomKeymapMigrationPreservesAlternateDeleteBindingWithLaterRows) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(),
                         "custom_keymap_alternate_with_later_rows.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config input;
  input.set_session_keymap(Config::CUSTOM);
  input.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tRightCtrl Delete\tDeleteSelectedCandidate\n"
      "Conversion\tCtrl y\tBackspace\n"
      "Conversion\tON\tIMEOn\n");

  ConfigHandler::SetConfig(input);
  const Config output = ConfigHandler::GetCopiedConfig();
  EXPECT_NE(output.custom_keymap_table().find(
                "Conversion\tRightCtrl Delete\tDeleteSelectedCandidate"),
            std::string::npos);
  EXPECT_EQ(output.custom_keymap_table().find(
                "Conversion\tCtrl Delete\tDeleteSelectedCandidate"),
            std::string::npos);
}

TEST_F(ConfigHandlerTest,
       CustomKeymapMigrationFindsDeleteCommandAnywhereInSequence) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(),
                         "custom_keymap_alternate_command_sequence.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config input;
  input.set_session_keymap(Config::CUSTOM);
  input.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tAlt Delete\tCancel | DeleteSelectedCandidate\n"
      "Conversion\tCtrl y\tBackspace\n");

  ConfigHandler::SetConfig(input);
  const Config output = ConfigHandler::GetCopiedConfig();
  EXPECT_EQ(output.custom_keymap_table().find(
                "Conversion\tCtrl Delete\tDeleteSelectedCandidate"),
            std::string::npos);
}

TEST_F(ConfigHandlerTest, CustomKeymapMigrationPreservesOccupiedCtrlDelete) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "custom_keymap_ctrl_delete_busy.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config input;
  input.set_session_keymap(Config::CUSTOM);
  input.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tCtrl Delete\tCancel\n");

  ConfigHandler::SetConfig(input);
  const Config output = ConfigHandler::GetCopiedConfig();
  EXPECT_NE(output.custom_keymap_table().find(
                "Conversion\tCtrl Delete\tCancel"),
            std::string::npos);
  EXPECT_EQ(output.custom_keymap_table().find(
                "Conversion\tCtrl Delete\tDeleteSelectedCandidate"),
            std::string::npos);
}

TEST_F(ConfigHandlerTest, CustomKeymapMigratesZenzSpaceExactlyOnce) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "zenz_space_migration.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config config;
  config.set_session_keymap(Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tSpace\tConvertNext\n"
      "Conversion\tEnter\tCommit\n");
  ConfigHandler::SetConfig(config);

  const std::string migrated =
      ConfigHandler::GetCopiedConfig().custom_keymap_table();
  constexpr absl::string_view row =
      "ZenzConversion\tSpace\tRevertZenzToMozc";
  const size_t at = migrated.find(row);
  ASSERT_NE(at, std::string::npos);
  EXPECT_EQ(migrated.find(row, at + 1), std::string::npos);
  EXPECT_NE(migrated.find("Conversion\tSpace\tConvertNext"),
            std::string::npos);
  EXPECT_NE(migrated.find("Conversion\tEnter\tCommit"),
            std::string::npos);

  ConfigHandler::SetConfig(ConfigHandler::GetCopiedConfig());
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().custom_keymap_table(), migrated);

  // The migrated row must survive storage and a subsequent reload.
  ConfigHandler::Reload();
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().custom_keymap_table(), migrated);
  std::ifstream ifs(config_file, std::ios::binary);
  ASSERT_TRUE(ifs);
  Config stored;
  ASSERT_TRUE(stored.ParseFromIstream(&ifs));
  EXPECT_EQ(stored.custom_keymap_table(), migrated);
}

TEST_F(ConfigHandlerTest, CustomKeymapZenzMigrationOnReloadPersists) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "zenz_space_reload.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config legacy;
  legacy.set_session_keymap(Config::CUSTOM);
  legacy.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tSpace\tConvertNext\n");
  {
    std::ofstream ofs(config_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(ofs);
    const std::string bytes = legacy.SerializeAsString();
    ofs.write(bytes.data(), bytes.size());
    ASSERT_TRUE(ofs);
  }
  ConfigHandler::Reload();
  const auto migrated = ConfigHandler::GetCopiedConfig().custom_keymap_table();
  EXPECT_NE(migrated.find("ZenzConversion\tSpace\tRevertZenzToMozc"),
            std::string::npos);
  ConfigHandler::Reload();
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().custom_keymap_table(), migrated);
  std::ifstream ifs(config_file, std::ios::binary);
  ASSERT_TRUE(ifs);
  Config stored;
  ASSERT_TRUE(stored.ParseFromIstream(&ifs));
  EXPECT_EQ(stored.custom_keymap_table(), migrated);
}

TEST_F(ConfigHandlerTest, CustomKeymapZenzMigrationPreservesUserSpaceRules) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "zenz_space_custom_rules.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  constexpr absl::string_view kZenzRevert =
      "ZenzConversion\tSpace\tRevertZenzToMozc";
  const std::vector<std::string> custom_tables = {
      // User explicitly selected a different Zenz action.
      "status\tkey\tcommand\n"
      "Conversion\tSpace\tConvertNext\n"
      "ZenzConversion\tSpace\tCommit\n",
      // Non-standard base action and multi-step command: leave untouched.
      "status\tkey\tcommand\n"
      "Conversion\tSpace\tConvertPrev\n",
      "status\tkey\tcommand\n"
      "Conversion\tSpace\tConvertNext|ConvertNext\n",
      // Missing base action and multiple base mappings are ambiguous.
      "status\tkey\tcommand\n"
      "Conversion\tEnter\tCommit\n",
      "status\tkey\tcommand\n"
      "Conversion\tSpace\tConvertNext\n"
      "Conversion\tSpace\tCommit\n",
  };
  for (const std::string& table : custom_tables) {
    Config config;
    config.set_session_keymap(Config::CUSTOM);
    config.set_custom_keymap_table(table);
    ConfigHandler::SetConfig(config);
    const std::string saved =
        ConfigHandler::GetCopiedConfig().custom_keymap_table();
    EXPECT_EQ(saved.find(kZenzRevert), std::string::npos);
    EXPECT_NE(saved.find(table.substr(table.find("\n") + 1)),
              std::string::npos);
  }
}

TEST_F(ConfigHandlerTest, CustomKeymapZenzMigrationPreservesExistingRevert) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "zenz_space_existing_revert.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config config;
  config.set_session_keymap(Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tSpace\tConvertNext\n"
      "ZenzConversion\tSpace\tRevertZenzToMozc\n");
  ConfigHandler::SetConfig(config);
  const std::string table = ConfigHandler::GetCopiedConfig().custom_keymap_table();
  constexpr absl::string_view kRevert =
      "ZenzConversion\tSpace\tRevertZenzToMozc";
  const size_t first = table.find(kRevert);
  ASSERT_NE(first, std::string::npos);
  EXPECT_EQ(table.find(kRevert, first + 1), std::string::npos);
}

TEST_F(ConfigHandlerTest, CustomZenzBlockMigrationIsSafeAndIdempotent) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "zenz_block_migration.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config config;
  config.set_session_keymap(Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tCtrl Delete\tDeleteSelectedCandidate\n");
  ConfigHandler::SetConfig(config);
  const std::string migrated =
      ConfigHandler::GetCopiedConfig().custom_keymap_table();
  constexpr absl::string_view row =
      "ZenzConversion\tCtrl Delete\tBlockVisibleZenzCorrection";
  const size_t first = migrated.find(row);
  ASSERT_NE(first, std::string::npos);
  EXPECT_EQ(migrated.find(row, first + 1), std::string::npos);
  ConfigHandler::SetConfig(ConfigHandler::GetCopiedConfig());
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().custom_keymap_table(), migrated);
  ConfigHandler::Reload();
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().custom_keymap_table(), migrated);

  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tCtrl Delete\tCancel\n");
  ConfigHandler::SetConfig(config);
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().custom_keymap_table().find(row),
            std::string::npos);

  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tCtrl Delete\tDeleteSelectedCandidate\n"
      "ZenzConversion\tCtrl Delete\tCommit\n");
  ConfigHandler::SetConfig(config);
  const std::string custom =
      ConfigHandler::GetCopiedConfig().custom_keymap_table();
  EXPECT_EQ(custom.find(row), std::string::npos);
  EXPECT_NE(custom.find("ZenzConversion\tCtrl Delete\tCommit"),
            std::string::npos);
}

TEST_F(ConfigHandlerTest,
       CustomZenzBlockMigrationPreservesSpecializedDeleteBindings) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file = FileUtil::JoinPath(
      temp_dir.path(), "zenz_block_specialized_delete.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  // Ctrl Delete overlaps side-specific rules; ZenzConversion also has
  // precedence over any LiveConversion Ctrl Delete fallback.
  const std::vector<std::string> specialized_bindings = {
      "ZenzConversion\tRightCtrl Delete\tCommit",
      "ZenzConversion\tLeftCtrl Delete\tCommit",
      "ZenzConversion\tCaps Ctrl Delete\tCommit",
      "ZenzConversion\tCtrl Shift Delete\tCommit",
      "LiveConversion\tCtrl Delete\tCancel",
      "LiveConversion\tRightCtrl Delete\tCommit",
  };
  for (const std::string& specialized : specialized_bindings) {
    Config config;
    config.set_session_keymap(Config::CUSTOM);
    const std::string table =
        absl::StrCat("status\tkey\tcommand\n",
                     "Conversion\tCtrl Delete\tDeleteSelectedCandidate\n",
                     specialized, "\n");
    config.set_custom_keymap_table(table);
    ConfigHandler::SetConfig(config);
    EXPECT_EQ(ConfigHandler::GetCopiedConfig().custom_keymap_table(), table)
        << specialized;
  }
}

TEST_F(ConfigHandlerTest, LiveBackspaceMigrationAddsOnlyLiveRuleOnce) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "live_backspace_migration.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config config;
  config.set_session_keymap(Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tBackspace\tCancel\n"
      "Conversion\tSpace\tConvertNext\n");
  ConfigHandler::SetConfig(config);
  const std::string table = ConfigHandler::GetCopiedConfig().custom_keymap_table();
  constexpr absl::string_view live_row =
      "LiveConversion\tBackspace\tBackspace";
  constexpr absl::string_view zenz_row =
      "ZenzConversion\tBackspace\tBackspace";
  const size_t live_pos = table.find(live_row);
  ASSERT_NE(live_pos, std::string::npos);
  EXPECT_EQ(table.find(live_row, live_pos + 1), std::string::npos);
  // Zenz correction inherits LiveConversion (live origin) or Conversion
  // (manual origin). It must not receive a shared Backspace override.
  EXPECT_EQ(table.find(zenz_row), std::string::npos);
  ConfigHandler::SetConfig(ConfigHandler::GetCopiedConfig());
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().custom_keymap_table(), table);
  ConfigHandler::Reload();
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().custom_keymap_table(), table);
}

TEST_F(ConfigHandlerTest, LiveBackspaceMigrationPreservesExplicitOverrides) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "live_backspace_overrides.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);
  Config config;
  config.set_session_keymap(Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tBackspace\tCancel\n"
      "LiveConversion\tBackspace\tCommit\n");
  ConfigHandler::SetConfig(config);
  const std::string table = ConfigHandler::GetCopiedConfig().custom_keymap_table();
  EXPECT_NE(table.find("LiveConversion\tBackspace\tCommit"),
            std::string::npos);
  EXPECT_EQ(table.find("ZenzConversion\tBackspace\tBackspace"),
            std::string::npos);
  EXPECT_EQ(table.find("LiveConversion\tBackspace\tBackspace"),
            std::string::npos);
}

TEST_F(ConfigHandlerTest, LiveBackspaceMigrationWithExistingLiveBindingIsNoop) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "live_backspace_noop.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  // The missing terminal newline detects a no-op migration that needlessly
  // serializes a rewritten table without adding a new rule.
  // Suppress the independent Ctrl+Delete migration so that this test
  // exclusively exercises a no-op LiveConversion Backspace migration.
  const std::string original_table =
      "status\tkey\tcommand\n"
      "Conversion\tCtrl Delete\tDeleteSelectedCandidate\n"
      "ZenzConversion\tCtrl Delete\tBlockVisibleZenzCorrection\n"
      "Conversion\tBackspace\tCancel\n"
      "LiveConversion\tBackspace\tCommit";
  Config config;
  config.set_session_keymap(Config::CUSTOM);
  config.set_custom_keymap_table(original_table);
  ConfigHandler::SetConfig(config);
  ASSERT_EQ(ConfigHandler::GetCopiedConfig().custom_keymap_table(),
            original_table);

  // Verify that Reload() does not persist a needless migration.  A fixed
  // previous timestamp makes a spurious SetMetaData()/AtomicUpdate detectable.
  Config stored = ConfigHandler::GetCopiedConfig();
  stored.mutable_general_config()->set_last_modified_time(1000);
  const std::string saved_bytes = stored.SerializeAsString();
  {
    std::ofstream ofs(config_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(ofs);
    ofs.write(saved_bytes.data(), saved_bytes.size());
    ASSERT_TRUE(ofs);
  }
  ConfigHandler::Reload();
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().custom_keymap_table(),
            original_table);
  std::ifstream ifs(config_file, std::ios::binary);
  ASSERT_TRUE(ifs);
  const std::string reloaded_bytes((std::istreambuf_iterator<char>(ifs)),
                                   std::istreambuf_iterator<char>());
  EXPECT_EQ(reloaded_bytes, saved_bytes);
}

TEST_F(ConfigHandlerTest, LiveBackspaceMigrationPreservesCustomZenzBinding) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "live_backspace_custom_zenz.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config config;
  config.set_session_keymap(Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Conversion\tBackspace\tCancel\n"
      "ZenzConversion\tBackspace\tCommit\n");
  ConfigHandler::SetConfig(config);
  const std::string migrated =
      ConfigHandler::GetCopiedConfig().custom_keymap_table();
  EXPECT_NE(migrated.find("LiveConversion\tBackspace\tBackspace"),
            std::string::npos);
  EXPECT_NE(migrated.find("ZenzConversion\tBackspace\tCommit"),
            std::string::npos);
  EXPECT_EQ(migrated.find("ZenzConversion\tBackspace\tBackspace"),
            std::string::npos);
  ConfigHandler::Reload();
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().custom_keymap_table(), migrated);
}

TEST_F(ConfigHandlerTest, SwitchingConfigFilesDoesNotReuseOldHash) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string first_path =
      FileUtil::JoinPath(temp_dir.path(), "hash_first.db");
  const std::string second_path =
      FileUtil::JoinPath(temp_dir.path(), "hash_second.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(first_path));
  ASSERT_OK(FileUtil::UnlinkIfExists(second_path));

  ConfigHandler::SetConfigFileNameForTesting(first_path);
  Config input;
  input.set_incognito_mode(true);
  ConfigHandler::SetConfig(input);
  ASSERT_TRUE(ConfigHandler::GetCopiedConfig().incognito_mode());

  // The second file does not exist.  Its empty config must not inherit the
  // fingerprint of the previously saved file.
  ConfigHandler::SetConfigFileNameForTesting(second_path);
  ASSERT_FALSE(ConfigHandler::GetCopiedConfig().incognito_mode());
  ConfigHandler::SetConfig(input);
  EXPECT_TRUE(ConfigHandler::GetCopiedConfig().incognito_mode());
  std::ifstream ifs(second_path, std::ios::binary);
  ASSERT_TRUE(ifs);
  Config persisted;
  ASSERT_TRUE(persisted.ParseFromIstream(&ifs));
  EXPECT_TRUE(persisted.incognito_mode());
}

TEST_F(ConfigHandlerTest, ReloadUpdatesDeduplicationHashes) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "hash_external_reload.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config input;
  input.set_incognito_mode(true);
  ConfigHandler::SetConfig(input);
  ASSERT_TRUE(ConfigHandler::GetCopiedConfig().incognito_mode());

  // Simulate a different process rewriting the same config file.
  Config external = ConfigHandler::GetCopiedConfig();
  external.set_incognito_mode(false);
  const std::string external_bytes = external.SerializeAsString();
  {
    std::ofstream ofs(config_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(ofs);
    ofs.write(external_bytes.data(), external_bytes.size());
    ASSERT_TRUE(ofs);
  }
  ConfigHandler::Reload();
  ASSERT_FALSE(ConfigHandler::GetCopiedConfig().incognito_mode());

  // Restoring the former value must not be suppressed by a stale hash.
  ConfigHandler::SetConfig(input);
  EXPECT_TRUE(ConfigHandler::GetCopiedConfig().incognito_mode());
  std::ifstream ifs(config_file, std::ios::binary);
  ASSERT_TRUE(ifs);
  Config persisted;
  ASSERT_TRUE(persisted.ParseFromIstream(&ifs));
  EXPECT_TRUE(persisted.incognito_mode());
}

TEST_F(ConfigHandlerTest, MissingConfigUsesMozkeyProductDefaults) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "mozc_config_test_tmp");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);
  ConfigHandler::Reload();

  ExpectMozkeyProductDefaults(ConfigHandler::GetCopiedConfig());
}

TEST_F(ConfigHandlerTest, ExistingProfilesKeepNagamochiHistoryPolicy) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "history.db");
  ConfigHandler::SetConfigFileNameForTesting(path);
  Config old;
  old.set_live_conversion_delay_msec(228);
  old.set_live_backspace_delay_msec(700);
  old.set_show_live_conversion_ruby_window(false);
  old.set_ruby_window_horizontal_padding(14);
  old.set_ruby_window_vertical_padding(4);
  old.set_ruby_window_composition_gap(4);
  old.set_ruby_window_font_weight(400);
  ASSERT_OK(FileUtil::SetContents(path, old.SerializeAsString()));
  ConfigHandler::Reload();
  const Config loaded = ConfigHandler::GetCopiedConfig();
  EXPECT_FALSE(loaded.has_use_nagamochi_history());
  EXPECT_FALSE(loaded.use_nagamochi_history());
  EXPECT_EQ(loaded.live_conversion_delay_msec(), 228u);
  EXPECT_EQ(loaded.live_backspace_delay_msec(), 700u);
  EXPECT_FALSE(loaded.show_live_conversion_ruby_window());
  EXPECT_EQ(loaded.ruby_window_horizontal_padding(), 14u);
  EXPECT_EQ(loaded.ruby_window_vertical_padding(), 4u);
  EXPECT_EQ(loaded.ruby_window_composition_gap(), 4u);
  EXPECT_EQ(loaded.ruby_window_font_weight(), 400u);
  for (const bool enabled : {true, false}) {
    old.set_use_nagamochi_history(enabled);
    ASSERT_TRUE(ConfigHandler::SetConfig(old));
    ConfigHandler::Reload();
    EXPECT_EQ(ConfigHandler::GetCopiedConfig().use_nagamochi_history(), enabled);
  }
  ASSERT_OK(FileUtil::SetContents(path, std::string(1, '\x80')));
  ConfigHandler::Reload();
  EXPECT_FALSE(ConfigHandler::GetCopiedConfig().use_nagamochi_history());
}

TEST_F(ConfigHandlerTest, MitsumeProductDefaultAndExplicitPreferences) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string file =
      FileUtil::JoinPath(temp_dir.path(), "mitsume_config.db");
  ConfigHandler::SetConfigFileNameForTesting(file);
  ConfigHandler::Reload();
  // Legacy profiles can have no ranking field. Raw request defaults stay off.
  EXPECT_FALSE(Config().use_mitsume_unified_ranking());
  Config legacy;
  legacy.set_use_zenz_live_correction(false);
  {
    std::ofstream out(file, std::ios::binary);
    ASSERT_TRUE(legacy.SerializeToOstream(&out));
  }
  ConfigHandler::Reload();
  Config config = ConfigHandler::GetCopiedConfig();
  EXPECT_EQ(config.use_mitsume_unified_ranking(), kExpectMitsume);
  EXPECT_FALSE(config.use_zenz_live_correction());
  for (bool enabled : {false, true, false}) {
    config.set_use_mitsume_unified_ranking(enabled);
    ASSERT_TRUE(ConfigHandler::SetConfig(config));
    ConfigHandler::Reload();
    config = ConfigHandler::GetCopiedConfig();
    EXPECT_TRUE(config.has_use_mitsume_unified_ranking());
    EXPECT_EQ(config.use_mitsume_unified_ranking(), enabled);
    EXPECT_FALSE(config.use_zenz_live_correction());
  }
  ASSERT_TRUE(ConfigHandler::SetConfig(ConfigHandler::GetProductDefaultConfig()));
  ConfigHandler::Reload();
  ExpectMozkeyProductDefaults(ConfigHandler::GetCopiedConfig());
}

TEST_F(ConfigHandlerTest, PunctuationConversionOverridesLiveConversion) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "punctuation_conversion.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config input;
  input.set_use_auto_conversion(true);
  input.set_auto_conversion_key(Config::AUTO_CONVERSION_TOUTEN);
  input.set_use_live_conversion(true);
  input.set_use_zenz_live_correction(true);
  ConfigHandler::SetConfig(input);
  ConfigHandler::Reload();
  Config output = ConfigHandler::GetCopiedConfig();
  EXPECT_TRUE(output.use_auto_conversion());
  EXPECT_FALSE(output.use_live_conversion());
  EXPECT_TRUE(output.use_zenz_live_correction());
  EXPECT_EQ(output.auto_conversion_key(), Config::AUTO_CONVERSION_TOUTEN);

  // Switching back to live conversion must retain the Zenz preference.
  output.set_use_auto_conversion(false);
  output.set_use_live_conversion(true);
  ConfigHandler::SetConfig(output);
  ConfigHandler::Reload();
  output = ConfigHandler::GetCopiedConfig();
  EXPECT_FALSE(output.use_auto_conversion());
  EXPECT_TRUE(output.use_live_conversion());
  EXPECT_TRUE(output.use_zenz_live_correction());
}

TEST_F(ConfigHandlerTest, PunctuationConversionNormalizesLegacyConfigOnReload) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "punctuation_legacy.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  // A legacy config may omit the field that Mozkey now defaults to true.
  for (const bool explicit_live : {false, true}) {
    Config input;
    input.set_use_auto_conversion(true);
    input.set_use_zenz_live_correction(false);
    if (explicit_live) {
      input.set_use_live_conversion(true);
    }
    {
      std::ofstream ofs(config_file, std::ios::binary | std::ios::trunc);
      ASSERT_TRUE(ofs);
      ASSERT_TRUE(input.SerializeToOstream(&ofs));
    }
    ConfigHandler::Reload();
    const Config output = ConfigHandler::GetCopiedConfig();
    EXPECT_TRUE(output.use_auto_conversion());
    EXPECT_FALSE(output.use_live_conversion());
    EXPECT_FALSE(output.use_zenz_live_correction());
  }
}

TEST_F(ConfigHandlerTest, DirectCommitExplicitPreferenceSurvivesReload) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "direct_commit_preference.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);
  ConfigHandler::Reload();

  for (const bool enabled : {true, false}) {
    Config input = ConfigHandler::GetCopiedConfig();
    input.set_use_direct_commit(enabled);
    input.set_direct_commit_key(Config::DIRECT_COMMIT_QUESTION_MARK);
    ConfigHandler::SetConfig(input);
    ConfigHandler::Reload();
    const Config output = ConfigHandler::GetCopiedConfig();
    EXPECT_TRUE(output.has_use_direct_commit());
    EXPECT_EQ(output.use_direct_commit(), enabled);
    EXPECT_EQ(output.direct_commit_key(), Config::DIRECT_COMMIT_QUESTION_MARK);
  }
}

TEST_F(ConfigHandlerTest, MozkeyProductDefaultsPreserveExplicitSettings) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "mozc_config_test_tmp");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);
  ConfigHandler::Reload();

  Config input;
  input.set_use_live_conversion(false);
  input.set_use_live_backspace_reading(false);
  input.set_resume_live_conversion_after_backspace(false);
  input.set_live_backspace_delay_msec(1000);
  input.set_show_live_conversion_ruby_window(true);
  input.set_show_candidate_window_on_initial_conversion(false);
  input.set_use_direct_commit(false);
  input.set_direct_commit_key(0);
  input.set_use_zenz_live_correction(false);
  input.set_use_zenz_strict_reading_preservation(true);
  input.set_allow_zenz_emoji_changes(true);
  input.set_use_zenz_feedback_learning(false);
  input.set_use_zenz_feedback_recording(false);
  input.set_use_zenz_feedback_reuse(true);
  input.set_use_zenz_mozc_history_learning(false);
  input.set_use_zenz_feedback_min_key_length(false);
  input.set_zenz_feedback_min_key_length(4);
  input.set_use_zenz_auto_block_rejected_correction(false);
  input.set_use_zenz_live_correction_right_context(false);
  input.set_use_realtime_conversion(true);
#ifdef _WIN32
  // Use values opposite to the product defaults so this test proves that
  // presence, not value equality, protects explicit user choices.
  input.set_dim_pending_roman_input(true);
  input.set_pending_roman_dimness_percent(40);
  input.set_use_custom_preedit_underline_color(false);
  input.set_preedit_underline_color(0x112233);
  input.set_use_custom_preedit_target_underline_color(false);
  input.set_preedit_target_underline_color(0x445566);
#endif  // _WIN32

  ConfigHandler::SetConfig(input);
  const Config output = ConfigHandler::GetCopiedConfig();

  EXPECT_FALSE(output.use_live_conversion());
  EXPECT_FALSE(output.use_live_backspace_reading());
  EXPECT_FALSE(output.resume_live_conversion_after_backspace());
  EXPECT_EQ(output.live_backspace_delay_msec(), 1000u);
  EXPECT_TRUE(output.show_live_conversion_ruby_window());
  EXPECT_FALSE(output.show_candidate_window_on_initial_conversion());
  EXPECT_FALSE(output.use_direct_commit());
  EXPECT_EQ(output.direct_commit_key(), 0);
  EXPECT_FALSE(output.use_zenz_live_correction());
  EXPECT_TRUE(output.use_zenz_strict_reading_preservation());
  EXPECT_TRUE(output.allow_zenz_emoji_changes());
  EXPECT_FALSE(output.use_zenz_feedback_learning());
  EXPECT_FALSE(output.use_zenz_feedback_recording());
  EXPECT_TRUE(output.use_zenz_feedback_reuse());
  EXPECT_FALSE(output.use_zenz_mozc_history_learning());
  EXPECT_FALSE(output.use_zenz_feedback_min_key_length());
  EXPECT_EQ(output.zenz_feedback_min_key_length(), 4);
  EXPECT_FALSE(output.use_zenz_auto_block_rejected_correction());
  EXPECT_FALSE(output.use_zenz_live_correction_right_context());
  EXPECT_TRUE(output.use_realtime_conversion());
#ifdef _WIN32
  EXPECT_TRUE(output.dim_pending_roman_input());
  EXPECT_EQ(output.pending_roman_dimness_percent(), 40);
  EXPECT_FALSE(output.use_custom_preedit_underline_color());
  EXPECT_EQ(output.preedit_underline_color(), 0x112233);
  EXPECT_FALSE(output.use_custom_preedit_target_underline_color());
  EXPECT_EQ(output.preedit_target_underline_color(), 0x445566);
#endif  // _WIN32
}

// Strict reading is opt-in. Missing fields must remain OFF, while an explicit
// ON preference must survive persistence and reload.
TEST_F(ConfigHandlerTest, StrictReadingDefaultOffPreservesExplicitOn) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "strict_reading_default.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);
  ConfigHandler::Reload();

  Config fresh;
  EXPECT_FALSE(fresh.use_zenz_strict_reading_preservation());
  EXPECT_FALSE(fresh.has_use_zenz_strict_reading_preservation());
  EXPECT_FALSE(
      ConfigHandler::GetCopiedConfig().use_zenz_strict_reading_preservation());

  Config explicit_on;
  explicit_on.set_use_zenz_strict_reading_preservation(true);
  ConfigHandler::SetConfig(explicit_on);
  EXPECT_TRUE(
      ConfigHandler::GetCopiedConfig().use_zenz_strict_reading_preservation());
  ConfigHandler::Reload();
  const Config persisted = ConfigHandler::GetCopiedConfig();
  EXPECT_TRUE(persisted.has_use_zenz_strict_reading_preservation());
  EXPECT_TRUE(persisted.use_zenz_strict_reading_preservation());
}

// A legacy on-disk config may contain only field 1011. Normalization must
// preserve that choice for all three new fields without rewriting the file.
TEST_F(ConfigHandlerTest, LegacyZenzFeedbackSettingsMigrateWithoutDiskRewrite) {
  for (const bool legacy_enabled : std::array{false, true}) {
    TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
    const std::string config_file = FileUtil::JoinPath(
        temp_dir.path(), "zenz_legacy_feedback_config.db");
    Config legacy;
    legacy.set_use_zenz_feedback_learning(legacy_enabled);
    {
      std::ofstream ofs(config_file, std::ios::binary | std::ios::trunc);
      ASSERT_TRUE(ofs);
      const std::string serialized = legacy.SerializeAsString();
      ofs.write(serialized.data(), serialized.size());
      ASSERT_TRUE(ofs);
    }

    ConfigHandler::SetConfigFileNameForTesting(config_file);
    const Config migrated = ConfigHandler::GetCopiedConfig();
    EXPECT_FALSE(migrated.has_use_linux_session_feedback());
    EXPECT_FALSE(migrated.has_use_linux_profile_feedback());
    EXPECT_FALSE(migrated.use_linux_profile_feedback());
    EXPECT_FALSE(migrated.use_linux_session_feedback());
    EXPECT_EQ(migrated.use_zenz_feedback_learning(), legacy_enabled);
    EXPECT_EQ(migrated.use_zenz_feedback_recording(), legacy_enabled);
    EXPECT_EQ(migrated.use_zenz_feedback_reuse(), legacy_enabled);
    EXPECT_FALSE(migrated.has_use_zenz_feedback_promotion());
    EXPECT_TRUE(migrated.use_zenz_feedback_promotion());
    EXPECT_EQ(migrated.use_zenz_mozc_history_learning(), legacy_enabled);
    EXPECT_TRUE(migrated.has_use_zenz_feedback_recording());
    EXPECT_TRUE(migrated.has_use_zenz_feedback_reuse());
    EXPECT_TRUE(migrated.has_use_zenz_mozc_history_learning());

    std::ifstream ifs(config_file, std::ios::binary);
    ASSERT_TRUE(ifs);
    Config persisted;
    ASSERT_TRUE(persisted.ParseFromIstream(&ifs));
    EXPECT_EQ(persisted.use_zenz_feedback_learning(), legacy_enabled);
    EXPECT_FALSE(persisted.has_use_zenz_feedback_recording());
    EXPECT_FALSE(persisted.has_use_zenz_feedback_reuse());
    EXPECT_FALSE(persisted.has_use_zenz_mozc_history_learning());
  }
}

TEST_F(ConfigHandlerTest, SavedProfilesKeepTheirFeedbackPolicyUntilReset) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "feedback.db");
  ConfigHandler::SetConfigFileNameForTesting(path);
  // The first profile predates feedback altogether. Also cover a disabled
  // master switch with a checked but inactive automatic block preference.
  for (int mask = -1; mask < 4; ++mask) {
    SCOPED_TRACE(mask);
    Config old;
    old.set_use_live_conversion(false);
    if (mask >= 0) {
      old.set_use_zenz_feedback_reuse((mask & 1) != 0);
      old.set_use_zenz_auto_block_rejected_correction((mask & 2) != 0);
    }
    ASSERT_OK(FileUtil::SetContents(path, old.SerializeAsString()));
    ConfigHandler::Reload();
    const Config loaded = ConfigHandler::GetCopiedConfig();
    EXPECT_FALSE(loaded.has_use_zenz_feedback_promotion());
    EXPECT_TRUE(loaded.use_zenz_feedback_promotion());
    EXPECT_EQ(loaded.use_zenz_feedback_reuse(), mask < 0 || (mask & 1) != 0);
    EXPECT_EQ(loaded.use_zenz_auto_block_rejected_correction(),
              mask < 0 || (mask & 2) != 0);
  }
  ASSERT_TRUE(ConfigHandler::SetConfig(ConfigHandler::GetProductDefaultConfig()));
  ConfigHandler::Reload();
  ExpectMozkeyProductDefaults(ConfigHandler::GetCopiedConfig());
}

TEST_F(ConfigHandlerTest, AmbiguousFieldNeverGrantsFeedbackConsent) {
  static_assert(Config::kUseLinuxSessionFeedbackFieldNumber == 1472);
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "legacy.db");
  ConfigHandler::SetConfigFileNameForTesting(path);
  for (bool bit : {false, true}) {
    for (bool profile : {false, true}) {
      Config legacy;
      legacy.set_use_live_conversion(false);
      legacy.set_use_linux_profile_feedback(profile);
      // Wire tag 1460, type varint. One fixture for both schemas.
      std::string bytes = legacy.SerializeAsString();
      bytes.append("\xa0\x5b", 2);
      bytes.push_back(bit ? 1 : 0);
      ASSERT_OK(FileUtil::SetContents(path, bytes));
      ConfigHandler::Reload();
      Config loaded = ConfigHandler::GetCopiedConfig();
      EXPECT_FALSE(loaded.use_linux_session_feedback());
      EXPECT_EQ(loaded.use_linux_profile_feedback(), profile && !bit);
      EXPECT_FALSE(loaded.use_live_conversion());
      loaded.set_use_live_conversion(true);
      ASSERT_TRUE(ConfigHandler::SetConfig(loaded));
      ConfigHandler::Reload();
      loaded = ConfigHandler::GetCopiedConfig();
      EXPECT_FALSE(loaded.use_linux_session_feedback());
      EXPECT_EQ(loaded.use_linux_profile_feedback(), profile && !bit);
      EXPECT_TRUE(loaded.use_live_conversion());
      EXPECT_NE(loaded.SerializeAsString().find(bytes.substr(bytes.size() - 3)),
                std::string::npos);
      loaded.set_use_linux_session_feedback(false);
      loaded.set_use_linux_profile_feedback(true);
      ASSERT_TRUE(ConfigHandler::SetConfig(loaded));
      ConfigHandler::Reload();
      EXPECT_TRUE(ConfigHandler::GetCopiedConfig().use_linux_profile_feedback());
    }
  }
}

TEST_F(ConfigHandlerTest, LinuxFeedbackConsentSurvivesOnlyExplicitConfiguration) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  ConfigHandler::SetConfigFileNameForTesting(
      FileUtil::JoinPath(dir.path(), "feedback.db"));
  ASSERT_FALSE(ConfigHandler::GetCopiedConfig().use_linux_session_feedback());
  for (bool consent : {true, false, true}) {
    Config cfg = ConfigHandler::GetCopiedConfig();
    cfg.set_use_linux_session_feedback(consent);
    cfg.set_use_zenz_feedback_recording(false);
    cfg.set_use_zenz_feedback_reuse(false);
    ASSERT_TRUE(ConfigHandler::SetConfig(cfg));
    ConfigHandler::Reload();
    const Config loaded = ConfigHandler::GetCopiedConfig();
    EXPECT_EQ(loaded.use_linux_session_feedback(), consent);
    EXPECT_FALSE(loaded.use_zenz_feedback_recording());
    EXPECT_FALSE(loaded.use_zenz_feedback_reuse());
  }
  ASSERT_TRUE(ConfigHandler::SetConfig(ConfigHandler::GetProductDefaultConfig()));
  ConfigHandler::Reload();
  EXPECT_FALSE(ConfigHandler::GetCopiedConfig().use_linux_session_feedback());
}

TEST_F(ConfigHandlerTest, LinuxProfileFeedbackConsentSurvivesOnlyExplicitConfiguration) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  ConfigHandler::SetConfigFileNameForTesting(
      FileUtil::JoinPath(dir.path(), "profile-feedback.db"));
  ASSERT_FALSE(ConfigHandler::GetCopiedConfig().use_linux_profile_feedback());
  for (bool consent : {true, false, true}) {
    Config cfg = ConfigHandler::GetCopiedConfig();
    cfg.set_use_linux_profile_feedback(consent);
    cfg.set_use_zenz_feedback_recording(false);
    cfg.set_use_zenz_feedback_reuse(false);
    ASSERT_TRUE(ConfigHandler::SetConfig(cfg));
    ConfigHandler::Reload();
    const Config loaded = ConfigHandler::GetCopiedConfig();
    EXPECT_EQ(loaded.use_linux_profile_feedback(), consent);
    EXPECT_FALSE(loaded.use_zenz_feedback_recording());
    EXPECT_FALSE(loaded.use_zenz_feedback_reuse());
  }
  ASSERT_TRUE(ConfigHandler::SetConfig(ConfigHandler::GetProductDefaultConfig()));
  ConfigHandler::Reload();
  EXPECT_FALSE(ConfigHandler::GetCopiedConfig().use_linux_profile_feedback());
}

TEST_F(ConfigHandlerTest, FeedbackPromotionAndAutoBlockRoundTrip) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  ConfigHandler::SetConfigFileNameForTesting(
      FileUtil::JoinPath(dir.path(), "feedback.db"));
  for (bool promote : {false, true}) {
    for (bool block : {false, true}) {
      Config cfg = ConfigHandler::GetCopiedConfig();
      cfg.set_use_zenz_feedback_reuse(promote || block);
      cfg.set_use_zenz_feedback_promotion(promote);
      cfg.set_use_zenz_auto_block_rejected_correction(block);
      ASSERT_TRUE(ConfigHandler::SetConfig(cfg));
      ConfigHandler::Reload();
      const Config loaded = ConfigHandler::GetCopiedConfig();
      EXPECT_EQ(loaded.use_zenz_feedback_reuse(), promote || block);
      EXPECT_TRUE(loaded.has_use_zenz_feedback_promotion());
      EXPECT_EQ(loaded.use_zenz_feedback_promotion(), promote);
      EXPECT_EQ(loaded.use_zenz_auto_block_rejected_correction(), block);
      EXPECT_TRUE(loaded.use_zenz_feedback_recording());
      EXPECT_TRUE(loaded.use_zenz_mozc_history_learning());
    }
  }
}

TEST_F(ConfigHandlerTest, PartialZenzFeedbackMigrationHonorsNewFields) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file = FileUtil::JoinPath(
      temp_dir.path(), "zenz_partial_feedback_config.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  // An explicit new ON overrides old OFF. Missing siblings inherit old OFF.
  Config input;
  input.set_use_zenz_feedback_learning(false);
  input.set_use_zenz_feedback_recording(true);
  ConfigHandler::SetConfig(input);
  const Config output = ConfigHandler::GetCopiedConfig();
  EXPECT_FALSE(output.use_zenz_feedback_learning());
  EXPECT_TRUE(output.use_zenz_feedback_recording());
  EXPECT_FALSE(output.use_zenz_feedback_reuse());
  EXPECT_FALSE(output.use_zenz_mozc_history_learning());

  // The three preferences are not synchronized back to the old field.
  ConfigHandler::Reload();
  const Config reloaded = ConfigHandler::GetCopiedConfig();
  EXPECT_FALSE(reloaded.use_zenz_feedback_learning());
  EXPECT_TRUE(reloaded.use_zenz_feedback_recording());
  EXPECT_FALSE(reloaded.use_zenz_feedback_reuse());
  EXPECT_FALSE(reloaded.use_zenz_mozc_history_learning());

  // Explicit new OFF must also override old ON (proto2 presence matters).
  Config opposite;
  opposite.set_use_zenz_feedback_learning(true);
  opposite.set_use_zenz_feedback_recording(false);
  ConfigHandler::SetConfig(opposite);
  ConfigHandler::Reload();
  const Config opposite_reloaded = ConfigHandler::GetCopiedConfig();
  EXPECT_TRUE(opposite_reloaded.use_zenz_feedback_learning());
  EXPECT_FALSE(opposite_reloaded.use_zenz_feedback_recording());
  EXPECT_TRUE(opposite_reloaded.use_zenz_feedback_reuse());
  EXPECT_TRUE(opposite_reloaded.use_zenz_mozc_history_learning());
}

TEST_F(ConfigHandlerTest, AllZenzLearningToggleCombinationsRoundTrip) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file = FileUtil::JoinPath(
      temp_dir.path(), "zenz_all_toggle_combinations.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  // A/B/C must be independently persisted for all eight combinations.
  for (int mask = 0; mask < 8; ++mask) {
    const bool recording = (mask & 1) != 0;
    const bool reuse = (mask & 2) != 0;
    const bool mozc_history = (mask & 4) != 0;
    Config config = ConfigHandler::GetCopiedConfig();
    config.set_use_zenz_feedback_learning(false);
    config.set_use_zenz_feedback_recording(recording);
    config.set_use_zenz_feedback_reuse(reuse);
    config.set_use_zenz_mozc_history_learning(mozc_history);
    ConfigHandler::SetConfig(config);
    ConfigHandler::Reload();

    const Config actual = ConfigHandler::GetCopiedConfig();
    EXPECT_FALSE(actual.use_zenz_feedback_learning()) << "mask=" << mask;
    EXPECT_EQ(actual.use_zenz_feedback_recording(), recording)
        << "mask=" << mask;
    EXPECT_EQ(actual.use_zenz_feedback_reuse(), reuse) << "mask=" << mask;
    EXPECT_EQ(actual.use_zenz_mozc_history_learning(), mozc_history)
        << "mask=" << mask;
  }
}

TEST_F(ConfigHandlerTest, ZenzFeedbackIndependentSettingsSurviveReload) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file = FileUtil::JoinPath(
      temp_dir.path(), "zenz_independent_feedback_config.db");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);

  Config input;
  input.set_use_zenz_feedback_learning(false);
  input.set_use_zenz_feedback_recording(true);
  input.set_use_zenz_feedback_reuse(false);
  input.set_use_zenz_mozc_history_learning(true);
  ConfigHandler::SetConfig(input);

  Config normalized = ConfigHandler::GetCopiedConfig();
  EXPECT_FALSE(normalized.use_zenz_feedback_learning());
  EXPECT_TRUE(normalized.use_zenz_feedback_recording());
  EXPECT_FALSE(normalized.use_zenz_feedback_reuse());
  EXPECT_TRUE(normalized.use_zenz_mozc_history_learning());

  // Changing B must not modify A, C, or the legacy preference.
  normalized.set_use_zenz_feedback_reuse(true);
  ConfigHandler::SetConfig(normalized);
  ConfigHandler::Reload();
  const Config reloaded = ConfigHandler::GetCopiedConfig();
  EXPECT_FALSE(reloaded.use_zenz_feedback_learning());
  EXPECT_TRUE(reloaded.use_zenz_feedback_recording());
  EXPECT_TRUE(reloaded.use_zenz_feedback_reuse());
  EXPECT_TRUE(reloaded.use_zenz_mozc_history_learning());

  std::ifstream ifs(config_file, std::ios::binary);
  ASSERT_TRUE(ifs);
  Config persisted;
  ASSERT_TRUE(persisted.ParseFromIstream(&ifs));
  EXPECT_TRUE(persisted.has_use_zenz_feedback_recording());
  EXPECT_TRUE(persisted.has_use_zenz_feedback_reuse());
  EXPECT_TRUE(persisted.has_use_zenz_mozc_history_learning());
  EXPECT_FALSE(persisted.use_zenz_feedback_learning());
  EXPECT_TRUE(persisted.use_zenz_feedback_recording());
  EXPECT_TRUE(persisted.use_zenz_feedback_reuse());
  EXPECT_TRUE(persisted.use_zenz_mozc_history_learning());
}

TEST_F(ConfigHandlerTest, CompareAndSetConfigReturnsCommittedSnapshot) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string file = FileUtil::JoinPath(temp_dir.path(), "cas.db");
  ConfigHandler::SetConfigFileNameForTesting(file);
  using Result = ConfigHandler::UpdateResult;
  const Config initial = ConfigHandler::GetCopiedConfig();
  Config pending = initial;
  pending.set_use_emoji_conversion(!initial.use_emoji_conversion());
  Config committed;
  ASSERT_EQ(ConfigHandler::CompareAndSetConfig(initial, pending, &committed),
            Result::kSuccess);
  EXPECT_EQ(committed.SerializeAsString(),
            ConfigHandler::GetCopiedConfig().SerializeAsString());
  EXPECT_TRUE(committed.general_config().has_last_modified_time());
  EXPECT_EQ(committed.use_emoji_conversion(), pending.use_emoji_conversion());

  // Stale writers cannot overwrite the first save.
  Config untouched;
  untouched.set_verbose_level(42);
  EXPECT_EQ(ConfigHandler::CompareAndSetConfig(initial, initial, &untouched),
            Result::kConflict);
  EXPECT_EQ(untouched.verbose_level(), 42);
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().SerializeAsString(),
            committed.SerializeAsString());

  // A second apply from the exact acknowledgement succeeds, including a reset
  // whose edit base is deliberately independent of the server snapshot.
  const Config defaults = ConfigHandler::GetProductDefaultConfig();
  Config second;
  ASSERT_EQ(ConfigHandler::CompareAndSetConfig(committed, defaults, &second),
            Result::kSuccess);
  EXPECT_EQ(second.SerializeAsString(),
            ConfigHandler::GetCopiedConfig().SerializeAsString());
  Config same;
  ASSERT_EQ(ConfigHandler::CompareAndSetConfig(second, second, &same),
            Result::kSuccess);
  EXPECT_EQ(second.SerializeAsString(), same.SerializeAsString());
}

TEST_F(ConfigHandlerTest, CompareAndSetConfigNoOpDoesNotRepublish) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  ConfigHandler::SetConfigFileNameForTesting(
      FileUtil::JoinPath(temp_dir.path(), "cas_no_op.db"));
  using Result = ConfigHandler::UpdateResult;
  const Config initial = ConfigHandler::GetCopiedConfig();
  Config requested = initial;
  requested.set_use_emoji_conversion(!initial.use_emoji_conversion());
  Config first;
  ASSERT_EQ(ConfigHandler::CompareAndSetConfig(initial, requested, &first),
            Result::kSuccess);
  const auto published = ConfigHandler::GetSharedConfig();
  Config same = first;
  same.mutable_general_config()->set_last_modified_time(1);
  same.mutable_general_config()->set_last_modified_product_version("old");
  same.mutable_general_config()->set_platform("old");
#ifdef NDEBUG
  same.set_verbose_level(0);
#endif
  Config committed;
  ASSERT_EQ(ConfigHandler::CompareAndSetConfig(first, same, &committed),
            Result::kSuccess);
  EXPECT_EQ(ConfigHandler::GetSharedConfig(), published);
  EXPECT_EQ(committed.SerializeAsString(), first.SerializeAsString());

  ConfigHandler::Reload();
  const auto reloaded = ConfigHandler::GetSharedConfig();
  ASSERT_EQ(ConfigHandler::CompareAndSetConfig(*reloaded, same, &committed),
            Result::kSuccess);
  EXPECT_EQ(ConfigHandler::GetSharedConfig(), reloaded);
}

TEST_F(ConfigHandlerTest, CompareAndSetConfigWriteFailureDoesNotPublish) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string file = FileUtil::JoinPath(
      FileUtil::JoinPath(temp_dir.path(), "missing_parent"), "config.db");
  ConfigHandler::SetConfigFileNameForTesting(file);
  const Config initial = ConfigHandler::GetCopiedConfig();
  Config pending = initial;
  pending.set_use_emoji_conversion(!initial.use_emoji_conversion());
  Config committed;
  committed.set_verbose_level(42);
  using Result = ConfigHandler::UpdateResult;
  EXPECT_EQ(ConfigHandler::CompareAndSetConfig(initial, pending, &committed),
            Result::kFailure);
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().SerializeAsString(),
            initial.SerializeAsString());
  EXPECT_EQ(committed.verbose_level(), 42);
  EXPECT_EQ(ConfigHandler::CompareAndSetConfig(initial, pending, &committed),
            Result::kFailure);
}

TEST_F(ConfigHandlerTest, LegacyConfigWriteFailureAppliesAndRetries) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string parent = FileUtil::JoinPath(temp_dir.path(), "missing_parent");
  const std::string file = FileUtil::JoinPath(parent, "config.db");
  ConfigHandler::SetConfigFileNameForTesting(file);
  Config pending = ConfigHandler::GetCopiedConfig();
  pending.set_incognito_mode(true);
  EXPECT_FALSE(ConfigHandler::SetConfig(pending));
  const Config runtime = ConfigHandler::GetCopiedConfig();
  EXPECT_TRUE(runtime.incognito_mode());
  // The identical runtime value is not a persisted no-op.
  EXPECT_FALSE(ConfigHandler::SetConfig(runtime));
  Config committed;
  using Result = ConfigHandler::UpdateResult;
  const Config before_retry = ConfigHandler::GetCopiedConfig();
  EXPECT_EQ(ConfigHandler::CompareAndSetConfig(before_retry, before_retry,
                                               &committed),
            Result::kFailure);
  ASSERT_TRUE(FileUtil::CreateDirectory(parent).ok());
  const Config current = ConfigHandler::GetCopiedConfig();
  ASSERT_EQ(ConfigHandler::CompareAndSetConfig(current, current, &committed),
            Result::kSuccess);
  ConfigHandler::Reload();
  EXPECT_TRUE(ConfigHandler::GetCopiedConfig().incognito_mode());
}

TEST_F(ConfigHandlerTest, CompareAndSetConfigAllowsOnlyOneConcurrentWriter) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string file = FileUtil::JoinPath(temp_dir.path(), "concurrent.db");
  ConfigHandler::SetConfigFileNameForTesting(file);
  const Config initial = ConfigHandler::GetCopiedConfig();
  Config a = initial;
  a.set_use_emoji_conversion(!initial.use_emoji_conversion());
  Config b = initial;
  b.set_incognito_mode(!initial.incognito_mode());
  using Result = ConfigHandler::UpdateResult;
  Result result_a = Result::kFailure;
  Result result_b = Result::kFailure;
  absl::Notification start;
  Thread first([&] {
    start.WaitForNotification();
    Config committed;
    result_a = ConfigHandler::CompareAndSetConfig(initial, a, &committed);
  });
  Thread second([&] {
    start.WaitForNotification();
    Config committed;
    result_b = ConfigHandler::CompareAndSetConfig(initial, b, &committed);
  });
  start.Notify();
  first.Join();
  second.Join();
  EXPECT_TRUE((result_a == Result::kSuccess && result_b == Result::kConflict) ||
              (result_b == Result::kSuccess && result_a == Result::kConflict));
}

TEST_F(ConfigHandlerTest, SetMetadata) {
  auto make_Config_with_clock = [](int seconds, bool incognito) {
    Config input = ConfigHandler::DefaultConfig();
    input.set_incognito_mode(incognito);
    ClockMock clock(absl::FromUnixSeconds(seconds));
    Clock::SetClockForUnitTest(&clock);
    ConfigHandler::SetConfig(input);
    Clock::SetClockForUnitTest(nullptr);
    return ConfigHandler::GetCopiedConfig();
  };

  {
    const Config input1 = make_Config_with_clock(1000, false);
    const Config input2 = make_Config_with_clock(1000, false);
    const Config input3 = make_Config_with_clock(1001, false);

    // Don't update the config as long as the content is the same.
    EXPECT_EQ(absl::StrCat(input1), absl::StrCat(input2));
    EXPECT_EQ(absl::StrCat(input2), absl::StrCat(input3));
  }

  {
    const Config input1 = make_Config_with_clock(1000, true);
    const Config input2 = make_Config_with_clock(1000, false);
    const Config input3 = make_Config_with_clock(1001, true);

    EXPECT_EQ(input1.general_config().last_modified_time(), 1000);
    EXPECT_EQ(input2.general_config().last_modified_time(), 1000);
    EXPECT_EQ(input3.general_config().last_modified_time(), 1001);
  }
}

TEST_F(ConfigHandlerTest, SetConfig_IdentityCheck) {
  Config input;

  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string config_file =
      FileUtil::JoinPath(temp_dir.path(), "mozc_config_test_tmp");
  ASSERT_OK(FileUtil::UnlinkIfExists(config_file));
  ConfigHandler::SetConfigFileNameForTesting(config_file);
  EXPECT_EQ(ConfigHandler::GetConfigFileNameForTesting(), config_file);
  ConfigHandler::Reload();

  ConfigHandler::GetDefaultConfig(&input);
  input.set_incognito_mode(true);
#ifndef NDEBUG
  input.set_verbose_level(2);
#endif  // NDEBUG

  ClockMock clock1(absl::FromUnixSeconds(1000));

  Clock::SetClockForUnitTest(&clock1);
  ConfigHandler::SetConfig(input);
  std::shared_ptr<const config::Config> output1 =
      ConfigHandler::GetSharedConfig();

  ClockMock clock2(absl::FromUnixSeconds(1001));
  Clock::SetClockForUnitTest(&clock2);
  ConfigHandler::SetConfig(input);
  std::shared_ptr<const config::Config> output2 =
      ConfigHandler::GetSharedConfig();

  // As SetConfig() is called twice with the same config,
  // GetSharedConfig() must return the identical (including metadata!) config.
  // This also means no actual storage write access happened.
  EXPECT_EQ(absl::StrCat(*output1), absl::StrCat(*output2));
  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(ConfigHandlerTest, ConfigFileNameConfig) {
  const std::string config_file = absl::StrCat("config", kConfigVersion, ".db");
  const std::string filename =
      FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(), config_file);
  ASSERT_OK(FileUtil::UnlinkIfExists(filename));
  Config input;
  ConfigHandler::SetConfig(input);
  EXPECT_OK(FileUtil::FileExists(filename));
}

TEST_F(ConfigHandlerTest, SetConfigFileName) {
  Config mozc_config;
  const bool default_incognito_mode = mozc_config.incognito_mode();
  mozc_config.set_incognito_mode(!default_incognito_mode);
  ConfigHandler::SetConfig(mozc_config);
  ConfigHandler::SetConfigFileNameForTesting(
      "memory://set_config_file_name_test.db");
  // After SetConfigFileName called, settings are set as default.
  EXPECT_EQ(ConfigHandler::GetSharedConfig()->incognito_mode(),
            default_incognito_mode);
}

#if !defined(__ANDROID__)
// Temporarily disable this test because FileUtil::CopyFile fails on
// Android for some reason.
TEST_F(ConfigHandlerTest, LoadTestConfig) {
  // TODO(yukawa): Generate test data automatically so that we can keep
  //     the compatibility among variety of config files.
  // TODO(yukawa): Enumerate test data in the directory automatically.
  constexpr std::array<absl::string_view, 3> kDataFiles = {
      "linux_config1.db",
      "mac_config1.db",
      "win_config1.db",
  };

  for (absl::string_view file_name : kDataFiles) {
    const std::string src_path = mozc::testing::GetSourceFileOrDie(
        {"data", "test", "config", file_name});
    const std::string dest_path =
        FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(), file_name);
    ASSERT_OK(FileUtil::CopyFile(src_path, dest_path))
        << "Copy failed: " << src_path << " to " << dest_path;

    ConfigHandler::SetConfigFileNameForTesting(
        absl::StrCat("user://", file_name));
    ConfigHandler::Reload();
  }
}
#endif  // !__ANDROID__

TEST_F(ConfigHandlerTest, GetDefaultConfig) {
  Config output;

  output.Clear();
  ConfigHandler::GetDefaultConfig(&output);
#ifdef __APPLE__
  EXPECT_EQ(output.session_keymap(), Config::KOTOERI);
#elif defined(OS_CHROMEOS)  // __APPLE__
  EXPECT_EQ(output.session_keymap(), Config::CHROMEOS);
#else   // __APPLE__ || OS_CHROMEOS
  EXPECT_EQ(output.session_keymap(), Config::MSIME);
#endif  // __APPLE__ || OS_CHROMEOS

  EXPECT_FALSE(output.has_use_live_conversion());
  EXPECT_FALSE(output.has_show_live_conversion_ruby_window());
  EXPECT_FALSE(output.has_show_candidate_window_on_initial_conversion());
  EXPECT_FALSE(output.has_use_direct_commit());
  EXPECT_FALSE(output.has_direct_commit_key());
  EXPECT_FALSE(output.has_use_zenz_live_correction());
  EXPECT_FALSE(output.has_use_zenz_feedback_learning());
  EXPECT_FALSE(output.has_use_zenz_feedback_recording());
  EXPECT_FALSE(output.has_use_zenz_feedback_reuse());
  EXPECT_FALSE(output.has_use_zenz_feedback_promotion());
  EXPECT_FALSE(output.has_use_zenz_mozc_history_learning());
  EXPECT_FALSE(output.has_use_zenz_live_correction_right_context());
  EXPECT_FALSE(output.has_use_realtime_conversion());
  EXPECT_EQ(output.live_conversion_min_key_length(), 2);
  EXPECT_EQ(output.character_form_rules_size(), 13);

  struct TestCase {
    absl::string_view group;
    Config::CharacterForm preedit_character_form;
    Config::CharacterForm conversion_character_form;
  };

  constexpr std::array<TestCase, 13> kTestCases = {{
      // "ア"
      {"ア", Config::FULL_WIDTH, Config::FULL_WIDTH},
      {"A", Config::FULL_WIDTH, Config::LAST_FORM},
      {"0", Config::LAST_FORM, Config::LAST_FORM},
      {"(){}[]", Config::FULL_WIDTH, Config::LAST_FORM},
      {".,", Config::FULL_WIDTH, Config::LAST_FORM},
      // "。、",
      {"。、", Config::FULL_WIDTH, Config::FULL_WIDTH},
      // "・「」"
      {"・「」", Config::FULL_WIDTH, Config::FULL_WIDTH},
      {"\"'", Config::FULL_WIDTH, Config::LAST_FORM},
      {":;", Config::FULL_WIDTH, Config::LAST_FORM},
      {"#%&@$^_|`\\", Config::FULL_WIDTH, Config::LAST_FORM},
      {"~", Config::FULL_WIDTH, Config::LAST_FORM},
      {"<>=+-/*", Config::FULL_WIDTH, Config::LAST_FORM},
      {"?!", Config::FULL_WIDTH, Config::LAST_FORM},
  }};
  EXPECT_EQ(output.character_form_rules_size(), kTestCases.size());
  for (size_t i = 0; i < kTestCases.size(); ++i) {
    EXPECT_EQ(output.character_form_rules(i).group(), kTestCases[i].group);
    EXPECT_EQ(output.character_form_rules(i).preedit_character_form(),
              kTestCases[i].preedit_character_form);
    EXPECT_EQ(output.character_form_rules(i).conversion_character_form(),
              kTestCases[i].conversion_character_form);
  }
}

TEST_F(ConfigHandlerTest, ProductDefaultConfig) {
  ExpectMozkeyProductDefaults(ConfigHandler::GetProductDefaultConfig());
}

TEST_F(ConfigHandlerTest, NumberWidthsSurviveApplyAndReload) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  ConfigHandler::SetConfigFileNameForTesting(
      FileUtil::JoinPath(dir.path(), "widths.db"));
  const Config initial = ConfigHandler::GetCopiedConfig();
  Config draft = ConfigHandler::GetProductDefaultConfig();
  int digits = 0;
  for (auto& rule : *draft.mutable_character_form_rules()) {
    if (rule.group() != "0") continue;
    ++digits;
    EXPECT_EQ(rule.preedit_character_form(), Config::LAST_FORM);
    EXPECT_EQ(rule.conversion_character_form(), Config::LAST_FORM);
    rule.set_preedit_character_form(Config::HALF_WIDTH);
    rule.set_conversion_character_form(Config::FULL_WIDTH);
  }
  ASSERT_EQ(digits, 1);
  Config committed;
  ASSERT_EQ(ConfigHandler::CompareAndSetConfig(initial, draft, &committed),
            ConfigHandler::UpdateResult::kSuccess);
  ConfigHandler::Reload();
  const Config reloaded = ConfigHandler::GetCopiedConfig();
  ASSERT_EQ(reloaded.character_form_rules_size(),
            draft.character_form_rules_size());
  for (int i = 0; i < draft.character_form_rules_size(); ++i) {
    EXPECT_EQ(reloaded.character_form_rules(i).SerializeAsString(),
              draft.character_form_rules(i).SerializeAsString());
  }
}

TEST_F(ConfigHandlerTest, DefaultConfig) {
  Config config;
  ConfigHandler::GetDefaultConfig(&config);
  EXPECT_EQ(absl::StrCat(ConfigHandler::DefaultConfig()), absl::StrCat(config));
}

// Returns concatenated serialized data of |Config::character_form_rules|.
std::string ExtractCharacterFormRules(const Config& config) {
  std::string rules;
  for (size_t i = 0; i < config.character_form_rules_size(); ++i) {
    EXPECT_TRUE(config.character_form_rules(i).AppendToString(&rules));
  }
  return rules;
}

TEST_F(ConfigHandlerTest, ConcurrentAccess) {
  std::vector<Config> configs;

  {
    Config config;
    ConfigHandler::GetDefaultConfig(&config);
    configs.push_back(config);
  }
  {
    Config config;
    ConfigHandler::GetDefaultConfig(&config);
    config.clear_character_form_rules();
    {
      auto* rule = config.add_character_form_rules();
      rule->set_group("0");
      rule->set_preedit_character_form(Config::HALF_WIDTH);
      rule->set_conversion_character_form(Config::HALF_WIDTH);
    }
    {
      auto* rule = config.add_character_form_rules();
      rule->set_group("A");
      rule->set_preedit_character_form(Config::LAST_FORM);
      rule->set_conversion_character_form(Config::LAST_FORM);
    }
    configs.push_back(config);
  }
  {
    Config config;
    ConfigHandler::GetDefaultConfig(&config);
    {
      auto* rule = config.add_character_form_rules();
      rule->set_group("0");
      rule->set_preedit_character_form(Config::HALF_WIDTH);
      rule->set_conversion_character_form(Config::HALF_WIDTH);
    }
    {
      auto* rule = config.add_character_form_rules();
      rule->set_group("A");
      rule->set_preedit_character_form(Config::LAST_FORM);
      rule->set_conversion_character_form(Config::LAST_FORM);
    }
    configs.push_back(config);
  }

  // Since |ConfigHandler::SetConfig()| actually updates some metadata in
  // |GeneralConfig|, the returned object from |ConfigHandler::GetConfig()|
  // is not predictable.  Hence we only make sure that
  // |Config::character_form_rules()| is one of expected values.
  absl::flat_hash_set<std::string> character_form_rules_set;
  for (const auto& config : configs) {
    character_form_rules_set.insert(ExtractCharacterFormRules(config));
  }

  // Before starting concurrent test, check to see if it works in single
  // thread.
  for (const auto& config : configs) {
    // Update the global config.
    ConfigHandler::SetConfig(config);

    // Check to see if the returned config contains one of expected
    // |Config::character_form_rules()|.
    const auto& rules =
        ExtractCharacterFormRules(ConfigHandler::GetCopiedConfig());
    ASSERT_TRUE(character_form_rules_set.contains(rules));
  }

  {
    absl::Notification cancel;

    std::vector<Thread> set_threads;
    for (int i = 0; i < 2; ++i) {
      set_threads.push_back(Thread([&cancel, &configs] {
        absl::BitGen gen;
        while (!cancel.HasBeenNotified()) {
          const size_t next_index = absl::Uniform(gen, 0u, configs.size());
          ConfigHandler::SetConfig(configs[next_index]);
        }
      }));
    }

    std::vector<Thread> get_threads;
    for (int i = 0; i < 4; ++i) {
      get_threads.push_back(Thread([&cancel, &character_form_rules_set] {
        while (!cancel.HasBeenNotified()) {
          const auto& rules =
              ExtractCharacterFormRules(ConfigHandler::GetCopiedConfig());
          EXPECT_TRUE(character_form_rules_set.contains(rules));
        }
      }));
    }

    // Wait for a while to see if everything goes well.
    // 250 msec is good enough to crash the code if it is not guarded by
    // the lock, but feel free to change the duration.  It is basically an
    // arbitrary number.
    absl::SleepFor(absl::Milliseconds(250));

    cancel.Notify();
    for (auto& set_thread : set_threads) {
      set_thread.Join();
    }
    for (auto& get_thread : get_threads) {
      get_thread.Join();
    }
  }
}

TEST_F(ConfigHandlerTest, GetSharedConfig) {
  auto config1 = ConfigHandler::GetSharedConfig();
  auto config2 = ConfigHandler::GetSharedConfig();
  EXPECT_EQ(config1, config2);

  Config config = *config1;
  config.set_incognito_mode(true);
  ConfigHandler::SetConfig(config);
  auto config3 = ConfigHandler::GetSharedConfig();
  EXPECT_NE(config1, config3);
  EXPECT_NE(config2, config3);

  auto config4 = ConfigHandler::GetSharedConfig();
  EXPECT_EQ(config3, config4);
}

// Missing is not an explicit user choice: old profiles enable the feature on
// upgrade. A saved false remains false; neither normalization nor reload may
// rewrite the original config file merely to resolve this default.
TEST_F(ConfigHandlerTest, EnglishFeatureUpgradeDefaultAndExplicitChoices) {
  for (const int state : {-1, 0, 1}) {
    TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
    const std::string file = FileUtil::JoinPath(
        temp_dir.path(), "english_feature_upgrade.db");
    Config legacy;
    if (state >= 0) {
      legacy.set_enable_english_input_exceptions(state == 1);
    }
    const std::string serialized = legacy.SerializeAsString();
    {
      std::ofstream ofs(file, std::ios::binary | std::ios::trunc);
      ASSERT_TRUE(ofs);
      ofs.write(serialized.data(), serialized.size());
      ASSERT_TRUE(ofs);
    }
    ConfigHandler::SetConfigFileNameForTesting(file);
    const Config loaded = ConfigHandler::GetCopiedConfig();
    EXPECT_EQ(loaded.enable_english_input_exceptions(), state != 0);
    EXPECT_TRUE(loaded.has_enable_english_input_exceptions());
    ConfigHandler::Reload();
    EXPECT_EQ(ConfigHandler::GetCopiedConfig()
                  .enable_english_input_exceptions(), state != 0);
    std::ifstream ifs(file, std::ios::binary);
    ASSERT_TRUE(ifs);
    Config persisted;
    ASSERT_TRUE(persisted.ParseFromIstream(&ifs));
    EXPECT_EQ(persisted.has_enable_english_input_exceptions(), state >= 0);
    if (state >= 0) {
      EXPECT_EQ(persisted.enable_english_input_exceptions(), state == 1);
    }
  }
}

TEST_F(ConfigHandlerTest, EnglishManagedCatalogRollback) {
  using Entry = Config::EnglishInputException;
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  for (bool sync : {false, true}) {
    ConfigHandler::SetConfigFileNameForTesting(FileUtil::JoinPath(
        dir.path(), sync ? "managed.db" : "frozen.db"));
    Config cfg;
    cfg.set_enable_english_input_exceptions(true);
    cfg.set_auto_update_english_presets(sync);
    cfg.add_suppressed_english_preset_ids("github");
    const auto add = [&](const char* key, const char* value, bool managed) {
      auto* row = cfg.add_english_input_exceptions();
      row->set_input(key);
      row->set_preferred(value);
      row->set_behavior(Entry::AUTO_ASCII);
      row->set_enabled(managed);
      if (managed) row->set_system_preset_id(key);
    };
    add("vnc", "VNC", true);
    add("amd", "AMD", true);
    add("iphone", "MyPhone", false);
    add("visualstudio", "My Studio", false);
    ConfigHandler::SetConfig(cfg);
    ConfigHandler::Reload();
    const Config saved = ConfigHandler::GetCopiedConfig();
    int removed = 0, restored = 0, custom = 0;
    for (const auto& e : saved.english_input_exceptions()) {
      EXPECT_NE(e.input(), "github");
      if (e.input() == "vnc") ++removed;
      if (e.input() == "amd") {
        ++restored;
        EXPECT_EQ(e.behavior(), sync ? Entry::CANDIDATE_ONLY : Entry::AUTO_ASCII);
      }
      if (e.input() == "iphone" || e.input() == "visualstudio") {
        ++custom;
        EXPECT_TRUE(e.system_preset_id().empty());
        EXPECT_FALSE(e.enabled());
        EXPECT_EQ(e.preferred(), e.input() == "iphone" ? "MyPhone" : "My Studio");
      }
    }
    EXPECT_EQ(removed, sync ? 0 : 1);
    EXPECT_EQ(restored, 1);
    EXPECT_EQ(custom, 2);
    EXPECT_EQ(saved.auto_update_english_presets(), sync);
    ASSERT_EQ(saved.suppressed_english_preset_ids_size(), 1);
    EXPECT_EQ(saved.suppressed_english_preset_ids(0), "github");
  }
}

TEST_F(ConfigHandlerTest, EnglishPresetsDefaultOnAndCatalogIsConservative) {
  const Config defaults = ConfigHandler::GetProductDefaultConfig();
  EXPECT_TRUE(defaults.enable_english_input_exceptions());
  EXPECT_TRUE(defaults.auto_update_english_presets());
  const auto& catalog = ConfigHandler::RecommendedEnglishInputExceptions();
  ASSERT_FALSE(catalog.empty());
  ASSERT_EQ(defaults.english_input_exceptions_size(), catalog.size());
  absl::flat_hash_set<std::string> ids;
  int automatic = 0;
  int candidate_only = 0;
  for (const auto& row : defaults.english_input_exceptions()) {
    ASSERT_TRUE(ids.insert(row.system_preset_id()).second);
    EXPECT_EQ(row.input(), row.system_preset_id());
    EXPECT_TRUE(row.enabled());
    EXPECT_GE(row.input().size(), 2);
    EXPECT_LE(row.input().size(), 64);
    EXPECT_FALSE(row.preferred().empty());
    EXPECT_LE(row.preferred().size(), 128);
    for (const unsigned char c : row.input()) {
      EXPECT_GE(c, 'a');
      EXPECT_LE(c, 'z');
    }
    for (const unsigned char c : row.preferred()) {
      EXPECT_GE(c, 0x21);
      EXPECT_LE(c, 0x7e);
    }
    if (row.behavior() == Config::EnglishInputException::AUTO_ASCII) {
      ++automatic;
    } else {
      EXPECT_EQ(row.behavior(),
                Config::EnglishInputException::CANDIDATE_ONLY);
      ++candidate_only;
    }
  }
  EXPECT_EQ(automatic + candidate_only,
            defaults.english_input_exceptions_size());
}

TEST_F(ConfigHandlerTest, YouTubePresetUsesAutomaticAsciiMode) {
  const Config defaults = ConfigHandler::GetProductDefaultConfig();
  int youtube_count = 0;
  for (const auto& entry : defaults.english_input_exceptions()) {
    if (entry.input() != "youtube") {
      continue;
    }
    ++youtube_count;
    EXPECT_EQ(entry.preferred(), "YouTube");
    EXPECT_TRUE(entry.enabled());
    EXPECT_EQ(entry.system_preset_id(), "youtube");
    EXPECT_EQ(entry.behavior(), Config::EnglishInputException::AUTO_ASCII);
  }
  EXPECT_EQ(youtube_count, 1);
}

TEST_F(ConfigHandlerTest, EnglishPresetsRespectCustomEditsAndTombstones) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string file =
      FileUtil::JoinPath(temp_dir.path(), "english_presets_custom.db");
  ConfigHandler::SetConfigFileNameForTesting(file);
  Config config = ConfigHandler::GetProductDefaultConfig();
  ASSERT_GT(config.english_input_exceptions_size(), 0);
  const std::string key = config.english_input_exceptions(0).input();
  auto* row = config.mutable_english_input_exceptions(0);
  row->set_preferred("CustomPreferred");
  row->clear_system_preset_id();
  config.add_suppressed_english_preset_ids(key);
  const int expected_count = config.english_input_exceptions_size();
  ConfigHandler::SetConfig(config);
  const Config first = ConfigHandler::GetCopiedConfig();
  ASSERT_EQ(first.english_input_exceptions_size(), expected_count);
  bool found = false;
  for (const auto& entry : first.english_input_exceptions()) {
    if (entry.input() == key) {
      EXPECT_EQ(entry.preferred(), "CustomPreferred");
      EXPECT_TRUE(entry.system_preset_id().empty());
      found = true;
    }
  }
  EXPECT_TRUE(found);
  ConfigHandler::Reload();
  const Config restored = ConfigHandler::GetCopiedConfig();
  EXPECT_EQ(restored.english_input_exceptions_size(), expected_count);
  bool still_custom = false;
  for (const auto& entry : restored.english_input_exceptions()) {
    if (entry.input() == key && entry.preferred() == "CustomPreferred" &&
        entry.system_preset_id().empty()) {
      still_custom = true;
    }
  }
  EXPECT_TRUE(still_custom);
}

TEST_F(ConfigHandlerTest, EnglishSourcesRoundTripAndSuppressFuturePresets) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  ConfigHandler::SetConfigFileNameForTesting(
      FileUtil::JoinPath(dir.path(), "english_sources.db"));
  Config cfg = ConfigHandler::GetProductDefaultConfig();
  auto* first = cfg.add_english_dictionary_sources();
  first->set_path("/example/team.tsv");
  auto* second = cfg.add_english_dictionary_sources();
  second->set_path("/example/personal.json");
  second->set_enabled(false);
  cfg.add_suppressed_english_inputs("github");
  cfg.add_suppressed_english_inputs("deleted");
  ASSERT_TRUE(ConfigHandler::SetConfig(cfg));
  ConfigHandler::Reload();
  const Config saved = ConfigHandler::GetCopiedConfig();
  ASSERT_EQ(saved.english_dictionary_sources_size(), 2);
  EXPECT_EQ(saved.english_dictionary_sources(0).path(), "/example/team.tsv");
  EXPECT_TRUE(saved.english_dictionary_sources(0).enabled());
  EXPECT_FALSE(saved.english_dictionary_sources(0).has_enabled());
  EXPECT_FALSE(saved.english_dictionary_sources(1).enabled());
  ASSERT_EQ(saved.suppressed_english_inputs_size(), 2);
  for (const auto& rule : saved.english_input_exceptions()) {
    EXPECT_NE(rule.input(), "github");
  }
  cfg = saved;
  cfg.clear_suppressed_english_inputs();
  ASSERT_TRUE(ConfigHandler::SetConfig(cfg));
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().english_input_exceptions_size(),
            saved.english_input_exceptions_size() + 1);
}

TEST_F(ConfigHandlerTest, InvalidEnglishSourceEditsDoNotPublishOrPersist) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  ConfigHandler::SetConfigFileNameForTesting(
      FileUtil::JoinPath(dir.path(), "english_invalid.db"));
  Config cfg = ConfigHandler::GetProductDefaultConfig();
  cfg.add_english_dictionary_sources()->set_path("/example/team.tsv");
  ASSERT_TRUE(ConfigHandler::SetConfig(cfg));
  const Config initial = ConfigHandler::GetCopiedConfig();
  const auto reject = [&](Config invalid) {
    Config committed;
    EXPECT_EQ(ConfigHandler::CompareAndSetConfig(initial, invalid, &committed),
              ConfigHandler::UpdateResult::kFailure);
    EXPECT_EQ(ConfigHandler::GetCopiedConfig().SerializeAsString(),
              initial.SerializeAsString());
  };
  for (const auto& path : {std::string(), std::string("/example/team.tsv"),
                           std::string("x\0.tsv", 6), std::string(4097, 'a')}) {
    Config bad = initial;
    bad.add_english_dictionary_sources()->set_path(path);
    reject(bad);
  }
  Config too_many = initial;
  for (int i = 0; i < 8; ++i) {
    too_many.add_english_dictionary_sources()->set_path(
        "/example/" + std::to_string(i) + ".tsv");
  }
  reject(too_many);
  Config invalid = initial;
  invalid.add_suppressed_english_inputs("Bad");
  reject(invalid);
  ConfigHandler::Reload();
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().SerializeAsString(),
            initial.SerializeAsString());
}

TEST_F(ConfigHandlerTest, EnglishPresetDeletionAndAutoUpdateOff) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string file =
      FileUtil::JoinPath(temp_dir.path(), "english_presets_delete.db");
  ConfigHandler::SetConfigFileNameForTesting(file);
  Config config = ConfigHandler::GetProductDefaultConfig();
  const int baseline = config.english_input_exceptions_size();
  ASSERT_GT(baseline, 0);
  const std::string removed = config.english_input_exceptions(0).input();
  config.mutable_english_input_exceptions()->DeleteSubrange(0, 1);
  config.add_suppressed_english_preset_ids(removed);
  ConfigHandler::SetConfig(config);
  ConfigHandler::Reload();
  Config restored = ConfigHandler::GetCopiedConfig();
  EXPECT_EQ(restored.english_input_exceptions_size(), baseline - 1);
  for (const auto& row : restored.english_input_exceptions()) {
    EXPECT_NE(row.input(), removed);
  }
  restored.set_auto_update_english_presets(false);
  restored.clear_english_input_exceptions();
  ConfigHandler::SetConfig(restored);
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().english_input_exceptions_size(), 0);
  restored = ConfigHandler::GetCopiedConfig();
  restored.set_auto_update_english_presets(true);
  ConfigHandler::SetConfig(restored);
  EXPECT_EQ(ConfigHandler::GetCopiedConfig().english_input_exceptions_size(),
            baseline - 1);
}

TEST_F(ConfigHandlerTest, CandidatePresentationDefaultsAndPersistence) {
  using Presentation = Config::CandidatePresentation;
  Config config;
  EXPECT_FALSE(config.has_candidate_window_presentation());
  EXPECT_FALSE(config.has_suggest_window_presentation());
  EXPECT_EQ(config.candidate_window_custom_corner_radius(), 13u);
  EXPECT_EQ(config.suggest_window_custom_corner_radius(), 9u);
  EXPECT_EQ(config.ruby_window_custom_corner_radius(), 16u);
  EXPECT_EQ(config.ruby_window_vertical_padding(), 3u);
  // Explicitly saved old corner values must not be migrated by default changes.
  config.set_candidate_window_custom_corner_radius(6);
  config.set_suggest_window_custom_corner_radius(6);
  config.set_ruby_window_custom_corner_radius(9);
  config.set_ruby_window_vertical_padding(6);
  EXPECT_EQ(config.candidate_window_presentation().spacing_adjustment(), 0);
  EXPECT_EQ(config.suggest_window_presentation().selection_style(),
            Presentation::SELECTION_ACCENT);
  EXPECT_FALSE(config.candidate_window_presentation().has_selection_color());
  auto* candidate = config.mutable_candidate_window_presentation();
  candidate->set_spacing_adjustment(5);
  candidate->set_scroll_margin(0);
  config.set_live_conversion_delay_msec(3000);
  candidate->set_selection_style(Presentation::SELECTION_OUTLINE);
  candidate->set_selection_color(0);  // Explicit black, not theme-following.
  auto* suggestion = config.mutable_suggest_window_presentation();
  suggestion->set_spacing_adjustment(-2);
  suggestion->set_selection_style(Presentation::SELECTION_BACKGROUND);
  ConfigHandler::SetConfig(config);
  ConfigHandler::Reload();
  Config restored = ConfigHandler::GetCopiedConfig();
  EXPECT_EQ(restored.candidate_window_custom_corner_radius(), 6u);
  EXPECT_EQ(restored.suggest_window_custom_corner_radius(), 6u);
  EXPECT_EQ(restored.ruby_window_custom_corner_radius(), 9u);
  EXPECT_EQ(restored.ruby_window_vertical_padding(), 6u);
  EXPECT_EQ(restored.candidate_window_presentation().SerializeAsString(),
            candidate->SerializeAsString());
  EXPECT_EQ(restored.suggest_window_presentation().SerializeAsString(),
            suggestion->SerializeAsString());
  EXPECT_TRUE(restored.candidate_window_presentation().has_scroll_margin());
  EXPECT_EQ(restored.candidate_window_presentation().scroll_margin(), 0u);
  EXPECT_EQ(restored.live_conversion_delay_msec(), 3000u);
  EXPECT_TRUE(restored.candidate_window_presentation().has_selection_color());
  EXPECT_EQ(restored.candidate_window_presentation().selection_color(), 0u);
  EXPECT_FALSE(restored.suggest_window_presentation().has_selection_color());
  restored.clear_candidate_window_presentation();
  restored.clear_suggest_window_presentation();
  restored.clear_ruby_window_custom_corner_radius();
  restored.clear_ruby_window_vertical_padding();
  ConfigHandler::SetConfig(restored);
  ConfigHandler::Reload();
  restored = ConfigHandler::GetCopiedConfig();
  EXPECT_FALSE(restored.has_candidate_window_presentation());
  EXPECT_EQ(restored.candidate_window_presentation().scroll_margin(), 1u);
  EXPECT_FALSE(restored.has_suggest_window_presentation());
  EXPECT_EQ(restored.ruby_window_custom_corner_radius(), 16u);
  EXPECT_EQ(restored.ruby_window_vertical_padding(), 3u);
}

}  // namespace
}  // namespace config
}  // namespace mozc

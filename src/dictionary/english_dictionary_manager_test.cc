// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "dictionary/english_dictionary_manager.h"

#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "base/file/temp_dir.h"
#include "base/file_util.h"
#include "composer/english_input_exceptions.h"
#include "dictionary/english_dictionary_merge.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc::dictionary {
namespace {
using config::Config;
using Entry = Config::EnglishInputException;
using Rules = composer::EnglishInputExceptions;
using Report = commands::LocalLexiconReport::EnglishSource;
using Decision = EnglishMergeResult::Decision;
using namespace std::chrono_literals;

Entry Row(std::string key, std::string value, bool enabled = true) {
  Entry row;
  row.set_input(key);
  row.set_preferred(value);
  row.set_enabled(enabled);
  return row;
}

Config Base(int rows = 0) {
  Config base;
  base.set_enable_english_input_exceptions(true);
  for (int i = 0; i < rows; ++i) {
    std::string key = "aaa";
    int n = i;
    for (char& c : key) {
      c += n % 26;
      n /= 26;
    }
    *base.add_english_input_exceptions() = Row(key, "Reserved");
  }
  return base;
}

TEST(EnglishMergeTest, PriorityDisabledAndSuppressedIncludingLegacy) {
  Config base = Base();
  *base.add_english_input_exceptions() = Row("git", "User");
  *base.add_english_input_exceptions() = Row("abc", "Off", false);
  *base.add_english_input_exceptions() = Row("hub", "Preset");
  base.mutable_english_input_exceptions(2)->set_system_preset_id("hub");
  base.add_suppressed_english_inputs("deleted");
  base.add_suppressed_english_preset_ids("old");
  const std::vector<Entry> first = {Row("git", "File"), Row("abc", "Other"),
                                    Row("hub", "New"),  Row("deleted", "X"),
                                    Row("old", "Y"),    Row("off", "Z", false)};
  const std::vector<Entry> second = {Row("hub", "New"), Row("off", "On"),
                                     Row("widget", "Widget")};
  const auto result = MergeEnglishDictionaries(base, {first, second});
  EXPECT_FALSE(result.overflow);
  EXPECT_EQ(
      result.decisions[0],
      (std::vector<Decision>{Decision::kInternal, Decision::kInternal,
                             Decision::kReplacedPreset, Decision::kSuppressed,
                             Decision::kSuppressed, Decision::kAdded}));
  EXPECT_EQ(result.decisions[1],
            (std::vector<Decision>{Decision::kDuplicate, Decision::kEarlierFile,
                                   Decision::kAdded}));
  ASSERT_EQ(result.entries.size(), 5);
  EXPECT_EQ(result.entries[0].preferred(), "User");
  EXPECT_FALSE(result.entries[1].enabled());
  EXPECT_EQ(result.entries[2].preferred(), "New");
  EXPECT_FALSE(result.entries[2].has_system_preset_id());
  EXPECT_FALSE(result.entries[3].enabled());
  EXPECT_EQ(result.entries[4].input(), "widget");
  EXPECT_EQ(base.english_input_exceptions(2).preferred(), "Preset");
}

TEST(EnglishMergeTest, DuplicateRetainsShortPresetGuardAndReservesPriority) {
  Config base = Base();
  auto* rule = base.add_english_input_exceptions();
  *rule = Row("oss", "OSS");
  rule->set_system_preset_id("oss");
  const std::vector<Entry> first = {Row("oss", "OSS")};
  const std::vector<Entry> second = {Row("oss", "Other")};
  const auto result = MergeEnglishDictionaries(base, {first, second});
  ASSERT_EQ(result.entries.size(), 1);
  EXPECT_EQ(result.entries[0].preferred(), "OSS");
  EXPECT_EQ(result.entries[0].system_preset_id(), "oss");
  EXPECT_EQ(result.decisions[0][0], Decision::kDuplicate);
  EXPECT_EQ(result.decisions[1][0], Decision::kEarlierFile);
}

TEST(EnglishMergeTest, NoPartialFileAndNoReorderingAtLimit) {
  auto base = Base(4095);
  const std::vector<Entry> two = {Row("xx", "X"), Row("yy", "Y")};
  const std::vector<Entry> one = {Row("zz", "Z")};
  auto merged = MergeEnglishDictionaries(base, {two, one});
  EXPECT_TRUE(merged.overflow);
  EXPECT_EQ(merged.decisions[0], std::vector<Decision>(2, Decision::kCapacity));
  ASSERT_EQ(merged.entries.size(), 4096);
  EXPECT_EQ(merged.entries.back().input(), "zz");
  EXPECT_EQ(merged.entries.front().input(), "aaa");
  EXPECT_EQ(merged.entries[4094].input(),
            base.english_input_exceptions(4094).input());
}

TEST(EnglishMergeTest, DuplicateInternalRemainsAmbiguous) {
  auto base = Base();
  *base.add_english_input_exceptions() = Row("foo", "A");
  *base.add_english_input_exceptions() = Row("foo", "B", false);
  const std::vector<Entry> file = {Row("foo", "C")};
  auto merged = MergeEnglishDictionaries(base, {file});
  ASSERT_EQ(merged.entries.size(), 2);
  EXPECT_EQ(merged.decisions.front().front(), Decision::kInternal);
  EXPECT_EQ(Rules::Find(base, "foo"), nullptr);
}

class EnglishManagerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    cfg.add_english_dictionary_sources()->set_path(path);
    Apply();
  }
  void Apply() { manager.SetConfig(std::make_shared<const Config>(cfg)); }
  void Write(const std::string& body) {
    ASSERT_TRUE(
        FileUtil::SetContents(path, "input\tpreferred\tmode\tenabled\n" + body)
            .ok());
  }
  void Poll() { manager.PollOnceForTesting(); }
  void Stable() {
    Poll();
    Poll();
  }
  Report Status(int i = 0) {
    commands::Output output;
    manager.GetStatus(&output);
    const auto& reports = output.local_lexicon_report();
    EXPECT_GT(reports.english_sources_size(), i);
    return reports.english_sources_size() > i ? reports.english_sources(i)
                                              : Report();
  }
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  std::string path = FileUtil::JoinPath(dir.path(), "original.tsv");
  Config cfg = Base();
  EnglishDictionaryManager manager{3s, false};
};

TEST_F(EnglishManagerTest, StableReadLifetimeAndRecovery) {
  const auto initial = manager.GetSnapshot();
  Write("github\tHalf\tauto\ttrue\n");
  Poll();
  EXPECT_EQ(Status().state(), Report::LOADING);
  EXPECT_EQ(manager.GetSnapshot(), initial);
  Write("github\tGitHub\tauto\ttrue\n");
  Poll();
  EXPECT_EQ(manager.GetSnapshot(), initial);
  Poll();
  const auto pinned = manager.GetSnapshot();
  const auto index = Rules::SharedIndex(pinned);
  ASSERT_NE(index->Find("github"), nullptr);
  EXPECT_EQ(index->Find("github")->preferred(), "GitHub");
  EXPECT_EQ(Status().state(), Report::READY);
  EXPECT_GT(Status().last_success_unix_seconds(), 0);
  EXPECT_EQ(Status().count(), 1);
  EXPECT_EQ(initial->english_input_exceptions_size(), 0);
  Write("bad\tIgnored\tauto\ttrue\ntruncated");
  Poll();
  EXPECT_EQ(Status().state(), Report::READ_ERROR);
  EXPECT_EQ(Status().line(), 3);
  EXPECT_TRUE(Status().stale());
  EXPECT_EQ(Status().problem(), "format");
  EXPECT_EQ(manager.GetSnapshot(), pinned);
  ASSERT_TRUE(FileUtil::UnlinkIfExists(path).ok());
  Stable();
  EXPECT_EQ(Status().problem(), "file");
  EXPECT_TRUE(Status().stale());
  Write("");
  Stable();
  EXPECT_EQ(Status().problem(), "empty");
  EXPECT_EQ(manager.GetSnapshot(), pinned);
  Write("github\tNew Hub\tcandidate\ttrue\n");
  Poll();
  EXPECT_TRUE(Status().stale());
  EXPECT_EQ(manager.GetSnapshot(), pinned);
  Poll();
  EXPECT_FALSE(Status().stale());
  EXPECT_EQ(Status().line(), 0);
  const auto updated = manager.GetSnapshot();
  ASSERT_NE(Rules::Find(*updated, "github"), nullptr);
  EXPECT_EQ(Rules::Find(*updated, "github")->behavior(), Entry::CANDIDATE_ONLY);
  EXPECT_EQ(index->Find("github")->preferred(), "GitHub");
  Stable();
  EXPECT_EQ(manager.GetSnapshot(), updated);
  const std::string wire = Status().SerializeAsString();
  EXPECT_EQ(wire.find("New Hub"), std::string::npos);
  EXPECT_EQ(wire.find(path), std::string::npos);
}

TEST_F(EnglishManagerTest, PriorityReorderDisableDetachAndPrivacy) {
  Write("github\tFirst\tauto\ttrue\n");
  const auto second = FileUtil::JoinPath(dir.path(), "second.json");
  ASSERT_TRUE(
      FileUtil::SetContents(
          second,
          R"({"schema_version":1,"rules":[{"input":"github","preferred":"Second","mode":"candidate","enabled":true}]})")
          .ok());
  cfg.add_english_dictionary_sources()->set_path(second);
  Apply();
  Stable();
  ASSERT_EQ(manager.GetSnapshot()->english_input_exceptions_size(), 1);
  EXPECT_EQ(manager.GetSnapshot()->english_input_exceptions(0).preferred(),
            "First");
  EXPECT_EQ(Status(1).conflicts(), 1);
  cfg.mutable_english_dictionary_sources()->SwapElements(0, 1);
  Apply();
  EXPECT_EQ(manager.GetSnapshot()->english_input_exceptions(0).preferred(),
            "Second");
  cfg.mutable_english_dictionary_sources(0)->set_enabled(false);
  Apply();
  EXPECT_EQ(Status().state(), Report::DISABLED);
  EXPECT_EQ(manager.GetSnapshot()->english_input_exceptions(0).preferred(),
            "First");
  for (int mode = 0; mode < 3; ++mode) {
    cfg.set_incognito_mode(mode == 0);
    cfg.set_presentation_mode(mode == 1);
    cfg.set_enable_english_input_exceptions(mode != 2);
    Apply();
    Stable();
    EXPECT_EQ(manager.GetSnapshot()->english_input_exceptions_size(), 0);
    EXPECT_EQ(Status(1).state(), Report::DISABLED);
  }
  cfg.set_enable_english_input_exceptions(true);
  Apply();
  Poll();
  cfg.clear_english_dictionary_sources();
  Apply();
  Stable();
  EXPECT_EQ(manager.GetSnapshot()->english_input_exceptions_size(), 0);
  EXPECT_TRUE(FileUtil::FileExists(path).ok());
}

TEST_F(EnglishManagerTest, InvalidSourceProbesKeepErrorAndRequireStableRecovery) {
  const auto probe = [&] { manager.PollOnceForTesting(/*force=*/false); };
  Write("xx\tFirst\tauto\ttrue\n");
  Stable();
  const auto original = manager.GetSnapshot();
  Write("xx\tOther\tauto\ttrue\ntruncated");
  probe();
  ASSERT_EQ(Status().state(), Report::READ_ERROR);
  ASSERT_EQ(Status().line(), 3);
  const auto error = Status().problem();
  for (int i = 0; i < 3; ++i) {
    probe();
    EXPECT_TRUE(Status().stale());
    EXPECT_EQ(Status().line(), 3);
    EXPECT_EQ(Status().problem(), error);
    EXPECT_EQ(manager.GetSnapshot(), original);
  }
  Write("truncated");
  probe();
  EXPECT_EQ(Status().line(), 2);
  Write("xx\tOther\tauto\ttrue\n");
  probe();
  EXPECT_EQ(Status().state(), Report::LOADING);
  EXPECT_EQ(manager.GetSnapshot(), original);
  probe();
  EXPECT_EQ(Status().state(), Report::READY);
  EXPECT_FALSE(Status().stale());
  const auto replaced = manager.GetSnapshot();
  const auto* row = Rules::Find(*replaced, "xx");
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->preferred(), "Other");
}

TEST_F(EnglishManagerTest, OverflowingUpdateCannotEvictHealthyFiles) {
  cfg = Base(4094);
  cfg.add_english_dictionary_sources()->set_path(path);
  const auto second = FileUtil::JoinPath(dir.path(), "second.tsv");
  cfg.add_english_dictionary_sources()->set_path(second);
  Apply();
  Write("xx\tOld\tauto\ttrue\n");
  ASSERT_TRUE(
      FileUtil::SetContents(
          second, "input\tpreferred\tmode\tenabled\nyy\tKeep\tauto\ttrue\n")
          .ok());
  Stable();
  const auto good = manager.GetSnapshot();
  ASSERT_EQ(good->english_input_exceptions_size(), 4096);
  Write("xx\tNew\tauto\ttrue\nzz\tOverflow\tauto\ttrue\n");
  Stable();
  EXPECT_EQ(manager.GetSnapshot(), good);
  EXPECT_EQ(Status().problem(), "capacity");
  EXPECT_TRUE(Status().stale());
  EXPECT_EQ(Status(1).state(), Report::READY);
  Poll();
  EXPECT_EQ(Status().problem(), "capacity");
  EXPECT_EQ(manager.GetSnapshot(), good);
  cfg.mutable_english_dictionary_sources(1)->set_enabled(false);
  Apply();
  Stable();
  EXPECT_EQ(Status().state(), Report::READY);
  EXPECT_NE(Rules::Find(*manager.GetSnapshot(), "zz"), nullptr);
}

TEST_F(EnglishManagerTest, CoordinatedAndStaggeredRenamesAtLimit) {
  cfg = Base(4095);
  cfg.add_english_dictionary_sources()->set_path(path);
  const auto second = FileUtil::JoinPath(dir.path(), "second.tsv");
  cfg.add_english_dictionary_sources()->set_path(second);
  Apply();
  const auto write_second = [&](const std::string& key) {
    ASSERT_TRUE(
        FileUtil::SetContents(second, "input\tpreferred\tmode\tenabled\n" +
                                          key + "\tSecond\tauto\ttrue\n")
            .ok());
  };
  Write("xx\tFirst\tauto\ttrue\n");
  write_second("xx");
  Stable();
  ASSERT_NE(Rules::Find(*manager.GetSnapshot(), "xx"), nullptr);
  Write("yy\tFirst\tauto\ttrue\n");
  write_second("yy");
  Stable();
  EXPECT_EQ(Rules::Find(*manager.GetSnapshot(), "xx"), nullptr);
  ASSERT_NE(Rules::Find(*manager.GetSnapshot(), "yy"), nullptr);
  Write("zz\tFirst\tauto\ttrue\n");
  Stable();
  EXPECT_TRUE(Status().stale());
  EXPECT_EQ(Status().problem(), "capacity");
  Poll();
  write_second("zz");
  Stable();
  EXPECT_EQ(Status().state(), Report::READY);
  EXPECT_EQ(Status(1).state(), Report::READY);
  EXPECT_EQ(manager.GetSnapshot()->english_input_exceptions_size(), 4096);
  ASSERT_NE(Rules::Find(*manager.GetSnapshot(), "zz"), nullptr);
  EXPECT_EQ(Rules::Find(*manager.GetSnapshot(), "zz")->preferred(), "First");
}

TEST_F(EnglishManagerTest, RealWorkerReplacesWholeSnapshot) {
  Write("aa\tA\tauto\ttrue\nbb\tA\tauto\ttrue\n");
  EnglishDictionaryManager worker(10ms);
  worker.SetConfig(std::make_shared<const Config>(cfg));
  const auto wait = [&](const std::string& expected) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
      auto snapshot = worker.GetSnapshot();
      if (snapshot->english_input_exceptions_size() == 2 &&
          snapshot->english_input_exceptions(0).preferred() == expected &&
          snapshot->english_input_exceptions(1).preferred() == expected)
        return true;
      std::this_thread::sleep_for(5ms);
    }
    return false;
  };
  ASSERT_TRUE(wait("A"));
  const auto held = worker.GetSnapshot();
  Write("aa\tB\tauto\ttrue\nbb\tB\tauto\ttrue\n");
  ASSERT_TRUE(wait("B"));
  EXPECT_EQ(held->english_input_exceptions(0).preferred(), "A");
  cfg.clear_english_dictionary_sources();
  worker.SetConfig(std::make_shared<const Config>(cfg));
  EXPECT_EQ(worker.GetSnapshot()->english_input_exceptions_size(), 0);
}
}  // namespace
}  // namespace mozc::dictionary

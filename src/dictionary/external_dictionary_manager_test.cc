// Copyright 2026 Mozkey contributors.
#include "dictionary/external_dictionary_manager.h"
#include "dictionary/local_lexicon_file.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__linux__)
#include <filesystem>
#include <system_error>
#endif
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "base/file_util.h"
#include "base/file/temp_dir.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mozc::dictionary {
namespace {

class ExternalDictionaryManagerTest : public ::testing::Test {
 protected:
  std::string File(const std::string& name) const {
    return FileUtil::JoinPath(directory_.path(), name);
  }

  void Write(const std::string& path, const std::string& data) {
    ASSERT_TRUE(FileUtil::SetContents(path, data).ok());
  }

  static bool AwaitValue(const ExternalDictionaryManager& manager,
                         const std::string& expected) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
      if (manager.LookupExact("777") ==
          std::vector<std::string>{expected}) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
  }

  TempDirectory directory_ = testing::MakeTempDirectoryOrDie();
};

#ifdef _WIN32
TEST_F(ExternalDictionaryManagerTest, WindowsReaderPrivilegeBoundary) {
  TOKEN_ELEVATION elevation{};
  DWORD size = 0;
  HANDLE token = nullptr;
  ASSERT_TRUE(::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token));
  const BOOL ok = ::GetTokenInformation(token, TokenElevation, &elevation,
                                        sizeof(elevation), &size);
  ::CloseHandle(token);
  ASSERT_TRUE(ok);
  ASSERT_EQ(size, sizeof(elevation));
  const bool elevated = elevation.TokenIsElevated != 0;
  const auto path = File("lexicon-guard.tsv");
  Write(path, "test\tvalue\n");
  const auto probe = ReadDictionaryFile(
      path, nullptr, DictionaryFileUse::kCandidateProbe);
  const auto candidate =
      ReadDictionaryFile(path, nullptr, DictionaryFileUse::kCandidate);
  const auto local = ReadLocalLexicon(
      FileUtil::NormalizeDirectorySeparator(directory_.path()), "guard", nullptr);
  std::fprintf(stderr, "DICTIONARY_GUARD elevated=%d probe=%d candidate=%d local=%d\n",
               elevated, static_cast<int>(probe.state),
               static_cast<int>(candidate.state), static_cast<int>(local.state));
  // This flag checks the CI execution context only. The reader never sees it.
  char expected[8] = {};
  const DWORD length = ::GetEnvironmentVariableA(
      "MOZC_EXPECT_ELEVATED", expected, sizeof(expected));
  if (length != 0) {
    ASSERT_EQ(length, 1u);
    EXPECT_STREQ(expected, elevated ? "1" : "0");
  }
  using F = LocalLexiconFile;
  EXPECT_EQ(probe.state, elevated ? F::kRevoked : F::kUnchanged);
  EXPECT_EQ(candidate.state, elevated ? F::kRevoked : F::kRead);
  EXPECT_EQ(local.state, elevated ? F::kRevoked : F::kRead);
  EXPECT_TRUE(probe.bytes.empty());
  if (elevated) {
    EXPECT_TRUE(candidate.bytes.empty());
    EXPECT_TRUE(local.bytes.empty());
  } else {
    EXPECT_EQ(candidate.bytes, "test\tvalue\n");
    EXPECT_EQ(local.bytes, candidate.bytes);
  }
}
#endif

#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
TEST_F(ExternalDictionaryManagerTest, Phase17CandidateLocalOnly) {
  using FileState = LocalLexiconFile;
  const auto path = File("local.tsv");
  Write(path, "はし\t橋\n");
  const auto probe = ReadDictionaryFile(path, nullptr, DictionaryFileUse::kCandidateProbe);
  ASSERT_EQ(probe.state, FileState::kUnchanged);
  EXPECT_TRUE(probe.bytes.empty());
  const auto loaded = ReadDictionaryFile(path, nullptr, DictionaryFileUse::kCandidate);
  ASSERT_EQ(loaded.state, FileState::kRead);
  EXPECT_EQ(loaded.stamp, probe.stamp);
  EXPECT_EQ(loaded.bytes, "はし\t橋\n");
  EXPECT_EQ(ReadDictionaryFile(path, &loaded.stamp, DictionaryFileUse::kCandidate).state,
            FileState::kUnchanged);
  for (const auto* blocked : {"relative.tsv", "file://invalid/x", "//invalid/x"}) {
    EXPECT_EQ(ReadDictionaryFile(blocked, nullptr, DictionaryFileUse::kCandidateProbe).state,
              FileState::kRevoked);
  }
}
#endif

#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
TEST_F(ExternalDictionaryManagerTest, LinuxLexiconChecksEachComponent) {
  using F = LocalLexiconFile;
  ASSERT_NE(::geteuid(), 0u);
  const auto parent = File("parent");
  const auto dir = parent + "/profile";
  ASSERT_EQ(::mkdir(parent.c_str(), 0700), 0);
  ASSERT_EQ(::mkdir(dir.c_str(), 0700), 0);
  const auto path = dir + "/lexicon-a.tsv";
  Write(path, "はし\t橋\n");
  ASSERT_EQ(::chmod(path.c_str(), 0644), 0);
  ASSERT_EQ(ReadLocalLexicon(dir, "a", nullptr).state, F::kRead);
  ASSERT_EQ(ReadDictionaryFile(path, nullptr, DictionaryFileUse::kImport).state,
            F::kRead);

  auto refused = [](const std::string& name) {
    for (auto use : {DictionaryFileUse::kLink, DictionaryFileUse::kImport}) {
      const auto result = ReadDictionaryFile(name, nullptr, use);
      EXPECT_EQ(result.state, F::kRevoked);
      EXPECT_TRUE(result.bytes.empty());
    }
  };
  refused(dir + "//lexicon-a.tsv");
  refused(dir + "/./lexicon-a.tsv");
  refused(dir + "/../profile/lexicon-a.tsv");
  refused(path + '\0' + ".safe");
  refused(path + "\n");
  refused("/proc/self/status");
  const auto alias = File("alias");
  ASSERT_EQ(::symlink(dir.c_str(), alias.c_str()), 0);
  refused(alias + "/lexicon-a.tsv");
  EXPECT_EQ(ReadLocalLexicon(alias, "a", nullptr).state, F::kRevoked);
  ASSERT_EQ(::symlink(path.c_str(), File("link").c_str()), 0);
  refused(File("link"));
  ASSERT_EQ(::mkfifo(File("fifo").c_str(), 0600), 0);
  refused(File("fifo"));
  refused(dir);

  ASSERT_EQ(::link(path.c_str(), File("hard").c_str()), 0);
  refused(path);
  refused(File("hard"));
  ASSERT_EQ(::unlink(File("hard").c_str()), 0);
  for (mode_t mode : {0620, 0602, 0200, 04600}) {
    ASSERT_EQ(::chmod(path.c_str(), mode), 0);
    refused(path);
  }
  ASSERT_EQ(::chmod(path.c_str(), 0600), 0);
  ASSERT_EQ(::chmod(dir.c_str(), 0770), 0);
  refused(path);
  ASSERT_EQ(::chmod(dir.c_str(), 0700), 0);
  ASSERT_EQ(::chmod(parent.c_str(), 0777), 0);
  refused(path);
  ASSERT_EQ(::chmod(parent.c_str(), 0700), 0);
  EXPECT_EQ(ReadDictionaryFile(path).state, F::kRead);
}

TEST_F(ExternalDictionaryManagerTest, LinuxLexiconSizeAndIdentity) {
  using F = LocalLexiconFile;
  const auto path = File("lexicon-a.tsv");
  const auto next = File("next");
  Write(path, "before");
  auto first = ReadDictionaryFile(path);
  ASSERT_EQ(first.state, F::kRead);
  EXPECT_EQ(first.bytes, "before");
  EXPECT_EQ(ReadLocalLexicon(directory_.path(), "a", &first.stamp).state,
            F::kUnchanged);
  Write(next, "after!");
  struct stat st{};
  ASSERT_EQ(::stat(path.c_str(), &st), 0);
  const struct timespec times[] = {st.st_atim, st.st_mtim};
  ASSERT_EQ(::utimensat(AT_FDCWD, next.c_str(), times, 0), 0);
  ASSERT_TRUE(FileUtil::AtomicRename(next, path).ok());
  const auto second = ReadDictionaryFile(path, &first.stamp);
  ASSERT_EQ(second.state, F::kRead);
  EXPECT_EQ(second.bytes, "after!");
  EXPECT_EQ(first.stamp[0], second.stamp[0]);
  EXPECT_EQ(first.stamp[3], second.stamp[3]);
  EXPECT_EQ(first.stamp[4], second.stamp[4]);
  EXPECT_NE(first.stamp[2], second.stamp[2]);

  ASSERT_EQ(::truncate(path.c_str(), 8 * 1024 * 1024 + 1), 0);
  const auto large = ReadLocalLexicon(directory_.path(), "a", nullptr);
  EXPECT_EQ(large.state, F::kTooLarge);
  EXPECT_TRUE(large.bytes.empty());
  const auto probe = ReadDictionaryFile(path, nullptr, DictionaryFileUse::kCandidateProbe);
  EXPECT_EQ(probe.state, F::kUnchanged);
  EXPECT_TRUE(probe.bytes.empty());
  ASSERT_EQ(::truncate(path.c_str(), 64 * 1024 * 1024 + 1), 0);
  EXPECT_EQ(ReadDictionaryFile(path, nullptr, DictionaryFileUse::kImport).state,
            F::kTooLarge);
}

// Repeated atomic swaps. The protected content must never come through a
// symlink. This exercises races; it cannot prove all schedules.
TEST_F(ExternalDictionaryManagerTest, LinuxLexiconNeverReadsSwappedLink) {
  using F = LocalLexiconFile;
  const auto path = File("lexicon-race.tsv");
  const auto other = File("other");
  const auto next = File("next");
  Write(path, "approved");
  Write(other, "not-selected");
  ASSERT_EQ(ReadDictionaryFile(path).state, F::kRead);
  std::atomic<bool> started(false);
  std::thread writer([&] {
    while (!started.load()) std::this_thread::yield();
    for (int i = 0; i < 128; ++i) {
      if (i % 2 == 0) {
        ASSERT_EQ(::symlink(other.c_str(), next.c_str()), 0);
      } else {
        ASSERT_TRUE(FileUtil::SetContents(next, "approved").ok());
      }
      ASSERT_EQ(::rename(next.c_str(), path.c_str()), 0);
    }
  });
  started.store(true);
  for (int i = 0; i < 128; ++i) {
    const auto read = ReadDictionaryFile(path);
    if (read.state == F::kRead) {
      EXPECT_EQ(read.bytes, "approved");
    } else {
      EXPECT_TRUE(read.state == F::kRevoked || read.state == F::kRetry);
      EXPECT_TRUE(read.bytes.empty());
    }
  }
  writer.join();
  EXPECT_EQ(ReadDictionaryFile(path).bytes, "approved");
}
#endif

TEST_F(ExternalDictionaryManagerTest, Phase16BoundedRead) {
  const auto file = File("limit.tsv");
  using Manager = ExternalDictionaryManager;
  Manager manager(std::chrono::seconds(3), false);
  Write(file, "はし\t橋\n");
  manager.SetPath(file);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  Write(file, std::string(16 * 1024 * 1024 + 1, 'x'));
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  auto rows = manager.GetSourceReports({{file, false}});
  ASSERT_EQ(rows.size(), 1);
  EXPECT_EQ(rows[0].problem, Manager::Problem::kLimit);
  EXPECT_EQ(manager.LookupExact("はし"), std::vector<std::string>{"橋"});
  Write(file, "はし\t箸\n");
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("はし"), std::vector<std::string>{"箸"});
}

TEST_F(ExternalDictionaryManagerTest, Phase14AutoCodecs) {
  const auto file = File("codec.tsv");
  using Manager = ExternalDictionaryManager;
  Manager manager(std::chrono::seconds(3), false);
  const std::vector<Manager::SourceSpec> sources = {{file, false, "auto"}};
  manager.SetSources(sources);
  const auto check = [&](const std::string& bytes, const std::string& code) {
    Write(file, bytes);
    ASSERT_TRUE(manager.PollOnceForTesting().ok());
    auto result = manager.GetSourceReports(sources);
    ASSERT_EQ(result.size(), 1);
    EXPECT_TRUE(result.front().loaded);
    EXPECT_EQ(result.front().charset, code);
    EXPECT_EQ(result.front().count, 1);
    EXPECT_EQ(manager.LookupExact("はし"), std::vector<std::string>{"橋"});
  };
  check("はし\t橋\nはし\t橋", "utf8");
  check("\x82\xcd\x82\xb5\x09\x8b\xb4", "sjis");
  check(std::string("\xff\xfe\x6f\x30\x57\x30\x09\x00\x4b\x6a", 10), "utf16");
  check(std::string("\xfe\xff\x30\x6f\x30\x57\x00\x09\x6a\x4b", 10), "utf16");
}

TEST_F(ExternalDictionaryManagerTest, Phase14StrictAndReselect) {
  const auto file = File("legacy.tsv");
  using Manager = ExternalDictionaryManager;
  Manager manager(std::chrono::seconds(3), false);
  Write(file, "\x82\xcd\x82\xb5\x09\x8b\xb4");
  manager.SetPath(file);
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  auto rows = manager.GetSourceReports({{file, false}});
  ASSERT_EQ(rows.size(), 1);
  EXPECT_EQ(rows[0].problem, Manager::Problem::kEncoding);
  EXPECT_FALSE(rows[0].loaded);
  manager.SetSources({{file, false, "sjis"}});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("はし"), std::vector<std::string>{"橋"});
  manager.SetPath(file);
  EXPECT_TRUE(manager.LookupExact("はし").empty());
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  EXPECT_TRUE(manager.GetSourceReports({{file, false, "sjis"}}).empty());
}

TEST_F(ExternalDictionaryManagerTest, Phase14RecoverSource) {
  const auto file = File("recover.tsv");
  const auto other = File("other.tsv");
  using Manager = ExternalDictionaryManager;
  Manager manager(std::chrono::seconds(3), false);
  const std::vector<Manager::SourceSpec> sources = {{file, true, "auto"}, {other, false}};
  manager.SetSources(sources);
  const std::string original = "abc0\tA\nabc0\tA\nabc0\tB\n";
  Write(file, original);
  Write(other, "abc0\tC");
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  Write(file, "# line\nabc0\tD\ninvalid");
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  auto rows = manager.GetSourceReports(sources);
  ASSERT_EQ(rows.size(), 2);
  EXPECT_EQ(rows[0].problem, Manager::Problem::kFormat);
  EXPECT_EQ(rows[0].line, 3);
  EXPECT_EQ(rows[0].count, 2);
  EXPECT_TRUE(rows[0].loaded);
  EXPECT_EQ(rows[1].problem, Manager::Problem::kNone);
  EXPECT_EQ(rows[1].count, 1);
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("abc"), (std::vector<std::string>{"A", "B"}));
  Write(file, original);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  rows = manager.GetSourceReports(sources);
  ASSERT_EQ(rows.size(), 2);
  EXPECT_EQ(rows[0].problem, Manager::Problem::kNone);
  EXPECT_EQ(rows[0].line, 0);
  EXPECT_TRUE(manager.GetSourceReports({sources[1], sources[0]}).empty());
}

TEST_F(ExternalDictionaryManagerTest, Phase14Utf16AndBadPair) {
  const auto file = File("wide.tsv");
  using Manager = ExternalDictionaryManager;
  Manager manager(std::chrono::seconds(3), false);
  manager.SetSources({{file, false, "utf16"}});
  Write(file, std::string("a\0\t\0b\0", 6));
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  Write(file, std::string("a\0\t\0\x00\xd8", 6));
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  auto rows = manager.GetSourceReports({{file, false, "utf16"}});
  ASSERT_EQ(rows.size(), 1);
  EXPECT_EQ(rows[0].problem, Manager::Problem::kEncoding);
  EXPECT_TRUE(rows[0].loaded);
  EXPECT_EQ(manager.LookupExact("a"), std::vector<std::string>{"b"});
}

TEST_F(ExternalDictionaryManagerTest, Phase14FileErrorAndEmpty) {
  const auto file = File("empty.tsv");
  using Manager = ExternalDictionaryManager;
  Manager manager(std::chrono::seconds(3), false);
  manager.SetSources({{file, false, "sjis"}});
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  auto rows = manager.GetSourceReports({{file, false, "sjis"}});
  ASSERT_EQ(rows.size(), 1);
  EXPECT_EQ(rows[0].problem, Manager::Problem::kFile);
  EXPECT_FALSE(rows[0].loaded);
  Write(file, "");
  EXPECT_TRUE(manager.PollOnceForTesting().ok());
  rows = manager.GetSourceReports({{file, false, "sjis"}});
  ASSERT_EQ(rows.size(), 1);
  EXPECT_TRUE(rows[0].loaded);
  EXPECT_EQ(rows[0].count, 0);
  EXPECT_EQ(rows[0].problem, Manager::Problem::kNone);
}

TEST_F(ExternalDictionaryManagerTest, DisabledByDefaultAndPathSwitchClears) {
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  EXPECT_EQ(manager.GetStatus().state,
            ExternalDictionaryManager::State::kDisabled);
  EXPECT_TRUE(manager.LookupExact("001").empty());

  const std::string first = File("one.tsv");
  const std::string second = File("two.tsv");
  Write(first, "001\tFirst\n");
  Write(second, "002\tSecond\n");
  manager.SetPath(first);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  ASSERT_EQ(manager.LookupExact("001"), std::vector<std::string>{"First"});

  manager.SetPath(second);
  EXPECT_TRUE(manager.LookupExact("001").empty());
  EXPECT_EQ(manager.GetStatus().state,
            ExternalDictionaryManager::State::kLoading);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("002"), std::vector<std::string>{"Second"});

  manager.SetPath("");
  EXPECT_TRUE(manager.LookupExact("002").empty());
  EXPECT_EQ(manager.GetStatus().state,
            ExternalDictionaryManager::State::kDisabled);
}

TEST_F(ExternalDictionaryManagerTest, Utf8CrLfBomAndRepeatedKeys) {
  const std::string path = File("entries.tsv");
  Write(path, "\xef\xbb\xbf# comment\r\n"
              "001234\t株式会社山田商事\r\n"
              "001234\t山田商事\r\n"
              "001234\t株式会社山田商事\r\n"
              "12\t田中太郎\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPath(path);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("001234"),
            (std::vector<std::string>{"株式会社山田商事", "山田商事"}));
  EXPECT_TRUE(manager.LookupExact("1234").empty());
  EXPECT_EQ(manager.LookupExact("12"),
            std::vector<std::string>{"田中太郎"});
  EXPECT_EQ(manager.GetStatus().entry_count, 3);
  EXPECT_EQ(manager.GetStatus().revision, 1);
}

TEST_F(ExternalDictionaryManagerTest, ReloadKeepsOldImmutableSnapshotAlive) {
  const std::string path = File("atomic.tsv");
  Write(path, "100\tOriginal\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPath(path);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto old_snapshot = manager.GetSnapshot();
  EXPECT_EQ(old_snapshot->entries().at("100").at(0), "Original");

  const std::string replacement = File("atomic.next.tsv");
  Write(replacement, "100\tUpdated\n101\tNew\n");
  ASSERT_TRUE(FileUtil::AtomicRename(replacement, path).ok());
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("100"),
            std::vector<std::string>{"Updated"});
  EXPECT_EQ(manager.LookupExact("101"), std::vector<std::string>{"New"});
  EXPECT_EQ(old_snapshot->entries().at("100").at(0), "Original");
  EXPECT_EQ(manager.GetStatus().revision, 2);
}

TEST_F(ExternalDictionaryManagerTest, MalformedUpdateRetainsLastGoodSnapshot) {
  const std::string path = File("malformed.tsv");
  Write(path, "100\tCorrect\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPath(path);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto before = manager.GetSnapshot();

  Write(path, "100\tCorrect\nBROKEN-ROW\n");
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.GetSnapshot(), before);
  EXPECT_EQ(manager.GetStatus().state,
            ExternalDictionaryManager::State::kError);
  EXPECT_TRUE(manager.GetStatus().serving_stale_data);
  EXPECT_EQ(manager.GetStatus().revision, 1);
  EXPECT_EQ(manager.LookupExact("100"),
            std::vector<std::string>{"Correct"});

  Write(path, "100\tRecovered\n");
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("100"),
            std::vector<std::string>{"Recovered"});
  EXPECT_EQ(manager.GetStatus().state,
            ExternalDictionaryManager::State::kReady);
  EXPECT_FALSE(manager.GetStatus().serving_stale_data);
}

TEST_F(ExternalDictionaryManagerTest, DeletionDoesNotMasqueradeAsEmptyFile) {
  const std::string path = File("deleted.tsv");
  Write(path, "100\tOld\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPath(path);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  ASSERT_TRUE(FileUtil::Unlink(path).ok());
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("100"), std::vector<std::string>{"Old"});

  Write(path, "100\tBack\n");
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("100"), std::vector<std::string>{"Back"});
}

TEST_F(ExternalDictionaryManagerTest, RejectsInvalidUtf8AndExtraColumns) {
  const std::string path = File("bad.tsv");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPath(path);

  Write(path, "k\tv\textra\n");
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  EXPECT_TRUE(manager.LookupExact("k").empty());

  Write(path, std::string("k\t") + "\xff" + "\n");
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  EXPECT_TRUE(manager.LookupExact("k").empty());

  Write(path, "k\tgood\n");
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("k"), std::vector<std::string>{"good"});
}

TEST_F(ExternalDictionaryManagerTest, SameBytesDoNotAdvanceRevision) {
  const std::string path = File("stable.tsv");
  Write(path, "42\tValue\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPath(path);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto snapshot = manager.GetSnapshot();
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.GetStatus().revision, 1);
  EXPECT_EQ(manager.GetSnapshot(), snapshot);
}

TEST_F(ExternalDictionaryManagerTest, EmptyFileIsValidAndClearsPreviousData) {
  const std::string path = File("empty.tsv");
  Write(path, "42\tValue\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPath(path);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  Write(path, "");
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_TRUE(manager.LookupExact("42").empty());
  EXPECT_EQ(manager.GetStatus().state,
            ExternalDictionaryManager::State::kReady);
  EXPECT_EQ(manager.GetStatus().entry_count, 0);
}

TEST_F(ExternalDictionaryManagerTest, RejectsOversizedFile) {
  const std::string path = File("large.tsv");
  Write(path, std::string(16 * 1024 * 1024 + 1, 'x'));
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPath(path);
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.GetStatus().state,
            ExternalDictionaryManager::State::kError);
}

TEST_F(ExternalDictionaryManagerTest, WorkerPicksUpChangesWithoutRestart) {
  const std::string path = File("hot.tsv");
  Write(path, "777\tBefore\n");
  ExternalDictionaryManager manager(std::chrono::milliseconds(20));
  manager.SetPath(path);

  ASSERT_TRUE(AwaitValue(manager, "Before"));
  const std::string next = File("hot.next.tsv");
  Write(next, "777\tAfter\n");
  ASSERT_TRUE(FileUtil::AtomicRename(next, path).ok());
  EXPECT_TRUE(AwaitValue(manager, "After"));
  manager.Stop();
}

#if defined(__linux__)
#if !defined(__ANDROID__) && !defined(OS_CHROMEOS)
TEST_F(ExternalDictionaryManagerTest, CandidateProbeAndReloadAgreeOnReplacement) {
  using Manager = ExternalDictionaryManager;
  const auto a = File("first.tsv");
  const auto b = File("second.tsv");
  const auto next = File("next.tsv");
  const auto other = File("other.tsv");
  Write(a, "にほんご\t国語\n");
  Write(b, "にほんご\t日本語\n");
  Write(other, "にほんご\t別名\n");
  const std::vector<Manager::SourceSpec> specs = {{a, true}, {b, false}};
  Manager manager(std::chrono::seconds(3), false);
  manager.SetSources(specs);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto prior = manager.GetSnapshot();

  ASSERT_EQ(::symlink(other.c_str(), next.c_str()), 0);
  ASSERT_TRUE(FileUtil::AtomicRename(next, a).ok());
  Write(next, "にほんご\t日本語学\n");
  ASSERT_TRUE(FileUtil::AtomicRename(next, b).ok());
  EXPECT_EQ(ReadDictionaryFile(a, nullptr, DictionaryFileUse::kCandidateProbe)
                .state, LocalLexiconFile::kRevoked);
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  EXPECT_TRUE(manager.GetStatus().serving_stale_data);
  const auto reports = manager.GetSourceReports(specs);
  ASSERT_EQ(reports.size(), 2);
  EXPECT_EQ(reports[0].problem, Manager::Problem::kFile);
  EXPECT_EQ(reports[1].problem, Manager::Problem::kNone);
  EXPECT_EQ(manager.LookupExact("にほんご"),
            (std::vector<std::string>{"国語", "日本語学"}));
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("にほん"),
            (std::vector<std::string>{"国語"}));
  EXPECT_EQ(prior->entries().at("にほんご"),
            (std::vector<std::string>{"国語", "日本語"}));

  Write(next, "にほんご\t日本語教育\n");
  ASSERT_TRUE(FileUtil::AtomicRename(next, a).ok());
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_FALSE(manager.GetStatus().serving_stale_data);
  EXPECT_EQ(manager.LookupExact("にほんご"),
            (std::vector<std::string>{"日本語教育", "日本語学"}));
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("にほん"),
            (std::vector<std::string>{"日本語教育"}));
}

TEST_F(ExternalDictionaryManagerTest, BackgroundReaderPublishesBothFiles) {
  const auto a = File("a.tsv");
  const auto b = File("b.tsv");
  const auto left = File("a.next");
  const auto right = File("b.next");
  Write(a, "777\tA\n");
  Write(b, "777\tB\n");
  ExternalDictionaryManager manager(std::chrono::milliseconds(10));
  manager.SetPaths({a, b});
  auto await = [&](const std::vector<std::string>& expected) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
      if (manager.LookupExact("777") == expected) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < end);
    return false;
  };
  ASSERT_TRUE(await({"A", "B"}));
  for (int i = 0; i < 8; ++i) {
    const std::string first = "A" + std::to_string(i);
    const std::string second = "B" + std::to_string(i);
    Write(left, "777\t" + first + "\n");
    Write(right, "777\t" + second + "\n");
    ASSERT_TRUE(FileUtil::AtomicRename(left, a).ok());
    ASSERT_TRUE(FileUtil::AtomicRename(right, b).ok());
    ASSERT_TRUE(await({first, second}));
  }
  manager.SetPaths({b});
  EXPECT_TRUE(await({"B7"}));
}
#endif

TEST_F(ExternalDictionaryManagerTest, WorkerReloadsSameMtimeAndSizeReplacement) {
  namespace fs = std::filesystem;
  const auto path = File("same.tsv");
  const auto next = File("same.next.tsv");
  Write(path, "777\tBefore\n");
  ExternalDictionaryManager manager(std::chrono::milliseconds(20));
  manager.SetPath(path);
  ASSERT_TRUE(AwaitValue(manager, "Before"));

  // Keep both files alive until rename so the replacement has a distinct inode.
  Write(next, "777\tAfter!\n");
  std::error_code ec;
  const auto original = fs::last_write_time(path, ec);
  ASSERT_FALSE(ec);
  fs::last_write_time(next, original, ec);
  ASSERT_FALSE(ec);
  ASSERT_TRUE(FileUtil::AtomicRename(next, path).ok());
  const auto replaced = fs::last_write_time(path, ec);
  ASSERT_FALSE(ec);
  ASSERT_EQ(original, replaced);
  EXPECT_TRUE(AwaitValue(manager, "After!"));
}
#endif

TEST_F(ExternalDictionaryManagerTest, LookupIsSafeDuringRepeatedSwaps) {
  const std::string path = File("concurrent.tsv");
  Write(path, "k\tA\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPath(path);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());

  std::atomic<bool> done(false);
  std::atomic<bool> invalid(false);
  std::thread reader([&] {
    while (!done.load()) {
      const auto values = manager.LookupExact("k");
      if (values.size() != 1 ||
          (values[0] != "A" && values[0] != "B")) {
        invalid.store(true);
      }
    }
  });
  for (int i = 0; i < 80; ++i) {
    Write(path, i % 2 == 0 ? "k\tB\n" : "k\tA\n");
    EXPECT_TRUE(manager.PollOnceForTesting().ok());
  }
  done.store(true);
  reader.join();
  EXPECT_FALSE(invalid.load());
}

TEST_F(ExternalDictionaryManagerTest, MultipleFilesMergeInUserSpecifiedOrder) {
  const std::string a = File("a.tsv");
  const std::string b = File("b.tsv");
  Write(a, "ぐう\t第一ファイル\nおなじ\t重複\n");
  Write(b, "ぐう\t第二ファイル\nおなじ\t重複\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPaths({a, b, a});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("ぐう"),
            (std::vector<std::string>{"第一ファイル", "第二ファイル"}));
  EXPECT_EQ(manager.LookupExact("おなじ"),
            (std::vector<std::string>{"重複"}));
  EXPECT_EQ(manager.GetStatus().entry_count, 3);

  manager.SetPaths({b, a});
  EXPECT_EQ(manager.LookupExact("ぐう"),
            (std::vector<std::string>{"第二ファイル", "第一ファイル"}));
  manager.SetPaths({b});
  EXPECT_EQ(manager.LookupExact("ぐう"),
            (std::vector<std::string>{"第二ファイル"}));
  manager.SetPaths({});
  EXPECT_TRUE(manager.LookupExact("ぐう").empty());
  EXPECT_EQ(manager.GetStatus().state,
            ExternalDictionaryManager::State::kDisabled);
}

TEST_F(ExternalDictionaryManagerTest, FailureInOneFilePreservesOthers) {
  const std::string a = File("keep.tsv");
  const std::string b = File("broken.tsv");
  Write(a, "あ\tA\n");
  Write(b, "い\tB\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPaths({a, b});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto old = manager.GetSnapshot();
  Write(a, "あ\tNewA\n");
  Write(b, "BROKEN\n");
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("あ"), (std::vector<std::string>{"NewA"}));
  EXPECT_EQ(manager.LookupExact("い"), (std::vector<std::string>{"B"}));
  EXPECT_EQ(old->entries().at("あ").at(0), "A");
  EXPECT_TRUE(manager.GetStatus().serving_stale_data);
  EXPECT_EQ(manager.GetStatus().state,
            ExternalDictionaryManager::State::kError);
  Write(b, "い\tNewB\n");
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("い"), (std::vector<std::string>{"NewB"}));
  EXPECT_EQ(manager.GetStatus().state,
            ExternalDictionaryManager::State::kReady);
}

TEST_F(ExternalDictionaryManagerTest, FailedNewFileDoesNotHideExistingFile) {
  const std::string a = File("working.tsv");
  const std::string b = File("missing.tsv");
  Write(a, "あ\tAvailable\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPaths({a, b});
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("あ"),
            (std::vector<std::string>{"Available"}));
  manager.SetPaths({a});
  EXPECT_EQ(manager.GetStatus().state,
            ExternalDictionaryManager::State::kReady);
}


TEST_F(ExternalDictionaryManagerTest, PrefixRequiresOptInAndThreeCodePoints) {
  const std::string a = File("prefix.tsv");
  Write(a, "せいひん\tExact\nせいひんえー\tA\nせいひんびー\tB\n"
           "abc0\tASCII\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetPath(a);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto exact_only = manager.GetSnapshot();
  EXPECT_TRUE(exact_only->prefix_entries.empty());
  manager.SetSources({{a, true}});
  const auto snapshot = manager.GetSnapshot();
  EXPECT_EQ(snapshot->LookupPrefix("せいひん"),
            (std::vector<std::string>{"A", "B"}));
  EXPECT_EQ(snapshot->LookupPrefix("abc"), std::vector<std::string>{"ASCII"});
  EXPECT_TRUE(snapshot->LookupPrefix("せい").empty());
  EXPECT_TRUE(snapshot->LookupPrefix("ab").empty());
  EXPECT_TRUE(snapshot->LookupPrefix("ひんえー").empty());
  EXPECT_TRUE(snapshot->LookupPrefix("せいひんえー").empty());
  EXPECT_TRUE(snapshot->LookupPrefix("\xff").empty());
  EXPECT_TRUE(snapshot->LookupPrefix("").empty());
  EXPECT_EQ(manager.LookupExact("せいひん"), std::vector<std::string>{"Exact"});
  EXPECT_TRUE(exact_only->LookupPrefix("せいひん").empty());
}

TEST_F(ExternalDictionaryManagerTest, PrefixDoesNotExposeExactOnlyPairs) {
  const std::string a = File("exact.tsv");
  const std::string b = File("prefix.tsv");
  Write(a, "abc0\tExactOnly\nabc0\tShared\nabc\tAlreadyExact\n");
  Write(b, "abc0\tPrefixFirst\nabc0\tShared\nabc1\tAlreadyExact\n"
           "abc2\tShared\nabc3\tOther\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetSources({{a, false}, {b, true}});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("abc"),
            (std::vector<std::string>{"PrefixFirst", "Shared", "Other"}));
  EXPECT_EQ(manager.LookupExact("abc0"),
            (std::vector<std::string>{"ExactOnly", "Shared", "PrefixFirst"}));
  manager.SetSources({{a, true}, {b, false}});
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("abc"),
            (std::vector<std::string>{"ExactOnly", "Shared"}));
  manager.SetPaths({a, b});
  EXPECT_TRUE(manager.GetSnapshot()->LookupPrefix("abc").empty());
}

TEST_F(ExternalDictionaryManagerTest, DualPrefixSharesLimitsAndExactExclusion) {
  const std::string path = File("dual.tsv");
  std::string contents = "abc\tRawExact\nあbc\tReadingExact\n"
                         "あbc0\tRawExact\nabc0\tReadingExact\n";
  for (int i = 0; i < 8; ++i) {
    contents += "あbc" + std::to_string(10 + i) + "\tR" +
                std::to_string(i) + "\n";
    contents += "abc" + std::to_string(10 + i) + "\tA" +
                std::to_string(i) + "\n";
  }
  Write(path, contents);
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetSources({{path, true}});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto snapshot = manager.GetSnapshot();
  EXPECT_EQ(snapshot->LookupPrefix("あbc", "abc"),
            (std::vector<std::string>{"R0", "R1", "R2", "R3", "R4",
                                      "R5", "R6", "R7", "A0", "A1"}));
  EXPECT_EQ(snapshot->LookupPrefix("abc", "abc"),
            snapshot->LookupPrefix("abc"));
}

TEST_F(ExternalDictionaryManagerTest, DualPrefixSharesVisitBudget) {
  const std::string path = File("dual_budget.tsv");
  std::string contents;
  for (int i = 1000; i < 1256; ++i) {
    contents += "あbc" + std::to_string(i) + "\tSame\n";
  }
  contents += "abc0\tBeyondSharedBudget\n";
  Write(path, contents);
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetSources({{path, true}});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto snapshot = manager.GetSnapshot();
  EXPECT_EQ(snapshot->LookupPrefix("あbc", "abc"),
            std::vector<std::string>{"Same"});
  EXPECT_EQ(snapshot->LookupPrefix("abc"),
            std::vector<std::string>{"BeyondSharedBudget"});
}

TEST_F(ExternalDictionaryManagerTest, PrefixOrderingAndResultLimit) {
  const std::string a = File("many.tsv");
  std::string contents;
  for (int i = 19; i >= 0; --i) {
    contents += "abc" + std::to_string(100 + i) + "\tV" +
                std::to_string(i) + "\n";
  }
  Write(a, contents);
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetSources({{a, true}});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  std::vector<std::string> expected;
  for (int i = 0; i < 10; ++i) expected.push_back("V" + std::to_string(i));
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("abc"), expected);
  EXPECT_EQ(manager.GetStatus().entry_count, 20);
}

TEST_F(ExternalDictionaryManagerTest, PrefixDuplicateScanHasFixedBudget) {
  const std::string a = File("duplicates.tsv");
  std::string contents;
  for (int i = 0; i < 256; ++i) {
    contents += "abc" + std::to_string(1000 + i) + "\tSame\n";
  }
  contents += "abcz\tBeyondBudget\n";
  Write(a, contents);
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetSources({{a, true}});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("abc"),
            std::vector<std::string>{"Same"});
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("abcz"),
            std::vector<std::string>{});
  EXPECT_EQ(manager.LookupExact("abcz"),
            std::vector<std::string>{"BeyondBudget"});
}

TEST_F(ExternalDictionaryManagerTest, PrefixCannotBypassMergedValueLimit) {
  const std::string a = File("full.tsv");
  const std::string b = File("overflow.tsv");
  std::string contents;
  for (int i = 0; i < 64; ++i) {
    contents += "abc0\tV" + std::to_string(i) + "\n";
  }
  Write(a, contents);
  Write(b, "abc0\tOverflow\nabc0\tV0\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetSources({{a, false}, {b, true}});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.LookupExact("abc0").size(), 64u);
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("abc"),
            std::vector<std::string>{"V0"});
}

TEST_F(ExternalDictionaryManagerTest, PrefixReloadFailureAndRemoval) {
  const std::string a = File("changing.tsv");
  Write(a, "abc0\tOld\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetSources({{a, true}});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto old = manager.GetSnapshot();
  Write(a, "BROKEN\n");
  EXPECT_FALSE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.GetSnapshot(), old);
  EXPECT_EQ(old->LookupPrefix("abc"), std::vector<std::string>{"Old"});
  manager.SetSources({{a, false}});
  EXPECT_TRUE(manager.GetSnapshot()->LookupPrefix("abc").empty());
  EXPECT_EQ(manager.LookupExact("abc0"), std::vector<std::string>{"Old"});
  manager.SetSources({{a, true}});
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("abc"),
            std::vector<std::string>{"Old"});
  Write(a, "abc1\tNew\n");
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("abc"),
            std::vector<std::string>{"New"});
  manager.SetSources({});
  EXPECT_TRUE(manager.GetSnapshot()->LookupPrefix("abc").empty());
  EXPECT_EQ(old->LookupPrefix("abc"), std::vector<std::string>{"Old"});
}

TEST_F(ExternalDictionaryManagerTest, ExactAndPrefixStayCoherentDuringPublication) {
  const std::string path = File("publication.tsv");
  Write(path, "abc0\tA\nabc1\tA\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetSources({{path, true}});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto original = manager.GetSnapshot();
  std::atomic<bool> ready(false);
  std::atomic<bool> done(false);
  std::atomic<bool> invalid(false);
  std::thread reader([&] {
    while (!done.load()) {
      const auto snapshot = manager.GetSnapshot();
      const auto first = snapshot->entries().find("abc0");
      const auto second = snapshot->entries().find("abc1");
      const auto prefix = snapshot->LookupPrefix("abc");
      if (snapshot->entry_count != 2 || snapshot->entries().size() != 2 ||
          first == snapshot->entries().end() ||
          second == snapshot->entries().end() || first->second.size() != 1 ||
          first->second != second->second ||
          (first->second[0] != "A" && first->second[0] != "B") ||
          (!prefix.empty() && prefix != first->second)) {
        invalid.store(true);
      }
      ready.store(true);
    }
  });
  while (!ready.load()) std::this_thread::yield();
  for (int i = 0; i < 40; ++i) {
    manager.SetSources({{path, false}});
    EXPECT_TRUE(manager.GetSnapshot()->LookupPrefix("abc").empty());
    Write(path, i % 2 == 0 ? "abc0\tB\nabc1\tB\n"
                           : "abc0\tA\nabc1\tA\n");
    EXPECT_TRUE(manager.PollOnceForTesting().ok());
    manager.SetSources({{path, true}});
    const auto current = manager.GetSnapshot();
    EXPECT_EQ(current->LookupPrefix("abc"),
              (std::vector<std::string>{i % 2 == 0 ? "B" : "A"}));
  }
  done.store(true);
  reader.join();
  EXPECT_FALSE(invalid.load());
  manager.SetSources({});
  EXPECT_TRUE(manager.GetSnapshot()->entries().empty());
  EXPECT_EQ(manager.GetStatus().entry_count, 0u);
  EXPECT_EQ(original->LookupPrefix("abc"), std::vector<std::string>{"A"});
}


TEST_F(ExternalDictionaryManagerTest, RetiredSnapshotReclaimedOnWriterPoll) {
  const std::string path = File("retired.tsv");
  Write(path, "abc0\tA\n");
  ExternalDictionaryManager manager(std::chrono::seconds(3), false);
  manager.SetSources({{path, true}});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  auto old = manager.GetSnapshot();
  const std::weak_ptr<const ExternalDictionaryManager::Snapshot> observer(old);
  Write(path, "abc0\tB\n");
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_EQ(old->LookupPrefix("abc"), std::vector<std::string>{"A"});
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("abc"),
            std::vector<std::string>{"B"});
  // A poll while the old reader is active must not release its generation.
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  old.reset();
  EXPECT_FALSE(observer.expired());
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_TRUE(observer.expired());
}

TEST_F(ExternalDictionaryManagerTest, PrefixSharesTableButNotPermission) {
  const auto path = File("shared.tsv");
  Write(path, "にほんご\t日本語\nにほんご\tにほんご\n");
  ExternalDictionaryManager manager(std::chrono::seconds(1), false);
  manager.SetPath(path);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto exact = manager.GetSnapshot();
  manager.SetSources({{path, true}});
  const auto prefix = manager.GetSnapshot();
  EXPECT_EQ(&prefix->entries(), &exact->entries());
  EXPECT_TRUE(exact->LookupPrefix("にほん").empty());
  ASSERT_EQ(prefix->prefix_entries.size(), 1);
  EXPECT_EQ(&prefix->prefix_entries.front().values(),
            &exact->entries().at("にほんご"));

  Write(path, "にほんご\t新しい候補\n");
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_NE(&manager.GetSnapshot()->entries(), &prefix->entries());
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("にほん"),
            std::vector<std::string>{"新しい候補"});
  manager.SetSources({});
  EXPECT_TRUE(manager.GetSnapshot()->entries().empty());
  EXPECT_EQ(prefix->LookupPrefix("にほん"),
            (std::vector<std::string>{"日本語", "にほんご"}));
  EXPECT_TRUE(exact->LookupPrefix("にほん").empty());
}

TEST_F(ExternalDictionaryManagerTest, SubsetSharesExactWithoutSharingPermissions) {
  const auto a = File("master.tsv");
  const auto b = File("subset.tsv");
  const auto c = File("additional.tsv");
  Write(a, "abc0\tA\nabc0\tB\nabc0\tC\nabc1\tD\n");
  Write(b, "abc0\tB\nabc0\tA\n");
  Write(c, "abc0\tA\nabc1\tD\n");
  ExternalDictionaryManager manager(std::chrono::seconds(1), false);
  manager.SetPath(a);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto original = manager.GetSnapshot();
  manager.SetSources({{a, false}, {b, true}, {c, true}});
  // Sources not yet loaded must not trigger a copy either.
  EXPECT_EQ(&manager.GetSnapshot()->entries(), &original->entries());
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto subset = manager.GetSnapshot();
  EXPECT_EQ(&subset->entries(), &original->entries());
  EXPECT_EQ(subset->entry_count, 4u);
  EXPECT_EQ(subset->LookupPrefix("abc"),
            (std::vector<std::string>{"B", "A", "D"}));
  EXPECT_TRUE(original->LookupPrefix("abc").empty());
  manager.SetSources({{a, true}, {b, true}, {c, true}});
  const auto all = manager.GetSnapshot();
  EXPECT_EQ(&all->entries(), &original->entries());
  EXPECT_EQ(all->LookupPrefix("abc"),
            (std::vector<std::string>{"A", "B", "C", "D"}));
  manager.SetPaths({a, b, c});
  EXPECT_EQ(manager.GetSnapshot(), original);
  EXPECT_TRUE(manager.GetSnapshot()->LookupPrefix("abc").empty());

  // One new pair must detach from the base without invalidating old readers.
  Write(c, "abc0\tC\nabc0\tE\n");
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto extended = manager.GetSnapshot();
  EXPECT_NE(&extended->entries(), &original->entries());
  EXPECT_EQ(extended->entry_count, 5u);
  EXPECT_EQ(extended->entries().at("abc0"),
            (std::vector<std::string>{"A", "B", "C", "E"}));
  EXPECT_TRUE(extended->LookupPrefix("abc").empty());
  manager.SetSources({});
  EXPECT_EQ(subset->LookupPrefix("abc"),
            (std::vector<std::string>{"B", "A", "D"}));
  EXPECT_EQ(original->entries().at("abc0"),
            (std::vector<std::string>{"A", "B", "C"}));
}

TEST_F(ExternalDictionaryManagerTest, RejectedPairsDoNotForceCopiesOrGrants) {
  const auto a = File("full-row.tsv");
  const auto b = File("subset-and-overflow.tsv");
  std::string contents;
  for (int i = 0; i < 64; ++i) {
    contents += "abc0\tV" + std::to_string(i) + "\n";
  }
  Write(a, contents);
  Write(b, "abc0\tRejected\nabc0\tV63\nabc0\tV0\n");
  ExternalDictionaryManager manager(std::chrono::seconds(1), false);
  manager.SetPath(a);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto full = manager.GetSnapshot();
  manager.SetSources({{a, false}, {b, true}});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  const auto subset = manager.GetSnapshot();
  EXPECT_EQ(&subset->entries(), &full->entries());
  EXPECT_EQ(subset->LookupPrefix("abc"),
            (std::vector<std::string>{"V63", "V0"}));

  // After removing the earlier source, its limit must no longer apply.
  manager.SetSources({{b, true}});
  EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("abc"),
            (std::vector<std::string>{"Rejected", "V63", "V0"}));
  EXPECT_EQ(subset->LookupPrefix("abc"),
            (std::vector<std::string>{"V63", "V0"}));
}

TEST_F(ExternalDictionaryManagerTest, RepublishedExactSourceRetiresOnlyOnce) {
  const auto path = File("reuse.tsv");
  Write(path, "abc0\t候補\nabc0\t候補\n");
  ExternalDictionaryManager manager(std::chrono::seconds(1), false);
  manager.SetPath(path);
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  auto exact = manager.GetSnapshot();
  ASSERT_EQ(exact->entry_count, 1);
  const std::weak_ptr<const ExternalDictionaryManager::Snapshot> held(exact);
  for (int i = 0; i < 3; ++i) {
    manager.SetSources({{path, true}});
    EXPECT_EQ(manager.GetSnapshot()->LookupPrefix("abc"),
              std::vector<std::string>{"候補"});
    EXPECT_TRUE(exact->LookupPrefix("abc").empty());
    manager.SetPath(path);
    EXPECT_EQ(manager.GetSnapshot(), exact);
  }
  manager.SetSources({});
  EXPECT_TRUE(manager.GetSnapshot()->entries().empty());
  EXPECT_EQ(exact->entries().at("abc0"), std::vector<std::string>{"候補"});
  exact.reset();
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  EXPECT_TRUE(held.expired());
}

TEST_F(ExternalDictionaryManagerTest, RetiredSnapshotReclaimedAfterDisable) {
  const std::string path = File("retired_disabled.tsv");
  Write(path, "abc0\tA\n");
  ExternalDictionaryManager manager(std::chrono::milliseconds(10));
  manager.SetSources({{path, true}});
  ASSERT_TRUE(manager.PollOnceForTesting().ok());
  auto old = manager.GetSnapshot();
  ASSERT_EQ(old->LookupPrefix("abc"), std::vector<std::string>{"A"});
  const std::weak_ptr<const ExternalDictionaryManager::Snapshot> observer(old);
  manager.SetSources({});
  EXPECT_TRUE(manager.GetSnapshot()->entries().empty());
  EXPECT_EQ(old->LookupPrefix("abc"), std::vector<std::string>{"A"});
  old.reset();
  // No manual poll or further publication: the worker must reclaim even
  // after the final source is removed. A generous deadline avoids relying on
  // exact scheduling or on the timing of a single sleep.
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::seconds(5);
  while (!observer.expired() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_TRUE(observer.expired());
  EXPECT_TRUE(manager.GetSnapshot()->entries().empty());
}

}  // namespace
}  // namespace mozc::dictionary

// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "dictionary/english_dictionary_file.h"

#include <cstddef>
#include <string>
#include <string_view>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__linux__) && !defined(__ANDROID__)
#include <filesystem>
#include <system_error>
#endif

#include "base/file/temp_dir.h"
#include "base/file_util.h"
#include "dictionary/local_lexicon_file.h"
#include "protocol/config.pb.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc::dictionary {
namespace {

using Problem = EnglishDictionaryFile::Problem;
using Entry = config::Config::EnglishInputException;

constexpr char kHeader[] = "input\tpreferred\tmode\tenabled\n";
constexpr char kTsv[] =
    "input\tpreferred\tmode\tenabled\n"
    "code\tVisual Studio\tcandidate\ttrue\n"
    "delta\tDelta\tauto\tfalse\n";
constexpr char kJson[] = R"json({
    "rules": [
        {
            "enabled": true,
            "input": "code",
            "mode": "candidate",
            "preferred": "Visual Studio"
        },
        {"mode":"auto", "preferred":"Delta", "input":"delta", "enabled":false}
    ],
    "schema_version": 1
})json";

TEST(EnglishDictionaryFileTest, ExportedFormatsProduceTheSameRulesInFileOrder) {
  auto tsv = ParseEnglishDictionaryFile(kTsv, false);
  auto json = ParseEnglishDictionaryFile(kJson, true);
  ASSERT_EQ(tsv.problem, Problem::kNone);
  ASSERT_EQ(json.problem, Problem::kNone);
  ASSERT_EQ(tsv.entries.size(), 2);
  ASSERT_EQ(json.entries.size(), 2);
  for (size_t i = 0; i < tsv.entries.size(); ++i) {
    EXPECT_EQ(tsv.entries[i].SerializeAsString(),
              json.entries[i].SerializeAsString());
    EXPECT_FALSE(json.entries[i].has_system_preset_id());
  }
  EXPECT_TRUE(tsv.entries[0].enabled());
  EXPECT_EQ(tsv.entries[0].behavior(), Entry::CANDIDATE_ONLY);
  EXPECT_EQ(tsv.entries[0].preferred(), "Visual Studio");
  EXPECT_FALSE(tsv.entries[1].enabled());
  EXPECT_EQ(tsv.entries[1].behavior(), Entry::AUTO_ASCII);
  EXPECT_EQ(tsv.entries[1].input(), "delta");
}

TEST(EnglishDictionaryFileTest, BomCrLfEmptyLinesAndNoFinalNewline) {
  auto file = ParseEnglishDictionaryFile(
      "\xef\xbb\xbfinput\tpreferred\tmode\tenabled\r\n\r\n"
      "code\tVisual Studio\tcandidate\ttrue",
      false);
  ASSERT_EQ(file.problem, Problem::kNone);
  ASSERT_EQ(file.entries.size(), 1);
  EXPECT_EQ(file.entries.front().preferred(), "Visual Studio");
}

TEST(EnglishDictionaryFileTest, EscapedPrintableJsonAndBom) {
  auto file = ParseEnglishDictionaryFile(
      "\xef\xbb\xbf"
      R"json({"schema_version":1,"rules":[{"input":"\u0061b",
        "pr\u0065ferred":"A\\B\"C\/\u002b","mode":"auto","enabled":true}]})json",
      true);
  ASSERT_EQ(file.problem, Problem::kNone);
  ASSERT_EQ(file.entries.size(), 1);
  EXPECT_EQ(file.entries.front().input(), "ab");
  EXPECT_EQ(file.entries.front().preferred(), "A\\B\"C/+");
}

TEST(EnglishDictionaryFileTest, TsvFailsAtomicallyWithPhysicalLine) {
  for (const auto* row :
       {"a\tx\tauto\ttrue", "AB\tx\tauto\ttrue", "ab\t x\tauto\ttrue",
        "ab\tx \tauto\ttrue", "ab\t\tauto\ttrue", "ab\tx\tAUTO\ttrue",
        "ab\tx\tauto\tFalse", "ab\tx\tauto\ttrue\t", "ab\tx\tauto",
        "ab\t日本語\tauto\ttrue", "ab\t\177\tauto\ttrue",
        "ab\tx\tauto\ttrue\r\r"}) {
    auto file =
        ParseEnglishDictionaryFile(std::string(kTsv) + "\n" + row, false);
    EXPECT_NE(file.problem, Problem::kNone);
    EXPECT_EQ(file.line, 5);
    EXPECT_TRUE(file.entries.empty());
  }
  EXPECT_EQ(ParseEnglishDictionaryFile("a\tb\tc\td\n", false).problem,
            Problem::kFormat);
}

TEST(EnglishDictionaryFileTest, BadUtf8OrEmbeddedNull) {
  for (const bool json : {true, false}) {
    for (const auto* invalid : {"\x80", "\xc0\x80", "\xed\xa0\x80", "\xf5"}) {
      auto file =
          ParseEnglishDictionaryFile(std::string("ok\n") + invalid, json);
      EXPECT_EQ(file.problem, Problem::kEncoding);
      EXPECT_EQ(file.line, 2);
    }
    auto file = ParseEnglishDictionaryFile(
        std::string(json ? kJson : kTsv) + '\0', json);
    EXPECT_NE(file.problem, Problem::kNone);
    EXPECT_TRUE(file.entries.empty());
  }
}

TEST(EnglishDictionaryFileTest, EmptyAndAmbiguousSourcesAreNeverPublished) {
  EXPECT_EQ(ParseEnglishDictionaryFile("", false).problem, Problem::kEmpty);
  EXPECT_EQ(ParseEnglishDictionaryFile(kHeader, false).problem,
            Problem::kEmpty);
  EXPECT_EQ(
      ParseEnglishDictionaryFile(R"({"schema_version":1,"rules":[]})", true)
          .problem,
      Problem::kEmpty);
  auto tsv = ParseEnglishDictionaryFile(
      std::string(kTsv) + "code\tCode\tauto\tfalse", false);
  EXPECT_EQ(tsv.problem, Problem::kDuplicate);
  EXPECT_EQ(tsv.line, 4);
  EXPECT_TRUE(tsv.entries.empty());
  auto json = ParseEnglishDictionaryFile(R"({
    "rules":[
      {"input":"ab","preferred":"AB","mode":"auto","enabled":false},
      {"input":"a\u0062","preferred":"AB","mode":"auto","enabled":true}
    ],"schema_version":1})",
                                         true);
  EXPECT_EQ(json.problem, Problem::kDuplicate);
  EXPECT_EQ(json.line, 4);
  EXPECT_TRUE(json.entries.empty());
}

TEST(EnglishDictionaryFileTest, RejectsUnexpectedJsonTypesFieldsAndEscapes) {
  for (
      const auto* bad :
      {R"({"schema_version":2,"rules":[]})",
       R"({"schema_version":"1","rules":[]})",
       R"({"schema_version":1,"schema_version":1})",
       R"({"rules":[],"rules":[]})", R"({"schema_version":1,"rules":{}})",
       R"({"schema_version":1,"rules":[null]})",
       R"({"schema_version":1,"rules":[{"input":"ab","preferred":"AB","mode":"auto","enabled":"true"}]})",
       R"({"schema_version":1,"rules":[{"input":"ab","preferred":"AB","mode":"auto","enabled":1}]})",
       R"({"schema_version":1,"rules":[{"input":"ab","input":"cd","mode":"auto","enabled":true}]})",
       R"({"schema_version":1,"rules":[{"input":"ab","preferred":"AB","mode":"auto","enabled":true,"system_preset_id":"evil"}]})",
       R"({"schema_version":1,"rules":[{"input":"ab","preferred":"\u0000","mode":"auto","enabled":true}]})",
       R"({"schema_version":1,"rules":[{"input":"ab","preferred":"\uD800","mode":"auto","enabled":true}]})",
       R"({"schema_version":1,"rules":[{"input":"ab","preferred":"\n","mode":"auto","enabled":true}]})",
       R"({"schema_version":1,"rules":[{"input":"ab","preferred":"\ud","mode":"auto","enabled":true}]})",
       R"({"schema_version":1,"rules":[{"input":"ab","preferred":"A","mode":"auto","enabled":true},]})"}) {
    auto file = ParseEnglishDictionaryFile(bad, true);
    EXPECT_NE(file.problem, Problem::kNone);
    EXPECT_NE(file.problem, Problem::kEmpty);
    EXPECT_TRUE(file.entries.empty());
  }
  EXPECT_EQ(ParseEnglishDictionaryFile(std::string(kJson) + "x", true).problem,
            Problem::kFormat);
  EXPECT_EQ(ParseEnglishDictionaryFile(std::string(65536, '['), true).problem,
            Problem::kFormat);
}

TEST(EnglishDictionaryFileTest, TruncatedJsonNeverReturnsAPartialBatch) {
  for (size_t i = 0; i < sizeof(kJson) - 1; ++i) {
    auto file = ParseEnglishDictionaryFile(std::string_view(kJson, i), true);
    EXPECT_NE(file.problem, Problem::kNone);
    EXPECT_TRUE(file.entries.empty());
  }
}

TEST(EnglishDictionaryFileTest, ExactStringAndByteLimits) {
  for (size_t input : {64, 65}) {
    for (size_t preferred : {128, 129}) {
      const auto key = std::string(input, 'a');
      const auto value = std::string(preferred, 'b');
      const auto expected =
          input == 64 && preferred == 128 ? Problem::kNone : Problem::kInvalid;
      EXPECT_EQ(ParseEnglishDictionaryFile(
                    kHeader + key + "\t" + value + "\tauto\ttrue", false)
                    .problem,
                expected);
      EXPECT_EQ(ParseEnglishDictionaryFile(
                    R"({"schema_version":1,"rules":[{"input":")" + key +
                        R"(","preferred":")" + value +
                        R"(","mode":"auto","enabled":true}]})",
                    true)
                    .problem,
                expected);
    }
  }
  for (const bool json : {true, false}) {
    std::string bytes = json ? kJson : kTsv;
    bytes.resize(kMaxEnglishFileBytes, '\n');
    EXPECT_EQ(ParseEnglishDictionaryFile(bytes, json).problem, Problem::kNone);
    bytes.push_back('\n');
    EXPECT_EQ(ParseEnglishDictionaryFile(bytes, json).problem, Problem::kLimit);
  }
}

TEST(EnglishDictionaryFileTest, ExactRowLimitCountsDisabledRowsToo) {
  std::string tsv = kHeader;
  std::string json = R"({"schema_version":1,"rules":[)";
  for (size_t i = 0; i <= kMaxEnglishFileEntries; ++i) {
    if (i == kMaxEnglishFileEntries) {
      EXPECT_EQ(ParseEnglishDictionaryFile(tsv, false).entries.size(), i);
      EXPECT_EQ(ParseEnglishDictionaryFile(json + "]}", true).entries.size(),
                i);
    }
    std::string key = "aaa";
    size_t number = i;
    for (char& ch : key) {
      ch += number % 26;
      number /= 26;
    }
    tsv += key + "\tx\tauto\tfalse\n";
    if (i) json += ",";
    json += R"({"input":")" + key +
            R"(","preferred":"x","mode":"auto","enabled":false})";
  }
  auto a = ParseEnglishDictionaryFile(tsv, false);
  auto b = ParseEnglishDictionaryFile(json + "]}", true);
  EXPECT_EQ(a.problem, Problem::kLimit);
  EXPECT_EQ(b.problem, Problem::kLimit);
  EXPECT_TRUE(a.entries.empty());
  EXPECT_TRUE(b.entries.empty());
}

TEST(EnglishDictionaryFileTest, RejectsRelativeRemoteAndMalformedPaths) {
  for (const auto* path :
       {"a.tsv", "file://remote/a.tsv", "//remote/a.json", "\\\\remote\\a.tsv",
        "../a.tsv", "/../a.tsv", "/tmp/bad\nfile.tsv", "/tmp/\xff.tsv"}) {
    EXPECT_EQ(ReadEnglishDictionaryFile(path).problem, Problem::kFile);
  }
  EXPECT_EQ(ReadEnglishDictionaryFile("x.csv").problem, Problem::kFormat);
  EXPECT_EQ(ReadEnglishDictionaryFile(std::string(4097, 'x')).problem,
            Problem::kFile);
}

#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__ANDROID__))
TEST(EnglishDictionaryFileTest, ReadsWithoutChangingTheOriginalAndChecksStamp) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "spell.JsOn");
  ASSERT_TRUE(FileUtil::SetContents(path, kJson).ok());
#ifdef _WIN32
  HANDLE token = nullptr;
  ASSERT_TRUE(::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token));
  TOKEN_ELEVATION elevation{};
  DWORD length = 0;
  const BOOL ok = ::GetTokenInformation(token, TokenElevation, &elevation,
                                        sizeof(elevation), &length);
  ::CloseHandle(token);
  ASSERT_TRUE(ok);
  ASSERT_EQ(length, sizeof(elevation));
  const bool elevated = elevation.TokenIsElevated != 0;
#else
  const bool elevated = ::geteuid() == 0;
  ASSERT_EQ(::chmod(path.c_str(), 0600), 0);
#endif
  const auto file = ReadEnglishDictionaryFile(path);
  if (elevated) {
    EXPECT_EQ(file.problem, Problem::kFile);
    EXPECT_TRUE(file.bytes.empty());
    return;
  }
  ASSERT_EQ(file.problem, Problem::kNone);
  EXPECT_EQ(file.bytes, kJson);
  EXPECT_TRUE(file.complete);
  EXPECT_FALSE(file.unchanged);
  auto again = ReadEnglishDictionaryFile(path, &file.stamp);
  EXPECT_TRUE(again.unchanged);
  EXPECT_FALSE(again.complete);
  EXPECT_EQ(again.problem, Problem::kNone);
  EXPECT_TRUE(again.bytes.empty());
  EXPECT_TRUE(again.entries.empty());
  auto probe =
      ReadDictionaryFile(path, nullptr, DictionaryFileUse::kEnglishProbe);
  EXPECT_EQ(probe.state, LocalLexiconFile::kUnchanged);
  EXPECT_EQ(probe.stamp, file.stamp);
  EXPECT_TRUE(probe.bytes.empty());
  ASSERT_TRUE(FileUtil::SetContents(path, "{").ok());
  auto changed = ReadEnglishDictionaryFile(path, &file.stamp);
  EXPECT_EQ(changed.problem, Problem::kFormat);
  EXPECT_FALSE(changed.unchanged);
  EXPECT_TRUE(changed.bytes.empty());
  ASSERT_TRUE(
      FileUtil::SetContents(path, std::string(kMaxEnglishFileBytes + 1, 'a'))
          .ok());
  auto large = ReadEnglishDictionaryFile(path);
  EXPECT_EQ(large.problem, Problem::kLimit);
  EXPECT_TRUE(large.bytes.empty());
  ASSERT_TRUE(FileUtil::UnlinkIfExists(path).ok());
  EXPECT_EQ(ReadEnglishDictionaryFile(path).problem, Problem::kFile);
}
#endif

#if defined(__linux__) && !defined(__ANDROID__)
// Linux supports user and candidate dictionary links separately. All intents
// enforce the same ownership policy, but English keeps its smaller byte limit.
TEST(EnglishDictionaryFileTest, LinuxReadersShareTrustChecksNotByteLimits) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "sizes.tsv");
  const std::string data(kMaxEnglishFileBytes + 1, 'x');
  ASSERT_TRUE(FileUtil::SetContents(path, data).ok());
  ASSERT_EQ(::chmod(path.c_str(), 0600), 0);
  for (const auto use : {DictionaryFileUse::kLink, DictionaryFileUse::kImport,
                         DictionaryFileUse::kCandidate,
                         DictionaryFileUse::kCandidateProbe,
                         DictionaryFileUse::kEnglish,
                         DictionaryFileUse::kEnglishProbe}) {
    SCOPED_TRACE(static_cast<int>(use));
    const auto read = ReadDictionaryFile(path, nullptr, use);
    if (::geteuid() == 0) {
      EXPECT_EQ(read.state, LocalLexiconFile::kRevoked);
    } else if (use == DictionaryFileUse::kEnglish ||
               use == DictionaryFileUse::kEnglishProbe) {
      EXPECT_EQ(read.state, LocalLexiconFile::kTooLarge);
    } else if (use == DictionaryFileUse::kCandidateProbe) {
      EXPECT_EQ(read.state, LocalLexiconFile::kUnchanged);
    } else {
      EXPECT_EQ(read.state, LocalLexiconFile::kRead);
      EXPECT_EQ(read.bytes, data);
    }
    if (read.state != LocalLexiconFile::kRead) EXPECT_TRUE(read.bytes.empty());
    ASSERT_EQ(::chmod(path.c_str(), 0666), 0);
    const auto rejected = ReadDictionaryFile(path, &read.stamp, use);
    EXPECT_EQ(rejected.state, LocalLexiconFile::kRevoked);
    EXPECT_TRUE(rejected.bytes.empty());
    ASSERT_EQ(::chmod(path.c_str(), 0600), 0);
  }
}

TEST(EnglishDictionaryFileTest, ReplacementWithSameSizeAndMtimeIsReadAgain) {
  namespace fs = std::filesystem;
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "current.tsv");
  const auto next = FileUtil::JoinPath(dir.path(), "replacement.tsv");
  ASSERT_TRUE(FileUtil::SetContents(path, kTsv).ok());
  ASSERT_EQ(::chmod(path.c_str(), 0600), 0);
  const auto old = ReadEnglishDictionaryFile(path);
  if (::geteuid() == 0) {
    EXPECT_EQ(old.problem, Problem::kFile);
    return;
  }
  ASSERT_EQ(old.problem, Problem::kNone);
  std::string replacement = kTsv;
  replacement.replace(replacement.find("Delta"), 5, "Omega");
  ASSERT_TRUE(FileUtil::SetContents(next, replacement).ok());
  ASSERT_EQ(::chmod(next.c_str(), 0600), 0);
  std::error_code error;
  const auto mtime = fs::last_write_time(path, error);
  ASSERT_FALSE(error);
  fs::last_write_time(next, mtime, error);
  ASSERT_FALSE(error);
  ASSERT_TRUE(FileUtil::AtomicRename(next, path).ok());
  const auto changed = ReadEnglishDictionaryFile(path, &old.stamp);
  ASSERT_EQ(changed.problem, Problem::kNone);
  EXPECT_EQ(changed.stamp[0], old.stamp[0]);  // size
  EXPECT_EQ(changed.stamp[3], old.stamp[3]);  // mtime seconds
  EXPECT_EQ(changed.stamp[4], old.stamp[4]);  // mtime nanoseconds
  EXPECT_NE(changed.stamp[2], old.stamp[2]);  // inode
  EXPECT_FALSE(changed.unchanged);
  EXPECT_EQ(changed.bytes, replacement);
}
#endif

#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
TEST(EnglishDictionaryFileTest, RefusesAliasesFifosAndWritableFiles) {
  TempDirectory dir = testing::MakeTempDirectoryOrDie();
  const auto path = FileUtil::JoinPath(dir.path(), "spell.tsv");
  const auto alias = FileUtil::JoinPath(dir.path(), "alias.tsv");
  ASSERT_TRUE(FileUtil::SetContents(path, kTsv).ok());
  ASSERT_EQ(::symlink(path.c_str(), alias.c_str()), 0);
  EXPECT_EQ(ReadEnglishDictionaryFile(alias).problem, Problem::kFile);
  ASSERT_EQ(::unlink(alias.c_str()), 0);
  ASSERT_EQ(::link(path.c_str(), alias.c_str()), 0);
  EXPECT_EQ(ReadEnglishDictionaryFile(path).problem, Problem::kFile);
  ASSERT_EQ(::unlink(alias.c_str()), 0);
  ASSERT_EQ(::mkfifo(alias.c_str(), 0600), 0);
  EXPECT_EQ(ReadEnglishDictionaryFile(alias).problem, Problem::kFile);
  ASSERT_EQ(::unlink(alias.c_str()), 0);
  ASSERT_EQ(::chmod(path.c_str(), 0666), 0);
  EXPECT_EQ(ReadEnglishDictionaryFile(path).problem, Problem::kFile);
}
#endif

}  // namespace
}  // namespace mozc::dictionary

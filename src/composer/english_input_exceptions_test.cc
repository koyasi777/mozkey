#include "composer/english_input_exceptions.h"

#include <memory>
#include <string>
#include <utility>

#include "protocol/config.pb.h"
#include "testing/gunit.h"

namespace mozc::composer {
namespace {
using Entry = config::Config::EnglishInputException;

TEST(EnglishInputExceptionsTest, NoAutomaticBuiltInWords) {
  config::Config cfg;
  cfg.set_enable_english_input_exceptions(true);
  EXPECT_EQ(EnglishInputExceptions::Find(cfg, "github"), nullptr);
  EXPECT_EQ(EnglishInputExceptions::Find(cfg, "google"), nullptr);
}

TEST(EnglishInputExceptionsTest, ExactCaseSensitiveAndDisabled) {
  config::Config cfg;
  auto* e = cfg.add_english_input_exceptions();
  e->set_input("github");
  e->set_preferred("GitHub");
  EXPECT_EQ(EnglishInputExceptions::Find(cfg, "github"), nullptr);
  cfg.set_enable_english_input_exceptions(true);
  ASSERT_NE(EnglishInputExceptions::Find(cfg, "github"), nullptr);
  EXPECT_EQ(EnglishInputExceptions::Find(cfg, "github")->preferred(), "GitHub");
  EXPECT_EQ(EnglishInputExceptions::Find(cfg, "GitHub"), nullptr);
  EXPECT_EQ(EnglishInputExceptions::Find(cfg, "githubno"), nullptr);
  e->set_enabled(false);
  EXPECT_EQ(EnglishInputExceptions::Find(cfg, "github"), nullptr);
}

TEST(EnglishInputExceptionsTest, RulesPersistInConfigProto) {
  config::Config cfg;
  cfg.set_enable_english_input_exceptions(true);
  auto* entry = cfg.add_english_input_exceptions();
  entry->set_input("postgresql");
  entry->set_preferred("PostgreSQL");
  entry->set_behavior(Entry::CANDIDATE_ONLY);
  const std::string serialized = cfg.SerializeAsString();
  config::Config restored;
  ASSERT_TRUE(restored.ParseFromString(serialized));
  const Entry* found = EnglishInputExceptions::Find(restored, "postgresql");
  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->preferred(), "PostgreSQL");
  EXPECT_EQ(found->behavior(), Entry::CANDIDATE_ONLY);
}

TEST(EnglishInputExceptionsTest, ValidateAndRejectDuplicates) {
  EXPECT_TRUE(EnglishInputExceptions::IsValidInput("go"));
  EXPECT_FALSE(EnglishInputExceptions::IsValidInput("GitHub"));
  EXPECT_FALSE(EnglishInputExceptions::IsValidInput("g+"));
  EXPECT_FALSE(EnglishInputExceptions::IsValidInput("a"));
  EXPECT_TRUE(EnglishInputExceptions::IsValidPreferred("GPT-6"));
  EXPECT_FALSE(EnglishInputExceptions::IsValidPreferred("Line\nBreak"));
  config::Config cfg;
  cfg.set_enable_english_input_exceptions(true);
  auto* a=cfg.add_english_input_exceptions();
  a->set_input("github");
  a->set_preferred("GitHub");
  auto* b=cfg.add_english_input_exceptions();
  b->set_input("github");
  b->set_preferred("NotGitHub");
  EXPECT_EQ(EnglishInputExceptions::Find(cfg, "github"), nullptr);
}

TEST(EnglishInputExceptionsTest, PreferredAllowsOnlyInternalAsciiSpaces) {
  using Rules = EnglishInputExceptions;
  EXPECT_TRUE(Rules::IsValidPreferred("Visual Studio"));
  EXPECT_TRUE(Rules::IsValidPreferred("A  B"));
  EXPECT_TRUE(Rules::IsValidPreferred("C++"));
  EXPECT_TRUE(Rules::IsValidPreferred("A"));
  EXPECT_TRUE(Rules::IsValidPreferred(std::string(126, 'A') + " B"));
  EXPECT_FALSE(Rules::IsValidPreferred(std::string(127, 'A') + " B"));
  EXPECT_FALSE(Rules::IsValidPreferred(""));
  EXPECT_FALSE(Rules::IsValidPreferred(" "));
  EXPECT_FALSE(Rules::IsValidPreferred("   "));
  EXPECT_FALSE(Rules::IsValidPreferred(" A"));
  EXPECT_FALSE(Rules::IsValidPreferred("A "));
  EXPECT_FALSE(Rules::IsValidPreferred("A\xE3\x80\x80" "B"));
  for (int byte = 0; byte <= 0xff; ++byte) {
    const std::string value = std::string("A") + static_cast<char>(byte) + "B";
    EXPECT_EQ(Rules::IsValidPreferred(value), byte >= 0x20 && byte <= 0x7e)
        << byte;
  }
  EXPECT_FALSE(Rules::IsValidInput("visual studio"));
}

TEST(EnglishInputExceptionsTest, MultiwordSurfacesPersistAndMatchExactly) {
  using Rules = EnglishInputExceptions;
  for (const auto mode : {Entry::AUTO_ASCII, Entry::CANDIDATE_ONLY}) {
    config::Config cfg;
    cfg.set_enable_english_input_exceptions(true);
    auto* rule = cfg.add_english_input_exceptions();
    rule->set_input("visualstudio");
    rule->set_preferred("Visual Studio");
    rule->set_behavior(mode);
    config::Config restored;
    ASSERT_TRUE(restored.ParseFromString(cfg.SerializeAsString()));
    const Rules::Index index(restored);
    const auto* found = Rules::Find(restored, "visualstudio");
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(found->preferred(), "Visual Studio");
    EXPECT_EQ(found->behavior(), mode);
    EXPECT_EQ(index.Find("visualstudio"), found);
    EXPECT_EQ(Rules::Find(restored, "visual studio"), nullptr);
    EXPECT_EQ(index.Find("visual studio"), nullptr);
    EXPECT_EQ(Rules::Find(restored, "visualstudiono"), nullptr);
    EXPECT_EQ(index.Find("visualstudiono"), nullptr);
  }
}

TEST(EnglishInputExceptionsTest, IndexedLookupPreservesFailClosedSemantics) {
  config::Config cfg;
  cfg.set_enable_english_input_exceptions(true);
  auto* first = cfg.add_english_input_exceptions();
  first->set_input("github");
  first->set_preferred("GitHub");
  auto* disabled = cfg.add_english_input_exceptions();
  disabled->set_input("docker");
  disabled->set_preferred("Docker");
  disabled->set_enabled(false);
  auto* invalid = cfg.add_english_input_exceptions();
  invalid->set_input("gitlab");
  invalid->set_preferred("not\tallowed");
  auto* duplicate = cfg.add_english_input_exceptions();
  duplicate->set_input("github");
  duplicate->set_preferred("Other");
  duplicate->set_enabled(false);
  const EnglishInputExceptions::Index index(cfg);
  EXPECT_EQ(index.Find("github"), nullptr);  // Even disabled duplicates.
  EXPECT_EQ(index.Find("docker"), nullptr);
  EXPECT_EQ(index.Find("gitlab"), nullptr);
  EXPECT_EQ(index.Find("GitHub"), nullptr);
  EXPECT_EQ(index.Find("githubno"), nullptr);
  EXPECT_EQ(index.Find("sushi"), nullptr);  // Never infer English.
  EXPECT_EQ(index.Find("github"), EnglishInputExceptions::Find(cfg, "github"));
}

TEST(EnglishInputExceptionsTest, ProperSuffixesRetainConfigOrder) {
  config::Config cfg;
  cfg.set_enable_english_input_exceptions(true);
  const auto add = [&](const char* input, const char* preferred,
                       Entry::Behavior behavior, bool enabled) {
    auto* entry = cfg.add_english_input_exceptions();
    entry->set_input(input);
    entry->set_preferred(preferred);
    entry->set_behavior(behavior);
    entry->set_enabled(enabled);
  };
  add("bar", "Bar", Entry::AUTO_ASCII, true);
  add("foobar", "Foo Bar", Entry::AUTO_ASCII, true);
  add("ar", "AR", Entry::CANDIDATE_ONLY, true);
  add("obar", "Obar", Entry::AUTO_ASCII, true);
  add("obar", "Other", Entry::AUTO_ASCII, false);
  add("oofoobar", "invalid\tvalue", Entry::AUTO_ASCII, true);
  add("oobar", "Oobar", Entry::AUTO_ASCII, false);
  auto snapshot = std::make_shared<const config::Config>(cfg);
  const EnglishInputExceptions::Index index(snapshot);
  snapshot.reset();  // The owning index retains all returned entries.
  const auto matches = index.FindAutoAsciiSuffixes("xoofoobar");
  ASSERT_EQ(matches.size(), 2);
  EXPECT_EQ(matches[0]->input(), "bar");
  EXPECT_EQ(matches[1]->input(), "foobar");
  EXPECT_EQ(matches[1]->preferred(), "Foo Bar");
  ASSERT_EQ(index.FindAutoAsciiSuffixes("foobar").size(), 1);
  EXPECT_TRUE(index.FindAutoAsciiSuffixes("bar").empty());
  EXPECT_TRUE(index.FindAutoAsciiSuffixes("xfoobaR").empty());
  EXPECT_TRUE(index.FindAutoAsciiSuffixes("xfoob ar").empty());
  cfg.set_enable_english_input_exceptions(false);
  const EnglishInputExceptions::Index disabled(cfg);
  EXPECT_TRUE(disabled.FindAutoAsciiSuffixes("xfoobar").empty());
}

TEST(EnglishInputExceptionsTest, PublishedIndicesPinOnlyTheirOwnSnapshot) {
  config::Config cfg;
  cfg.set_enable_english_input_exceptions(true);
  cfg.add_english_dictionary_sources()->set_path("/example/team.tsv");
  auto* entry = cfg.add_english_input_exceptions();
  entry->set_input("github");
  entry->set_preferred("GitHub");
  auto original = std::make_shared<const config::Config>(cfg);
  std::weak_ptr<const config::Config> weak = original;
  auto index = EnglishInputExceptions::SharedIndex(original);
  ASSERT_EQ(index, EnglishInputExceptions::SharedIndex(original));
  EXPECT_EQ(index->Find("github"),
            EnglishInputExceptions::Find(*original, "github"));
  for (int i = 0; i < 8; ++i) {
    entry->set_enabled(i % 2 == 0);
    auto other = std::make_shared<const config::Config>(cfg);
    auto next = EnglishInputExceptions::SharedIndex(other);
    EXPECT_NE(next, index);
    EXPECT_EQ(next->Find("github") != nullptr, entry->enabled());
    EXPECT_EQ(EnglishInputExceptions::Find(*other, "github") != nullptr,
              entry->enabled());
  }
  original.reset();
  EXPECT_FALSE(weak.expired());
  EXPECT_NE(index->Find("github"), nullptr);
  index.reset();
  EXPECT_TRUE(weak.expired());
}

TEST(EnglishInputExceptionsTest, InternalSnapshotDoesNotCacheMutableCopies) {
  config::Config draft;
  draft.set_enable_english_input_exceptions(true);
  auto* entry = draft.add_english_input_exceptions();
  entry->set_input("github");
  entry->set_preferred("GitHub");
  auto original = std::make_shared<const config::Config>(draft);
  auto index = EnglishInputExceptions::SharedIndex(original);
  ASSERT_EQ(index, EnglishInputExceptions::SharedIndex(original));
  const auto* match = EnglishInputExceptions::Find(*original, "github");
  ASSERT_NE(match, nullptr);
  EXPECT_EQ(index->Find("github"), match);

  ASSERT_NE(EnglishInputExceptions::Find(draft, "github"), nullptr);
  entry->set_preferred("Git Hub");
  ASSERT_NE(EnglishInputExceptions::Find(draft, "github"), nullptr);
  EXPECT_EQ(EnglishInputExceptions::Find(draft, "github")->preferred(),
            "Git Hub");
  draft.add_english_input_exceptions()->set_input("github");
  EXPECT_EQ(EnglishInputExceptions::Find(draft, "github"), nullptr);
  for (int i = 0; i < 8; ++i) {
    auto duplicate = std::make_shared<const config::Config>(draft);
    auto other = EnglishInputExceptions::SharedIndex(duplicate);
    EXPECT_EQ(other->Find("github"), nullptr);
    EXPECT_EQ(EnglishInputExceptions::Find(*duplicate, "github"), nullptr);
  }
  EXPECT_EQ(EnglishInputExceptions::Find(*original, "github"), match);
  EXPECT_EQ(match->preferred(), "GitHub");
}

TEST(EnglishInputExceptionsTest, IndexedLookupHandles4096AndRejects4097) {
  config::Config cfg;
  cfg.set_enable_english_input_exceptions(true);
  std::string first_word;
  std::string last_word;
  for (int i = 0; i < 4096; ++i) {
    // Alphabetic-only unique keys, identical to the supported trigger rules.
    std::string word = "test";
    for (int value = i; value >= 0; value = value / 26 - 1) {
      word.push_back(static_cast<char>('a' + value % 26));
    }
    if (i == 0) first_word = word;
    if (i == 4095) last_word = word;
    auto* entry = cfg.add_english_input_exceptions();
    entry->set_input(word);
    entry->set_preferred("English");
  }
  const EnglishInputExceptions::Index full(cfg);
  ASSERT_NE(full.Find(first_word), nullptr);
  ASSERT_NE(full.Find(last_word), nullptr);
  EXPECT_EQ(full.Find("noentry"), nullptr);
  auto* extra = cfg.add_english_input_exceptions();
  extra->set_input("extra");
  extra->set_preferred("Extra");
  const EnglishInputExceptions::Index oversized(cfg);
  EXPECT_EQ(oversized.Find(first_word), nullptr);
  EXPECT_EQ(oversized.Find(last_word), nullptr);
}
}  // namespace
}  // namespace mozc::composer

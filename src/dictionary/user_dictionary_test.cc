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

#include "dictionary/user_dictionary.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "base/container/tuple.h"
#include "base/file/temp_dir.h"
#include "base/file_util.h"
#include "base/random.h"
#include "base/system_util.h"
#include "base/thread.h"
#include "data_manager/testing/mock_data_manager.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_mock.h"
#include "dictionary/dictionary_test_util.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/ordinary_lexicon.h"
#include "dictionary/pos_matcher.h"
#include "request/options.h"
#include "dictionary/user_dictionary_storage.h"
#include "dictionary/user_dictionary_util.h"
#include "dictionary/user_pos.h"
#include "protocol/user_dictionary_storage.pb.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace dictionary {
namespace {

using ::mozc::dictionary::DictionaryInterface;
using ::testing::_;
using ::testing::AnyNumber;
using ::testing::AnyOf;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Return;
using ::testing::UnorderedElementsAreArray;

constexpr char kUserDictionary0[] =
    "start\tstart\tverb\n"
    "star\tstar\tnoun\n"
    "starting\tstarting\tnoun\n"
    "stamp\tstamp\tnoun\n"
    "stand\tstand\tverb\n"
    "smile\tsmile\tverb\n"
    "smog\tsmog\tnoun\n"
    // invalid characters "あ\x81\x84う" in reading. "い" is "E3 81 84".
    "あ\x81\x84う\tvalue\tnoun\n"

    // This is also a valid entry. Key can contain any valid characters.
    "水雲\tvalue\tnoun\n"

    // Empty key
    "\tvalue\tnoun\n"
    // Empty value
    "start\t\tnoun\n"
    // Invalid POS
    "star\tvalue\tpos\n"
    // Empty POS
    "star\tvalue\t\n"
    // Duplicate entry
    "start\tstart\tverb\n"
    // The following are for tests for LookupComment
    // No comment
    "comment_key1\tcomment_value1\tnoun\n"
    // Has comment
    "comment_key2\tcomment_value2\tnoun\tcomment\n"
    // Different POS
    "comment_key3\tcomment_value3\tnoun\tcomment1\n"
    "comment_key3\tcomment_value3\tverb\tcomment2\n"
    // White spaces comment
    "comment_key4\tcomment_value4\tverb\t     \n";

constexpr char kUserDictionary1[] = "end\tend\tverb\n";

void PushBackToken(absl::string_view key, absl::string_view value, uint16_t id,
                   std::vector<UserPos::Token>* tokens) {
  tokens->push_back(UserPos::Token{
      .key = std::string(key),
      .value = std::string(value),
      .id = id,
  });
}

// This class is a mock class for writing unit tests of a class that
// depends on POS. It accepts only two values for part-of-speech:
// "noun" as words without inflection and "verb" as words with
// inflection.
class UserPosMock : public UserPos {
 public:
  // Given a verb, this method expands it to three different forms,
  // i.e. base form (the word itself), "-ed" form and "-ing" form. For
  // example, if the given word is "play", the method returns "play",
  // "played" and "playing". When a noun is passed, it returns only
  // base form. The method set lid and rid of the word as following:
  //
  //  POS              | lid | rid
  // ------------------+-----+-----
  //  noun             | 100 | 100
  //  verb (base form) | 200 | 200
  //  verb (-ed form)  | 210 | 210
  //  verb (-ing form) | 220 | 220
  std::vector<UserPos::Token> GetTokens(
      absl::string_view key, absl::string_view value,
      user_dictionary::UserDictionary::PosType pos_type,
      absl::string_view locale) const override {
    std::vector<UserPos::Token> tokens;
    if (key.empty() || value.empty()) {
      return tokens;
    }

    if (pos_type == kNoun) {
      PushBackToken(key, value, 100, &tokens);
    } else if (pos_type == kVerb) {
      PushBackToken(key, value, 200, &tokens);
      PushBackToken(absl::StrCat(key, "ed"), absl::StrCat(value, "ed"), 210,
                    &tokens);
      PushBackToken(absl::StrCat(key, "ing"), absl::StrCat(value, "ing"), 220,
                    &tokens);
    }

    return tokens;
  }

  std::vector<std::string> GetPosList() const override { return {"名詞"}; }
  int GetPosListDefaultIndex() const override { return 0; }

  std::optional<uint16_t> GetPosIds(absl::string_view pos) const override {
    return std::nullopt;
  }

  static constexpr user_dictionary::UserDictionary::PosType kNoun =
      user_dictionary::UserDictionary::NOUN;
  static constexpr user_dictionary::UserDictionary::PosType kVerb =
      user_dictionary::UserDictionary::WA_GROUP1_VERB;
};

class UserDictionaryTest : public testing::TestWithTempUserProfile {
 protected:
  // Workaround for the constructor of UserDictionary being protected.
  // Creates a user dictionary with mock pos data.
  std::unique_ptr<UserDictionary> CreateDictionaryWithMockPos() {
    return std::make_unique<UserDictionary>(
        std::make_unique<UserPosMock>(),
        dictionary::PosMatcher(mock_data_manager_.GetPosMatcherData()));
  }

  // Creates a user dictionary with actual pos data.
  std::unique_ptr<UserDictionary> CreateDictionary() {
    return std::make_unique<UserDictionary>(
        make_unique_from_tuples<UserPos>(mock_data_manager_.GetUserPosData()),
        dictionary::PosMatcher(mock_data_manager_.GetPosMatcherData()));
  }

  std::unique_ptr<UserDictionary> CreateDictionaryWithFilename(
      std::string filename) {
    return std::make_unique<UserDictionary>(
        make_unique_from_tuples<UserPos>(mock_data_manager_.GetUserPosData()),
        dictionary::PosMatcher(mock_data_manager_.GetPosMatcherData()),
        std::move(filename));
  }

  struct Entry {
    std::string key;
    std::string value;
    uint16_t lid;
    uint16_t rid;
    bool is_explicit_registration = false;

    bool operator==(const Entry& rhs) const {
      return std::tie(key, value, lid, rid) ==
             std::tie(rhs.key, rhs.value, rhs.lid, rhs.rid);
    }

    template <typename Sink>
    friend void AbslStringify(Sink& sink, const Entry& entry) {
      absl::Format(&sink, "key = %s, value = %s, lid = %d, rid = %d", entry.key,
                   entry.value, entry.lid, entry.rid);
    }
  };

  class EntryCollector : public DictionaryInterface::Callback {
   public:
    ResultType OnToken(absl::string_view,  // key
                       absl::string_view,  // actual_key
                       Token token) override {
      // Collect only user dictionary entries.
      if (token.attributes & Token::USER_DICTIONARY) {
        entries_.push_back(Entry({.key = std::move(token.key),
                                  .value = std::move(token.value),
                                  .lid = static_cast<uint16_t>(token.lid),
                                  .rid = static_cast<uint16_t>(token.rid),
                                  .is_explicit_registration =
                                      token.is_explicit_user_registration}));
      }
      return TRAVERSE_CONTINUE;
    }

    std::vector<Entry>&& entries() && { return std::move(entries_); }

   private:
    std::vector<Entry> entries_;
  };

  std::vector<Entry> LookupPredictive(absl::string_view key,
                                      const UserDictionary& dic) {
    EntryCollector collector;
    dic.LookupPredictive(key, &collector);
    return std::move(collector).entries();
  }

  std::vector<Entry> LookupPrefix(absl::string_view key,
                                  const UserDictionary& dic) {
    EntryCollector collector;
    dic.LookupPrefix(key, &collector);
    return std::move(collector).entries();
  }

  std::vector<Entry> LookupExact(absl::string_view key,
                                 const UserDictionary& dic) {
    EntryCollector collector;
    dic.LookupExact(key, &collector);
    return std::move(collector).entries();
  }

  static void LoadFromString(absl::string_view contents,
                             UserDictionaryStorage* storage) {
    storage->GetProto().Clear();
    UserDictionaryStorage::UserDictionary* dic =
        storage->GetProto().add_dictionaries();
    CHECK(dic);

    for (absl::string_view line : absl::StrSplit(contents, '\n')) {
      if (line.empty() || line[0] == '#') {
        continue;
      }
      std::vector<absl::string_view> fields =
          absl::StrSplit(line, '\t', absl::AllowEmpty());
      EXPECT_GE(fields.size(), 3) << line;
      UserDictionaryStorage::UserDictionaryEntry* entry = dic->add_entries();
      CHECK(entry);
      entry->set_key(fields[0]);
      entry->set_value(fields[1]);
      if (fields[2] == "verb") {
        entry->set_pos(user_dictionary::UserDictionary::WA_GROUP1_VERB);
      } else if (fields[2] == "noun") {
        entry->set_pos(user_dictionary::UserDictionary::NOUN);
      }
      if (fields.size() >= 4 && !fields[3].empty()) {
        entry->set_comment(fields[3]);
      }
    }
  }

  // Helper function to lookup comment string from |dic|.
  std::string LookupComment(const UserDictionary& dic, absl::string_view key,
                            absl::string_view value) {
    std::string comment;
    dic.LookupComment(key, value, &comment);
    return comment;
  }

 private:
  const testing::MockDataManager mock_data_manager_;
};

using PersonalDictionary = user_dictionary::UserDictionary;

void AddPersonalEntry(PersonalDictionary* dictionary, absl::string_view key,
                      absl::string_view value, PersonalDictionary::PosType pos,
                      absl::string_view comment = "") {
  auto* entry = dictionary->add_entries();
  entry->set_key(key);
  entry->set_value(value);
  entry->set_pos(pos);
  entry->set_comment(comment);
}

// Personal ranking must survive unrelated entries and inflections.
void ExpectBridge(const UserDictionary& dic, int cost) {
  CollectTokenCallback cb;
  dic.LookupExact("はし", &cb);
  ASSERT_EQ(cb.tokens().size(), 1);
  const Token& token = cb.tokens().front();
  EXPECT_EQ(token.key, "はし");
  EXPECT_EQ(token.value, "橋");
  EXPECT_EQ(token.cost, cost);
  EXPECT_EQ(token.lid, token.rid);
  EXPECT_EQ(token.attributes, Token::USER_DICTIONARY);
  EXPECT_TRUE(token.is_explicit_user_registration);
}

TEST_F(UserDictionaryTest, Phase16DisabledReservedName) {
  auto dic = CreateDictionary();
  dic->WaitForReloader();
  user_dictionary::UserDictionaryStorage storage;
  auto* words = storage.add_dictionaries();
  words->set_name("非表示候補");
  words->set_disabled(true);
  AddPersonalEntry(words, "はし", "橋", PersonalDictionary::NOUN);
  AddPersonalEntry(words, "はこ", "箱", PersonalDictionary::NOUN);
  words->mutable_entries(1)->set_contextual(true);
  AddPersonalEntry(words, "はし", "箸", PersonalDictionary::SUPPRESSION_WORD);
  ASSERT_TRUE(dic->Load(storage));
  EXPECT_TRUE(dic->IsSuppressedEntry("はし", "箸"));
  EXPECT_FALSE(dic->ContextLexicon());
  CollectTokenCallback cb;
  dic->LookupExact("はし", &cb);
  EXPECT_TRUE(cb.tokens().empty());
  EXPECT_EQ(words->entries_size(), 3);
}

TEST_F(UserDictionaryTest, Phase16PredictiveCostAndLocale) {
  auto dic = CreateDictionary();
  dic->WaitForReloader();
  user_dictionary::UserDictionaryStorage storage;
  auto* words = storage.add_dictionaries();
  AddPersonalEntry(words, "ぬめ", "短語", PersonalDictionary::NO_POS);
  AddPersonalEntry(words, "るせれも", "Sample", PersonalDictionary::NOUN);
  words->mutable_entries(1)->set_locale("en");
  ASSERT_TRUE(dic->Load(storage));
  CollectTokenCallback short_word, foreign;
  dic->LookupPredictive("ぬめ", &short_word);
  dic->LookupExact("るせれも", &foreign);
  ASSERT_EQ(short_word.tokens().size(), 1);
  ASSERT_EQ(foreign.tokens().size(), 1);
  EXPECT_EQ(short_word.tokens().front().cost, 6500);
  EXPECT_EQ(foreign.tokens().front().cost, 10000);
}

TEST_F(UserDictionaryTest, Phase14InternalNoPos) {
  auto dic = CreateDictionary();
  dic->WaitForReloader();
  testing::MockDataManager dm;
  const PosMatcher matcher(dm.GetPosMatcherData());
  int penalty = 6000;
  for (const std::string key : {"ぬ", "ぬめ", "ぬめれ", "ぬめれそ", "ぬめれそぬ"}) {
    user_dictionary::UserDictionaryStorage storage;
    auto* words = storage.add_dictionaries();
    AddPersonalEntry(words, key, "架空語甲", PersonalDictionary::NO_POS);
    AddPersonalEntry(words, key, "架空語乙", PersonalDictionary::NO_POS);
    words->mutable_entries(1)->set_contextual(true);
    ASSERT_TRUE(dic->Load(storage));
    CollectTokenCallback prefer;
    dic->LookupExact(key, &prefer);
    ASSERT_EQ(prefer.tokens().size(), 1);
    EXPECT_EQ(prefer.tokens().front().cost, 2500 + penalty);
    const auto ordinary = dic->ContextLexicon();
    ASSERT_TRUE(ordinary);
    CollectTokenCallback normal;
    ordinary->LookupPrefix(key, ConversionOptions{}, matcher, *dic, 32, &normal);
    ASSERT_EQ(normal.tokens().size(), 1);
    EXPECT_EQ(normal.tokens().front().cost, 5000 + penalty);
    if (penalty) penalty -= 2000;
  }
}

TEST_F(UserDictionaryTest, Phase12SizeDoesNotChangeOneWord) {
  auto dic = CreateDictionary();
  dic->WaitForReloader();
  user_dictionary::UserDictionaryStorage storage;
  auto* words = storage.add_dictionaries();
  AddPersonalEntry(words, "はし", "橋", PersonalDictionary::NOUN);
  for (int size : {1, 148, 10000}) {
    while (words->entries_size() < size)
      AddPersonalEntry(words, absl::StrCat("ほか", words->entries_size()), "別", PersonalDictionary::NOUN);
    ASSERT_TRUE(dic->Load(storage));
    ExpectBridge(*dic, 4000);
  }
}

TEST_F(UserDictionaryTest, Phase12DisableRestoresStoredRows) {
  auto dic = CreateDictionary();
  dic->WaitForReloader();
  user_dictionary::UserDictionaryStorage storage;
  auto* words = storage.add_dictionaries();
  words->set_name("試験辞書");
  AddPersonalEntry(words, "はし", "橋", PersonalDictionary::NOUN);
  AddPersonalEntry(words, "はこ", "箱", PersonalDictionary::NOUN);
  words->mutable_entries(1)->set_contextual(true);
  AddPersonalEntry(words, "はし", "箸", PersonalDictionary::SUPPRESSION_WORD);
  words->set_disabled(true);
  ASSERT_TRUE(dic->Load(storage));
  CollectTokenCallback cb;
  dic->LookupExact("はし", &cb);
  EXPECT_TRUE(cb.tokens().empty());
  EXPECT_FALSE(dic->ContextLexicon());
  EXPECT_FALSE(dic->IsSuppressedEntry("はし", "箸"));
  EXPECT_EQ(words->entries_size(), 3);
  words->clear_disabled();
  ASSERT_TRUE(dic->Load(storage));
  ExpectBridge(*dic, 4000);
  EXPECT_TRUE(dic->ContextLexicon());
  EXPECT_TRUE(dic->IsSuppressedEntry("はし", "箸"));
}

TEST_F(UserDictionaryTest, LexiconLegacyPolicyAndGrammarRestore) {
  using user_dictionary::EntryPolicy;
  PersonalDictionary::Entry entry;
  entry.set_key("わらう");
  entry.set_value("嗤う");
  entry.set_pos(PersonalDictionary::WA_GROUP1_VERB);
  EXPECT_EQ(user_dictionary::PolicyOf(entry), EntryPolicy::kPersonal);
  const auto grammar = entry.pos();
  for (const auto policy : {EntryPolicy::kSuggest, EntryPolicy::kExpand,
                            EntryPolicy::kSuppress, EntryPolicy::kContext,
                            EntryPolicy::kPersonal}) {
    user_dictionary::SetPolicy(policy, user_dictionary::GrammarOf(entry), &entry);
    PersonalDictionary::Entry saved;
    ASSERT_TRUE(saved.ParseFromString(entry.SerializeAsString()));
    EXPECT_EQ(user_dictionary::PolicyOf(saved), policy);
    EXPECT_EQ(user_dictionary::GrammarOf(saved), grammar);
    EXPECT_TRUE(user_dictionary::ValidateEntry(saved).ok());
    EXPECT_EQ(saved.contextual(), policy == EntryPolicy::kContext);
  }
  EXPECT_FALSE(entry.has_contextual());
  EXPECT_FALSE(entry.has_grammatical_pos());
}

TEST_F(UserDictionaryTest, LexiconExportKeepsFourAndFiveColumnMeanings) {
  PersonalDictionary::Entry entry;
  entry.set_key("はし");
  entry.set_value("橋");
  entry.set_pos(PersonalDictionary::NOUN);
  entry.set_comment("記載");
  EXPECT_EQ(UserDictionaryStorage::ExportLine(entry), "はし\t橋\t名詞\t記載\n");
  entry.set_contextual(true);
  EXPECT_EQ(UserDictionaryStorage::ExportLine(entry),
            "はし\t橋\t名詞\t記載\tmozkey:context\n");
}

TEST_F(UserDictionaryTest, LexiconPinDoesNotMutateContextEntry) {
  PersonalDictionary::Entry entry;
  entry.set_key("はし");
  entry.set_value("橋");
  entry.set_pos(PersonalDictionary::NOUN);
  entry.set_contextual(true);
  const auto original = entry.SerializeAsString();
  user_dictionary::SetPolicy(user_dictionary::EntryPolicy::kPin,
                             PersonalDictionary::PLACE_NAME, &entry);
  EXPECT_EQ(entry.SerializeAsString(), original);
}

TEST_F(UserDictionaryTest, LexiconInvalidContextGroupDoesNotHidePersonal) {
  auto dic = CreateDictionary();
  dic->WaitForReloader();
  user_dictionary::UserDictionaryStorage storage;
  auto* words = storage.add_dictionaries();
  AddPersonalEntry(words, "はし", "橋", PersonalDictionary::NOUN);
  AddPersonalEntry(words, "はこ", "箱", PersonalDictionary::WA_GROUP1_VERB);
  words->mutable_entries(1)->set_contextual(true);
  ASSERT_TRUE(dic->Load(storage));
  EXPECT_TRUE(dic->ContextEntriesSkipped());
  EXPECT_FALSE(dic->ContextLexicon());
  ExpectBridge(*dic, 4000);
  words->mutable_entries(1)->set_pos(PersonalDictionary::NOUN);
  ASSERT_TRUE(dic->Load(storage));
  EXPECT_FALSE(dic->ContextEntriesSkipped());
  EXPECT_TRUE(dic->ContextLexicon());
  ExpectBridge(*dic, 4000);
}

TEST_F(UserDictionaryTest, LexiconLegacySpecialPoliciesRejectContradictions) {
  using user_dictionary::EntryPolicy;
  PersonalDictionary::Entry entry;
  entry.set_key("れい");
  entry.set_value("例");
  entry.set_pos(PersonalDictionary::ABBREVIATION);
  EXPECT_EQ(user_dictionary::PolicyOf(entry), EntryPolicy::kExpand);
  entry.set_pos(PersonalDictionary::SUPPRESSION_WORD);
  EXPECT_EQ(user_dictionary::PolicyOf(entry), EntryPolicy::kSuppress);
  entry.set_pos(PersonalDictionary::SUGGESTION_ONLY);
  EXPECT_EQ(user_dictionary::PolicyOf(entry), EntryPolicy::kSuggest);
  EXPECT_EQ(user_dictionary::GrammarOf(entry), PersonalDictionary::NOUN);
  entry.set_contextual(true);
  EXPECT_FALSE(user_dictionary::ValidateEntry(entry).ok());
}

TEST_F(UserDictionaryTest, LexiconContextIsOutsidePersonalCountsAndPrediction) {
  auto dic = CreateDictionary();
  dic->WaitForReloader();
  user_dictionary::UserDictionaryStorage storage;
  auto* words = storage.add_dictionaries();
  AddPersonalEntry(words, "はし", "橋", PersonalDictionary::NOUN);
  AddPersonalEntry(words, "わらう", "嗤う", PersonalDictionary::WA_GROUP1_VERB);
  words->mutable_entries(1)->set_contextual(true);
  AddPersonalEntry(words, "はし", "橋", PersonalDictionary::NOUN);
  words->mutable_entries(2)->set_contextual(true);
  ASSERT_TRUE(dic->Load(storage));
  ASSERT_TRUE(dic->ContextLexicon());
  ExpectBridge(*dic, 4000);
  EXPECT_TRUE(LookupPredictive("わら", *dic).empty());
  CollectTokenCallback cb;
  dic->LookupExact("わらう", &cb);
  EXPECT_TRUE(cb.tokens().empty());
  ASSERT_TRUE(dic->Load(user_dictionary::UserDictionaryStorage{}));
  EXPECT_FALSE(dic->ContextLexicon());
}

TEST_F(UserDictionaryTest, LexiconPersonalPartitionAndFirstComment) {
  auto dic = CreateDictionary();
  dic->WaitForReloader();
  for (bool split : {false, true}) {
    SCOPED_TRACE(split);
    user_dictionary::UserDictionaryStorage storage;
    auto* first = storage.add_dictionaries();
    AddPersonalEntry(first, "はし", "橋", PersonalDictionary::NOUN, " first ");
    auto* second = split ? storage.add_dictionaries() : first;
    AddPersonalEntry(second, "ハシ", "橋", PersonalDictionary::NOUN, "second");
    AddPersonalEntry(second, "はし", "箸", PersonalDictionary::SUPPRESSION_WORD);
    ASSERT_TRUE(dic->Load(storage));
    ExpectBridge(*dic, 4000);
    EXPECT_TRUE(dic->IsSuppressedEntry("はし", "箸"));
    EXPECT_EQ(LookupComment(*dic, "はし", "橋"), "first");

    AddPersonalEntry(second, "はこ", "箱", PersonalDictionary::NOUN);
    ASSERT_TRUE(dic->Load(storage));
    ExpectBridge(*dic, 4000);
    if (split) {
      storage.mutable_dictionaries()->SwapElements(0, 1);
      ASSERT_TRUE(dic->Load(storage));
      ExpectBridge(*dic, 4000);
      EXPECT_EQ(LookupComment(*dic, "はし", "橋"), "second");
    }
  }
}

TEST_F(UserDictionaryTest, LexiconSameSurfaceKeepsDistinctPartsOfSpeech) {
  auto dic = CreateDictionary();
  dic->WaitForReloader();
  user_dictionary::UserDictionaryStorage storage;
  auto* first = storage.add_dictionaries();
  AddPersonalEntry(first, "はし", "橋", PersonalDictionary::NOUN);
  AddPersonalEntry(first, "ほし", "星", PersonalDictionary::NOUN);
  AddPersonalEntry(storage.add_dictionaries(), "ほし", "星",
                   PersonalDictionary::PROPER_NOUN);
  ASSERT_TRUE(dic->Load(storage));
  ExpectBridge(*dic, 4000);
  const auto entries = LookupExact("ほし", *dic);
  ASSERT_EQ(entries.size(), 2);
  EXPECT_NE(entries[0].lid, entries[1].lid);
  for (const auto& entry : entries) {
    EXPECT_EQ(entry.value, "星");
    EXPECT_EQ(entry.lid, entry.rid);
    EXPECT_TRUE(entry.is_explicit_registration);
  }
}

TEST_F(UserDictionaryTest, LexiconInflectionCountsBothConnections) {
  auto dic = CreateDictionary();
  dic->WaitForReloader();
  user_dictionary::UserDictionaryStorage storage;
  AddPersonalEntry(storage.add_dictionaries(), "はし", "橋",
                   PersonalDictionary::NOUN);
  AddPersonalEntry(storage.add_dictionaries(), "わらう", "嗤う",
                   PersonalDictionary::WA_GROUP1_VERB, "verb");
  ASSERT_TRUE(dic->Load(storage));
  ExpectBridge(*dic, 4000);  // One noun and seven verb tokens.
  CollectTokenCallback cb;
  dic->LookupExact("わらう", &cb);
  ASSERT_EQ(cb.tokens().size(), 1);
  EXPECT_EQ(cb.tokens().front().value, "嗤う");
  EXPECT_TRUE(cb.tokens().front().is_explicit_user_registration);
  cb.Clear();
  dic->LookupExact("わらえ", &cb);
  ASSERT_EQ(cb.tokens().size(), 2);
  EXPECT_NE(cb.tokens()[0].lid, cb.tokens()[1].lid);
  for (const auto& token : cb.tokens()) {
    EXPECT_EQ(token.key, "わらえ");
    EXPECT_EQ(token.value, "嗤え");
    EXPECT_EQ(token.lid, token.rid);
    EXPECT_EQ(token.cost, 4000);
    EXPECT_EQ(token.attributes, Token::USER_DICTIONARY);
    EXPECT_FALSE(token.is_explicit_user_registration);
  }
  EXPECT_EQ(LookupComment(*dic, "わらえ", "嗤え"), "verb");
}

TEST_F(UserDictionaryTest, LexiconSpecialEntriesCountAcrossDictionaries) {
  auto dic = CreateDictionary();
  dic->WaitForReloader();
  user_dictionary::UserDictionaryStorage storage;
  AddPersonalEntry(storage.add_dictionaries(), "はし", "橋",
                   PersonalDictionary::NOUN);
  auto* second = storage.add_dictionaries();
  AddPersonalEntry(second, "たん", "短縮", PersonalDictionary::ABBREVIATION);
  AddPersonalEntry(second, "きごう", "記号", PersonalDictionary::SUGGESTION_ONLY);
  ASSERT_TRUE(dic->Load(storage));
  ExpectBridge(*dic, 4000);
  CollectTokenCallback cb;
  dic->LookupExact("たん", &cb);
  ASSERT_EQ(cb.tokens().size(), 1);
  EXPECT_EQ(cb.tokens().front().cost, 200);
  EXPECT_TRUE(LookupExact("きごう", *dic).empty());
  EXPECT_TRUE(LookupPrefix("きごうを", *dic).empty());
  const auto predicted = LookupPredictive("きご", *dic);
  ASSERT_EQ(predicted.size(), 1);
  EXPECT_EQ(predicted.front().value, "記号");
}

TEST_F(UserDictionaryTest, ZenzYoiAdjectivePrefixLookupCharacterization) {
  std::unique_ptr<UserDictionary> dic(CreateDictionary());
  dic->WaitForReloader();
  UserDictionaryStorage storage("");
  ASSERT_TRUE(storage.CreateDictionary("Zenz yoi reproduction").ok());
  ASSERT_TRUE(dic->Load(storage.GetProto()));
  EXPECT_TRUE(LookupPrefix("ように", *dic).empty());

  auto* entry = storage.GetProto().mutable_dictionaries(0)->add_entries();
  entry->set_key("よい");
  entry->set_value("よい");
  entry->set_pos(user_dictionary::UserDictionary::ADJECTIVE);
  ASSERT_TRUE(dic->Load(storage.GetProto()));

  // Prefix lookup exposes inflected dictionary tokens, not a selected path.
  EXPECT_TRUE(LookupPrefix("かぜひかないように", *dic).empty());
  const auto formal_noun_context = LookupPrefix("ように", *dic);
  const auto adjective_context = LookupPrefix("ようございます", *dic);
  const auto is_yoi_inflection = [](const Entry& e) {
    return e.key == "よう" && e.value == "よう";
  };
  const auto a = std::find_if(formal_noun_context.begin(),
                              formal_noun_context.end(), is_yoi_inflection);
  const auto b = std::find_if(adjective_context.begin(),
                              adjective_context.end(), is_yoi_inflection);
  ASSERT_NE(a, formal_noun_context.end());
  ASSERT_NE(b, adjective_context.end());
  EXPECT_EQ(a->lid, b->lid);
  EXPECT_EQ(a->rid, b->rid);
  EXPECT_FALSE(a->is_explicit_registration);
  EXPECT_FALSE(b->is_explicit_registration);
  const auto base = LookupExact("よい", *dic);
  ASSERT_FALSE(base.empty());
  EXPECT_TRUE(base.front().is_explicit_registration);
  EXPECT_NE(a->lid, base.front().lid);
  EXPECT_NE(a->rid, base.front().rid);

  storage.GetProto().mutable_dictionaries(0)->clear_entries();
  ASSERT_TRUE(dic->Load(storage.GetProto()));
  EXPECT_TRUE(LookupPrefix("ように", *dic).empty());
}

TEST_F(UserDictionaryTest, EmoticonPosPreservesSemanticProvenance) {
  std::unique_ptr<UserDictionary> dic(CreateDictionary());
  dic->WaitForReloader();

  UserPos::Token emoticon;
  emoticon.key = "えがお";
  emoticon.value = "(^_^)";
  emoticon.id = 100;
  emoticon.set_pos_type(user_dictionary::UserDictionary::EMOTICON);

  Token emoticon_token;
  dic->PopulateTokenFromUserPosToken(emoticon, UserDictionary::EXACT,
                                     &emoticon_token);
  EXPECT_NE(emoticon_token.attributes & Token::USER_DICTIONARY, 0);
  EXPECT_NE(emoticon_token.attributes & Token::EMOTICON, 0);

  UserPos::Token symbol = emoticon;
  symbol.set_pos_type(user_dictionary::UserDictionary::SYMBOL);

  Token symbol_token;
  dic->PopulateTokenFromUserPosToken(symbol, UserDictionary::EXACT,
                                     &symbol_token);
  EXPECT_NE(symbol_token.attributes & Token::USER_DICTIONARY, 0);
  EXPECT_EQ(symbol_token.attributes & Token::EMOTICON, 0);
}

TEST_F(UserDictionaryTest,
       EmoticonAndSymbolSameSurfacePreserveDistinctLookupProvenance) {
  std::unique_ptr<UserDictionary> dic(CreateDictionary());
  dic->WaitForReloader();

  UserDictionaryStorage storage("");
  EXPECT_OK(storage.CreateDictionary("semantic provenance"));
  UserDictionaryStorage::UserDictionary* storage_dic =
      storage.GetProto().mutable_dictionaries(0);

  auto* emoticon_entry = storage_dic->add_entries();
  emoticon_entry->set_key("えがお");
  emoticon_entry->set_value("(^^)");
  emoticon_entry->set_pos(user_dictionary::UserDictionary::EMOTICON);

  auto* symbol_entry = storage_dic->add_entries();
  symbol_entry->set_key("えがお");
  symbol_entry->set_value("(^^)");
  symbol_entry->set_pos(user_dictionary::UserDictionary::SYMBOL);

  ASSERT_TRUE(dic->Load(storage.GetProto()));

  int matching_tokens = 0;
  int emoticon_tokens = 0;
  int unconstrained_tokens = 0;
  InlineCallback callback;
  callback.OnToken(
      [&](absl::string_view, absl::string_view, Token token) {
        if (token.value != "(^^)") {
          return DictionaryInterface::Callback::TRAVERSE_CONTINUE;
        }
        ++matching_tokens;
        if (token.attributes & Token::EMOTICON) {
          ++emoticon_tokens;
        } else {
          ++unconstrained_tokens;
        }
        return DictionaryInterface::Callback::TRAVERSE_CONTINUE;
      });

  dic->LookupExact("えがお", &callback);

  EXPECT_EQ(matching_tokens, 2);
  EXPECT_EQ(emoticon_tokens, 1);
  EXPECT_EQ(unconstrained_tokens, 1);
}

TEST_F(UserDictionaryTest, TestLookupPredictiveCallback) {
  std::unique_ptr<UserDictionary> dic(CreateDictionaryWithMockPos());
  // Wait for async reload called from the constructor.
  dic->WaitForReloader();

  {
    UserDictionaryStorage storage("");
    UserDictionaryTest::LoadFromString(kUserDictionary0, &storage);
    dic->Load(storage.GetProto());
  }

  MockCallback mock_callback;
  EXPECT_CALL(mock_callback, OnKey(_))
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
  EXPECT_CALL(mock_callback, OnActualKey(_, _, _))
      .Times(AnyNumber())
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
  EXPECT_CALL(mock_callback, OnToken(_, _, _))
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));

  EXPECT_CALL(mock_callback, OnKey(Eq("start")))
      .Times(1)
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
  EXPECT_CALL(mock_callback, OnActualKey(Eq("start"), Eq("start"), Eq(0)))
      .Times(1)
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
  EXPECT_CALL(mock_callback, OnToken(Eq("start"), Eq("start"), _))
      .Times(1)
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));

  dic->LookupPredictive("start", &mock_callback);
}

TEST_F(UserDictionaryTest, TestLookupExactCallback) {
  std::unique_ptr<UserDictionary> dic(CreateDictionaryWithMockPos());
  // Wait for async reload called from the constructor.
  dic->WaitForReloader();

  {
    UserDictionaryStorage storage("");
    UserDictionaryTest::LoadFromString(kUserDictionary0, &storage);
    dic->Load(storage.GetProto());
  }

  MockCallback mock_callback;
  EXPECT_CALL(mock_callback, OnKey(Eq("start")))
      .Times(1)
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
  EXPECT_CALL(mock_callback, OnActualKey(Eq("start"), Eq("start"), Eq(0)))
      .Times(1)
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
  EXPECT_CALL(mock_callback, OnToken(Eq("start"), Eq("start"), _))
      .Times(1)
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));

  dic->LookupExact("start", &mock_callback);
}

TEST_F(UserDictionaryTest, TestLookupPrefixCallback) {
  std::unique_ptr<UserDictionary> dic(CreateDictionaryWithMockPos());
  // Wait for async reload called from the constructor.
  dic->WaitForReloader();

  {
    UserDictionaryStorage storage("");
    UserDictionaryTest::LoadFromString(kUserDictionary0, &storage);
    dic->Load(storage.GetProto());
  }

  MockCallback mock_callback;
  EXPECT_CALL(mock_callback, OnKey(_))
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
  EXPECT_CALL(mock_callback, OnActualKey(_, _, _))
      .Times(AnyNumber())
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
  EXPECT_CALL(mock_callback, OnToken(_, _, _))
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));

  EXPECT_CALL(mock_callback, OnKey(Eq("start")))
      .Times(1)
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
  EXPECT_CALL(mock_callback, OnActualKey(Eq("start"), Eq("start"), Eq(0)))
      .Times(1)
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
  EXPECT_CALL(mock_callback, OnToken(Eq("start"), Eq("start"), _))
      .Times(1)
      .WillRepeatedly(Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));

  dic->LookupPrefix("start", &mock_callback);
}

TEST_F(UserDictionaryTest, TestLookupPredictive) {
  std::unique_ptr<UserDictionary> dic(CreateDictionaryWithMockPos());
  // Wait for async reload called from the constructor.
  dic->WaitForReloader();

  {
    UserDictionaryStorage storage("");
    UserDictionaryTest::LoadFromString(kUserDictionary0, &storage);
    dic->Load(storage.GetProto());
  }

  // A normal lookup operation.
  const Entry kExpected0[] = {
      {"start", "start", 200, 200},
      {"started", "started", 210, 210},
      {"starting", "starting", 100, 100},
      {"starting", "starting", 220, 220},
  };
  EXPECT_THAT(LookupPredictive("start", *dic),
              UnorderedElementsAreArray(kExpected0));

  // Another normal lookup operation.
  const Entry kExpected1[] = {
      {"stamp", "stamp", 100, 100},       {"stand", "stand", 200, 200},
      {"standed", "standed", 210, 210},   {"standing", "standing", 220, 220},
      {"star", "star", 100, 100},         {"start", "start", 200, 200},
      {"started", "started", 210, 210},   {"starting", "starting", 100, 100},
      {"starting", "starting", 220, 220},
  };
  EXPECT_THAT(LookupPredictive("st", *dic),
              UnorderedElementsAreArray(kExpected1));

  // Invalid input values should be just ignored.
  EXPECT_THAT(LookupPredictive("", *dic), IsEmpty());
  EXPECT_THAT(LookupPredictive("あ\x81\x84う", *dic), IsEmpty());

  // Kanji is also a valid key chararcter.
  EXPECT_THAT(LookupPredictive("水雲", *dic),
              ElementsAre(Entry{"水雲", "value", 100, 100}));

  // Make a change to the dictionary file and load it again.
  {
    UserDictionaryStorage storage("");
    LoadFromString(kUserDictionary1, &storage);
    dic->Load(storage.GetProto());
  }

  // A normal lookup again.
  const Entry kExpected3[] = {
      {"end", "end", 200, 200},
      {"ended", "ended", 210, 210},
      {"ending", "ending", 220, 220},
  };
  EXPECT_THAT(LookupPredictive("end", *dic),
              UnorderedElementsAreArray(kExpected3));

  // Entries in the dictionary before reloading cannot be looked up.
  EXPECT_THAT(LookupPredictive("start", *dic), IsEmpty());
  EXPECT_THAT(LookupPredictive("st", *dic), IsEmpty());
}

TEST_F(UserDictionaryTest, TestLookupPrefix) {
  std::unique_ptr<UserDictionary> dic(CreateDictionaryWithMockPos());
  // Wait for async reload called from the constructor.
  dic->WaitForReloader();

  {
    UserDictionaryStorage storage("");
    LoadFromString(kUserDictionary0, &storage);
    dic->Load(storage.GetProto());
  }

  // A normal lookup operation.
  const Entry kExpected0[] = {
      {"star", "star", 100, 100},
      {"start", "start", 200, 200},
      {"started", "started", 210, 210},
  };
  EXPECT_THAT(LookupPrefix("started", *dic),
              UnorderedElementsAreArray(kExpected0));

  // Another normal lookup operation.
  const Entry kExpected1[] = {
      {"star", "star", 100, 100},
      {"start", "start", 200, 200},
      {"starting", "starting", 100, 100},
      {"starting", "starting", 220, 220},
  };
  EXPECT_THAT(LookupPrefix("starting", *dic),
              UnorderedElementsAreArray(kExpected1));

  // Invalid input values should be just ignored.
  EXPECT_THAT(LookupPrefix("", *dic), IsEmpty());
  EXPECT_THAT(LookupPrefix("あ\x81\x84う", *dic), IsEmpty());

  // Kanji is also a valid key chararcter.
  EXPECT_THAT(LookupPrefix("水雲", *dic),
              ElementsAre(Entry{"水雲", "value", 100, 100}));

  // Make a change to the dictionary file and load it again.
  {
    UserDictionaryStorage storage("");
    LoadFromString(kUserDictionary1, &storage);
    dic->Load(storage.GetProto());
  }

  // A normal lookup.
  const Entry kExpected3[] = {
      {"end", "end", 200, 200},
      {"ending", "ending", 220, 220},
  };
  EXPECT_THAT(LookupPrefix("ending", *dic),
              UnorderedElementsAreArray(kExpected3));

  // Lookup for entries which are gone should returns empty result.
  EXPECT_THAT(LookupPrefix("started", *dic), IsEmpty());
  EXPECT_THAT(LookupPrefix("starting", *dic), IsEmpty());
}

TEST_F(UserDictionaryTest, TestLookupExact) {
  std::unique_ptr<UserDictionary> dic(CreateDictionaryWithMockPos());
  // Wait for async reload called from the constructor.
  dic->WaitForReloader();

  {
    UserDictionaryStorage storage("");
    LoadFromString(kUserDictionary0, &storage);
    dic->Load(storage.GetProto());
  }

  // A normal lookup operation.
  EXPECT_THAT(LookupExact("start", *dic),
              ElementsAre(Entry{"start", "start", 200, 200}));

  // Another normal lookup operation.
  const Entry kExpected1[] = {
      {"starting", "starting", 100, 100},
      {"starting", "starting", 220, 220},
  };
  EXPECT_THAT(LookupExact("starting", *dic),
              UnorderedElementsAreArray(kExpected1));

  // Invalid input values should be just ignored.
  EXPECT_THAT(LookupExact("", *dic), IsEmpty());
  EXPECT_THAT(LookupExact("あ\x81\x84う", *dic), IsEmpty());

  // Kanji is also a valid key chararcter.
  EXPECT_THAT(LookupExact("水雲", *dic),
              ElementsAre(Entry{"水雲", "value", 100, 100}));
}

TEST_F(UserDictionaryTest, TestLookupExactWithSuggestionOnlyWords) {
  std::unique_ptr<UserDictionary> user_dic(CreateDictionary());
  user_dic->WaitForReloader();

  // Create dictionary
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string filename =
      FileUtil::JoinPath(temp_dir.path(), "suggestion_only_test.db");
  UserDictionaryStorage storage(filename);
  {
    EXPECT_OK(storage.CreateDictionary("test"));
    UserDictionaryStorage::UserDictionary* dic =
        storage.GetProto().mutable_dictionaries(0);

    // "名詞"
    UserDictionaryStorage::UserDictionaryEntry* entry = dic->add_entries();
    entry->set_key("key");
    entry->set_value("noun");
    entry->set_pos(user_dictionary::UserDictionary::NOUN);

    // "サジェストのみ"
    entry = dic->add_entries();
    entry->set_key("key");
    entry->set_value("suggest_only");
    entry->set_pos(user_dictionary::UserDictionary::SUGGESTION_ONLY);

    user_dic->Load(storage.GetProto());
  }

  // "suggestion_only" should not be looked up.
  const testing::MockDataManager mock_data_manager;
  const dictionary::PosMatcher pos_matcher(
      mock_data_manager.GetPosMatcherData());
  const uint16_t kNounId = pos_matcher.GetGeneralNounId();
  EXPECT_THAT(LookupExact("key", *user_dic),
              ElementsAre(Entry{"key", "noun", kNounId, kNounId}));
}

TEST_F(UserDictionaryTest, TestLookupWithNoPos) {
  std::unique_ptr<UserDictionary> user_dic(CreateDictionary());
  user_dic->WaitForReloader();

  // Create dictionary
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string filename =
      FileUtil::JoinPath(temp_dir.path(), "shortcut_test.db");
  UserDictionaryStorage storage(filename);
  {
    // Creates the shortcut dictionary (from Gboard Android).
    EXPECT_OK(storage.CreateDictionary(
        "__auto_imported_android_shortcuts_dictionary"));
    UserDictionaryStorage::UserDictionary* dic =
        storage.GetProto().mutable_dictionaries(0);

    // "名詞"
    UserDictionaryStorage::UserDictionaryEntry* entry = dic->add_entries();
    entry->set_key("key");
    entry->set_value("noun");
    entry->set_pos(user_dictionary::UserDictionary::NOUN);

    // SUGGESTION ONLY word is handled as NO_POS word.
    entry = dic->add_entries();
    entry->set_key("key");
    entry->set_value("suggest_only");
    entry->set_pos(user_dictionary::UserDictionary::SUGGESTION_ONLY);

    // NO POS word is handled as NO_POS word.
    entry = dic->add_entries();
    entry->set_key("key");
    entry->set_value("no_pos");
    entry->set_pos(user_dictionary::UserDictionary::NO_POS);

    user_dic->Load(storage.GetProto());
  }

  // NO_POS words are looked up.
  const testing::MockDataManager mock_data_manager;
  const dictionary::PosMatcher pos_matcher(
      mock_data_manager.GetPosMatcherData());
  const uint16_t kNounId = pos_matcher.GetGeneralNounId();
  const uint16_t kUnknownId = pos_matcher.GetUnknownId();
  const Entry kExpected2[] = {
      {"key", "noun", kNounId, kNounId},
      {"key", "no_pos", kUnknownId, kUnknownId},
  };
  const Entry kExpectedPrediction[] = {
      {"key", "noun", kNounId, kNounId},
      {"key", "no_pos", kUnknownId, kUnknownId},
      {"key", "suggest_only", kUnknownId, kUnknownId},
  };

  EXPECT_THAT(LookupExact("key", *user_dic),
              UnorderedElementsAreArray(kExpected2));
  EXPECT_THAT(LookupPredictive("ke", *user_dic),
              UnorderedElementsAreArray(kExpectedPrediction));
  EXPECT_THAT(LookupPrefix("key", *user_dic),
              UnorderedElementsAreArray(kExpected2));
}

TEST_F(UserDictionaryTest, TestKeyNormalization) {
  std::unique_ptr<UserDictionary> user_dic(CreateDictionary());
  user_dic->WaitForReloader();

  // Create dictionary
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string filename =
      FileUtil::JoinPath(temp_dir.path(), "normalization_test.db");
  UserDictionaryStorage storage(filename);
  {
    EXPECT_OK(storage.CreateDictionary("normalization_test"));
    UserDictionaryStorage::UserDictionary* dic =
        storage.GetProto().mutable_dictionaries(0);

    // "名詞"(NOUN)
    // Full width will be normalized to half width.
    UserDictionaryStorage::UserDictionaryEntry* entry = dic->add_entries();
    entry->set_key("１％");
    entry->set_value("１％");
    entry->set_pos(user_dictionary::UserDictionary::NOUN);

    // Half width katakana will be normalized to full width hiragana.
    entry = dic->add_entries();
    entry->set_key("ｸﾞｰｸﾞﾙ");
    entry->set_value("Google");
    entry->set_pos(user_dictionary::UserDictionary::NOUN);

    // NO POS word is handled as NO_POS word.
    // voiced sound mark in「う゛」 will be normalized to be 「ゔ」.
    entry = dic->add_entries();
    entry->set_key("う゛ぃくとりー");
    entry->set_value("ヴィクトリー");
    entry->set_pos(user_dictionary::UserDictionary::NO_POS);

    // Katakana will be normalized to hiragana.
    entry = dic->add_entries();
    entry->set_key("ジーボード");
    entry->set_value("Gboard");
    entry->set_pos(user_dictionary::UserDictionary::NO_POS);

    // Readings with combining and spacing voiced marks must be stored under
    // their canonical hiragana keys, without changing the registered values.
    entry = dic->add_entries();
    entry->set_key("ｻ\u3099ｶﾅ");
    entry->set_value("青青");
    entry->set_pos(user_dictionary::UserDictionary::NO_POS);

    entry = dic->add_entries();
    entry->set_key("サ゛カナ");
    entry->set_value("魚");
    entry->set_pos(user_dictionary::UserDictionary::NO_POS);

    user_dic->Load(storage.GetProto());
  }

  EXPECT_EQ(LookupExact("1%", *user_dic).size(), 1);
  EXPECT_EQ(LookupExact("１％", *user_dic).size(), 0);

  EXPECT_EQ(LookupExact("ぐーぐる", *user_dic).size(), 1);
  EXPECT_EQ(LookupExact("グーグル", *user_dic).size(), 0);
  EXPECT_EQ(LookupExact("ｸﾞｰｸﾞﾙ", *user_dic).size(), 0);

  EXPECT_EQ(LookupExact("ゔぃくとりー", *user_dic).size(), 1);
  EXPECT_EQ(LookupExact("う゛ぃくとりー", *user_dic).size(), 0);
  EXPECT_EQ(LookupExact("ヴィクトリー", *user_dic).size(), 0);

  EXPECT_EQ(LookupExact("じーぼーど", *user_dic).size(), 1);
  EXPECT_EQ(LookupExact("ジーボード", *user_dic).size(), 0);

  EXPECT_EQ(LookupExact("ざかな", *user_dic).size(), 2);
  EXPECT_EQ(LookupExact("ｻ\u3099ｶﾅ", *user_dic).size(), 0);
  EXPECT_EQ(LookupExact("サ゛カナ", *user_dic).size(), 0);
}

TEST_F(UserDictionaryTest, AsyncLoadTest) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string filename =
      FileUtil::JoinPath(temp_dir.path(), "async_load_test.db");
  Random random;

  // Create dictionary
  std::vector<std::string> keys;
  {
    UserDictionaryStorage storage(filename);

    EXPECT_FALSE(storage.Load().ok());
    EXPECT_TRUE(storage.Lock());

    EXPECT_OK(storage.CreateDictionary("test"));
    UserDictionaryStorage::UserDictionary* dic =
        storage.GetProto().mutable_dictionaries(0);
    for (size_t j = 0; j < 10000; ++j) {
      UserDictionaryStorage::UserDictionaryEntry* entry = dic->add_entries();
      entry->set_key(random.Utf8StringRandomLen(10, 'a', 'z'));
      entry->set_value(random.Utf8StringRandomLen(10, 'a', 'z'));
      entry->set_pos(user_dictionary::UserDictionary::NOUN);
      entry->set_comment(random.Utf8StringRandomLen(10, 'a', 'z'));
      keys.push_back(entry->key());
    }
    EXPECT_OK(storage.Save());
    EXPECT_TRUE(storage.UnLock());
  }

  {
    std::unique_ptr<UserDictionary> dic(CreateDictionaryWithFilename(filename));
    // Wait for async reload called from the constructor.
    dic->WaitForReloader();

    for (int i = 0; i < 32; ++i) {
      std::shuffle(keys.begin(), keys.end(), random);
      dic->Reload();
      for (int i = 0; i < 1000; ++i) {
        CollectTokenCallback callback;
        dic->LookupPrefix(keys[i], &callback);
        EXPECT_FALSE(callback.tokens().empty());
      }
    }
    dic->WaitForReloader();
  }

  // Fix b//341758719. Waits the reload inside the destructor.
  {
    std::unique_ptr<UserDictionary> dic(CreateDictionaryWithFilename(filename));
    dic->Reload();
  }
}

TEST_F(UserDictionaryTest, AddSuppressionEntryPersistsInDedicatedDictionary) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string filename =
      FileUtil::JoinPath(temp_dir.path(), "add_suppression_test.db");

  std::unique_ptr<UserDictionary> user_dic(
      CreateDictionaryWithFilename(filename));
  user_dic->WaitForReloader();

  EXPECT_TRUE(user_dic->AddSuppressionEntry("グーグル", "グーグル"));
  EXPECT_TRUE(user_dic->IsSuppressedEntry("ぐーぐる", "グーグル"));

  {
    UserDictionaryStorage storage(filename);
    EXPECT_OK(storage.Load());
    const auto id = storage.GetUserDictionaryId("非表示候補");
    ASSERT_OK(id);
    const UserDictionaryStorage::UserDictionary* dictionary =
        storage.GetUserDictionary(*id);
    ASSERT_NE(dictionary, nullptr);
    ASSERT_EQ(dictionary->entries_size(), 1);
    EXPECT_EQ(dictionary->entries(0).key(), "ぐーぐる");
    EXPECT_EQ(dictionary->entries(0).value(), "グーグル");
    EXPECT_EQ(dictionary->entries(0).pos(),
              user_dictionary::UserDictionary::SUPPRESSION_WORD);
  }

  EXPECT_TRUE(user_dic->AddSuppressionEntry("ぐーぐる", "グーグル"));
  {
    UserDictionaryStorage storage(filename);
    EXPECT_OK(storage.Load());
    const auto id = storage.GetUserDictionaryId("非表示候補");
    ASSERT_OK(id);
    const UserDictionaryStorage::UserDictionary* dictionary =
        storage.GetUserDictionary(*id);
    ASSERT_NE(dictionary, nullptr);
    EXPECT_EQ(dictionary->entries_size(), 1);
  }
}

TEST_F(UserDictionaryTest, CanonicalEnglishSuppressionIsSurfaceSpecific) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string filename = FileUtil::JoinPath(
      temp_dir.path(), "canonical_english_suppression_test.db");
  std::unique_ptr<UserDictionary> user_dic(
      CreateDictionaryWithFilename(filename));
  user_dic->WaitForReloader();

  ASSERT_TRUE(user_dic->AddSuppressionEntry("github", "GitHub"));
  EXPECT_TRUE(user_dic->IsSuppressedEntry("github", "GitHub"));
  EXPECT_FALSE(user_dic->IsSuppressedEntry("github", "github"));
  EXPECT_FALSE(user_dic->IsSuppressedEntry("github", "Github"));
  EXPECT_FALSE(user_dic->IsSuppressedEntry("github", "GITHUB"));

  ASSERT_TRUE(user_dic->AddSuppressionEntry("github", "Github"));
  EXPECT_TRUE(user_dic->IsSuppressedEntry("github", "Github"));
  EXPECT_FALSE(user_dic->IsSuppressedEntry("github", "github"));
  EXPECT_FALSE(user_dic->IsSuppressedEntry("github", "GITHUB"));

  UserDictionaryStorage storage(filename);
  EXPECT_OK(storage.Load());
  const auto id = storage.GetUserDictionaryId("非表示候補");
  ASSERT_OK(id);
  const UserDictionaryStorage::UserDictionary* dictionary =
      storage.GetUserDictionary(*id);
  ASSERT_NE(dictionary, nullptr);
  EXPECT_EQ(dictionary->entries_size(), 2);
}

TEST_F(UserDictionaryTest, ConsecutiveReloadTest) {
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string filename =
      FileUtil::JoinPath(temp_dir.path(), "consecutive_reload_test.db");

  std::unique_ptr<UserDictionary> dic(CreateDictionaryWithFilename(filename));
  dic->WaitForReloader();

  constexpr int kNumUpdates = 10;
  for (int i = 0; i < kNumUpdates; ++i) {
    UserDictionaryStorage storage(filename);
    if (i > 0) {
      EXPECT_OK(storage.Load());
    }
    EXPECT_TRUE(storage.Lock());
    EXPECT_OK(storage.CreateDictionary(absl::StrCat("dic_", i)));
    UserDictionaryStorage::UserDictionary* user_dic =
        storage.GetProto().mutable_dictionaries(i);
    for (int j = 0; j < 500; ++j) {
      UserDictionaryStorage::UserDictionaryEntry* entry =
          user_dic->add_entries();
      entry->set_key(absl::StrFormat("key_%d_%d", i, j));
      entry->set_value(absl::StrFormat("value_%d_%d", i, j));
      entry->set_pos(user_dictionary::UserDictionary::NOUN);
    }
    EXPECT_OK(storage.Save());
    EXPECT_TRUE(storage.UnLock());

    // Trigger Reload() immediately without waiting for the previous reload to
    // finish.
    EXPECT_TRUE(dic->Reload());
  }

  dic->WaitForReloader();

  for (int i = 0; i < kNumUpdates; ++i) {
    EXPECT_FALSE(LookupExact(absl::StrFormat("key_%d_0", i), *dic).empty());
  }
}

TEST_F(UserDictionaryTest, TestSuppressionDictionary) {
  std::unique_ptr<UserDictionary> user_dic(CreateDictionaryWithMockPos());
  user_dic->WaitForReloader();

  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string filename =
      FileUtil::JoinPath(temp_dir.path(), "suppression_test.db");

  UserDictionaryStorage storage(filename);

  // Create dictionary
  {
    EXPECT_OK(storage.CreateDictionary("test"));
    UserDictionaryStorage::UserDictionary* dic =
        storage.GetProto().mutable_dictionaries(0);
    for (size_t j = 0; j < 10000; ++j) {
      UserDictionaryStorage::UserDictionaryEntry* entry = dic->add_entries();
      entry->set_key(absl::StrCat("no_suppress_key", j));
      entry->set_value(absl::StrCat("no_suppress_value", j));
      entry->set_pos(user_dictionary::UserDictionary::NOUN);
    }

    for (size_t j = 0; j < 10; ++j) {
      UserDictionaryStorage::UserDictionaryEntry* entry = dic->add_entries();
      entry->set_key(absl::StrCat("suppress_key", j));
      entry->set_value(absl::StrCat("suppress_value", j));
      // entry->set_pos("抑制単語");
      entry->set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
    }

    user_dic->Load(storage.GetProto());

    for (size_t j = 0; j < 10; ++j) {
      EXPECT_TRUE(user_dic->IsSuppressedEntry(
          absl::StrCat("suppress_key", j), absl::StrCat("suppress_value", j)));
    }
  }

  // Remove suppression entry
  {
    storage.GetProto().Clear();
    EXPECT_OK(storage.CreateDictionary("test"));
    UserDictionaryStorage::UserDictionary* dic =
        storage.GetProto().mutable_dictionaries(0);
    for (size_t j = 0; j < 10000; ++j) {
      UserDictionaryStorage::UserDictionaryEntry* entry = dic->add_entries();
      entry->set_key(absl::StrCat("no_suppress_key", j));
      entry->set_value(absl::StrCat("no_suppress_value", j));
      entry->set_pos(user_dictionary::UserDictionary::NOUN);
    }

    user_dic->Load(storage.GetProto());

    for (size_t j = 0; j < 10; ++j) {
      EXPECT_FALSE(user_dic->IsSuppressedEntry(
          absl::StrCat("suppress_key", j), absl::StrCat("suppress_value", j)));
    }
  }
}

TEST_F(UserDictionaryTest, TestSuggestionOnlyWord) {
  std::unique_ptr<UserDictionary> user_dic(CreateDictionary());
  user_dic->WaitForReloader();

  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string filename =
      FileUtil::JoinPath(temp_dir.path(), "suggestion_only_test.db");

  UserDictionaryStorage storage(filename);

  // Create dictionary
  {
    EXPECT_OK(storage.CreateDictionary("test"));
    UserDictionaryStorage::UserDictionary* dic =
        storage.GetProto().mutable_dictionaries(0);

    for (size_t j = 0; j < 10; ++j) {
      UserDictionaryStorage::UserDictionaryEntry* entry = dic->add_entries();
      entry->set_key(absl::StrCat("key", j));
      entry->set_value("default");
      // "名詞"
      entry->set_pos(user_dictionary::UserDictionary::NOUN);
    }

    for (size_t j = 0; j < 10; ++j) {
      UserDictionaryStorage::UserDictionaryEntry* entry = dic->add_entries();
      entry->set_key(absl::StrCat("key", j));
      entry->set_value("suggest_only");
      // "サジェストのみ"
      entry->set_pos(user_dictionary::UserDictionary::SUGGESTION_ONLY);
    }

    user_dic->Load(storage.GetProto());
  }

  {
    constexpr char kKey[] = "key0123";
    CollectTokenCallback callback;
    user_dic->LookupPrefix(kKey, &callback);
    EXPECT_THAT(callback.tokens(), Each(Field(&Token::value, Eq("default"))));
  }
  {
    constexpr char kKey[] = "key";
    CollectTokenCallback callback;
    user_dic->LookupPredictive(kKey, &callback);
    EXPECT_THAT(
        callback.tokens(),
        Each(Field(&Token::value, AnyOf(Eq("suggest_only"), Eq("default")))));
  }
}

TEST_F(UserDictionaryTest, LookupComment) {
  std::unique_ptr<UserDictionary> dic(CreateDictionaryWithMockPos());
  // Wait for async reload called from the constructor.
  dic->WaitForReloader();

  {
    UserDictionaryStorage storage("");
    UserDictionaryTest::LoadFromString(kUserDictionary0, &storage);
    dic->Load(storage.GetProto());
  }

  // Entry is in user dictionary but has no comment.
  std::string comment;
  comment = "prev comment";
  EXPECT_FALSE(dic->LookupComment("comment_key1", "comment_value2", &comment));
  EXPECT_EQ(comment, "prev comment");

  // Usual case: single key-value pair with comment.
  EXPECT_TRUE(dic->LookupComment("comment_key2", "comment_value2", &comment));
  EXPECT_EQ(comment, "comment");

  // There exist two entries having the same key, value and POS.  Since POS is
  // irrelevant to comment lookup, the first nonempty comment should be found.
  EXPECT_TRUE(dic->LookupComment("comment_key3", "comment_value3", &comment));
  EXPECT_EQ(comment, "comment1");

  // White-space only comments should be cleared.
  EXPECT_FALSE(dic->LookupComment("comment_key4", "comment_value4", &comment));
  // The previous comment should remain.
  EXPECT_EQ(comment, "comment1");

  // Comment should be found iff key and value match.
  EXPECT_TRUE(LookupComment(*dic, "comment_key", "mismatching_value").empty());
  EXPECT_TRUE(LookupComment(*dic, "comment_key1", "mismatching_value").empty());
  EXPECT_TRUE(LookupComment(*dic, "comment_key2", "mismatching_value").empty());
  EXPECT_TRUE(LookupComment(*dic, "comment_key3", "mismatching_value").empty());
  EXPECT_TRUE(LookupComment(*dic, "comment_key4", "mismatching_value").empty());
  EXPECT_TRUE(LookupComment(*dic, "mismatching_key", "comment_value").empty());
  EXPECT_TRUE(LookupComment(*dic, "mismatching_key", "comment_value1").empty());
  EXPECT_TRUE(LookupComment(*dic, "mismatching_key", "comment_value2").empty());
  EXPECT_TRUE(LookupComment(*dic, "mismatching_key", "comment_value3").empty());
  EXPECT_TRUE(LookupComment(*dic, "mismatching_key", "comment_value4").empty());
}

TEST_F(UserDictionaryTest, TestPopulateTokenFromUserPosToken) {
  std::unique_ptr<UserDictionary> dic(CreateDictionaryWithMockPos());
  dic->WaitForReloader();

  const testing::MockDataManager mock_data_manager;
  const dictionary::PosMatcher pos_matcher(
      mock_data_manager.GetPosMatcherData());

  UserPos::Token user_token{.key = "key", .value = "value", .id = 10};
  user_token.set_pos_type(user_dictionary::UserDictionary::
                              SA_IRREGULAR_CONJUGATION_NOUN);  // 名詞サ変

  const int expected_cost = UserPos::GetCostFromPosType(user_token.pos_type());
  Token token;

  dic->PopulateTokenFromUserPosToken(user_token, UserDictionary::PREFIX,
                                     &token);
  EXPECT_EQ(token.key, "key");
  EXPECT_EQ(token.value, "value");
  EXPECT_EQ(token.lid, 10);
  EXPECT_EQ(token.rid, 10);
  EXPECT_EQ(token.cost, 4000);
  EXPECT_EQ(token.attributes, Token::USER_DICTIONARY);

  user_token.add_attribute(UserPos::Token::NON_JA_LOCALE);
  dic->PopulateTokenFromUserPosToken(user_token, UserDictionary::PREFIX,
                                     &token);
  EXPECT_EQ(token.cost, 10000);

  user_token.attributes = 0;
  user_token.set_pos_type(user_dictionary::UserDictionary::ABBREVIATION);
  dic->PopulateTokenFromUserPosToken(user_token, UserDictionary::PREFIX,
                                     &token);
  EXPECT_EQ(token.cost, 200);

  user_token.attributes = 0;
  user_token.set_pos_type(user_dictionary::UserDictionary::SUGGESTION_ONLY);
  dic->PopulateTokenFromUserPosToken(
      user_token, UserDictionary::UserDictionary::PREFIX, &token);
  EXPECT_EQ(token.lid, pos_matcher.GetUnknownId());
  EXPECT_EQ(token.rid, pos_matcher.GetUnknownId());
  EXPECT_EQ(token.cost, expected_cost);

  user_token.attributes = 0;
  user_token.set_pos_type(user_dictionary::UserDictionary::NO_POS);
  dic->PopulateTokenFromUserPosToken(user_token, UserDictionary::PREDICTIVE,
                                     &token);
  // Three-character NO_POS words use the same guard in prediction.
  EXPECT_EQ(token.cost, expected_cost + 2000);

  user_token.attributes = 0;
  user_token.set_pos_type(user_dictionary::UserDictionary::NO_POS);

  user_token.key = "a";  // one char
  dic->PopulateTokenFromUserPosToken(user_token, UserDictionary::PREFIX,
                                     &token);
  EXPECT_EQ(token.cost, expected_cost + 2000 * 3);

  user_token.key = "aa";
  dic->PopulateTokenFromUserPosToken(user_token, UserDictionary::PREFIX,
                                     &token);
  EXPECT_EQ(token.cost, expected_cost + 2000 * 2);

  user_token.key = "aaa";
  dic->PopulateTokenFromUserPosToken(user_token, UserDictionary::PREFIX,
                                     &token);
  EXPECT_EQ(token.cost, expected_cost + 2000);

  user_token.key = "aaaa";
  dic->PopulateTokenFromUserPosToken(user_token, UserDictionary::PREFIX,
                                     &token);
  EXPECT_EQ(token.cost, expected_cost);

  user_token.key = "aaaaaaa";
  dic->PopulateTokenFromUserPosToken(user_token, UserDictionary::PREFIX,
                                     &token);
  EXPECT_EQ(token.cost, expected_cost);
}

TEST_F(UserDictionaryTest, TestPopulateTokenFromUserPosTokenWithEntryPenalty) {
  std::unique_ptr<UserDictionary> dic(CreateDictionaryWithMockPos());
  user_dictionary::UserDictionaryStorage storage;
  user_dictionary::UserDictionary* user_dic = storage.add_dictionaries();
  for (int i = 0; i < 10; ++i) {
    user_dictionary::UserDictionary::Entry* entry = user_dic->add_entries();
    entry->set_key(absl::StrCat("key", i));
    entry->set_value(absl::StrCat("value", i));
    entry->set_pos(user_dictionary::UserDictionary::NOUN);
  }
  dic->Load(storage);

  UserPos::Token user_token{.key = "key0", .value = "value0", .id = 10};
  user_token.set_pos_type(user_dictionary::UserDictionary::NOUN);

  Token token;
  dic->PopulateTokenFromUserPosToken(user_token, UserDictionary::PREFIX,
                                     &token);
  EXPECT_EQ(token.cost, 4000);
  user_token.set_pos_type(user_dictionary::UserDictionary::WA_GROUP1_VERB);
  dic->PopulateTokenFromUserPosToken(user_token, UserDictionary::PREFIX,
                                     &token);
  EXPECT_EQ(token.cost, 4000);

  // ABBREVIATION keeps a fixed cost independent of dictionary entry count.
  user_token.set_pos_type(user_dictionary::UserDictionary::ABBREVIATION);
  dic->PopulateTokenFromUserPosToken(user_token,
                                               UserDictionary::PREFIX, &token);
  EXPECT_EQ(token.cost, 200);

  // Regression at the old penalty crossover.
  for (int i = 10; i < 148; ++i) {
    user_dictionary::UserDictionary::Entry* entry = user_dic->add_entries();
    entry->set_key(absl::StrCat("key", i));
    entry->set_value(absl::StrCat("value", i));
    entry->set_pos(user_dictionary::UserDictionary::NOUN);
  }
  dic->Load(storage);

  for (const auto pos_type : {
           user_dictionary::UserDictionary::NOUN,
           user_dictionary::UserDictionary::PERSONAL_NAME,
           user_dictionary::UserDictionary::SYMBOL,
           user_dictionary::UserDictionary::EMOTICON,
           user_dictionary::UserDictionary::FREE_STANDING_WORD,
       }) {
    user_token.set_pos_type(pos_type);
    dic->PopulateTokenFromUserPosToken(
        user_token, UserDictionary::PREFIX, &token);
    EXPECT_EQ(token.cost, 4000);
  }

  user_token.set_pos_type(user_dictionary::UserDictionary::ABBREVIATION);
  dic->PopulateTokenFromUserPosToken(user_token,
                                               UserDictionary::PREFIX, &token);
  EXPECT_EQ(token.cost, 200);
}

TEST_F(UserDictionaryTest, AsyncImportTest) {
  const std::string filename = FileUtil::JoinPath(
      SystemUtil::GetUserProfileDirectory(), "async_import_test.db");

  const testing::MockDataManager mock_data_manager;

  auto make_dic = [&]() {
    return UserDictionary(
        make_unique_from_tuples<UserPos>(mock_data_manager.GetUserPosData()),
        PosMatcher(mock_data_manager.GetPosMatcherData()), filename);
  };

  auto dic = make_dic();

  constexpr int kThreadsSize = 100;
  constexpr int kEntrySize = 1000;

  auto make_tsv_dic = [](int i) {
    std::string tsv;
    for (int n = 0; n < kEntrySize; ++n) {
      absl::StrAppendFormat(&tsv, "key_%2.2d%4.4d\tvalue_%2.2d%4.4d\t名詞\n", i,
                            n, i, n);
    }
    // Adds one invalid line.
    absl::StrAppendFormat(&tsv, "__INVALID__");
    return tsv;
  };

  {
    // Import TSV dictionary asynchronously.
    user_dictionary::AsyncUserDictionaryImporter importer(dic);

    std::vector<Thread> threads;
    for (int i = 0; i < kThreadsSize; ++i) {
      threads.emplace_back([&, i]() {
        importer.Import(absl::StrCat("dic", i), make_tsv_dic(i));
      });
    }

    for (auto& thread : threads) {
      thread.Join();
    }

    // The importing process is canceled in destructor so we need to call
    // Wait() explicitly.
    importer.Wait();
  }

  EXPECT_OK(FileUtil::FileExists(filename));

  auto check_entries = [](const UserDictionary& dic) {
    for (int i = 0; i < kThreadsSize; ++i) {
      for (int n = 0; n < kEntrySize; ++n) {
        const std::string key = absl::StrFormat("key_%2.2d%4.4d", i, n);
        MockCallback mock_callback;
        EXPECT_CALL(mock_callback, OnKey(Eq(key)))
            .Times(1)
            .WillRepeatedly(
                Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
        EXPECT_CALL(mock_callback, OnActualKey(_, _, _))
            .Times(1)
            .WillRepeatedly(
                Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
        EXPECT_CALL(mock_callback, OnToken(_, _, _))
            .WillRepeatedly(
                Return(DictionaryInterface::Callback::TRAVERSE_CONTINUE));
        dic.LookupExact(key, &mock_callback);
      }
    }
  };

  check_entries(dic);

  auto dic_reloaded = make_dic();

  // reload data.
  {
    dic_reloaded.Reload();
    dic_reloaded.WaitForReloader();
    check_entries(dic_reloaded);
  }

  // Clear dictionary with empty TSV.
  {
    user_dictionary::AsyncUserDictionaryImporter importer(dic_reloaded);

    importer.Import("dic0", "");
    importer.Wait();

    mozc::UserDictionaryStorage storage(filename);
    EXPECT_OK(storage.Load());
    EXPECT_FALSE(storage.GetUserDictionaryId("dic0").ok());
    EXPECT_TRUE(storage.GetUserDictionaryId("dic1").ok());
  }
}

}  // namespace
}  // namespace dictionary
}  // namespace mozc

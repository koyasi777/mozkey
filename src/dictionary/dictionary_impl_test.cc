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

#include "dictionary/dictionary_impl.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "base/container/tuple.h"
#include "base/util.h"
#include "config/config_handler.h"
#include "data_manager/testing/mock_data_manager.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/ordinary_lexicon.h"
#include "dictionary/pos_matcher.h"
#include "dictionary/system/system_dictionary.h"
#include "dictionary/system/value_dictionary.h"
#include "dictionary/user_dictionary.h"
#include "dictionary/user_pos.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "request/options.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace dictionary {
namespace {

using UserEntry = user_dictionary::UserDictionary::Entry;

// A deterministic dictionary for testing exact raw-token provenance, without
// depending on the contents of the shipped system dictionary.
class SingleTokenDictionary final : public DictionaryInterface {
 public:
  explicit SingleTokenDictionary(Token token) : token_(std::move(token)) {}

  void LookupExact(absl::string_view reading,
                   Callback* callback) const override {
    if (reading != token_.key ||
        callback->OnKey(reading) != Callback::TRAVERSE_CONTINUE ||
        callback->OnActualKey(reading, reading, 0) !=
            Callback::TRAVERSE_CONTINUE) {
      return;
    }
    callback->OnToken(reading, reading, token_);
  }

 private:
  Token token_;
};

struct DictionaryData {
  std::unique_ptr<UserDictionaryInterface> user_dictionary;
  std::unique_ptr<PosMatcher> pos_matcher;
  std::unique_ptr<DictionaryInterface> dictionary;
};

std::unique_ptr<DictionaryData> CreateDictionaryData() {
  auto ret = std::make_unique<DictionaryData>();
  testing::MockDataManager data_manager;
  ret->pos_matcher =
      std::make_unique<PosMatcher>(data_manager.GetPosMatcherData());
  absl::string_view dictionary_data = data_manager.GetSystemDictionaryData();
  std::unique_ptr<SystemDictionary> sys_dict =
      SystemDictionary::Builder(dictionary_data.data(), dictionary_data.size())
          .Build()
          .value();
  auto val_dict = std::make_unique<ValueDictionary>(*ret->pos_matcher,
                                                    sys_dict->value_trie());

  auto user_pos =
      make_unique_from_tuples<UserPos>(data_manager.GetUserPosData());

  ret->user_dictionary = std::make_unique<dictionary::UserDictionary>(
      std::move(user_pos), *ret->pos_matcher);
  // Complete the asynchronous reload of the isolated test profile before
  // loading synthetic entries; a late reload must not replace test fixtures.
  ret->user_dictionary->WaitForReloader();

  ret->dictionary = std::make_unique<DictionaryImpl>(
      std::move(sys_dict), std::move(val_dict), *ret->user_dictionary,
      *ret->pos_matcher);
  return ret;
}

}  // namespace

class DictionaryImplTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override { config::ConfigHandler::GetDefaultConfig(&config_); }

  class CheckKeyValueExistenceCallback : public DictionaryInterface::Callback {
   public:
    CheckKeyValueExistenceCallback(absl::string_view key,
                                   absl::string_view value)
        : key_(key), value_(value), found_(false) {}

    ResultType OnToken(absl::string_view /* key */,
                       absl::string_view /* actual_key */,
                       Token token) override {
      // Read-only inspection; std::move is not used because token is only
      // checked and not stored.
      if (token.key == key_ && token.value == value_) {
        found_ = true;
        return TRAVERSE_DONE;
      }
      return TRAVERSE_CONTINUE;
    }

    bool found() const { return found_; }

   private:
    const absl::string_view key_, value_;
    bool found_;
  };

  class CheckSpellingExistenceCallback : public DictionaryInterface::Callback {
   public:
    CheckSpellingExistenceCallback(absl::string_view key,
                                   absl::string_view value)
        : key_(key), value_(value), found_(false) {}

    ResultType OnToken(absl::string_view /* key */,
                       absl::string_view /* actual_key */,
                       Token token) override {
      // Read-only inspection; std::move is not used because token is only
      // checked and not stored.
      if (token.key == key_ && token.value == value_ &&
          (token.attributes & Token::SPELLING_CORRECTION)) {
        found_ = true;
        return TRAVERSE_DONE;
      }
      return TRAVERSE_CONTINUE;
    }

    bool found() const { return found_; }

   private:
    const absl::string_view key_, value_;
    bool found_;
  };

  class CheckZipCodeExistenceCallback : public DictionaryInterface::Callback {
   public:
    explicit CheckZipCodeExistenceCallback(absl::string_view key,
                                           absl::string_view value,
                                           const PosMatcher& pos_matcher)
        : key_(key), value_(value), pos_matcher_(pos_matcher), found_(false) {}

    ResultType OnToken(absl::string_view /* key */,
                       absl::string_view /* actual_key */,
                       Token token) override {
      // Read-only inspection; std::move is not used because token is only
      // checked and not stored.
      if (token.key == key_ && token.value == value_ &&
          pos_matcher_.IsZipcode(token.lid)) {
        found_ = true;
        return TRAVERSE_DONE;
      }
      return TRAVERSE_CONTINUE;
    }

    bool found() const { return found_; }

   private:
    const absl::string_view key_, value_;
    const PosMatcher& pos_matcher_;
    bool found_;
  };

  class CheckEnglishT13nCallback : public DictionaryInterface::Callback {
   public:
    CheckEnglishT13nCallback(absl::string_view key, absl::string_view value)
        : key_(key), value_(value), found_(false) {}

    ResultType OnToken(absl::string_view /* key */,
                       absl::string_view /* actual_key */,
                       Token token) override {
      // Read-only inspection; std::move is not used because token is only
      // checked and not stored.
      if (token.key == key_ && token.value == value_ &&
          Util::IsEnglishTransliteration(token.value)) {
        found_ = true;
        return TRAVERSE_DONE;
      }
      return TRAVERSE_CONTINUE;
    }

    bool found() const { return found_; }

   private:
    const absl::string_view key_, value_;
    bool found_;
  };

  // Pair of DictionaryInterface's lookup method and query text.
  struct LookupMethodAndQuery {
    void (DictionaryInterface::*lookup_method)(
        absl::string_view, const ConversionOptions&,
        DictionaryInterface::Callback*) const;
    const char* query;
  };

  static ConversionRequest ConvReq(const config::Config& config) {
    return ConversionRequestBuilder().SetConfig(config).Build();
  }

  config::Config config_;
};

TEST_F(DictionaryImplTest, WordSuppressionTest) {
  std::unique_ptr<DictionaryData> data = CreateDictionaryData();
  DictionaryInterface* d = data->dictionary.get();

  constexpr absl::string_view kKey = "ぐーぐる";
  constexpr absl::string_view kValue = "グーグル";

  const LookupMethodAndQuery kTestPair[] = {
      {&DictionaryInterface::LookupPrefix, "ぐーぐるは"},
      {&DictionaryInterface::LookupPredictive, "ぐーぐ"},
  };

  // First add (kKey, kValue) to the suppression dictionary; thus it should not
  // be looked up.

  {
    user_dictionary::UserDictionaryStorage storage;
    UserEntry* entry = storage.add_dictionaries()->add_entries();
    entry->set_key(kKey);
    entry->set_value(kValue);
    entry->set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
    data->user_dictionary->Load(storage);
    EXPECT_TRUE(data->user_dictionary->HasSuppressedEntries());
  }

  const ConversionRequest convreq1 = ConvReq(config_);
  for (size_t i = 0; i < std::size(kTestPair); ++i) {
    CheckKeyValueExistenceCallback callback(kKey, kValue);
    (d->*kTestPair[i].lookup_method)(kTestPair[i].query, convreq1.options(),
                                     &callback);
    EXPECT_FALSE(callback.found());
  }

  {
    user_dictionary::UserDictionaryStorage storage;
    data->user_dictionary->Load(storage);
    EXPECT_FALSE(data->user_dictionary->HasSuppressedEntries());
  }

  const ConversionRequest convreq2 = ConvReq(config_);
  for (size_t i = 0; i < std::size(kTestPair); ++i) {
    CheckKeyValueExistenceCallback callback(kKey, kValue);
    (d->*kTestPair[i].lookup_method)(kTestPair[i].query, convreq2.options(),
                                     &callback);
    EXPECT_TRUE(callback.found());
  }
}

TEST_F(DictionaryImplTest, DisableSpellingCorrectionTest) {
  std::unique_ptr<DictionaryData> data = CreateDictionaryData();
  DictionaryInterface* d = data->dictionary.get();

  // "あぼがど" -> "アボカド", which is in the test dictionary.
  constexpr char kKey[] = "あぼがど";
  constexpr char kValue[] = "アボカド";

  const LookupMethodAndQuery kTestPair[] = {
      {&DictionaryInterface::LookupPrefix, kKey},
      {&DictionaryInterface::LookupPredictive, "あぼ"},
  };

  // The spelling correction entry (kKey, kValue) should be found if spelling
  // correction flag is set in the config.
  config_.set_use_spelling_correction(true);
  const ConversionRequest convreq1 = ConvReq(config_);
  for (size_t i = 0; i < std::size(kTestPair); ++i) {
    CheckSpellingExistenceCallback callback(kKey, kValue);
    (d->*kTestPair[i].lookup_method)(kTestPair[i].query, convreq1.options(),
                                     &callback);
    EXPECT_TRUE(callback.found());
  }

  // Without the flag, it should be suppressed.
  config_.set_use_spelling_correction(false);
  const ConversionRequest convreq2 = ConvReq(config_);
  for (size_t i = 0; i < std::size(kTestPair); ++i) {
    CheckSpellingExistenceCallback callback(kKey, kValue);
    (d->*kTestPair[i].lookup_method)(kTestPair[i].query, convreq2.options(),
                                     &callback);
    EXPECT_FALSE(callback.found());
  }
}

TEST_F(DictionaryImplTest, DisableZipCodeConversionTest) {
  std::unique_ptr<DictionaryData> data = CreateDictionaryData();
  DictionaryInterface* d = data->dictionary.get();

  // "100-0000" -> "東京都千代田区", which is in the test dictionary.
  constexpr char kKey[] = "100-0000";
  constexpr char kValue[] = "東京都千代田区";

  const LookupMethodAndQuery kTestPair[] = {
      {&DictionaryInterface::LookupPrefix, kKey},
      {&DictionaryInterface::LookupPredictive, "100"},
  };

  // The zip code entry (kKey, kValue) should be found if the flag is set in the
  // config.
  config_.set_use_zip_code_conversion(true);
  const ConversionRequest convreq1 = ConvReq(config_);
  for (size_t i = 0; i < std::size(kTestPair); ++i) {
    CheckZipCodeExistenceCallback callback(kKey, kValue, *data->pos_matcher);
    (d->*kTestPair[i].lookup_method)(kTestPair[i].query, convreq1.options(),
                                     &callback);
    EXPECT_TRUE(callback.found());
  }

  // Without the flag, it should be suppressed.
  config_.set_use_zip_code_conversion(false);
  const ConversionRequest convreq2 = ConvReq(config_);
  for (size_t i = 0; i < std::size(kTestPair); ++i) {
    CheckZipCodeExistenceCallback callback(kKey, kValue, *data->pos_matcher);
    (d->*kTestPair[i].lookup_method)(kTestPair[i].query, convreq2.options(),
                                     &callback);
    EXPECT_FALSE(callback.found());
  }
}

TEST_F(DictionaryImplTest, HyphenlessZipcodeLookup) {
  std::unique_ptr<DictionaryData> data = CreateDictionaryData();
  DictionaryInterface* dictionary = data->dictionary.get();

  // The mock dictionary only contains "100-0000", not "1000000".
  constexpr char kOriginalKey[] = "1000000";
  constexpr char kAddress[] = "東京都千代田区";
  const LookupMethodAndQuery kPositiveCases[] = {
      {&DictionaryInterface::LookupPrefix, kOriginalKey},
      {&DictionaryInterface::LookupPrefix, "1000000です"},
      {&DictionaryInterface::LookupPredictive, kOriginalKey},
      {&DictionaryInterface::LookupExact, kOriginalKey},
  };

  config_.set_use_zip_code_conversion(true);
  const ConversionRequest enabled = ConversionRequestBuilder()
                                        .SetConfig(config_)
                                        .SetKey(kOriginalKey)
                                        .Build();
  ASSERT_TRUE(enabled.options().enable_hyphenless_zipcode_alias);
  for (const auto& test_case : kPositiveCases) {
    CheckZipCodeExistenceCallback callback(kOriginalKey, kAddress,
                                           *data->pos_matcher);
    (dictionary->*test_case.lookup_method)(test_case.query, enabled.options(),
                                           &callback);
    EXPECT_TRUE(callback.found()) << test_case.query;
  }

  // Do not match partial or overlong numeric keys, even in prefix lookup.
  constexpr absl::string_view kNonZipcodeKeys[] = {
      "100000", "10000000", "10000000です", "x1000000", "100000x",
      "1000000A", "1000000ABC", "1000000x", "1000000aです"};
  for (const absl::string_view query : kNonZipcodeKeys) {
    CheckZipCodeExistenceCallback callback(kOriginalKey, kAddress,
                                           *data->pos_matcher);
    dictionary->LookupPrefix(query, enabled.options(), &callback);
    EXPECT_FALSE(callback.found()) << query;
  }

  // Sentence conversion now permits the alias. The caller that knows the
  // lattice offset, not DictionaryImpl, checks the preceding digit boundary.
  const ConversionRequest embedded = ConversionRequestBuilder()
                                         .SetConfig(config_)
                                         .SetKey("文中1000000")
                                         .Build();
  EXPECT_TRUE(embedded.options().enable_hyphenless_zipcode_alias);
  {
    CheckZipCodeExistenceCallback callback(kOriginalKey, kAddress,
                                           *data->pos_matcher);
    dictionary->LookupPrefix(kOriginalKey, embedded.options(), &callback);
    EXPECT_TRUE(callback.found());
  }

  config_.set_use_zip_code_conversion(false);
  const ConversionRequest disabled = ConversionRequestBuilder()
                                         .SetConfig(config_)
                                         .SetKey(kOriginalKey)
                                         .Build();
  for (const auto& test_case : kPositiveCases) {
    CheckZipCodeExistenceCallback callback(kOriginalKey, kAddress,
                                           *data->pos_matcher);
    (dictionary->*test_case.lookup_method)(test_case.query, disabled.options(),
                                           &callback);
    EXPECT_FALSE(callback.found()) << test_case.query;
  }
}

TEST_F(DictionaryImplTest, DisableT13nConversionTest) {
  std::unique_ptr<DictionaryData> data = CreateDictionaryData();
  DictionaryInterface* d = data->dictionary.get();

  constexpr char kKey[] = "ぐーぐる";
  constexpr char kValue[] = "Google";

  const LookupMethodAndQuery kTestPair[] = {
      {&DictionaryInterface::LookupPrefix, kKey},
      {&DictionaryInterface::LookupPredictive, "ぐー"},
  };

  // The T13N entry (kKey, kValue) should be found if the flag is set in the
  // config.
  config_.set_use_t13n_conversion(true);
  const ConversionRequest convreq1 = ConvReq(config_);
  for (size_t i = 0; i < std::size(kTestPair); ++i) {
    CheckEnglishT13nCallback callback(kKey, kValue);
    (d->*kTestPair[i].lookup_method)(kTestPair[i].query, convreq1.options(),
                                     &callback);
    EXPECT_TRUE(callback.found());
  }

  // Without the flag, it should be suppressed.
  config_.set_use_t13n_conversion(false);
  const ConversionRequest convreq2 = ConvReq(config_);
  for (size_t i = 0; i < std::size(kTestPair); ++i) {
    CheckEnglishT13nCallback callback(kKey, kValue);
    (d->*kTestPair[i].lookup_method)(kTestPair[i].query, convreq2.options(),
                                     &callback);
    EXPECT_FALSE(callback.found());
  }
}

TEST_F(DictionaryImplTest, LookupComment) {
  std::unique_ptr<DictionaryData> data = CreateDictionaryData();
  DictionaryInterface* d = data->dictionary.get();

  {
    user_dictionary::UserDictionaryStorage storage;
    UserEntry* entry = storage.add_dictionaries()->add_entries();
    entry->set_key("key");
    entry->set_value("comment");
    entry->set_comment("UserDictionaryStub");
    entry->set_pos(user_dictionary::UserDictionary::NOUN);
    data->user_dictionary->Load(storage);
  }

  std::string comment;
  const ConversionRequest convreq = ConvReq(config_);
  EXPECT_FALSE(d->LookupComment("key", "value", convreq.options(), &comment));
  EXPECT_TRUE(comment.empty());

  // If key or value is "comment", UserDictionaryStub returns
  // "UserDictionaryStub" as comment.
  EXPECT_TRUE(d->LookupComment("key", "comment", convreq.options(), &comment));
  EXPECT_EQ(comment, "UserDictionaryStub");
}

TEST_F(DictionaryImplTest, HasKeyValue) {
  std::unique_ptr<DictionaryData> data = CreateDictionaryData();
  DictionaryInterface* d = data->dictionary.get();
  EXPECT_TRUE(d->HasKey("きょうと"));
  EXPECT_TRUE(d->HasValue("京都"));

  EXPECT_FALSE(d->HasKey("__きょうと__"));
  EXPECT_FALSE(d->HasValue("__京都__"));
}

// Stand-in for ordinary tokens only. Being visible through the system slot
// does not grant permission to use an external source in that slot.
class LexiconTestDictionary final : public DictionaryInterface {
 public:
  std::vector<Token> tokens;

  // In the prefix fixture all supplied tokens share a single reading.
  void LookupPrefix(absl::string_view key, Callback* cb) const override {
    if (!tokens.empty() && key.starts_with(tokens.front().key)) {
      LookupExact(tokens.front().key, cb);
    }
  }

  void LookupExact(absl::string_view key, Callback* cb) const override {
    bool started = false;
    for (const auto& token : tokens) {
      if (token.key != key) continue;
      if (!started) {
        if (cb->OnKey(key) != Callback::TRAVERSE_CONTINUE ||
            cb->OnActualKey(key, key, 0) != Callback::TRAVERSE_CONTINUE) {
          return;
        }
        started = true;
      }
      if (cb->OnToken(key, key, token) != Callback::TRAVERSE_CONTINUE) return;
    }
  }
};

TEST_F(DictionaryImplTest, LexiconPreferredCostIndependentOfDictionarySize) {
  auto data = CreateDictionaryData();
  auto system = std::make_unique<LexiconTestDictionary>();
  auto& words = system->tokens;
  DictionaryImpl dic(std::move(system), std::make_unique<LexiconTestDictionary>(),
                     *data->user_dictionary, *data->pos_matcher);
  user_dictionary::UserDictionaryStorage storage;
  auto* bridge = storage.add_dictionaries()->add_entries();
  bridge->set_key("はし");
  bridge->set_value("橋");
  bridge->set_pos(user_dictionary::UserDictionary::NOUN);
  bridge->set_comment("personal");
  ASSERT_TRUE(data->user_dictionary->Load(storage));
  // Keep the expected preference independent of production constants. Neither
  // the system vocabulary nor 9,999 unrelated personal entries may change it.
  auto check_bridge = [&]() {
    const auto raw = dic.LookupExactCostEntries("はし");
    ASSERT_EQ(raw.entries.size(), 1);
    EXPECT_EQ(raw.entries.front().source,
              DictionaryImpl::CostEntry::Source::kUser);
    const Token& token = raw.entries.front().token;
    EXPECT_EQ(token.value, "橋");
    EXPECT_EQ(token.cost, 4000);
    EXPECT_TRUE(token.attributes & Token::USER_DICTIONARY);
    EXPECT_TRUE(token.is_explicit_user_registration);
    std::string comment;
    EXPECT_TRUE(dic.LookupComment("はし", "橋", ConvReq(config_).options(),
                                  &comment));
    EXPECT_EQ(comment, "personal");
  };
  check_bridge();
  auto* extra = storage.add_dictionaries();
  const auto id = data->pos_matcher->GetGeneralNounId();
  for (int i = 1; i < 10000; ++i) {
    auto* entry = extra->add_entries();
    entry->set_key("むかんけい" + std::to_string(i));
    entry->set_value("語" + std::to_string(i));
    entry->set_pos(user_dictionary::UserDictionary::NOUN);
    words.emplace_back(entry->key(), entry->value(), 4000, id, id, Token::NONE);
  }
  auto has_last = [&] {
    CheckKeyValueExistenceCallback cb("むかんけい9999", "語9999");
    dic.LookupExact("むかんけい9999", ConvReq(config_).options(), &cb);
    return cb.found();
  };
  ASSERT_TRUE(has_last());
  check_bridge();
  words.clear();
  EXPECT_FALSE(has_last());
  check_bridge();
  ASSERT_TRUE(data->user_dictionary->Load(storage));
  ASSERT_TRUE(has_last());
  check_bridge();
}

TEST_F(DictionaryImplTest, LexiconSystemSlotScopeAndSuppression) {
  auto data = CreateDictionaryData();
  auto system = std::make_unique<LexiconTestDictionary>();
  auto& words = system->tokens;
  DictionaryImpl dic(std::move(system), std::make_unique<LexiconTestDictionary>(),
                     *data->user_dictionary, *data->pos_matcher);
  user_dictionary::UserDictionaryStorage storage;
  auto* entries = storage.add_dictionaries();
  auto* bridge = entries->add_entries();
  bridge->set_key("はし");
  bridge->set_value("橋");
  bridge->set_pos(user_dictionary::UserDictionary::NOUN);
  ASSERT_TRUE(data->user_dictionary->Load(storage));
  const auto id = data->pos_matcher->GetGeneralNounId();
  words.emplace_back("はし", "箸", 4000, id, id, Token::NONE);
  auto lookup = [&](bool incognito) {
    ConversionOptions options = ConvReq(config_).options();
    options.incognito_mode = incognito;
    std::vector<Token> hits;
    InlineCallback cb;
    cb.OnToken([&](absl::string_view, absl::string_view, Token token) {
      hits.push_back(std::move(token));
      return InlineCallback::TRAVERSE_CONTINUE;
    });
    dic.LookupExact("はし", options, &cb);
    return hits;
  };
  auto hits = lookup(false);
  ASSERT_EQ(hits.size(), 2);
  if (hits.front().value == "橋") std::swap(hits.front(), hits.back());
  EXPECT_EQ(hits.front().value, "箸");
  EXPECT_FALSE(hits.front().attributes & Token::USER_DICTIONARY);
  EXPECT_FALSE(hits.front().is_explicit_user_registration);
  EXPECT_EQ(hits.back().value, "橋");
  EXPECT_TRUE(hits.back().is_explicit_user_registration);

  auto prefix_has = [&](absl::string_view value, bool spelling) {
    auto options = ConvReq(config_).options();
    options.use_spelling_correction = spelling;
    CheckKeyValueExistenceCallback cb("はし", value);
    dic.LookupPrefix("はしを", options, &cb);
    return cb.found();
  };
  EXPECT_TRUE(prefix_has("橋", false));
  EXPECT_TRUE(prefix_has("箸", false));
  words.front().attributes = Token::SPELLING_CORRECTION;
  EXPECT_FALSE(prefix_has("箸", false));
  EXPECT_TRUE(prefix_has("箸", true));
  words.front().attributes = Token::NONE;

  // A system source stays visible in incognito. This is a negative control.
  const auto incognito = lookup(true);
  ASSERT_EQ(incognito.size(), 1);
  EXPECT_EQ(incognito.front().value, "箸");
  auto* hidden = entries->add_entries();
  hidden->set_key("はし");
  hidden->set_value("箸");
  hidden->set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
  ASSERT_TRUE(data->user_dictionary->Load(storage));
  hits = lookup(false);
  ASSERT_EQ(hits.size(), 1);
  EXPECT_EQ(hits.front().value, "橋");
  EXPECT_EQ(hits.front().cost, 4000);
  EXPECT_TRUE(lookup(true).empty());
  EXPECT_FALSE(prefix_has("箸", true));
  EXPECT_TRUE(prefix_has("橋", true));
  // Raw cost inspection intentionally bypasses suppression.
  EXPECT_EQ(dic.LookupExactCostEntries("はし").entries.size(), 2);

  // This layer emits both ordinary copies. Only one token is personal.
  words.emplace_back("はし", "橋", 4000, id, id, Token::NONE);
  words.emplace_back("はし", "橋", 4000, id, id, Token::NONE);
  hits = lookup(false);
  ASSERT_EQ(hits.size(), 3);
  int personal = 0;
  for (const auto& token : hits) {
    EXPECT_EQ(token.value, "橋");
    const bool user = token.attributes & Token::USER_DICTIONARY;
    EXPECT_EQ(token.is_explicit_user_registration, user);
    if (user) ++personal;
  }
  EXPECT_EQ(personal, 1);
}

namespace {

using OrdinaryEntry = OrdinaryLexicon::Entry;

std::vector<Token> FindOrdinary(const OrdinaryLexicon& index,
                                const PosMatcher& matcher,
                                const UserDictionaryInterface& user,
                                absl::string_view input, size_t budget = 32) {
  std::vector<Token> hits;
  InlineCallback cb;
  cb.OnToken([&](absl::string_view, absl::string_view, Token t) {
    EXPECT_EQ(t.attributes, Token::NONE);
    EXPECT_FALSE(t.is_explicit_user_registration);
    hits.push_back(std::move(t));
    return InlineCallback::TRAVERSE_CONTINUE;
  });
  index.LookupPrefix(input, ConversionOptions{}, matcher, user, budget, &cb);
  return hits;
}

TEST_F(DictionaryImplTest, LexiconReadingVariantsShareSuppression) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<UserPos>(dm.GetUserPosData());
  const OrdinaryEntry entries[] = {{"ﾊｼ", "橋", "名詞", 5000},
                                   {"ハシ", "橋", "名詞", 5000},
                                   {"はし", "橋", "名詞", 5000}};
  const auto index = OrdinaryLexicon::Build(*pos, entries);
  ASSERT_TRUE(index);
  auto data = CreateDictionaryData();
  ASSERT_TRUE(data->user_dictionary->Load(user_dictionary::UserDictionaryStorage{}));
  const auto find = [&] {
    return FindOrdinary(*index, *data->pos_matcher, *data->user_dictionary, "はし");
  };
  ASSERT_EQ(find().size(), 1);
  user_dictionary::UserDictionaryStorage storage;
  auto* hidden = storage.add_dictionaries()->add_entries();
  hidden->set_key("はし");
  hidden->set_value("橋");
  hidden->set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
  ASSERT_TRUE(data->user_dictionary->Load(storage));
  EXPECT_TRUE(find().empty());
}

TEST_F(DictionaryImplTest, LexiconLongerPrefixSurvivesCrowdedShortKey) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<UserPos>(dm.GetUserPosData());
  std::vector<OrdinaryEntry> rows;
  std::vector<std::string> values;
  values.reserve(65);
  auto data = CreateDictionaryData();
  user_dictionary::UserDictionaryStorage storage;
  auto* words = storage.add_dictionaries();
  for (int i = 0; i < 65; ++i) {
    values.push_back("短" + std::to_string(i));
    rows.push_back({"は", values.back(), "名詞", 5000});
    auto* hidden = words->add_entries();
    hidden->set_key("は");
    hidden->set_value(values.back());
    hidden->set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
  }
  ASSERT_TRUE(data->user_dictionary->Load(storage));
  rows.push_back({"はし", "橋", "名詞", 5000});
  const auto index = OrdinaryLexicon::Build(*pos, rows);
  ASSERT_TRUE(index);
  const auto hits = FindOrdinary(*index, *data->pos_matcher, *data->user_dictionary,
                                  "はし", 64);
  ASSERT_EQ(hits.size(), 1);
  EXPECT_EQ(hits[0].value, "橋");
}

TEST_F(DictionaryImplTest, LexiconCompletionSharesBudgetAndSuppression) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<UserPos>(dm.GetUserPosData());
  const OrdinaryEntry entries[] = {{"はし", "橋", "名詞", 5000},
                                   {"はしら", "柱", "名詞", 5000},
                                   {"はた", "旗", "名詞", 5000}};
  auto data = CreateDictionaryData();
  const auto index = OrdinaryLexicon::Build(*pos, entries);
  ASSERT_TRUE(index);
  ASSERT_TRUE(data->user_dictionary->Load(user_dictionary::UserDictionaryStorage{}));
  ConversionOptions opt;
  opt.request_type = RequestType::SUGGESTION;
  const auto find = [&](size_t limit) {
    std::vector<Token> hits;
    InlineCallback cb;
    cb.OnToken([&](absl::string_view, absl::string_view, Token t) {
      EXPECT_EQ(t.attributes, Token::NONE);
      EXPECT_FALSE(t.is_explicit_user_registration);
      hits.push_back(std::move(t));
      return InlineCallback::TRAVERSE_CONTINUE;
    });
    index->LookupPredictive("はし", opt, *data->pos_matcher,
                            *data->user_dictionary, limit, &cb, index.get());
    return hits;
  };
  EXPECT_TRUE(find(0).empty());
  EXPECT_EQ(find(1).size(), 1);
  EXPECT_EQ(find(10).size(), 2);
  opt.request_type = RequestType::PREDICTION;
  EXPECT_EQ(find(2).size(), 2);
  user_dictionary::UserDictionaryStorage storage;
  auto* hidden = storage.add_dictionaries()->add_entries();
  hidden->set_key("はし");
  hidden->set_value("橋");
  hidden->set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
  ASSERT_TRUE(data->user_dictionary->Load(storage));
  EXPECT_TRUE(find(1).empty());
  const auto filtered = find(2);
  ASSERT_EQ(filtered.size(), 1);
  EXPECT_EQ(filtered.front().value, "柱");
  opt.incognito_mode = true;
  EXPECT_TRUE(find(4).empty());
  opt.incognito_mode = false;
  opt.used_in_predictor_realtime_conversion = true;
  EXPECT_TRUE(find(4).empty());
  opt.used_in_predictor_realtime_conversion = false;
  opt.request_type = RequestType::CONVERSION;
  EXPECT_TRUE(find(4).empty());
}

TEST_F(DictionaryImplTest, LexiconDuplicateRegistrationsDoNotStarveTail) {
  auto data = CreateDictionaryData();
  auto& user = *data->user_dictionary;
  for (const bool first : {false, true}) {
    user_dictionary::UserDictionaryStorage storage;
    for (int i = 0; i < 11; ++i) {
      const int source = first ? (i + 10) % 11 : i;
      const bool unique = source == 10;
      auto* words = storage.add_dictionaries();
      for (int j = 0; j < (unique ? 1 : 10000); ++j) {
        auto* e = words->add_entries();
        e->set_key(unique ? "う" : "あ");
        e->set_value(unique ? std::string("宇")
                            : "合成" + std::to_string(source % 5 * 10000 + j));
        e->set_pos(user_dictionary::UserDictionary::NOUN);
        e->set_contextual(true);
      }
    }
    ASSERT_TRUE(user.Load(storage));
    EXPECT_FALSE(user.ContextEntriesSkipped());
    const auto index = user.ContextLexicon();
    ASSERT_TRUE(index);
    const auto rows = FindOrdinary(*index, *data->pos_matcher, user, "う");
    ASSERT_EQ(rows.size(), 1);
    EXPECT_EQ(rows.front().value, "宇");
  }
}

TEST_F(DictionaryImplTest, LexiconNormalizedDuplicateKeepsOtherConnection) {
  auto data = CreateDictionaryData();
  user_dictionary::UserDictionaryStorage storage;
  auto* words = storage.add_dictionaries();
  using Pos = user_dictionary::UserDictionary;
  for (auto type : {Pos::NOUN, Pos::PROPER_NOUN}) {
    for (const auto* key : {"はし", "ハシ"}) {
      auto* e = words->add_entries();
      e->set_key(key);
      e->set_value("橋");
      e->set_pos(type);
      e->set_contextual(true);
    }
  }
  auto& user = *data->user_dictionary;
  ASSERT_TRUE(user.Load(storage));
  const auto index = user.ContextLexicon();
  ASSERT_TRUE(index);
  const auto rows = FindOrdinary(*index, *data->pos_matcher, user, "はし");
  ASSERT_EQ(rows.size(), 2);
  EXPECT_NE(rows[0].lid, rows[1].lid);
}

TEST_F(DictionaryImplTest, LexiconPrefixRangePreservesSecondSourceAndShortKey) {
  auto data = CreateDictionaryData();
  ASSERT_TRUE(data->user_dictionary->Load(user_dictionary::UserDictionaryStorage{}));
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<UserPos>(dm.GetUserPosData());
  const OrdinaryEntry a[] = {{"みどり", "緑", "名詞", 5000}};
  const OrdinaryEntry b[] = {{"あ", "亜", "名詞", 5000},
                              {"あい", "愛", "名詞", 5000}};
  const auto left = OrdinaryLexicon::Build(*pos, a);
  const auto right = OrdinaryLexicon::Build(*pos, b);
  ASSERT_TRUE(left && right);
  for (const bool reverse : {true, false}) {
    std::vector<std::string> values;
    InlineCallback cb;
    cb.OnToken([&](absl::string_view, absl::string_view, Token t) {
      values.push_back(t.value);
      return InlineCallback::TRAVERSE_CONTINUE;
    });
    // Longer than the last key lexicographically, but "あ" is a prefix.
    (reverse ? left : right)->LookupPrefix(
        "あう", ConversionOptions{}, *data->pos_matcher, *data->user_dictionary,
        64, &cb, (reverse ? right : left).get());
    EXPECT_EQ(values, std::vector<std::string>{"亜"});
  }
}

TEST_F(DictionaryImplTest, LexiconMergeContextAndFileSharesBudget) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<UserPos>(dm.GetUserPosData());
  const OrdinaryEntry entries[] = {
      {"はし", "橋", "名詞", OrdinaryLexicon::kWordCost},
      {"はし", "箸", "名詞", OrdinaryLexicon::kWordCost}};
  const auto file = OrdinaryLexicon::Build(*pos, entries);
  ASSERT_TRUE(file);
  auto data = CreateDictionaryData();
  user_dictionary::UserDictionaryStorage storage;
  auto* e = storage.add_dictionaries()->add_entries();
  e->set_key("ハシ");
  e->set_value("橋");
  e->set_pos(user_dictionary::UserDictionary::NOUN);
  e->set_contextual(true);
  ASSERT_TRUE(data->user_dictionary->Load(storage));
  const auto personal = data->user_dictionary->ContextLexicon();
  ASSERT_TRUE(personal);
  const auto collect = [&](const OrdinaryLexicon& first,
                           const OrdinaryLexicon& second, size_t budget) {
    std::vector<std::string> values;
    InlineCallback cb;
    cb.OnToken([&](absl::string_view, absl::string_view, Token token) {
      EXPECT_EQ(token.attributes, Token::NONE);
      EXPECT_FALSE(token.is_explicit_user_registration);
      values.push_back(token.value);
      return InlineCallback::TRAVERSE_CONTINUE;
    });
    first.LookupPrefix("はしを", ConversionOptions{}, *data->pos_matcher,
                       *data->user_dictionary, budget, &cb, &second);
    return values;
  };
  const std::vector<std::string> both{"橋", "箸"};
  EXPECT_EQ(collect(*file, *personal, 2), both);
  EXPECT_EQ(collect(*personal, *file, 10), both);
  EXPECT_EQ(collect(*file, *personal, 1), std::vector<std::string>{"橋"});
  EXPECT_TRUE(collect(*file, *personal, 0).empty());
}

TEST_F(DictionaryImplTest, LexiconSnapshotSourceRemovalAndPersonalIsolation) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<UserPos>(dm.GetUserPosData());
  const OrdinaryEntry a{"はし", "橋", "名詞", 4100};
  const OrdinaryEntry b{"はし", "橋", "名詞", 4100};
  const OrdinaryEntry only_a{"はし", "箸", "名詞", 4300};
  const OrdinaryEntry only_b{"はし", "端", "名詞", 4200};
  const std::vector<std::vector<OrdinaryEntry>> active = {
      {}, {a, only_a}, {a, only_a, b, only_b}, {b, only_b, a, only_a},
      {b, only_b}, {}};
  const std::vector<std::vector<std::string>> expected = {
      {}, {"橋", "箸"}, {"橋", "端", "箸"}, {"橋", "端", "箸"}, {"橋", "端"}, {}};
  auto data = CreateDictionaryData();
  ASSERT_TRUE(data->user_dictionary->Load(user_dictionary::UserDictionaryStorage{}));
  for (bool personal : {false, true}) {
    user_dictionary::UserDictionaryStorage storage;
    auto* dict = storage.add_dictionaries();
    if (personal) {
      auto* word = dict->add_entries();
      word->set_key("はし");
      word->set_value("橋");
      word->set_pos(user_dictionary::UserDictionary::NOUN);
    }
    ASSERT_TRUE(data->user_dictionary->Load(storage));
    for (size_t i = 0; i < active.size(); ++i) {
      SCOPED_TRACE(i);
      auto index = OrdinaryLexicon::Build(*pos, active[i]);
      ASSERT_TRUE(index);
      std::vector<std::string> values;
      for (const Token& t : FindOrdinary(*index, *data->pos_matcher,
                                         *data->user_dictionary, "はしを")) {
        values.push_back(t.value);
      }
      EXPECT_EQ(values, expected[i]);
      int count = 0;
      InlineCallback cb;
      cb.OnToken([&](absl::string_view, absl::string_view, Token t) {
        EXPECT_EQ(t.cost, 4000);
        EXPECT_TRUE(t.is_explicit_user_registration);
        ++count;
        return InlineCallback::TRAVERSE_CONTINUE;
      });
      data->user_dictionary->LookupExact("はし", &cb);
      EXPECT_EQ(count, personal ? 1 : 0);
    }
  }
}

TEST_F(DictionaryImplTest, LexiconFormsDistinctCostsAndSuppression) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<UserPos>(dm.GetUserPosData());
  auto data = CreateDictionaryData();
  ASSERT_TRUE(data->user_dictionary->Load(user_dictionary::UserDictionaryStorage{}));
  const OrdinaryEntry entries[] = {
      {"すいた", "吹田", "姓", 4400}, {"すいた", "吹田", "地名", 4400},
      {"わらう", "嗤う", "動詞ワ行五段", 4700},
      {"はし", "橋", "名詞", 4900}, {"はし", "橋", "名詞", 4200}};
  auto index = OrdinaryLexicon::Build(*pos, entries);
  ASSERT_TRUE(index);
  auto find = [&](absl::string_view input) {
    return FindOrdinary(*index, *data->pos_matcher, *data->user_dictionary,
                        input);
  };
  auto place = find("すいた");
  ASSERT_EQ(place.size(), 2);
  EXPECT_NE(place[0].lid, place[1].lid);
  auto forms = find("わらえ");
  ASSERT_EQ(forms.size(), 2);
  EXPECT_EQ(forms[0].value, "嗤え");
  EXPECT_EQ(forms[1].value, "嗤え");
  EXPECT_NE(forms[0].rid, forms[1].rid);
  auto hits = find("はし");
  ASSERT_EQ(hits.size(), 2);
  EXPECT_EQ(hits[0].cost, 4200);
  EXPECT_EQ(hits[1].cost, 4900);
  user_dictionary::UserDictionaryStorage storage;
  auto* hidden = storage.add_dictionaries()->add_entries();
  hidden->set_key("はし");
  hidden->set_value("橋");
  hidden->set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
  ASSERT_TRUE(data->user_dictionary->Load(storage));
  EXPECT_TRUE(find("はし").empty());
  EXPECT_EQ(find("すいた").size(), 2);
}

TEST_F(DictionaryImplTest, LexiconSnapshotRejectsInvalidBatchAndOwnsStrings) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<UserPos>(dm.GetUserPosData());
  auto data = CreateDictionaryData();
  ASSERT_TRUE(data->user_dictionary->Load(user_dictionary::UserDictionaryStorage{}));
  std::string value = "橋";
  const OrdinaryEntry good{"はし", value, "名詞", 4100};
  const std::vector<OrdinaryEntry> invalid = {
      {"", "橋", "名詞", 4100}, {"はし", "", "名詞", 4100},
      {"はし", "橋", "名詞", -1}, {"はし", "橋", "名詞", 32768},
      {"はし", "橋", "短縮よみ", 4100}, {"はし", "橋", "抑制単語", 4100},
      {"はし", "橋", "サジェストのみ", 4100}, {"はし", "橋", "未知品詞", 4100},
      {"はし", "橋\n", "名詞", 4100}, {"はし", "\xff", "名詞", 4100}};
  for (const auto& bad : invalid) {
    const OrdinaryEntry batch[] = {good, bad};
    EXPECT_FALSE(OrdinaryLexicon::Build(*pos, batch));
  }
  const OrdinaryEntry batch[] = {good};
  auto index = OrdinaryLexicon::Build(*pos, batch);
  ASSERT_TRUE(index);
  value = "別";
  auto hits = FindOrdinary(*index, *data->pos_matcher, *data->user_dictionary,
                           "はし");
  ASSERT_EQ(hits.size(), 1);
  EXPECT_EQ(hits.front().value, "橋");
}

TEST_F(DictionaryImplTest, LexiconTraversalStopsAndSkipsDisallowedRequests) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<UserPos>(dm.GetUserPosData());
  auto data = CreateDictionaryData();
  ASSERT_TRUE(data->user_dictionary->Load(user_dictionary::UserDictionaryStorage{}));
  const OrdinaryEntry entries[] = {{"はし", "橋", "名詞", 4100},
                                   {"はし", "箸", "名詞", 4100},
                                   {"はしば", "橋場", "名詞", 4100}};
  auto index = OrdinaryLexicon::Build(*pos, entries);
  ASSERT_TRUE(index);
  using Callback = DictionaryInterface::Callback;
  struct Counter : Callback {
    int keys = 0;
    int tokens = 0;
    ResultType action = TRAVERSE_CONTINUE;
    ResultType OnKey(absl::string_view) override {
      ++keys;
      return TRAVERSE_CONTINUE;
    }
    ResultType OnToken(absl::string_view, absl::string_view, Token) override {
      ++tokens;
      return action;
    }
  };
  auto probe = [&](ConversionOptions options, size_t budget,
                   Callback::ResultType action, int keys, int tokens) {
    Counter cb;
    cb.action = action;
    index->LookupPrefix("はしば", options, *data->pos_matcher,
                        *data->user_dictionary, budget, &cb);
    EXPECT_EQ(cb.keys, keys);
    EXPECT_EQ(cb.tokens, tokens);
  };
  probe({}, 0, Callback::TRAVERSE_CONTINUE, 0, 0);
  probe({}, 1, Callback::TRAVERSE_CONTINUE, 1, 1);
  probe({}, 8, Callback::TRAVERSE_CONTINUE, 2, 3);
  probe({}, 8, Callback::TRAVERSE_DONE, 1, 1);
  probe({}, 8, Callback::TRAVERSE_CULL, 1, 1);
  probe({}, 8, Callback::TRAVERSE_NEXT_KEY, 2, 2);
  for (auto type : {RequestType::SUGGESTION, RequestType::PREDICTION,
                    RequestType::REVERSE_CONVERSION}) {
    probe({.request_type = type}, 8, Callback::TRAVERSE_CONTINUE, 0, 0);
  }
  probe({.incognito_mode = true}, 8, Callback::TRAVERSE_CONTINUE, 0, 0);
  probe({.used_in_predictor_realtime_conversion = true}, 8,
        Callback::TRAVERSE_CONTINUE, 0, 0);
}

}  // namespace

TEST_F(DictionaryImplTest, CostLookupSeparatesSourcesAndIgnoresValueDictionary) {
  auto data = CreateDictionaryData();
  user_dictionary::UserDictionaryStorage storage;
  UserEntry* user_entry = storage.add_dictionaries()->add_entries();
  user_entry->set_key("てすとよみ");
  user_entry->set_value("ユーザー語");
  user_entry->set_pos(user_dictionary::UserDictionary::NOUN);
  ASSERT_TRUE(data->user_dictionary->Load(storage));

  DictionaryImpl dictionary(
      std::make_unique<SingleTokenDictionary>(
          Token("てすとよみ", "システム語", 4800, 1, 2, 0)),
      std::make_unique<SingleTokenDictionary>(
          Token("てすとよみ", "値辞書の合成語", 100, 3, 4, 0)),
      *data->user_dictionary, *data->pos_matcher);

  const auto result = dictionary.LookupExactCostEntries("てすとよみ");
  ASSERT_EQ(result.entries.size(), 2);
  EXPECT_FALSE(result.system_truncated);
  EXPECT_FALSE(result.user_truncated);

  const auto& system_entry = result.entries[0];
  EXPECT_EQ(system_entry.source, DictionaryImpl::CostEntry::Source::kSystem);
  EXPECT_EQ(system_entry.token.key, "てすとよみ");
  EXPECT_EQ(system_entry.token.value, "システム語");
  EXPECT_EQ(system_entry.token.cost, 4800);
  EXPECT_EQ(system_entry.token.lid, 1);
  EXPECT_EQ(system_entry.token.rid, 2);

  const auto& actual_user_entry = result.entries[1];
  EXPECT_EQ(actual_user_entry.source,
            DictionaryImpl::CostEntry::Source::kUser);
  EXPECT_EQ(actual_user_entry.token.key, "てすとよみ");
  EXPECT_EQ(actual_user_entry.token.value, "ユーザー語");
  EXPECT_GT(actual_user_entry.token.cost, 0);
  EXPECT_TRUE(actual_user_entry.token.attributes & Token::USER_DICTIONARY);
}

TEST_F(DictionaryImplTest, CostLookupLimitsSourcesIndependently) {
  auto data = CreateDictionaryData();
  user_dictionary::UserDictionaryStorage storage;
  for (const char* value : {"ユーザー語一", "ユーザー語二"}) {
    UserEntry* entry = storage.add_dictionaries()->add_entries();
    entry->set_key("てすとよみ");
    entry->set_value(value);
    entry->set_pos(user_dictionary::UserDictionary::NOUN);
  }
  ASSERT_TRUE(data->user_dictionary->Load(storage));

  DictionaryImpl dictionary(
      std::make_unique<SingleTokenDictionary>(
          Token("てすとよみ", "システム語", 4800, 1, 2, 0)),
      std::make_unique<SingleTokenDictionary>(
          Token("てすとよみ", "値辞書の合成語", 100, 3, 4, 0)),
      *data->user_dictionary, *data->pos_matcher);

  const auto limited = dictionary.LookupExactCostEntries("てすとよみ", 1);
  ASSERT_EQ(limited.entries.size(), 2);
  EXPECT_EQ(limited.entries[0].source,
            DictionaryImpl::CostEntry::Source::kSystem);
  EXPECT_EQ(limited.entries[1].source,
            DictionaryImpl::CostEntry::Source::kUser);
  EXPECT_FALSE(limited.system_truncated);
  EXPECT_TRUE(limited.user_truncated);

  const auto all = dictionary.LookupExactCostEntries("てすとよみ", 2);
  EXPECT_EQ(all.entries.size(), 3);
  EXPECT_FALSE(all.system_truncated);
  EXPECT_FALSE(all.user_truncated);
  const auto none = dictionary.LookupExactCostEntries("てすとよみ", 0);
  EXPECT_TRUE(none.entries.empty());
  EXPECT_FALSE(none.system_truncated);
  EXPECT_FALSE(none.user_truncated);
}

TEST_F(DictionaryImplTest, CostLookupRequiresExactNonEmptyReading) {
  auto data = CreateDictionaryData();
  DictionaryImpl* dictionary =
      static_cast<DictionaryImpl*>(data->dictionary.get());
  EXPECT_TRUE(dictionary->LookupExactCostEntries("").entries.empty());
  EXPECT_TRUE(dictionary->LookupExactCostEntries("__きょうと__").entries.empty());
  const auto exact = dictionary->LookupExactCostEntries("きょうと");
  EXPECT_TRUE(std::any_of(
      exact.entries.begin(), exact.entries.end(),
      [](const DictionaryImpl::CostEntry& entry) {
        return entry.source == DictionaryImpl::CostEntry::Source::kSystem &&
               entry.token.key == "きょうと";
      }));
}

TEST_F(DictionaryImplTest, CostLookupDoesNotExposeSuggestionOnlyUserWords) {
  auto data = CreateDictionaryData();
  user_dictionary::UserDictionaryStorage storage;
  UserEntry* entry = storage.add_dictionaries()->add_entries();
  entry->set_key("てすとよみ");
  entry->set_value("サジェスト専用");
  entry->set_pos(user_dictionary::UserDictionary::SUGGESTION_ONLY);
  ASSERT_TRUE(data->user_dictionary->Load(storage));
  DictionaryImpl dictionary(
      std::make_unique<SingleTokenDictionary>(
          Token("べつのよみ", "システム語", 1000, 1, 2, 0)),
      std::make_unique<SingleTokenDictionary>(
          Token("べつのよみ", "値辞書の合成語", 100, 3, 4, 0)),
      *data->user_dictionary, *data->pos_matcher);
  EXPECT_TRUE(dictionary.LookupExactCostEntries("てすとよみ").entries.empty());
}

}  // namespace dictionary
}  // namespace mozc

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

#include "converter/immutable_converter.h"

#ifdef __APPLE__
#include <sys/resource.h>
#endif

#include <chrono>
#include <cstddef>
#include <cstring>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "converter/lexicon_watcher.h"
#include "protocol/user_dictionary_storage.pb.h"
#include "base/container/tuple.h"
#include "base/util.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/inner_segment.h"
#include "converter/lattice.h"
#include "converter/lexicon_conversion.h"
#include "converter/lexicon_reload.h"
#include "converter/node.h"
#include "converter/segments.h"
#include "converter/segments_matchers.h"
#include "data_manager/testing/mock_data_manager.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/dictionary_text.h"
#include "dictionary/lexicon_tsv.h"
#include "dictionary/local_lexicon_file.h"
#include "dictionary/ordinary_lexicon.h"
#include "dictionary/user_pos.h"
#include "engine/modules.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "request/options.h"
#include "request/request_test_util.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/test_peer.h"

namespace mozc {

class ImmutableConverterTestPeer : testing::TestPeer<ImmutableConverter> {
 public:
  explicit ImmutableConverterTestPeer(ImmutableConverter& converter)
      : testing::TestPeer<ImmutableConverter>(converter) {}

  // Make them public via peer class.
  PEER_METHOD(MakeLattice);
  PEER_METHOD(Viterbi);
  PEER_METHOD(InsertDummyCandidates);
  PEER_METHOD(ApplyFunctionalKanaGuard);
};

namespace {

using converter::Attribute;
using converter::Candidate;
using dictionary::DictionaryInterface;
using ::testing::StrEq;

void SetCandidate(std::string key, std::string value, Segment* segment) {
  segment->set_key(key);
  Candidate* candidate = segment->add_candidate();
  candidate->key = key;
  candidate->value = value;
  candidate->content_key = std::move(key);
  candidate->content_value = std::move(value);
}

int GetCandidateIndexByValue(absl::string_view value, const Segment& segment) {
  for (size_t i = 0; i < segment.candidates_size(); ++i) {
    if (segment.candidate(i).value == value) {
      return i;
    }
  }
  return -1;  // not found
}

class MockDataAndImmutableConverter {
 public:
  // Initializes data and immutable converter with given dictionaries. If
  // nullptr is passed, the default mock dictionary is used. This class owns the
  // first argument dictionary but doesn't the second because the same
  // dictionary may be passed to the arguments.
  MockDataAndImmutableConverter() {
    modules_ =
        engine::Modules::Create(std::make_unique<testing::MockDataManager>())
            .value();
    immutable_converter_ = std::make_unique<ImmutableConverter>(*modules_);
    CHECK(immutable_converter_);
  }

  MockDataAndImmutableConverter(
      std::unique_ptr<DictionaryInterface> dictionary,
      std::unique_ptr<DictionaryInterface> suffix_dictionary) {
    modules_ = engine::ModulesPresetBuilder()
                   .PresetDictionary(std::move(dictionary))
                   .PresetSuffixDictionary(std::move(suffix_dictionary))
                   .Build(std::make_unique<testing::MockDataManager>())
                   .value();
    immutable_converter_ = std::make_unique<ImmutableConverter>(*modules_);
    CHECK(immutable_converter_);
  }

  ImmutableConverter* GetConverter() { return immutable_converter_.get(); }
  const dictionary::PosMatcher& GetPosMatcher() const {
    return modules_->GetPosMatcher();
  }
  ImmutableConverterTestPeer GetConverterTestPeer() {
    return ImmutableConverterTestPeer(*immutable_converter_);
  }

 private:
  std::unique_ptr<engine::Modules> modules_;
  std::unique_ptr<ImmutableConverter> immutable_converter_;
};

}  // namespace

namespace {

class LexiconLatticeTest : public testing::TestWithTempUserProfile {};

// Supply only the forms required by the two sentences. No ranking policy or
// permission check is implemented by this test double.
class LexiconSentenceDictionary final : public DictionaryInterface {
 public:
  std::vector<dictionary::Token> tokens;
  mutable int verb_lookups = 0;

  void LookupPrefix(absl::string_view key, const ConversionOptions& options,
                    Callback* cb) const override {
    if (key.starts_with("ほか")) ++verb_lookups;
    for (const auto& token : tokens) {
      if (!key.starts_with(token.key)) continue;
      EXPECT_EQ(options.request_type, ConversionRequest::CONVERSION);
      if (cb->OnKey(token.key) != Callback::TRAVERSE_CONTINUE ||
          cb->OnActualKey(token.key, token.key, 0) !=
              Callback::TRAVERSE_CONTINUE) {
        return;
      }
      cb->OnToken(token.key, token.key, token);
      return;  // At most one matching key and one token per key here.
    }
  }
};

TEST_F(LexiconLatticeTest, LexiconOrdinaryVerbConnectsToBothAuxiliaries) {
  testing::MockDataManager data;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(data.GetUserPosData());
  auto source = std::make_unique<LexiconSentenceDictionary>();
  auto* input = source.get();
  // Neighbor IDs are local to data/test/dictionary/id.def. Low fixture costs
  // distinguish this route from single-kana fallback without tuning production.
  auto add = [&](absl::string_view key, absl::string_view value, int id) {
    input->tokens.emplace_back(key, value, 100, id, id, dictionary::Token::NONE);
  };
  add("ふるい", "古い", 2376);
  add("はこ", "箱", 1939);
  add("を", "を", 392);
  add("た", "た", 161);
  add("ない", "ない", 220);
  MockDataAndImmutableConverter modules(std::move(source), nullptr);
  auto converter = modules.GetConverterTestPeer();
  const ConversionOptions options;
  auto check = [&](const std::string& stem, const std::string& ending,
                   bool supplied) {
    SCOPED_TRACE(stem);
    SCOPED_TRACE(supplied);
    const std::string key = "ふるいはこを" + stem + ending;
    Segments segments;
    auto* segment = segments.add_segment();
    segment->set_segment_type(Segment::FREE);
    segment->set_key(key);
    Lattice lattice;
    input->verb_lookups = 0;
    ASSERT_TRUE(converter.MakeLattice(options, &segments, &lattice));
    ASSERT_GT(input->verb_lookups, 0);
    ASSERT_TRUE(converter.Viterbi(options, segments, &lattice));
    bool used = false;
    std::string surface;
    for (const Node* n = lattice.bos_node()->next; n != lattice.eos_node();
         n = n->next) {
      ASSERT_NE(n, nullptr);
      surface += n->value;
      if (n->key != stem) continue;
      used = true;
      EXPECT_EQ(n->value, stem);
      ASSERT_NE(n->prev, nullptr);
      ASSERT_NE(n->next, nullptr);
      EXPECT_EQ(n->prev->key, "を");
      EXPECT_EQ(n->next->key, ending);
      EXPECT_FALSE(n->attributes & Node::USER_DICTIONARY);
      EXPECT_FALSE(n->attributes & Node::NO_VARIANTS_EXPANSION);
    }
    // Fallback can produce the same kana. The actual node must be present.
    EXPECT_EQ(used, supplied);
    if (supplied) EXPECT_EQ(surface, "古い箱を" + stem + ending);
  };
  check("ほかし", "た", false);
  check("ほかさ", "ない", false);
  for (const auto& form : pos->GetTokens("ほかす", "ほかす", "動詞サ行五段")) {
    if (form.key == "ほかし" || form.key == "ほかさ") {
      add(form.key, form.value, form.id);
    }
  }
  ASSERT_EQ(input->tokens.size(), 7);
  check("ほかし", "た", true);
  check("ほかさ", "ない", true);
}

}  // namespace

namespace {

commands::Context NormalLexiconContext() {
  commands::Context context;
  context.set_input_field_type(commands::Context::NORMAL);
  context.set_is_private_input(false);
  context.set_local_lexicon_normal_input(true);
  return context;
}

auto TestLexicon(absl::Span<const dictionary::OrdinaryLexicon::Entry> entries) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  return dictionary::OrdinaryLexicon::Build(*pos, entries);
}

std::unique_ptr<Segments> ExplicitDraft(const engine::Modules& modules,
                                      const dictionary::OrdinaryLexicon& index,
                                      const ConversionRequest& request) {
  if (!LexiconConversion::Eligible(request)) return nullptr;
  ImmutableConverter converter(modules);
  auto draft = std::make_unique<Segments>();
  draft->InitForConvert(request.key());
  if (!converter.ConvertWithLexicon(request.options(), draft.get(),
                                    {&index, nullptr})) return nullptr;
  return draft;
}

TEST_F(LexiconLatticeTest, LexiconExplicitDraftIsLocalAndRemovable) {
  auto modules = engine::ModulesPresetBuilder()
                     .PresetDictionary(std::make_unique<LexiconSentenceDictionary>())
                     .Build(std::make_unique<testing::MockDataManager>())
                     .value();
  modules->GetUserDictionary().WaitForReloader();
  const dictionary::OrdinaryLexicon::Entry entries[] = {
      {"ぬめれそ", "架空語甲", "名詞", 100}};
  auto enabled = TestLexicon(entries);
  auto empty = TestLexicon({});
  ASSERT_TRUE(enabled);
  ASSERT_TRUE(empty);
  const auto req = ConversionRequestBuilder()
                       .SetContext(NormalLexiconContext())
                       .SetKey("ぬめれそ")
                       .Build();
  auto contains = [](const Segments& result) {
    for (size_t i = 0; i < result.conversion_segments_size(); ++i) {
      const Segment& segment = result.conversion_segment(i);
      const int rank = GetCandidateIndexByValue("架空語甲", segment);
      if (rank >= 0) {
        EXPECT_FALSE(segment.candidate(rank).attributes &
                     Attribute::USER_DICTIONARY);
        return true;
      }
    }
    return false;
  };
  const auto before = ExplicitDraft(*modules, *empty, req);
  const auto during = ExplicitDraft(*modules, *enabled, req);
  const auto removed = ExplicitDraft(*modules, *empty, req);
  ASSERT_TRUE(before);
  ASSERT_TRUE(during);
  ASSERT_TRUE(removed);
  EXPECT_FALSE(contains(*before));
  EXPECT_TRUE(contains(*during));
  EXPECT_FALSE(contains(*removed));
  ImmutableConverter ordinary(*modules);
  Segments separate;
  separate.add_segment()->set_key(req.key());
  ASSERT_TRUE(ordinary.Convert(req.options(), &separate));
  EXPECT_FALSE(contains(separate));
}

TEST_F(LexiconLatticeTest, LexiconDraftRejectsIndirectOrPrivateRequests) {
  auto dict = std::make_unique<LexiconSentenceDictionary>();
  auto* observer = dict.get();
  auto modules = engine::ModulesPresetBuilder()
                     .PresetDictionary(std::move(dict))
                     .Build(std::make_unique<testing::MockDataManager>())
                     .value();
  modules->GetUserDictionary().WaitForReloader();
  const dictionary::OrdinaryLexicon::Entry entries[] = {
      {"ほかす", "ほかす", "動詞サ行五段", 100}};
  auto experiment = TestLexicon(entries);
  ASSERT_TRUE(experiment);
  auto ctx = NormalLexiconContext();
  config::Config cfg;
  commands::Request client;
  auto run = [&](ConversionOptions options) {
    return ExplicitDraft(*modules, *experiment, ConversionRequestBuilder()
                                           .SetRequest(client)
                                           .SetContext(ctx)
                                           .SetConfig(cfg)
                                           .SetOptions(options)
                                           .SetKey("ほかした")
                                           .Build());
  };
  observer->verb_lookups = 0;
  for (auto type : {RequestType::SUGGESTION, RequestType::PREDICTION,
                    RequestType::PARTIAL_SUGGESTION, RequestType::PARTIAL_PREDICTION,
                    RequestType::REVERSE_CONVERSION}) {
    EXPECT_FALSE(run({.request_type = type}));
  }
  EXPECT_FALSE(run({.composer_key_selection = PREDICTION_KEY}));
  EXPECT_FALSE(run({.used_in_predictor_realtime_conversion = true}));
  EXPECT_FALSE(run({.use_already_typing_corrected_key = true}));
  EXPECT_FALSE(run({.enable_verified_suggestion_segment_learning = true}));
  EXPECT_FALSE(run({.incognito_mode = true}));
  client.set_is_incognito_mode(true);
  EXPECT_FALSE(run({}));
  client.clear_is_incognito_mode();
  cfg.set_incognito_mode(true);
  EXPECT_FALSE(run({}));
  cfg.Clear();
  EXPECT_EQ(observer->verb_lookups, 0);
  cfg.set_use_mitsume_unified_ranking(true);
  EXPECT_TRUE(run({}));
  cfg.Clear();
  cfg.set_use_zenz_live_correction(true);
  EXPECT_TRUE(run({}));
  cfg.Clear();
  cfg.set_use_live_conversion(true);
  EXPECT_TRUE(run({}));
  EXPECT_GT(observer->verb_lookups, 0);
  observer->verb_lookups = 0;
  cfg.Clear();
  ctx.set_is_private_input(true);
  EXPECT_FALSE(run({}));
  ctx.clear_is_private_input();
  ctx.clear_local_lexicon_normal_input();
  EXPECT_FALSE(run({}));
  ctx.set_is_private_input(false);
  ctx.set_local_lexicon_normal_input(true);
  ctx.set_input_field_type(commands::Context::PASSWORD);
  EXPECT_FALSE(run({}));
  ctx.clear_input_field_type();
  ctx.clear_local_lexicon_normal_input();
  EXPECT_FALSE(run({}));
  EXPECT_EQ(observer->verb_lookups, 0);
  ctx = NormalLexiconContext();
  ASSERT_TRUE(run({}));
  EXPECT_GT(observer->verb_lookups, 0);
}

TEST_F(LexiconLatticeTest, LexiconSnapshotVerbInSentence) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  const dictionary::OrdinaryLexicon::Entry entries[] = {
      {"ほかす", "ほかす", "動詞サ行五段", 100}};
  auto snapshot = dictionary::OrdinaryLexicon::Build(*pos, entries);
  ASSERT_TRUE(snapshot);
  auto source = std::make_unique<LexiconSentenceDictionary>();
  source->tokens.emplace_back("はこ", "箱", 100, 1939, 1939, dictionary::Token::NONE);
  source->tokens.emplace_back("を", "を", 100, 392, 392, dictionary::Token::NONE);
  source->tokens.emplace_back("た", "た", 100, 161, 161, dictionary::Token::NONE);
  source->tokens.emplace_back("ない", "ない", 100, 220, 220, dictionary::Token::NONE);
  MockDataAndImmutableConverter modules(std::move(source), nullptr);
  auto peer = modules.GetConverterTestPeer();
  auto check = [&](const std::string& stem, const std::string& ending,
                   bool enabled) {
    Segments segments;
    segments.add_segment()->set_key("はこを" + stem + ending);
    Lattice lattice;
    const ConversionOptions options;
    const dictionary::OrdinaryLexicon::Sources sources{snapshot.get(), nullptr};
    ASSERT_TRUE(peer.MakeLattice(options, &segments, &lattice,
                                 enabled ? &sources : nullptr));
    ASSERT_TRUE(peer.Viterbi(options, segments, &lattice));
    bool found = false;
    for (const Node* n = lattice.bos_node()->next; n != lattice.eos_node();
         n = n->next) {
      ASSERT_NE(n, nullptr);
      if (n->key != stem) continue;
      found = true;
      ASSERT_NE(n->prev, nullptr);
      ASSERT_NE(n->next, nullptr);
      EXPECT_EQ(n->prev->key, "を");
      EXPECT_EQ(n->next->key, ending);
      EXPECT_FALSE(n->attributes & Node::USER_DICTIONARY);
    }
    EXPECT_EQ(found, enabled);
  };
  for (bool enabled : {false, true, false}) {
    check("ほかし", "た", enabled);
    check("ほかさ", "ない", enabled);
  }
}

}  // namespace

namespace {

using dictionary::LexiconTsv;

TEST_F(LexiconLatticeTest, LexiconRegistrationNamesAreNotPaths) {
  EXPECT_TRUE(dictionary::ValidLexiconId("common-1_a"));
  EXPECT_TRUE(dictionary::ValidLexiconId(std::string(48, 'x')));
  for (const auto& id : std::vector<std::string>{
           "", ".", "..", "../a", "/tmp/a", "a.tsv", "a:b", "x\\y",
           "C:\\file", "\\\\remote\\share", "A", "a b", std::string(49, 'a'),
           std::string("a\0b", 3)}) {
    EXPECT_FALSE(dictionary::ValidLexiconId(id));
  }
}

std::optional<std::string> ReadTestStream(std::istream& input, size_t size) {
  if (size > LexiconTsv::kMaxBytes || !input.good() ||
      input.exceptions() != std::ios_base::goodbit) {
    return std::nullopt;
  }
  std::string bytes(size, '\0');
  if (!input.read(bytes.data(), static_cast<std::streamsize>(size)) ||
      input.peek() != std::char_traits<char>::eof() || !input.eof() ||
      input.bad()) {
    return std::nullopt;
  }
  return bytes;
}

TEST_F(LexiconLatticeTest, LexiconStreamRequiresExactBoundedRead) {
  const std::string row = "ぬめれそ\t架空語甲\t名詞\n";
  std::istringstream file(row);
  auto bytes = ReadTestStream(file, row.size());
  ASSERT_TRUE(bytes);
  EXPECT_EQ(*bytes, row);
  std::istringstream truncated(row);
  EXPECT_FALSE(ReadTestStream(truncated, row.size() + 1));
  std::istringstream longer(row);
  EXPECT_FALSE(ReadTestStream(longer, row.size() - 1));
  std::istringstream large(row);
  EXPECT_FALSE(ReadTestStream(large, LexiconTsv::kMaxBytes + 1));
  EXPECT_EQ(large.tellg(), std::streampos(0));
  large.setstate(std::ios::badbit);
  EXPECT_FALSE(ReadTestStream(large, 0));
  std::istringstream empty;
  ASSERT_TRUE(ReadTestStream(empty, 0));
}

TEST_F(LexiconLatticeTest, LexiconThreeColumnFramingAndLimits) {
  const std::string row = "ぬめれそ\t架空語甲\t名詞";
  const auto bytes = "\xef\xbb\xbf" + row + "\r\n" + row;
  auto rows = LexiconTsv::Split(bytes, 2);
  ASSERT_TRUE(rows);
  ASSERT_EQ(rows->size(), 2);
  EXPECT_EQ(rows->front().value, "架空語甲");
  EXPECT_EQ(rows->back().pos, "名詞");
  EXPECT_FALSE(LexiconTsv::Split(bytes, 1));
  for (const auto& invalid : std::vector<std::string>{
           "よみ\t表記", row + "\t100", row + "\t", row + "\r",
           row + "\n\n", "a\tb\t", "a\t\tc", "\tb\tc", row + '\0',
           row + "\xef\xbb\xbf", std::string(256, 'a') + "\tb\tc"}) {
    EXPECT_FALSE(LexiconTsv::Split(invalid, 2));
  }
}

constexpr char kLexiconA[] = "ぬめれそ\t架空語甲\t名詞\n";
constexpr char kLexiconB[] = "るせれも\t架空語乙\t名詞\n";

bool LexiconDraftHas(const engine::Modules& modules, const LexiconReload::Index& index,
                     const std::string& key,
                     const std::string& value) {
  const auto request = ConversionRequestBuilder()
                           .SetContext(NormalLexiconContext())
                           .SetKey(key)
                           .Build();
  if (!index) return false;
  auto draft = ExplicitDraft(modules, *index, request);
  if (!draft) return false;
  for (size_t i = 0; i < draft->conversion_segments_size(); ++i) {
    if (GetCandidateIndexByValue(value, draft->conversion_segment(i)) >= 0) {
      return true;
    }
  }
  return false;
}

auto MakeReloadModules() {
  auto modules = engine::ModulesPresetBuilder()
                     .PresetDictionary(std::make_unique<LexiconSentenceDictionary>())
                     .Build(std::make_unique<testing::MockDataManager>())
                     .value();
  modules->GetUserDictionary().WaitForReloader();
  return modules;
}

TEST_F(LexiconLatticeTest, Phase11OptionalFourthColumn) {
  const std::string row = "ぬめれそ\t架空語甲\t名詞";
  for (const auto* mode : {"normal", "prefer", "pin", "suggest", "expand", "suppress"}) {
    const std::string tsv = row + "\r\n" + row + "\t" + mode + "\r\n";
    auto rows = LexiconTsv::Split(tsv, 2);
    ASSERT_TRUE(rows);
    ASSERT_EQ(rows->size(), 2);
    EXPECT_TRUE(rows->front().mode.empty());
    EXPECT_EQ(rows->back().mode, mode);
  }
  for (const auto* bad : {"", "PIN", "unknown", " pin", "pin\textra", "1"}) {
    EXPECT_FALSE(LexiconTsv::Split(row + "\t" + bad, 1));
  }
}

TEST_F(LexiconLatticeTest, Phase11DefaultChangeOnIdenticalBytes) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  for (const std::string mode : {"normal", "prefer", "pin", "suggest", "expand", "suppress"}) {
    const auto previous = index;
    ASSERT_TRUE(reload.Replace(1, kLexiconA, mode));
    ASSERT_TRUE(reload.Finish(&index));
    ASSERT_TRUE(index);
    EXPECT_NE(previous, index);
    EXPECT_EQ(index->Pinned("ぬめれそ") == "架空語甲", mode == "pin");
    EXPECT_EQ(index->Suppresses("ぬめれそ", "架空語甲"), mode == "suppress");
    EXPECT_EQ(reload.Rows(1), 1);
  }
  EXPECT_FALSE(reload.Replace(1, kLexiconA, "bad"));
}

TEST_F(LexiconLatticeTest, Phase11RowOverridesAndFailedReload) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  const std::string rows = std::string(kLexiconA) + "るせれも\t架空語乙\t名詞\tsuppress\n"
      "るせれも\t架空語丙\t名詞\tnormal\n";
  ASSERT_TRUE(reload.Replace(1, rows, "pin"));
  ASSERT_TRUE(reload.Finish(&index));
  ASSERT_TRUE(index);
  EXPECT_EQ(index->Pinned("ぬめれそ"), "架空語甲");
  EXPECT_TRUE(index->Pinned("るせれも").empty());
  EXPECT_TRUE(index->Suppresses("るせれも", "架空語乙"));
  EXPECT_FALSE(index->Suppresses("るせれも", "架空語丙"));
  const auto previous = index;
  EXPECT_FALSE(reload.Replace(1, rows + "か\t仮\t名詞\tINVALID\n", "pin"));
  ASSERT_TRUE(reload.Finish(&index));
  EXPECT_EQ(previous, index);
  EXPECT_EQ(reload.Rows(1), 3);
  ASSERT_TRUE(reload.Replace(1, "ぬめれそ\t架空語甲\t名詞\tpin\n", "suppress"));
  ASSERT_TRUE(reload.Finish(&index));
  ASSERT_TRUE(index);
  EXPECT_EQ(index->Pinned("ぬめれそ"), "架空語甲");
  EXPECT_FALSE(index->HasSuppressions());
}

TEST_F(LexiconLatticeTest, Phase11CompetingPinsNeverDependOnLoadOrder) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  for (bool reverse : {true, false}) {
    LexiconReload reload(*pos);
    LexiconReload::Index index;
    const std::string b = "ぬめれそ\t架空語乙\t名詞\tpin\n";
    ASSERT_TRUE(reload.Replace(reverse ? 2 : 1, kLexiconA, "pin"));
    ASSERT_TRUE(reload.Replace(reverse ? 1 : 2, b));
    ASSERT_TRUE(reload.Finish(&index));
    ASSERT_TRUE(index);
    EXPECT_TRUE(index->Pinned("ぬめれそ").empty());
    reload.Remove(reverse ? 1 : 2);
    ASSERT_TRUE(reload.Replace(3, kLexiconA, "pin"));
    ASSERT_TRUE(reload.Finish(&index));
    ASSERT_TRUE(index);
    EXPECT_EQ(index->Pinned("ぬめれそ"), "架空語甲");
    ASSERT_TRUE(reload.Replace(4, kLexiconA, "suppress"));
    ASSERT_TRUE(reload.Finish(&index));
    ASSERT_TRUE(index);
    EXPECT_TRUE(index->Pinned("ぬめれそ").empty());
    reload.Remove(4);
    reload.Remove(3);
    ASSERT_TRUE(reload.Finish(&index));
    ASSERT_TRUE(index);
    EXPECT_EQ(index->Pinned("ぬめれそ"), "架空語甲");
  }
}

struct Phase11Tokens final : dictionary::DictionaryInterface::Callback {
  std::vector<dictionary::Token> found;
  ResultType OnToken(absl::string_view, absl::string_view,
                     dictionary::Token token) override {
    found.push_back(std::move(token));
    return TRAVERSE_CONTINUE;
  }
};

TEST_F(LexiconLatticeTest, Phase17WireIsolation) {
  commands::Context ctx;
  ASSERT_TRUE(ctx.ParseFromString("\xf8\x3e\x01"));
  EXPECT_FALSE(ctx.local_lexicon_normal_input());
  EXPECT_FALSE(ctx.verified_empty_surroundings());
  for (bool local : {false, true}) {
    for (bool empty : {false, true}) {
      ctx.Clear();
      ctx.set_local_lexicon_normal_input(local);
      ctx.set_verified_empty_surroundings(empty);
      const std::string wire = ctx.SerializeAsString();
      EXPECT_EQ(wire.find("\xf8\x3e"), std::string::npos);
      ASSERT_TRUE(ctx.ParseFromString(wire));
      EXPECT_EQ(ctx.local_lexicon_normal_input(), local);
      EXPECT_EQ(ctx.verified_empty_surroundings(), empty);
    }
  }
}

TEST_F(LexiconLatticeTest, Phase17RestoreAndAppendIdentity) {
  for (const std::string mode : {"suggest", "expand", "suppress", "normal", "prefer"}) {
    std::string text = std::string(dictionary::kMozkeyHeader) + "\r\n";
    for (const auto* row : {"名詞\t甲", "固有名詞\t乙", "名詞\t乙",
                            "名詞:en\t乙", "名詞\t甲"}) {
      text += std::string("はし\t橋\t") + row + "\t" + mode + "\r\n";
    }
    const auto data = dictionary::ParseDictionaryText(text, "", "", "normal", {}, {}, true);
    ASSERT_TRUE(data.complete()) << mode;
    EXPECT_EQ(dictionary::SelectImportRows(data, nullptr),
              (std::vector<size_t>{0, 1, 2, 3, 4}));
    user_dictionary::UserDictionary existing;
    EXPECT_FALSE(dictionary::CanRestoreExport(existing, true));
    *existing.add_entries() = data.words[0].entry;
    EXPECT_TRUE(dictionary::CanRestoreExport(existing, true));
    EXPECT_EQ(dictionary::SelectImportRows(data, &existing),
              (std::vector<size_t>{1, 2, 3}));
    for (auto i : dictionary::SelectImportRows(data, &existing))
      *existing.add_entries() = data.words[i].entry;
    EXPECT_TRUE(dictionary::SelectImportRows(data, &existing).empty());
  }
}

TEST_F(LexiconLatticeTest, Phase17SkippedRowsCannotGrantPins) {
  const auto data = dictionary::ParseDictionaryText(
      "# Mozkey User Dictionary v1\nはし\t橋\t名詞\t甲\tprefer\n"
      "はし\t橋\t名詞\t乙\tpin\n", "", "", "normal", {}, {}, true);
  ASSERT_TRUE(data.complete());
  ASSERT_EQ(data.words.size(), 2);
  EXPECT_TRUE(data.words[1].pin);
  EXPECT_EQ(dictionary::SelectImportRows(data, nullptr), (std::vector<size_t>{0}));
  const auto other = dictionary::ParseDictionaryText(
      "はし\t橋\t名詞\t甲\nはし\t橋\t名詞\t乙\n", "mozc", "", "prefer");
  ASSERT_TRUE(other.complete());
  EXPECT_EQ(dictionary::SelectImportRows(other, nullptr), (std::vector<size_t>{0}));
}

TEST_F(LexiconLatticeTest, Phase18ExportRoundTripGuard) {
  user_dictionary::UserDictionary words;
  auto* entry = words.add_entries();
  entry->set_key("はし");
  entry->set_value("橋");
  entry->set_pos(user_dictionary::UserDictionary::NOUN);
  for (bool crlf : {false, true}) {
    const std::string eol = crlf ? "\r\n" : "\n";
    const auto read_back = [&]() {
      std::string line = dictionary::MozkeyLine(*entry);
      if (crlf && !line.empty()) line.insert(line.size() - 1, 1, '\r');
      return dictionary::ParseDictionaryText(
          std::string(dictionary::kMozkeyHeader) + eol + line, "", "",
          "normal", {}, {}, true);
    };
    entry->set_comment("甲乙");
    ASSERT_TRUE(dictionary::CanRestoreExport(words, crlf));
    ASSERT_TRUE(read_back().complete());
    entry->set_comment("甲\uFEFF乙");
    EXPECT_EQ(read_back().error, dictionary::DictionaryText::kEncoding);
    EXPECT_FALSE(dictionary::CanRestoreExport(words, crlf));
    entry->set_comment(std::string("a\0b", 3));
    EXPECT_FALSE(dictionary::CanRestoreExport(words, crlf));
  }
}

TEST_F(LexiconLatticeTest, Phase18ProfileHashReading) {
  const std::string bytes =
      "\xef\xbb\xbf#tag\t記号\t名詞\tpin\r\nはし\t橋\t名詞\r\n";
  const auto rows = LexiconTsv::Split(bytes, 2);
  ASSERT_TRUE(rows);
  ASSERT_EQ(rows->size(), 2);
  const auto data = dictionary::PreviewProfileLexicon(bytes, "normal");
  ASSERT_TRUE(data.complete());
  ASSERT_EQ(data.words.size(), rows->size());
  EXPECT_EQ(data.words[0].entry.key(), "#tag");
  EXPECT_EQ(data.words[0].line, 1);
  EXPECT_TRUE(data.words[0].pin);
  EXPECT_TRUE(data.words[1].entry.contextual());
}

TEST_F(LexiconLatticeTest, Phase18ProfileBoundaries) {
  std::string text;
  for (size_t i = 0; i < LexiconTsv::kBlockRows; ++i) {
    text += "はし\t橋\t名詞\n";
  }
  text += "#tag\t記号\t名詞\tsuppress\n";
  const auto data = dictionary::PreviewProfileLexicon(text, "prefer");
  ASSERT_TRUE(data.complete());
  ASSERT_EQ(data.words.size(), LexiconTsv::kBlockRows + 1);
  EXPECT_EQ(data.words.back().line, LexiconTsv::kBlockRows + 1);
  EXPECT_EQ(data.words.back().mode(), "suppress");
  const auto broken = dictionary::PreviewProfileLexicon(text + "broken", "prefer");
  EXPECT_FALSE(broken.complete());
  EXPECT_TRUE(broken.words.empty());
  EXPECT_EQ(broken.accepted, 0);
}

TEST_F(LexiconLatticeTest, Phase18ExplicitFormatComments) {
  for (const char* format : {"mozc", "legacy"}) {
    const auto data = dictionary::ParseDictionaryText(
        "#tag\t記号\t名詞\nはし\t橋\t名詞\n", format, "utf8", "normal");
    ASSERT_TRUE(data.complete());
    ASSERT_EQ(data.words.size(), 1);
    EXPECT_EQ(data.words.front().entry.value(), "橋");
  }
}

TEST_F(LexiconLatticeTest, Phase17RestoreBoundaries) {
  std::string text = std::string(dictionary::kMozkeyHeader) + "\r\n";
  const auto consume = [](const auto& block) { return block.size() <= 512; };
  const auto parse = [&](bool manual) {
    return dictionary::ParseDictionaryText(text, "", "utf8", "normal",
                                           consume, {}, manual);
  };
  for (int i = 0; i < 99999; ++i) text += "はし\t橋\t名詞\t\tprefer\r\n";
  EXPECT_TRUE(parse(false).complete());
  text += "はし\t箸\t名詞\t\tprefer\r\n";
  EXPECT_TRUE(parse(false).complete());
  text += "はし\t端\t名詞\t\tprefer\r\n";
  EXPECT_EQ(parse(false).error, dictionary::DictionaryText::kLimit);
  EXPECT_EQ(parse(true).accepted, 100001);
  text += "broken\r\n";
  EXPECT_EQ(parse(true).error, dictionary::DictionaryText::kFormat);
  text = std::string(dictionary::kMozkeyHeader) + "\nはし\t橋\t名詞\t\tnormal\n";
  while (text.size() + 8192 < 8 * 1024 * 1024) {
    text += "#" + std::string(8190, 'a') + "\n";
  }
  text += "#";
  text.resize(8 * 1024 * 1024 - 1, 'a');
  EXPECT_TRUE(parse(false).complete());
  text += "a";
  EXPECT_TRUE(parse(false).complete());
  text += "a";
  EXPECT_EQ(parse(false).error, dictionary::DictionaryText::kLimit);
  EXPECT_TRUE(parse(true).complete());
  text[0] = 'x';
  EXPECT_EQ(parse(true).error, dictionary::DictionaryText::kLimit);
}

TEST_F(LexiconLatticeTest, Phase16MixedExportRoundTrip) {
  const std::string text = std::string(dictionary::kMozkeyHeader) + "\n"
      "はし\t橋\t名詞\t甲\tnormal\n"
      "はし\t橋\t名詞\t乙\tprefer\n"
      "るせれも\tSample\t名詞:en\t\tprefer\n"
      "ぬめれそ\t架空語\t名詞\tnormal\tsuggest\n"
      "こたえ\t回答\t名詞\t\texpand\n"
      "こたえ\t応答\t名詞\t\tsuppress\n";
  const auto initial = dictionary::ParseDictionaryText(text, "", "", "normal");
  ASSERT_TRUE(initial.complete());
  ASSERT_EQ(initial.words.size(), 6);
  std::string exported = std::string(dictionary::kMozkeyHeader) + "\n";
  for (const auto& w : initial.words) exported += dictionary::MozkeyLine(w.entry);
  EXPECT_EQ(exported, text);
  for (const auto* fallback : {"normal", "prefer"}) {
    const auto restored = dictionary::ParseDictionaryText(exported, "", "", fallback);
    ASSERT_TRUE(restored.complete());
    ASSERT_EQ(restored.words.size(), 6);
    EXPECT_TRUE(restored.words[0].entry.contextual());
    EXPECT_FALSE(restored.words[1].entry.contextual());
    EXPECT_EQ(restored.words[1].entry.comment(), "乙");
    EXPECT_EQ(restored.words[2].entry.locale(), "en");
    EXPECT_EQ(restored.words[3].mode(), "suggest");
    EXPECT_EQ(restored.words[4].mode(), "expand");
    EXPECT_EQ(restored.words[5].mode(), "suppress");
  }
}

TEST_F(LexiconLatticeTest, Phase16SuggestionBudget) {
  auto modules = MakeReloadModules();
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  ConversionOptions options;
  options.request_type = RequestType::SUGGESTION;
  for (int count : {31, 32, 33, 1024}) {
    LexiconReload reload(*pos);
    LexiconReload::Index index;
    std::string text = kLexiconA;
    for (int i = 0; i < count; ++i)
      text += "ぬめれそと\t架空語" + std::to_string(i) + "\t名詞\tsuggest\n";
    ASSERT_TRUE(reload.Replace(1, text));
    ASSERT_TRUE(reload.Finish(&index));
    ASSERT_TRUE(index);
    Phase11Tokens cb;
    index->LookupPredictive("ぬめれそ", options, modules->GetPosMatcher(),
                            modules->GetUserDictionary(), 32, &cb);
    ASSERT_EQ(cb.found.size(), 1);
    EXPECT_EQ(cb.found.front().value, "架空語甲");
  }
}

TEST_F(LexiconLatticeTest, Phase16BlocksAndAtomicity) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  std::string data;
  for (int i = 0; i < 1025; ++i) data += kLexiconA;
  std::vector<size_t> blocks;
  ASSERT_TRUE(LexiconTsv::Visit(data, 1025, [&](const auto& block) {
    blocks.push_back(block.size());
    return true;
  }));
  EXPECT_EQ(blocks, (std::vector<size_t>{512, 512, 1}));
  ASSERT_TRUE(reload.Replace(1, data));
  ASSERT_TRUE(reload.Replace(2, kLexiconB));
  ASSERT_TRUE(reload.Finish(&index));
  ASSERT_TRUE(index);
  const auto previous = index;
  EXPECT_FALSE(reload.Replace(1, data + "broken\ttail"));
  ASSERT_TRUE(reload.Finish(&index));
  EXPECT_EQ(index, previous);
  EXPECT_EQ(reload.Rows(1), 1025);
  EXPECT_EQ(reload.Rows(2), 1);
}

TEST_F(LexiconLatticeTest, Phase16LinkedCostAndLocale) {
  auto modules = MakeReloadModules();
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  ASSERT_TRUE(reload.Replace(1, "ぬめ\t短語\t品詞なし\nるせれも\tSample\t名詞:en\n",
                             "prefer", "mozc", "utf8"));
  ASSERT_TRUE(reload.Finish(&index));
  ASSERT_TRUE(index);
  ConversionOptions options;
  options.request_type = RequestType::PREDICTION;
  Phase11Tokens short_word, foreign;
  index->LookupPredictive("ぬめ", options, modules->GetPosMatcher(),
                          modules->GetUserDictionary(), 32, &short_word);
  index->LookupPredictive("るせれも", options, modules->GetPosMatcher(),
                          modules->GetUserDictionary(), 32, &foreign);
  ASSERT_EQ(short_word.found.size(), 1);
  ASSERT_EQ(foreign.found.size(), 1);
  EXPECT_EQ(short_word.found.front().cost, 6500);
  EXPECT_EQ(foreign.found.front().cost, 10000);
}

TEST_F(LexiconLatticeTest, Phase14TwoColumnAuto) {
  const auto d = dictionary::ParseDictionaryText(
      "# list\r\nはし\t橋\r\n", "", "", "normal", {}, "品詞なし");
  ASSERT_TRUE(d.complete());
  ASSERT_EQ(d.words.size(), 1);
  EXPECT_EQ(d.format, "mozc");
  EXPECT_EQ(d.supplied_pos, 1);
  EXPECT_EQ(d.words[0].entry.pos(), user_dictionary::UserDictionary::NO_POS);
  EXPECT_EQ(d.words[0].mode(), "normal");
}

TEST_F(LexiconLatticeTest, Phase14OnlyEmptyFields) {
  const auto d = dictionary::ParseDictionaryText(
      "はし\t橋\t\t注記\nはし\t箸\t名詞\nはし\t端\t品詞なし",
      "mozc", "utf8", "prefer", {}, "固有名詞");
  ASSERT_TRUE(d.complete());
  ASSERT_EQ(d.words.size(), 3);
  EXPECT_EQ(d.supplied_pos, 1);
  using Pos = user_dictionary::UserDictionary;
  EXPECT_EQ(d.words[0].entry.pos(), Pos::PROPER_NOUN);
  EXPECT_EQ(d.words[0].entry.comment(), "注記");
  EXPECT_EQ(d.words[1].entry.pos(), Pos::NOUN);
  EXPECT_EQ(d.words[2].entry.pos(), Pos::NO_POS);
}

TEST_F(LexiconLatticeTest, Phase14KeepStrictLinks) {
  for (const auto* format : {"mozc", "legacy", "msime", "atok", "gboard"}) {
    EXPECT_FALSE(dictionary::ParseDictionaryText(
        "はし\t橋", format, "utf8", "normal").complete());
    if (std::string(format) != "mozc")
      EXPECT_FALSE(dictionary::ParseDictionaryText(
          "はし\t橋", format, "utf8", "normal", {}, "名詞").complete());
  }
  EXPECT_FALSE(dictionary::ParseDictionaryText(
      "# Mozkey User Dictionary v1\nはし\t橋", "", "", "normal", {}, "名詞").complete());
}

TEST_F(LexiconLatticeTest, Phase14NoUnknownTags) {
  const auto d = dictionary::ParseDictionaryText(
      "はし\t橋\nはし\t箸\t未知の品詞\nはし\t\n\t端", "mozc", "utf8",
      "prefer", {}, "名詞");
  EXPECT_FALSE(d.complete());
  EXPECT_EQ(d.accepted, 1);
  EXPECT_EQ(d.skipped, 3);
  EXPECT_EQ(d.first_bad_line, 2);
  for (const auto* invalid : {"抑制単語", "短縮よみ", "存在しない品詞"})
    EXPECT_FALSE(dictionary::ParseDictionaryText(
        "はし\t橋", "mozc", "utf8", "normal", {}, invalid).complete());
}

TEST_F(LexiconLatticeTest, Phase14PolicyIsIndependent) {
  for (const auto* mode : {"normal", "prefer", "suggest", "expand", "pin", "suppress"}) {
    const auto d = dictionary::ParseDictionaryText(
        "はし\t橋", "mozc", "utf8", mode, {}, "品詞なし");
    ASSERT_TRUE(d.complete());
    EXPECT_EQ(d.words.front().mode(), mode);
  }
}

TEST_F(LexiconLatticeTest, Phase14StreamingFallback) {
  std::string rows;
  for (int i = 0; i < 1025; ++i) rows += "はし\t橋\n";
  int calls = 0;
  const auto data = dictionary::ParseDictionaryText(
      rows, "", "", "normal", [&](const auto& block) {
        ++calls;
        EXPECT_LE(block.size(), 512);
        EXPECT_EQ(block.front().entry.pos(), user_dictionary::UserDictionary::NOUN);
        return true;
      }, "名詞");
  EXPECT_TRUE(data.complete());
  EXPECT_EQ(data.supplied_pos, 1025);
  EXPECT_EQ(calls, 3);
  EXPECT_TRUE(data.words.empty());
}

TEST_F(LexiconLatticeTest, Phase14FallbackReload) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  const std::string row = "はし\t橋";
  ASSERT_TRUE(reload.Replace(1, row, "pin", "mozc", "utf8", "名詞"));
  ASSERT_TRUE(reload.Finish(&index));
  ASSERT_TRUE(index);
  const auto first = index;
  ASSERT_TRUE(reload.Replace(1, row, "pin", "mozc", "utf8", "固有名詞"));
  ASSERT_TRUE(reload.Finish(&index));
  EXPECT_NE(first, index);
  EXPECT_FALSE(reload.Replace(1, row, "pin", "mozc", "utf8"));
  EXPECT_FALSE(reload.Replace(1, row + "\n壊れた行", "pin", "mozc", "utf8", "名詞"));
  ASSERT_TRUE(reload.Replace(2, "はし\t箸", "suppress", "mozc", "utf8", "品詞なし"));
  ASSERT_TRUE(reload.Finish(&index));
  ASSERT_TRUE(index);
  EXPECT_EQ(index->Pinned("はし"), "橋");
  EXPECT_TRUE(index->Suppresses("はし", "箸"));
}

TEST_F(LexiconLatticeTest, Phase14NoPosCosts) {
  auto modules = MakeReloadModules();
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  int penalty = 6000;
  for (const std::string key : {"ぬ", "ぬめ", "ぬめれ", "ぬめれそ", "ぬめれそぬ"}) {
    for (const std::string mode : {"normal", "prefer"}) {
      ASSERT_TRUE(reload.Replace(1, key + "\t架空語甲", mode, "mozc", "utf8", "品詞なし"));
      ASSERT_TRUE(reload.Finish(&index));
      ASSERT_TRUE(index);
      Phase11Tokens cb;
      index->LookupPrefix(key, ConversionOptions{}, modules->GetPosMatcher(),
                          modules->GetUserDictionary(), 32, &cb);
      ASSERT_EQ(cb.found.size(), 1);
      EXPECT_EQ(cb.found.front().cost, (mode == "normal" ? 5000 : 2500) + penalty);
    }
    if (penalty) penalty -= 2000;
  }
}

TEST_F(LexiconLatticeTest, Phase12HeaderSeparatesCommentsFromRules) {
  auto d = dictionary::ParseDictionaryText(
      "# Mozkey User Dictionary v1\r\n"
      "はし\t橋\t名詞\tpin\r\nはし\t箸\t名詞\t道具\tnormal\r\n", "", "", "prefer");
  ASSERT_TRUE(d.complete());
  ASSERT_EQ(d.words.size(), 2);
  EXPECT_EQ(d.format, "mozkey");
  EXPECT_EQ(d.words[0].entry.comment(), "pin");
  EXPECT_FALSE(d.words[0].pin);
  EXPECT_EQ(d.words[0].mode(), "prefer");
  EXPECT_EQ(d.words[1].mode(), "normal");
  EXPECT_EQ(d.words[1].line, 3);
}

TEST_F(LexiconLatticeTest, Phase12FourthColumnNeedsChoice) {
  const std::string row = "はし\t橋\t名詞\tsuppress";
  auto a = dictionary::ParseDictionaryText(row, "", "", "normal");
  EXPECT_EQ(a.error, dictionary::DictionaryText::kAmbiguous);
  EXPECT_TRUE(a.words.empty());
  auto b = dictionary::ParseDictionaryText(row, "mozc", "", "normal");
  ASSERT_TRUE(b.complete());
  EXPECT_EQ(b.words.front().mode(), "normal");
  EXPECT_EQ(b.words.front().entry.comment(), "suppress");
  auto c = dictionary::ParseDictionaryText(row, "legacy", "", "normal");
  ASSERT_TRUE(c.complete());
  EXPECT_EQ(c.words.front().mode(), "suppress");
}

TEST_F(LexiconLatticeTest, Phase12OldContextMetadataWins) {
  auto d = dictionary::ParseDictionaryText("はし\t橋\t名詞\t橋梁\tmozkey:context",
                                            "", "", "pin");
  ASSERT_TRUE(d.complete());
  EXPECT_TRUE(d.words.front().entry.contextual());
  EXPECT_FALSE(d.words.front().pin);
  EXPECT_EQ(d.words.front().entry.comment(), "橋梁");
  EXPECT_FALSE(dictionary::ParseDictionaryText(
      "はし\t橋\t名詞\t橋梁\tmozkey:unknown", "mozc", "utf8", "normal").complete());
}

TEST_F(LexiconLatticeTest, Phase12DefaultsAndEveryOverride) {
  for (const std::string mode : {"normal", "prefer", "pin", "suggest", "expand", "suppress"}) {
    auto d = dictionary::ParseDictionaryText(
        "# Mozkey User Dictionary v1\nはし\t橋\t名詞\nはし\t箸\t名詞\t\t" +
            mode + "\nはし\t端\t名詞\t\tnormal", "mozkey", "utf8", mode);
    ASSERT_TRUE(d.complete());
    ASSERT_EQ(d.words.size(), 3);
    EXPECT_EQ(d.words[0].mode(), mode);
    EXPECT_FALSE(d.words[0].explicit_mode);
    EXPECT_EQ(d.words[1].mode(), mode);
    EXPECT_TRUE(d.words[1].explicit_mode);
    EXPECT_EQ(d.words[2].mode(), "normal");
    EXPECT_FALSE(d.words[2].pin);
  }
}

TEST_F(LexiconLatticeTest, Phase12DetectVendorHeadersAndCsv) {
  for (const std::string header : {"!Microsoft IME Dictionary Tool", "!!DICUT11",
                                   "!!ATOK_TANGO_TEXT_HEADER_1"}) {
    const auto d = dictionary::ParseDictionaryText(
        header + "\nはし\t橋\t名詞\t欄", "", "", "normal");
    ASSERT_TRUE(d.complete());
    EXPECT_EQ(d.format, header[1] == '!' ? "atok" : "msime");
    EXPECT_EQ(d.words.front().entry.comment(), "欄");
  }
  const auto csv = dictionary::ParseDictionaryText(
      "\"はし\",\"橋\",\"名詞\",\"A,B\"", "", "", "normal");
  ASSERT_TRUE(csv.complete());
  EXPECT_EQ(csv.format, "kotoeri");
  EXPECT_EQ(csv.words.front().entry.comment(), "A,B");
}

TEST_F(LexiconLatticeTest, Phase12Utf16ByteOrderAndPair) {
  for (bool be : {false, true}) {
    std::string raw;
    for (char16_t c : std::u16string(u"\ufeffはし\t橋\t名詞\t😀\n")) {
      raw.push_back(static_cast<char>(be ? c >> 8 : c & 255));
      raw.push_back(static_cast<char>(be ? c & 255 : c >> 8));
    }
    const auto d = dictionary::ParseDictionaryText(raw, "", "", "normal");
    ASSERT_TRUE(d.complete());
    EXPECT_EQ(d.charset, "utf16");
    EXPECT_EQ(d.words.front().entry.comment(), "😀");
    raw.pop_back();
    EXPECT_FALSE(dictionary::ParseDictionaryText(raw, "", "", "normal").complete());
  }
}

TEST_F(LexiconLatticeTest, Phase12ShiftJisDetector) {
  const std::string raw = "\x82\xcd\x82\xb5\x09\x8b\xb4\x09\x96\xbc\x8e\x8c";
  auto d = dictionary::ParseDictionaryText(raw, "", "", "normal");
  ASSERT_TRUE(d.complete());
  EXPECT_EQ(d.charset, "sjis");
  EXPECT_EQ(d.words.front().entry.value(), "橋");
  EXPECT_FALSE(dictionary::ParseDictionaryText(raw, "mozc", "utf8", "normal").complete());
  EXPECT_FALSE(dictionary::ParseDictionaryText(raw + "\x82", "mozc", "sjis", "normal").complete());
}

TEST_F(LexiconLatticeTest, Phase12DecoderRejectsTruncationAndWrongFormat) {
  for (const std::string bad : {"\xff\xfe\x01\xd8", "\xfe\xff\xdc\x01", "\xef\xbb\xbf\xff"})
    EXPECT_FALSE(dictionary::ParseDictionaryText(bad, "", "", "normal").complete());
  EXPECT_FALSE(dictionary::ParseDictionaryText(
      "# Mozkey User Dictionary v2\nはし\t橋\t名詞", "", "", "normal").complete());
  EXPECT_FALSE(dictionary::ParseDictionaryText(
      "!!DICUT10\nはし\t橋\t名詞", "atok", "", "normal").complete());
  EXPECT_FALSE(dictionary::ParseDictionaryText(
      "はし\t橋\t名詞", "mozkey", "", "normal").complete());
  EXPECT_FALSE(dictionary::ParseDictionaryText(
      "はし\t橋\t名詞", "mozc", "", "bad").complete());
}

TEST_F(LexiconLatticeTest, Phase12BoundedAndPartialPreview) {
  auto d = dictionary::ParseDictionaryText(
      "はし\t橋\t名詞\nmalformed\nはし\t端\t名詞", "mozc", "", "normal");
  EXPECT_FALSE(d.complete());
  EXPECT_EQ(d.words.size(), 2);
  EXPECT_EQ(d.skipped, 1);
  EXPECT_EQ(d.first_bad_line, 2);
  std::string large(dictionary::LexiconTsv::kMaxBytes + 1, 'x');
  EXPECT_EQ(dictionary::ParseDictionaryText(large, "", "", "normal").error,
            dictionary::DictionaryText::kLimit);
}

TEST_F(LexiconLatticeTest, Phase12NoSilentCharacterLoss) {
  std::string raw("はし\t橋\t名詞");
  raw += '\0';
  EXPECT_FALSE(dictionary::ParseDictionaryText(raw, "mozc", "utf8", "normal").complete());
  std::string data("\xff\xfe", 2);
  data.append(2, '\0');
  EXPECT_EQ(dictionary::ParseDictionaryText(data, "", "", "normal").error,
            dictionary::DictionaryText::kEncoding);
  EXPECT_FALSE(dictionary::ParseDictionaryText(
      "\"はし\",\"橋\",\"名詞\",\"A\",\"B\"", "kotoeri", "utf8", "normal").complete());
}

TEST_F(LexiconLatticeTest, Phase12LargeFileBoundary) {
  std::string raw;
  for (size_t i = 0; i < dictionary::LexiconTsv::kMaxRows; ++i)
    raw += "はし\t橋\t名詞\n";
  EXPECT_TRUE(dictionary::ParseDictionaryText(raw, "mozc", "utf8", "normal").complete());
  raw += "はし\t箸\t名詞\n";
  EXPECT_EQ(dictionary::ParseDictionaryText(raw, "mozc", "utf8", "normal").error,
            dictionary::DictionaryText::kLimit);
}

TEST_F(LexiconLatticeTest, Phase12StreamingBoundAndLateCorruption) {
  std::string raw;
  for (int i = 0; i < 1025; ++i) raw += "はし\t橋\t名詞\t説明\n";
  int blocks = 0;
  size_t seen = 0;
  const auto d = dictionary::ParseDictionaryText(raw, "mozc", "utf8", "normal",
      [&](const std::vector<dictionary::FileWord>& part) {
        ++blocks;
        seen += part.size();
        return part.size() <= 512;
      });
  ASSERT_TRUE(d.complete());
  EXPECT_TRUE(d.words.empty());
  EXPECT_EQ(seen, 1025);
  EXPECT_EQ(blocks, 3);
  EXPECT_EQ(d.accepted, seen);
  EXPECT_FALSE(dictionary::ParseDictionaryText(raw + "bad", "mozc", "utf8", "normal",
      [](const auto&) { return true; }).complete());
  EXPECT_FALSE(dictionary::ParseDictionaryText(raw, "mozc", "utf8", "normal",
      [](const auto&) { return false; }).complete());
}

TEST_F(LexiconLatticeTest, Phase12SourceIndependentPrefer) {
  auto modules = MakeReloadModules();
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  for (const std::string mode : {"normal", "prefer", "expand", "pin"}) {
    ASSERT_TRUE(reload.Replace(1, "ぬめれそ\t架空語甲\t名詞\t注記", mode, "mozc", "utf8"));
    ASSERT_TRUE(reload.Finish(&index));
    ASSERT_TRUE(index);
    Phase11Tokens cb;
    index->LookupPrefix("ぬめれそ", ConversionOptions{}, modules->GetPosMatcher(),
                        modules->GetUserDictionary(), 32, &cb);
    ASSERT_EQ(cb.found.size(), 1);
    const auto& token = cb.found.front();
    EXPECT_EQ(token.cost, mode == "normal" ? 5000 : mode == "expand" ? 200 : 4000);
    EXPECT_FALSE(token.is_explicit_user_registration);
    EXPECT_EQ(index->Pinned("ぬめれそ") == "架空語甲", mode == "pin");
  }
}

TEST_F(LexiconLatticeTest, Phase12ReloadNeverPublishesPrefix) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  ASSERT_TRUE(reload.Replace(1, "はし\t橋\t名詞", "pin", "mozc", "utf8"));
  ASSERT_TRUE(reload.Finish(&index));
  ASSERT_TRUE(index);
  EXPECT_FALSE(reload.Replace(1, "はし\t箸\t名詞\nbad", "pin", "mozc", "utf8"));
  EXPECT_FALSE(reload.Replace(1, "はし\t箸\t名詞", "pin", "mozc", ""));
  EXPECT_EQ(index->Pinned("はし"), "橋");
  ASSERT_TRUE(reload.Replace(2, "はし\t端\t名詞", "suppress", "mozc", "utf8"));
  ASSERT_TRUE(reload.Finish(&index));
  ASSERT_TRUE(index);
  EXPECT_EQ(index->Pinned("はし"), "橋");
  EXPECT_TRUE(index->Suppresses("はし", "端"));
  ASSERT_TRUE(reload.Replace(1, "", "pin", "mozc", "utf8"));
  ASSERT_TRUE(reload.Finish(&index));
  ASSERT_TRUE(index);
  EXPECT_TRUE(index->Pinned("はし").empty());
  EXPECT_TRUE(index->Suppresses("はし", "端"));
}

TEST_F(LexiconLatticeTest, Phase12PathValidation) {
  for (const auto* path : {"", "words.tsv", "../words.tsv", "C:/bad.tsv",
                           R"(\\server\share\a.tsv)", R"(C:\words.tsv:more)"}) {
    EXPECT_EQ(dictionary::ReadDictionaryFile(path).state, dictionary::LocalLexiconFile::kRevoked);
  }
}

TEST_F(LexiconLatticeTest, Phase11OrdinaryPreferAndExpansion) {
  auto modules = MakeReloadModules();
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  for (const std::string mode : {"normal", "prefer", "expand"}) {
    ASSERT_TRUE(reload.Replace(1, "ぬめれそ\t架空語甲\t名詞\t" + mode + "\n"));
    ASSERT_TRUE(reload.Finish(&index));
    ASSERT_TRUE(index);
    Phase11Tokens cb;
    index->LookupPrefix("ぬめれそ", ConversionOptions{}, modules->GetPosMatcher(),
                        modules->GetUserDictionary(), 32, &cb);
    ASSERT_EQ(cb.found.size(), 1);
    const auto& token = cb.found.front();
    EXPECT_EQ(token.attributes, mode == "normal" ? dictionary::Token::NONE
                                                  : dictionary::Token::USER_DICTIONARY);
    EXPECT_FALSE(token.is_explicit_user_registration);
    if (mode == "expand") EXPECT_EQ(token.cost, 200);
  }
}

TEST_F(LexiconLatticeTest, Phase11SuggestionIsExcludedFromPredictionAndSpace) {
  auto modules = MakeReloadModules();
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  ASSERT_TRUE(reload.Replace(1, kLexiconA, "suggest"));
  ASSERT_TRUE(reload.Finish(&index));
  ASSERT_TRUE(index);
  Phase11Tokens cb;
  ConversionOptions options;
  index->LookupPrefix("ぬめれそ", options, modules->GetPosMatcher(),
                      modules->GetUserDictionary(), 32, &cb);
  EXPECT_TRUE(cb.found.empty());
  options.request_type = RequestType::PREDICTION;
  index->LookupPredictive("ぬめれ", options, modules->GetPosMatcher(),
                          modules->GetUserDictionary(), 32, &cb);
  EXPECT_TRUE(cb.found.empty());
  options.request_type = RequestType::SUGGESTION;
  index->LookupPredictive("ぬめれ", options, modules->GetPosMatcher(),
                          modules->GetUserDictionary(), 32, &cb);
  EXPECT_TRUE(cb.found.empty());
  index->LookupPredictive("ぬめれそ", options, modules->GetPosMatcher(),
                          modules->GetUserDictionary(), 32, &cb);
  ASSERT_EQ(cb.found.size(), 1);
  EXPECT_EQ(cb.found.front().value, "架空語甲");
  EXPECT_EQ(cb.found.front().lid, modules->GetPosMatcher().GetUnknownId());
}

TEST_F(LexiconLatticeTest, Phase11DensePinUsesExistingBudget) {
  auto modules = MakeReloadModules();
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  std::string tsv;
  for (int i = 0; i < 100; ++i)
    tsv += "ぬめれそ\tA" + std::to_string(i) + "\t名詞\n";
  tsv += "ぬめれそ\tZ100\t名詞\tpin\n";
  ASSERT_TRUE(reload.Replace(1, tsv));
  ASSERT_TRUE(reload.Finish(&index));
  ASSERT_TRUE(index);
  Phase11Tokens cb;
  index->LookupPrefix("ぬめれそ", ConversionOptions{}, modules->GetPosMatcher(),
                      modules->GetUserDictionary(), 8, &cb);
  ASSERT_FALSE(cb.found.empty());
  EXPECT_LE(cb.found.size(), 8);
  EXPECT_EQ(cb.found.front().value, "Z100");
}

TEST_F(LexiconLatticeTest, LexiconReloadPreservesIndependentOriginals) {
  auto modules = MakeReloadModules();
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  ASSERT_TRUE(reload.Replace(1, kLexiconA));
  ASSERT_TRUE(reload.Replace(2, std::string(kLexiconA) + kLexiconB));
  ASSERT_TRUE(reload.Finish(&index));
  EXPECT_TRUE(LexiconDraftHas(*modules, index, "ぬめれそ", "架空語甲"));
  EXPECT_TRUE(LexiconDraftHas(*modules, index, "るせれも", "架空語乙"));
  const auto previous = index;
  ASSERT_TRUE(reload.Replace(1, kLexiconA));
  ASSERT_TRUE(reload.Finish(&index));
  EXPECT_EQ(index, previous);
  reload.Remove(1);
  ASSERT_TRUE(reload.Finish(&index));
  EXPECT_TRUE(LexiconDraftHas(*modules, index, "ぬめれそ", "架空語甲"));
  ASSERT_TRUE(reload.Replace(2, kLexiconB));
  ASSERT_TRUE(reload.Finish(&index));
  EXPECT_FALSE(LexiconDraftHas(*modules, index, "ぬめれそ", "架空語甲"));
  EXPECT_TRUE(LexiconDraftHas(*modules, index, "るせれも", "架空語乙"));
  ASSERT_TRUE(reload.Replace(2, ""));
  ASSERT_TRUE(reload.Finish(&index));
  EXPECT_FALSE(index);
}

TEST_F(LexiconLatticeTest, LexiconReloadRejectsPartialAndSpecialEntries) {
  auto modules = MakeReloadModules();
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  ASSERT_TRUE(reload.Replace(1, kLexiconA));
  ASSERT_TRUE(reload.Finish(&index));
  const auto previous = index;
  for (const auto& tail : {"a\tb", "a\tb\t短縮よみ", "a\tb\t抑制単語",
                           "a\tb\tサジェストのみ", "a\t\xff\t名詞",
                           "a\t\xed\xa0\x80\t名詞", "a\t\xf4\x90\x80\x80\t名詞",
                           "a\t\xf8\x88\x80\x80\x80\t名詞",
                           "a\tb\t不明", "a\tb\t名詞\t1"}) {
    EXPECT_FALSE(reload.Replace(1, std::string(kLexiconB) + tail));
    ASSERT_TRUE(reload.Finish(&index));
    EXPECT_EQ(index, previous);
    EXPECT_TRUE(LexiconDraftHas(*modules, index, "ぬめれそ", "架空語甲"));
    EXPECT_FALSE(LexiconDraftHas(*modules, index, "るせれも", "架空語乙"));
  }
}

#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
TEST_F(LexiconLatticeTest, Phase16ReaderScope) {
  using File = dictionary::LocalLexiconFile;
  const auto profile = SystemUtil::GetUserProfileDirectory();
  const auto path = FileUtil::JoinPath(profile, "lexicon-scope.tsv");
  ASSERT_TRUE(FileUtil::SetContents(path, kLexiconA).ok());
#ifdef __APPLE__
  constexpr int kind = IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES;
  const auto before = ::getiopolicy_np(kind, IOPOL_SCOPE_THREAD);
  ASSERT_GE(before, 0);
#endif
  const auto read = dictionary::ReadLocalLexicon(profile, "scope", nullptr);
  EXPECT_EQ(read.state, File::kRead);
  EXPECT_EQ(dictionary::ReadLocalLexicon(profile, "scope", &read.stamp).state,
            File::kUnchanged);
  EXPECT_NE(dictionary::ReadLocalLexicon(profile, "missing", nullptr).state,
            File::kRead);
#ifdef __APPLE__
  EXPECT_EQ(::getiopolicy_np(kind, IOPOL_SCOPE_THREAD), before);
#endif
}

TEST_F(LexiconLatticeTest, Phase11PickerListsOnlyNamedLexicons) {
  const auto profile = SystemUtil::GetUserProfileDirectory();
  for (const char* name : {"lexicon-one.tsv", "lexicon-A.tsv", "lexicon-.tsv",
                           "lexicon-two.tsv.bak", "candidates.tsv"}) {
    ASSERT_TRUE(FileUtil::SetContents(FileUtil::JoinPath(profile, name), kLexiconA).ok());
  }
  using File = dictionary::LocalLexiconFile;
  EXPECT_EQ(dictionary::ReadLocalLexicon(profile, "one", nullptr).state, File::kRead);
  for (const auto* id : {"A", "", "two.tsv.bak", "../candidates"})
    EXPECT_EQ(dictionary::ReadLocalLexicon(profile, id, nullptr).state, File::kRevoked);
}

TEST_F(LexiconLatticeTest, LexiconReloadRevokesPendingReadsAndRejectsReplay) {
  auto modules = MakeReloadModules();
  const auto path = FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                                       "lexicon-alpha.tsv");
  ASSERT_TRUE(FileUtil::SetContents(path, kLexiconA).ok());
  LexiconWatcher watcher(*modules);
  config::Config cfg;
  cfg.add_local_lexicon_ids("alpha");
  auto wait = [&] {
    for (int i = 0; i < 160; ++i) {
      if (watcher.Acquire(cfg).index) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
  };
  watcher.Configure(cfg);
  ASSERT_TRUE(wait());
  const auto old = watcher.Acquire(cfg);
  ASSERT_TRUE(old.index);
  watcher.Configure(cfg, true);
  watcher.Configure({});
  EXPECT_FALSE(watcher.IsCurrent(old));
  EXPECT_FALSE(watcher.Acquire(cfg).index);
  watcher.Configure(cfg);
  ASSERT_TRUE(wait());
  EXPECT_FALSE(watcher.IsCurrent(old));
  EXPECT_TRUE(watcher.IsCurrent(watcher.Acquire(cfg)));
}

#endif  // desktop local lexicon reader

TEST_F(LexiconLatticeTest, LexiconReloadBoundsRegistrationsAndRows) {
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index index;
  EXPECT_FALSE(reload.Replace(0, kLexiconA));
  for (int i = 1; i <= 16; ++i) EXPECT_TRUE(reload.Replace(i, kLexiconA));
  EXPECT_FALSE(reload.Replace(17, kLexiconB));
  reload.Remove(2);
  EXPECT_TRUE(reload.Replace(17, kLexiconB));
  ASSERT_TRUE(reload.Finish(&index));
  ASSERT_TRUE(index);
  std::string many;
  for (size_t i = 0; i <= LexiconTsv::kMaxRows; ++i) many += kLexiconA;
  EXPECT_FALSE(reload.Replace(1, std::move(many)));
  EXPECT_TRUE(reload.Finish(&index));
  EXPECT_TRUE(index);
}

TEST_F(LexiconLatticeTest, LexiconAggregateLimitIsOrderIndependent) {
  std::string many;
  for (size_t i = 0; i < LexiconTsv::kMaxRows; ++i) many += kLexiconA;
  testing::MockDataManager dm;
  auto pos = make_unique_from_tuples<dictionary::UserPos>(dm.GetUserPosData());
  for (bool reverse : {false, true}) {
    LexiconReload reload(*pos);
    LexiconReload::Index index;
    ASSERT_TRUE(reload.Replace(1, reverse ? kLexiconB : many));
    ASSERT_TRUE(reload.Finish(&index));
    ASSERT_TRUE(index);
    ASSERT_TRUE(reload.Replace(2, reverse ? many : kLexiconB));
    ASSERT_FALSE(reload.Finish(&index));
    EXPECT_FALSE(index);
    ASSERT_TRUE(reload.Replace(2, kLexiconB));
    ASSERT_TRUE(reload.Finish(&index));
    EXPECT_TRUE(index);
    EXPECT_FALSE(reload.HasRows(1));
  }
}

TEST_F(LexiconLatticeTest, LexiconReloadDropsDraftWhenRemovedDuringLookup) {
  class RevokingDictionary final : public DictionaryInterface {
   public:
    dictionary::UserDictionaryInterface* user = nullptr;
    void LookupPrefix(absl::string_view, const ConversionOptions&,
                      Callback*) const override {
      if (user) EXPECT_TRUE(user->Load(user_dictionary::UserDictionaryStorage{}));
    }
  };
  auto dict = std::make_unique<RevokingDictionary>();
  auto* observer = dict.get();
  auto modules = engine::ModulesPresetBuilder()
                     .PresetDictionary(std::move(dict))
                     .Build(std::make_unique<testing::MockDataManager>())
                     .value();
  auto& user = modules->GetUserDictionary();
  user.WaitForReloader();
  user_dictionary::UserDictionaryStorage storage;
  auto* e = storage.add_dictionaries()->add_entries();
  e->set_key("ぬめれそ");
  e->set_value("架空語甲");
  e->set_pos(user_dictionary::UserDictionary::NOUN);
  e->set_contextual(true);
  ASSERT_TRUE(user.Load(storage));
  LexiconWatcher watcher(*modules);
  const auto request = ConversionRequestBuilder()
                           .SetContext(NormalLexiconContext())
                           .SetKey("ぬめれそ")
                           .Build();
  auto view = LexiconConversion::Acquire(request, user, watcher);
  ASSERT_TRUE(view);
  EXPECT_TRUE(view->IsCurrent(user, watcher));
  observer->user = &user;
  ImmutableConverter converter(*modules);
  Segments draft;
  draft.InitForConvert(request.key());
  ASSERT_TRUE(converter.ConvertWithLexicon(request.options(), &draft, view->sources()));
  EXPECT_FALSE(view->IsCurrent(user, watcher));
  EXPECT_FALSE(LexiconConversion::Acquire(request, user, watcher));
}

}  // namespace

TEST(ImmutableConverterTest, KeepKeyForPrediction) {
  std::unique_ptr<MockDataAndImmutableConverter> data_and_converter =
      std::make_unique<MockDataAndImmutableConverter>();
  Segments segments;
  const ConversionRequest request =
      ConversionRequestBuilder()
          .SetOptions({.request_type = ConversionRequest::PREDICTION,
                       .max_conversion_candidates_size = 10})
          .Build();
  Segment* segment = segments.add_segment();
  const std::string kRequestKey = "よろしくおねがいしま";
  segment->set_key(kRequestKey);
  EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                          &segments));
  EXPECT_EQ(segments.segments_size(), 1);
  EXPECT_GT(segments.segment(0).candidates_size(), 0);
  EXPECT_EQ(segments.segment(0).key(), kRequestKey);
}

TEST(ImmutableConverterTest, ResegmentTest) {
  std::unique_ptr<MockDataAndImmutableConverter> data_and_converter =
      std::make_unique<MockDataAndImmutableConverter>();
  Segments segments;
  const ConversionRequest request =
      ConversionRequestBuilder()
          .SetOptions({.request_type = ConversionRequest::CONVERSION,
                       .max_conversion_candidates_size = 10})
          .Build();

  {
    segments.Clear();
    Segment* segment = segments.add_segment();
    const std::string kRequestKey = "1ねんせい";
    segment->set_key(kRequestKey);
    EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                            &segments));
    EXPECT_EQ(segments.segments_size(), 2);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "1");
    EXPECT_EQ(segments.segment(1).candidate(0).value, "年生");
  }

  {
    segments.Clear();
    Segment* segment = segments.add_segment();
    const std::string kRequestKey = "ちゅう2";
    segment->set_key(kRequestKey);
    EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                            &segments));
    EXPECT_EQ(segments.segments_size(), 2);
    EXPECT_EQ(segments.segment(0).candidate(0).value, "中");
    EXPECT_EQ(segments.segment(1).candidate(0).value, "2");
  }
}

TEST(ImmutableConverterTest, DummyCandidatesCost) {
  std::unique_ptr<MockDataAndImmutableConverter> data_and_converter =
      std::make_unique<MockDataAndImmutableConverter>();
  Segment segment;
  SetCandidate("てすと", "test", &segment);
  data_and_converter->GetConverterTestPeer().InsertDummyCandidates(&segment,
                                                                   10);
  EXPECT_GE(segment.candidates_size(), 3);
  EXPECT_LT(segment.candidate(0).wcost, segment.candidate(1).wcost);
  EXPECT_LT(segment.candidate(0).wcost, segment.candidate(2).wcost);
}

TEST(ImmutableConverterTest, DummyCandidatesInnerSegmentBoundary) {
  std::unique_ptr<MockDataAndImmutableConverter> data_and_converter =
      std::make_unique<MockDataAndImmutableConverter>();
  Segment segment;
  SetCandidate("てすと", "test", &segment);
  Candidate* c = segment.mutable_candidate(0);
  c->inner_segment_boundary = converter::BuildInnerSegmentBoundary(
      {{3, 2, 3, 2}, {6, 2, 6, 2}}, c->key, c->value);
  EXPECT_EQ(c->inner_segment_boundary.size(), 2);

  data_and_converter->GetConverterTestPeer().InsertDummyCandidates(&segment,
                                                                   10);
  ASSERT_GE(segment.candidates_size(), 3);
  for (size_t i = 1; i < 3; ++i) {
    EXPECT_TRUE(segment.candidate(i).inner_segment_boundary.empty());
  }
}

namespace {
class KeyCheckDictionary : public DictionaryInterface {
 public:
  explicit KeyCheckDictionary(absl::string_view query)
      : target_query_(query), received_target_query_(false) {}
  ~KeyCheckDictionary() override = default;

  bool HasKey(absl::string_view key) const override { return false; }
  bool HasValue(absl::string_view value) const override { return false; }

  void LookupPredictive(absl::string_view key, const ConversionOptions& options,
                        Callback* callback) const override {
    if (key == target_query_) {
      received_target_query_ = true;
    }
  }

  void LookupPrefix(absl::string_view key, const ConversionOptions& options,
                    Callback* callback) const override {
    // No check
  }

  void LookupExact(absl::string_view key, const ConversionOptions& options,
                   Callback* callback) const override {
    // No check
  }

  void LookupReverse(absl::string_view str, const ConversionOptions& options,
                     Callback* callback) const override {
    // No check
  }

  bool received_target_query() const { return received_target_query_; }

  void clear_received_target_query() { received_target_query_ = false; }

 private:
  const std::string target_query_;
  mutable bool received_target_query_;
};
}  // namespace

TEST(ImmutableConverterTest, InnerSegmenBoundaryForPrediction) {
  std::unique_ptr<MockDataAndImmutableConverter> data_and_converter =
      std::make_unique<MockDataAndImmutableConverter>();
  Segments segments;
  Segment* segment = segments.add_segment();
  const std::string kRequestKey = "わたしのなまえはなかのです";
  segment->set_key(kRequestKey);
  const ConversionRequest request =
      ConversionRequestBuilder()
          .SetOptions({.request_type = ConversionRequest::PREDICTION,
                       .max_conversion_candidates_size = 1})
          .Build();
  EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                          &segments));
  ASSERT_EQ(1, segments.segments_size());
  ASSERT_EQ(1, segments.segment(0).candidates_size());

  // Result will be, "私の|名前は|中ノです" with mock dictionary.
  const Candidate& cand = segments.segment(0).candidate(0);
  std::vector<absl::string_view> keys, values, content_keys, content_values;
  for (const auto& iter : cand.inner_segments()) {
    keys.push_back(iter.GetKey());
    values.push_back(iter.GetValue());
    content_keys.push_back(iter.GetContentKey());
    content_values.push_back(iter.GetContentValue());
  }
  ASSERT_EQ(keys.size(), 3);
  EXPECT_EQ(keys[0], "わたしの");
  EXPECT_EQ(keys[1], "なまえは");
  EXPECT_EQ(keys[2], "なかのです");

  ASSERT_EQ(values.size(), 3);
  EXPECT_EQ(values[0], "私の");
  EXPECT_EQ(values[1], "名前は");
  EXPECT_EQ(values[2], "中ノです");

  ASSERT_EQ(3, content_keys.size());
  EXPECT_EQ(content_keys[0], "わたし");
  EXPECT_EQ(content_keys[1], "なまえ");
  EXPECT_EQ(content_keys[2], "なかの");

  ASSERT_EQ(content_values.size(), 3);
  EXPECT_EQ(content_values[0], "私");
  EXPECT_EQ(content_values[1], "名前");
  EXPECT_EQ(content_values[2], "中ノ");
}

TEST(ImmutableConverterTest, NoInnerSegmenBoundaryForConversion) {
  std::unique_ptr<MockDataAndImmutableConverter> data_and_converter =
      std::make_unique<MockDataAndImmutableConverter>();
  Segments segments;
  Segment* segment = segments.add_segment();
  const std::string kRequestKey = "わたしのなまえはなかのです";
  segment->set_key(kRequestKey);
  const ConversionRequest request =
      ConversionRequestBuilder()
          .SetRequestType(ConversionRequest::CONVERSION)
          .Build();
  EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                          &segments));
  EXPECT_LE(1, segments.segments_size());
  EXPECT_LT(0, segments.segment(0).candidates_size());
  for (size_t i = 0; i < segments.segment(0).candidates_size(); ++i) {
    const Candidate& cand = segments.segment(0).candidate(i);
    EXPECT_TRUE(cand.inner_segment_boundary.empty());
  }
}

TEST(ImmutableConverterTest, MakeLatticeKatakana) {
  std::unique_ptr<MockDataAndImmutableConverter> data_and_converter =
      std::make_unique<MockDataAndImmutableConverter>();
  ImmutableConverterTestPeer converter =
      data_and_converter->GetConverterTestPeer();

  Segments segments;

  Segment* segment = segments.add_segment();
  segment->set_segment_type(Segment::FREE);
  segment->set_key("カタカナです");

  Lattice lattice;
  lattice.SetKey("カタカナです");
  const ConversionRequest request;
  converter.MakeLattice(request.options(), &segments, &lattice);

  // If the first character of a node is `ALPHABET` or `KATAKANA`,
  // `AddCharacterTypeBasedNodes` should create a node of the character type.
  const Node* node = lattice.begin_nodes(0).back();
  EXPECT_EQ(node->key, "カタカナ");
  EXPECT_EQ(node->value, "カタカナ");
}

TEST(ImmutableConverterTest, NotConnectedTest) {
  std::unique_ptr<MockDataAndImmutableConverter> data_and_converter =
      std::make_unique<MockDataAndImmutableConverter>();
  ImmutableConverterTestPeer converter =
      data_and_converter->GetConverterTestPeer();

  Segments segments;

  Segment* segment = segments.add_segment();
  segment->set_segment_type(Segment::FIXED_BOUNDARY);
  segment->set_key("しょうめい");

  segment = segments.add_segment();
  segment->set_segment_type(Segment::FREE);
  segment->set_key("できる");

  Lattice lattice;
  lattice.SetKey("しょうめいできる");
  const ConversionRequest request;
  converter.MakeLattice(request.options(), &segments, &lattice);

  converter.Viterbi(request.options(), segments, &lattice);

  // Intentionally segmented position - 1
  const size_t pos = strlen("しょうめ");
  bool tested = false;
  for (const Node* rnode : lattice.begin_nodes(pos)) {
    if (Util::CharsLen(rnode->key) <= 1) {
      continue;
    }
    // If len(rnode->value) > 1, that node should cross over the boundary
    EXPECT_EQ(rnode->prev, nullptr);
    tested = true;
  }
  EXPECT_TRUE(tested);
}

TEST(ImmutableConverterTest, HistoryKeyLengthIsVeryLong) {
  // "あ..." (100 times)
  const std::string kA100 =
      "あああああああああああああああああああああああああ"
      "あああああああああああああああああああああああああ"
      "あああああああああああああああああああああああああ"
      "あああああああああああああああああああああああああ";

  // Set up history segments.
  Segments segments;
  for (int i = 0; i < 4; ++i) {
    Segment* segment = segments.add_segment();
    segment->set_key(kA100);
    segment->set_segment_type(Segment::HISTORY);
    Candidate* candidate = segment->add_candidate();
    candidate->key = kA100;
    candidate->value = kA100;
  }

  // Set up a conversion segment.
  Segment* segment = segments.add_segment();
  const std::string kRequestKey = "あ";
  segment->set_key(kRequestKey);

  // Verify that history segments are cleared due to its length limit and at
  // least one candidate is generated.
  std::unique_ptr<MockDataAndImmutableConverter> data_and_converter =
      std::make_unique<MockDataAndImmutableConverter>();
  const ConversionRequest request =
      ConversionRequestBuilder()
          .SetRequestType(ConversionRequest::CONVERSION)
          .Build();
  EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                          &segments));
  EXPECT_EQ(segments.history_segments_size(), 0);
  ASSERT_EQ(segments.conversion_segments_size(), 1);
  EXPECT_GT(segments.segment(0).candidates_size(), 0);
  EXPECT_EQ(segments.segment(0).key(), kRequestKey);
}

namespace {
bool AutoPartialSuggestionTestHelper(const ConversionRequest& request) {
  std::unique_ptr<MockDataAndImmutableConverter> data_and_converter =
      std::make_unique<MockDataAndImmutableConverter>();
  Segments segments;
  ConversionRequest::Options options = request.options();
  options.request_type = ConversionRequest::PREDICTION;
  options.max_conversion_candidates_size = 10;
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetConversionRequest(request)
          .SetOptions(std::move(options))
          .Build();
  Segment* segment = segments.add_segment();
  const std::string kRequestKey = "わたしのなまえはなかのです";
  segment->set_key(kRequestKey);
  EXPECT_TRUE(data_and_converter->GetConverter()->Convert(
      conversion_request.options(), &segments));
  EXPECT_EQ(segments.conversion_segments_size(), 1);
  EXPECT_LT(0, segments.segment(0).candidates_size());
  bool includes_only_first = false;
  absl::string_view segment_key = segments.segment(0).key();
  for (size_t i = 0; i < segments.segment(0).candidates_size(); ++i) {
    const Candidate& cand = segments.segment(0).candidate(i);
    if (cand.key.size() < segment_key.size() &&
        segment_key.starts_with(cand.key)) {
      includes_only_first = true;
      break;
    }
  }
  return includes_only_first;
}
}  // namespace

TEST(ImmutableConverterTest, EnableAutoPartialSuggestion) {
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetOptions({.create_partial_candidates = true})
          .Build();
  EXPECT_TRUE(conversion_request.options().create_partial_candidates);
  EXPECT_TRUE(AutoPartialSuggestionTestHelper(conversion_request));
}

TEST(ImmutableConverterTest, DisableAutoPartialSuggestion) {
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetOptions({.create_partial_candidates = false})
          .Build();
  EXPECT_FALSE(AutoPartialSuggestionTestHelper(conversion_request));
}

TEST(ImmutableConverterTest, AutoPartialSuggestionDefault) {
  const ConversionRequest conversion_request;
  EXPECT_FALSE(AutoPartialSuggestionTestHelper(conversion_request));
}

TEST(ImmutableConverterTest, FirstInnerSegment) {
  commands::Request request;
  request_test_util::FillMobileRequest(&request);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequest(request)
          .SetOptions({
              .request_type = ConversionRequest::PREDICTION,
              .max_conversion_candidates_size = 100,
              .create_partial_candidates = true,
          })
          .Build();

  auto data_and_converter = std::make_unique<MockDataAndImmutableConverter>();

  Segments segments;
  Segment* segment = segments.add_segment();
  segment->set_key("くるまでこうどうした");
  EXPECT_TRUE(data_and_converter->GetConverter()->Convert(
      conversion_request.options(), &segments));

  constexpr auto KeyIs = [](const auto& key) {
    return Field(&Candidate::key, StrEq(key));
  };

  EXPECT_THAT(*segment, ContainsCandidate(KeyIs("くるまでこうどうした")));
  EXPECT_THAT(*segment, ContainsCandidate(KeyIs("くるまで")));
  EXPECT_THAT(*segment, ContainsCandidate(KeyIs("くる")));
}

TEST(ImmutableConverterTest, FirstInnerSegmentFiltering) {
  commands::Request request;
  request_test_util::FillMobileRequest(&request);
  const ConversionRequest conversion_request =
      ConversionRequestBuilder()
          .SetRequest(request)
          .SetOptions({
              .request_type = ConversionRequest::PREDICTION,
              .max_conversion_candidates_size = 100,
              .create_partial_candidates = true,
          })
          .Build();

  auto data_and_converter = std::make_unique<MockDataAndImmutableConverter>();
  constexpr auto ValueIs = [](const auto& value) {
    return Field(&Candidate::value, StrEq(value));
  };

  {
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("したとき");
    EXPECT_TRUE(data_and_converter->GetConverter()->Convert(
        conversion_request.options(), &segments));

    EXPECT_THAT(*segment, ContainsCandidate(ValueIs("した時")));
    // The same segment structure, but included by char coverage rule.
    EXPECT_THAT(*segment, ContainsCandidate(ValueIs("したとき")));
  }
  {
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("のとき");
    EXPECT_TRUE(data_and_converter->GetConverter()->Convert(
        conversion_request.options(), &segments));

    EXPECT_THAT(*segment, ContainsCandidate(ValueIs("の時")));
    // The same segment structure, included by char coverage.
    EXPECT_THAT(*segment, ContainsCandidate(ValueIs("のとき")));
  }
  {
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("かえる");
    EXPECT_TRUE(data_and_converter->GetConverter()->Convert(
        conversion_request.options(), &segments));

    EXPECT_THAT(*segment, ContainsCandidate(ValueIs("換える")));
    EXPECT_THAT(*segment, ContainsCandidate(ValueIs("代える")));
    EXPECT_THAT(*segment, ContainsCandidate(ValueIs("買える")));
    // Included by cost diff
    EXPECT_THAT(*segment, ContainsCandidate(ValueIs("飼える")));
  }
  {
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("くるまでこうどうした");
    EXPECT_TRUE(data_and_converter->GetConverter()->Convert(
        conversion_request.options(), &segments));

    EXPECT_THAT(*segment, ContainsCandidate(ValueIs("車で行動した")));
    EXPECT_THAT(*segment, ContainsCandidate(ValueIs("車で")));
    EXPECT_THAT(*segment, ContainsCandidate(ValueIs("来るまで")));
    EXPECT_THAT(*segment, ContainsCandidate(ValueIs("くるまで")));
  }
}

// Confirm t13n (Hiragana to English) conversions twice work (b/427316871).
TEST(ImmutableConverterTest, T13nConversionTwice) {
  std::unique_ptr<MockDataAndImmutableConverter> data_and_converter =
      std::make_unique<MockDataAndImmutableConverter>();
  Segments segments;
  {
    Segment* segment = segments.add_segment();
    segment->set_key("ぐうぐる");
  }
  const ConversionRequest request;
  EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                          &segments));
  ASSERT_EQ(segments.segments_size(), 1);

  const int index =
      GetCandidateIndexByValue("Google", segments.conversion_segment(0));
  ASSERT_NE(index, -1);

  {  // Make the existing segment HISTORY
    Segment& segment = *segments.mutable_segment(0);
    segment.set_segment_type(Segment::HISTORY);
    segment.move_candidate(index, 0);
    if (index != 0) {
      segment.mutable_candidate(0)->attributes |= Attribute::RERANKED;
    }
  }

  {  // Add a new segment for t13n conversion again.
    Segment* segment = segments.add_segment();
    segment->set_key("ぐーぐる");
  }
  EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                          &segments));
  ASSERT_EQ(segments.segments_size(), 2);
  ASSERT_EQ(segments.conversion_segments_size(), 1);

  ASSERT_NE(GetCandidateIndexByValue("Google", segments.conversion_segment(0)),
            -1);
}

TEST(ImmutableConverterTest, ParticleOmissionBonusTest) {
  auto data_and_converter = std::make_unique<MockDataAndImmutableConverter>();
  const std::string kRequestKey = "あんけーとひかえる";

  int cost_bonus_2000 = 0;
  {
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key(kRequestKey);

    commands::Request request_proto;
    request_proto.mutable_decoder_experiment_params()
        ->set_particle_omission_transition_cost_bonus(2000);

    const ConversionRequest request =
        ConversionRequestBuilder()
            .SetRequest(request_proto)
            .SetRequestType(ConversionRequest::CONVERSION)
            .Build();

    EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                            &segments));
    ASSERT_GT(segments.segments_size(), 0);
    ASSERT_GT(segments.segment(0).candidates_size(), 0);
    std::string converted_value;
    for (size_t i = 0; i < segments.segments_size(); ++i) {
      converted_value += segments.segment(i).candidate(0).value;
    }
    EXPECT_EQ(converted_value, "アンケート控える");
    cost_bonus_2000 = segments.segment(0).candidate(0).cost;
  }

  int cost_bonus_2001 = 0;
  {
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key(kRequestKey);

    commands::Request request_proto;
    request_proto.mutable_decoder_experiment_params()
        ->set_particle_omission_transition_cost_bonus(2001);

    const ConversionRequest request =
        ConversionRequestBuilder()
            .SetRequest(request_proto)
            .SetRequestType(ConversionRequest::CONVERSION)
            .Build();

    EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                            &segments));
    ASSERT_GT(segments.segments_size(), 0);
    ASSERT_GT(segments.segment(0).candidates_size(), 0);
    std::string converted_value;
    for (size_t i = 0; i < segments.segments_size(); ++i) {
      converted_value += segments.segment(i).candidate(0).value;
    }
    EXPECT_EQ(converted_value, "アンケート控える");
    cost_bonus_2001 = segments.segment(0).candidate(0).cost;
  }

  // Cost of the first segment should be reduced by 1 for bonus 2001 compared to
  // 2000.
  EXPECT_EQ(cost_bonus_2000 - cost_bonus_2001, 1);
}

TEST(ImmutableConverterTest, ParticleOmissionBonusPredictionTest) {
  auto data_and_converter = std::make_unique<MockDataAndImmutableConverter>();
  const std::string kRequestKey = "あんけーとひかえる";

  int cost_bonus_2000 = 0;
  {
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key(kRequestKey);

    commands::Request request_proto;
    request_proto.mutable_decoder_experiment_params()
        ->set_particle_omission_transition_cost_bonus(2000);

    const ConversionRequest request =
        ConversionRequestBuilder()
            .SetRequest(request_proto)
            .SetRequestType(ConversionRequest::PREDICTION)
            .Build();

    EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                            &segments));
    ASSERT_GT(segments.segments_size(), 0);
    ASSERT_GT(segments.segment(0).candidates_size(), 0);
    std::string converted_value;
    for (size_t i = 0; i < segments.segments_size(); ++i) {
      converted_value += segments.segment(i).candidate(0).value;
    }
    EXPECT_EQ(converted_value, "アンケート控える");
    cost_bonus_2000 = segments.segment(0).candidate(0).cost;
  }

  int cost_bonus_2001 = 0;
  {
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key(kRequestKey);

    commands::Request request_proto;
    request_proto.mutable_decoder_experiment_params()
        ->set_particle_omission_transition_cost_bonus(2001);

    const ConversionRequest request =
        ConversionRequestBuilder()
            .SetRequest(request_proto)
            .SetRequestType(ConversionRequest::PREDICTION)
            .Build();

    EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                            &segments));
    ASSERT_GT(segments.segments_size(), 0);
    ASSERT_GT(segments.segment(0).candidates_size(), 0);
    std::string converted_value;
    for (size_t i = 0; i < segments.segments_size(); ++i) {
      converted_value += segments.segment(i).candidate(0).value;
    }
    EXPECT_EQ(converted_value, "アンケート控える");
    cost_bonus_2001 = segments.segment(0).candidate(0).cost;
  }

  // Cost of the first segment should be reduced by 1 for bonus 2001 compared to
  // 2000.
  EXPECT_EQ(cost_bonus_2000 - cost_bonus_2001, 1);
}

TEST(ImmutableConverterTest,
     NormalizeHistorySegmentsClearsInconsistentInnerSegmentBoundary) {
  auto data_and_converter = std::make_unique<MockDataAndImmutableConverter>();
  Segments segments;

  Segment* history_segment = segments.add_segment();
  history_segment->set_key("１２");
  history_segment->set_segment_type(Segment::HISTORY);
  Candidate* history_cand = history_segment->add_candidate();
  history_cand->key = "１２";
  history_cand->value = "１２";
  history_cand->content_key = "１２";
  history_cand->content_value = "１２";
  history_cand->inner_segment_boundary =
      converter::BuildInnerSegmentBoundary({{6, 6, 6, 6}}, "１２", "１２");
  ASSERT_FALSE(history_cand->inner_segment_boundary.empty());

  Segment* conversion_segment = segments.add_segment();
  conversion_segment->set_key("がつ");

  const ConversionRequest request =
      ConversionRequestBuilder()
          .SetRequestType(ConversionRequest::CONVERSION)
          .Build();
  EXPECT_TRUE(data_and_converter->GetConverter()->Convert(request.options(),
                                                          &segments));
  ASSERT_EQ(segments.history_segments_size(), 1);
  EXPECT_EQ(segments.history_segment(0).key(), "2");
  EXPECT_EQ(segments.history_segment(0).candidate(0).key, "12");
  EXPECT_EQ(segments.history_segment(0).candidate(0).value, "2");
  EXPECT_TRUE(
      segments.history_segment(0).candidate(0).inner_segment_boundary.empty());
}

TEST(ImmutableConverterTest, FunctionalNiShikaPenalizesKanjiHijack) {
  auto fixture = std::make_unique<MockDataAndImmutableConverter>();
  const dictionary::PosMatcher& pos = fixture->GetPosMatcher();
  const uint16_t particle_id = pos.GetAcceptableParticleAtBeginOfSegmentId();
  const uint16_t number_id = pos.GetKanjiNumberId();
  ASSERT_TRUE(pos.IsFunctional(particle_id));
  ASSERT_TRUE(pos.IsKanjiNumber(number_id));

  Lattice lattice;
  lattice.SetKey("にしか");
  Node* numeral = lattice.NewNode();
  numeral->key = "に";
  numeral->value = "二";
  numeral->lid = number_id;
  numeral->rid = number_id;
  numeral->node_type = Node::NOR_NODE;
  numeral->wcost = 0;
  lattice.Insert(0, numeral);

  Node* ni = lattice.NewNode();
  ni->key = "に";
  ni->value = "に";
  ni->lid = particle_id;
  ni->rid = particle_id;
  ni->node_type = Node::NOR_NODE;
  lattice.Insert(0, ni);

  Node* shika = lattice.NewNode();
  shika->key = "しか";
  shika->value = "しか";
  shika->lid = particle_id;
  shika->rid = particle_id;
  shika->node_type = Node::NOR_NODE;
  lattice.Insert(std::string("に").size(), shika);

  fixture->GetConverterTestPeer().ApplyFunctionalKanaGuard("", &lattice);
  EXPECT_GT(numeral->wcost, 0);
}

TEST(ImmutableConverterTest, FunctionalPathRunsFromEachRequestedBoundary) {
  auto fixture = std::make_unique<MockDataAndImmutableConverter>();
  const auto& pos = fixture->GetPosMatcher();
  const auto particle = pos.GetAcceptableParticleAtBeginOfSegmentId();
  const auto number = pos.GetKanjiNumberId();
  for (bool linked : {false, true}) {
    SCOPED_TRACE(linked);
    Lattice lattice;
    lattice.SetKey("にはにはに");
    auto add = [&](size_t start, const char* key, const char* value,
                   uint16_t id) {
      Node* node = lattice.NewNode();
      node->key = key;
      node->value = value;
      node->lid = node->rid = id;
      node->node_type = Node::NOR_NODE;
      node->wcost = 0;
      lattice.Insert(start, node);
      return node;
    };
    const size_t width = std::string("に").size();
    Node* old = add(0, "に", "二", number);
    add(0, "には", "には", particle);
    Node* one = add(2 * width, "に", "二", number);
    Node* two = add(2 * width, "に", "二", number);
    // A whole phrase supports the first guard. Only a suffix path
    // beginning at は can provide numeric evidence after 二.
    add(2 * width, "には", "には", particle);
    add(2 * width, "に", "に", particle);
    if (linked) add(3 * width, "は", "は", particle);
    add(4 * width, "に", "二", number);
    fixture->GetConverterTestPeer().ApplyFunctionalKanaGuard("には", &lattice);
    EXPECT_EQ(old->wcost, 0);
    EXPECT_EQ(one->wcost, linked ? 1000 : 2800);
    EXPECT_EQ(two->wcost, one->wcost);
  }
}

TEST(ImmutableConverterTest, FunctionalNiShikaNeedsRealKanaPath) {
  auto fixture = std::make_unique<MockDataAndImmutableConverter>();
  const dictionary::PosMatcher& pos = fixture->GetPosMatcher();
  Lattice lattice;
  lattice.SetKey("にしか");
  Node* numeral = lattice.NewNode();
  numeral->key = "に";
  numeral->value = "二";
  numeral->lid = pos.GetKanjiNumberId();
  numeral->rid = pos.GetKanjiNumberId();
  numeral->node_type = Node::NOR_NODE;
  numeral->wcost = 0;
  lattice.Insert(0, numeral);
  // With no alternate functional path, the guard must not change numeric cost.
  fixture->GetConverterTestPeer().ApplyFunctionalKanaGuard("", &lattice);
  EXPECT_EQ(numeral->wcost, 0);
}

TEST(ImmutableConverterTest, FunctionalNiShikaDoesNotBiasLongNumericReading) {
  auto fixture = std::make_unique<MockDataAndImmutableConverter>();
  const dictionary::PosMatcher& pos = fixture->GetPosMatcher();
  const uint16_t particle_id = pos.GetAcceptableParticleAtBeginOfSegmentId();
  const uint16_t number_id = pos.GetKanjiNumberId();
  ASSERT_TRUE(pos.IsFunctional(particle_id));
  ASSERT_TRUE(pos.IsKanjiNumber(number_id));

  for (const absl::string_view key : {"にしかない", "にしかできない"}) {
    Lattice lattice;
    lattice.SetKey(std::string(key));
    Node* numeral = lattice.NewNode();
    numeral->key = "に";
    numeral->value = "二";
    numeral->lid = number_id;
    numeral->rid = number_id;
    numeral->node_type = Node::NOR_NODE;
    numeral->wcost = 0;
    lattice.Insert(0, numeral);

    Node* ni = lattice.NewNode();
    ni->key = "に";
    ni->value = "に";
    ni->lid = particle_id;
    ni->rid = particle_id;
    ni->node_type = Node::NOR_NODE;
    lattice.Insert(0, ni);
    Node* shika = lattice.NewNode();
    shika->key = "しか";
    shika->value = "しか";
    shika->lid = particle_id;
    shika->rid = particle_id;
    shika->node_type = Node::NOR_NODE;
    lattice.Insert(std::string("に").size(), shika);
    fixture->GetConverterTestPeer().ApplyFunctionalKanaGuard("", &lattice);
    EXPECT_EQ(numeral->wcost, 0) << std::string(key);
  }
}

}  // namespace mozc

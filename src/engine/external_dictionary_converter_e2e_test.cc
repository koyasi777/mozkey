// Copyright 2026 Mozkey contributors.
// End-to-end converter regression tests without installing or launching an IME.
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "base/file_util.h"
#include "base/file/temp_dir.h"
#include "base/system_util.h"
#include "composer/composer.h"
#include "composer/table.h"
#include "config/config_handler.h"
#include "converter/converter_mock.h"
#include "converter/segments.h"
#include "data_manager/testing/mock_data_manager.h"
#include "dictionary/external_dictionary_manager.h"
#include "engine/engine.h"
#include "engine/engine_converter.h"
#include "protocol/commands.pb.h"
#include "protocol/user_dictionary_storage.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace {

class ExternalDictionaryConverterE2ETest
    : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    original_config_ = config::ConfigHandler::GetCopiedConfig();
    file_ = FileUtil::JoinPath(dir_.path(), "external.tsv");
  }

  void TearDown() override {
    config::ConfigHandler::SetConfig(original_config_);
  }

  void Initialize(const std::string& contents) {
    ASSERT_TRUE(FileUtil::SetContents(file_, contents).ok());
    config::Config config = config::ConfigHandler::GetCopiedConfig();
    config.set_enable_external_dictionary(true);
    config.set_external_dictionary_path(file_);
    config::ConfigHandler::SetConfig(config);

    auto maybe_engine =
        Engine::CreateEngine(std::make_unique<testing::MockDataManager>());
    ASSERT_TRUE(maybe_engine.ok()) << maybe_engine.status();
    engine_ = std::move(*maybe_engine);
    manager_ = engine_->GetModulesForTesting().GetExternalDictionaryManager();
    ASSERT_NE(manager_, nullptr);
    ASSERT_TRUE(manager_->PollOnceForTesting().ok());
  }

  bool HasExternalCandidate(const std::string& key,
                            const std::string& surface) const {
    Segments segments;
    const ConversionRequest request = ConversionRequestBuilder()
        .SetRequestType(ConversionRequest::CONVERSION)
        .SetKey(key)
        .Build();
    if (!engine_->GetConverter()->StartConversion(request, &segments)) {
      ADD_FAILURE() << "StartConversion failed for " << key;
      return false;
    }
    if (segments.conversion_segments_size() != 1) {
      ADD_FAILURE() << "External candidate not injectable: reading=" << key
                    << ", conversion_segments="
                    << segments.conversion_segments_size()
                    << ", segments=" << segments.DebugString();
      return false;
    }
    const Segment& segment = segments.conversion_segment(0);
    for (size_t i = 0; i < segment.candidates_size(); ++i) {
      const auto& c = segment.candidate(i);
      if (c.value == surface && c.description == "外部辞書") {
        return i > 0;  // Native first candidate must stay first.
      }
    }
    ADD_FAILURE() << "External candidate missing: reading=" << key
                  << ", expected=" << surface
                  << ", segments=" << segments.DebugString();
    return false;
  }

  TempDirectory dir_ = testing::MakeTempDirectoryOrDie();
  std::string file_;
  config::Config original_config_;
  std::unique_ptr<Engine> engine_;
  std::shared_ptr<dictionary::ExternalDictionaryManager> manager_;
};

TEST_F(ExternalDictionaryConverterE2ETest, Phase14ReportTracksCodec) {
  ASSERT_NO_FATAL_FAILURE(Initialize("はし\t橋\n"));
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_incognito_mode(false);
  cfg.set_presentation_mode(false);
  auto report = engine_->GetLocalLexiconReport(cfg);
  ASSERT_EQ(report.candidate_sources_size(), 1);
  EXPECT_EQ(report.candidate_sources(0).entry_count(), 1);
  EXPECT_EQ(report.candidate_sources(0).resolved_charset(), "utf8");
  const auto previous = cfg;
  auto* option = cfg.add_external_dictionary_source_options();
  option->set_path(file_);
  option->set_charset("auto");
  ASSERT_TRUE(FileUtil::SetContents(file_, "\x82\xcd\x82\xb5\x09\x8b\xb4").ok());
  engine_->ApplyConfig(previous, cfg);
  ASSERT_TRUE(manager_->PollOnceForTesting().ok());
  report = engine_->GetLocalLexiconReport(cfg);
  ASSERT_EQ(report.candidate_sources_size(), 1);
  EXPECT_EQ(report.candidate_sources(0).resolved_charset(), "sjis");
  EXPECT_EQ(report.candidate_sources(0).entry_count(), 1);
  EXPECT_EQ(report.SerializeAsString().find(file_), std::string::npos);
  EXPECT_EQ(report.SerializeAsString().find("橋"), std::string::npos);
  cfg.set_incognito_mode(true);
  EXPECT_EQ(engine_->GetLocalLexiconReport(cfg).candidate_sources_size(), 0);
}

TEST_F(ExternalDictionaryConverterE2ETest, Phase14ReportRejectsBrokenRow) {
  ASSERT_NO_FATAL_FAILURE(Initialize("001\tFirst\n"));
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_incognito_mode(false);
  cfg.set_presentation_mode(false);
  ASSERT_TRUE(FileUtil::SetContents(file_, "001\tNext\ninvalid").ok());
  EXPECT_FALSE(manager_->PollOnceForTesting().ok());
  const auto report = engine_->GetLocalLexiconReport(cfg);
  ASSERT_EQ(report.candidate_sources_size(), 1);
  const auto& row = report.candidate_sources(0);
  EXPECT_EQ(row.problem(), commands::LocalLexiconReport::CandidateSource::INVALID_TSV);
  EXPECT_EQ(row.line(), 2);
  EXPECT_TRUE(row.loaded());
  EXPECT_EQ(row.entry_count(), 1);
  EXPECT_EQ(manager_->LookupExact("001"), std::vector<std::string>{"First"});
}

TEST_F(ExternalDictionaryConverterE2ETest, KanaReadingReachesFullConverter) {
  Initialize("ぐうぐる\t外部辞書候補あ\n");
  ASSERT_NE(engine_, nullptr);
  EXPECT_TRUE(HasExternalCandidate("ぐうぐる", "外部辞書候補あ"));
}

TEST_F(ExternalDictionaryConverterE2ETest, NumericCodeReachesFullConverter) {
  Initialize("001234\t外部辞書候補い\n");
  ASSERT_NE(engine_, nullptr);
  EXPECT_TRUE(HasExternalCandidate("001234", "外部辞書候補い"));
}

TEST_F(ExternalDictionaryConverterE2ETest, AtomicReplacementAndDisable) {
  Initialize("ぐうぐる\t外部辞書旧候補\n");
  ASSERT_NE(engine_, nullptr);
  ASSERT_TRUE(HasExternalCandidate("ぐうぐる", "外部辞書旧候補"));

  const std::string replacement = FileUtil::JoinPath(dir_.path(), "next.tsv");
  ASSERT_TRUE(FileUtil::SetContents(replacement,
                                    "ぐうぐる\t外部辞書新候補\n").ok());
  ASSERT_TRUE(FileUtil::AtomicRename(replacement, file_).ok());
  ASSERT_TRUE(manager_->PollOnceForTesting().ok());
  EXPECT_TRUE(HasExternalCandidate("ぐうぐる", "外部辞書新候補"));

  config::Config config = config::ConfigHandler::GetCopiedConfig();
  config.set_enable_external_dictionary(false);
  config::ConfigHandler::SetConfig(config);
  ASSERT_TRUE(engine_->Reload());
  EXPECT_EQ(manager_->GetStatus().state,
            dictionary::ExternalDictionaryManager::State::kDisabled);
  EXPECT_TRUE(manager_->LookupExact("ぐうぐる").empty());
}

#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
class LexiconFileTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    original_ = config::ConfigHandler::GetCopiedConfig();
    config_ = original_;
    config_.set_use_dictionary_suggest(true);
    config_.set_use_live_conversion(false);
    config_.set_use_mitsume_unified_ranking(false);
    config_.set_use_zenz_live_correction(false);
    config_.set_incognito_mode(false);
    config_.clear_local_lexicon_ids();
    config_.add_local_lexicon_ids("alpha");
    path_ = FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                               "lexicon-alpha.tsv");
    context_.set_local_lexicon_normal_input(true);
  }
  void TearDown() override {
    engine_.reset();
    config::ConfigHandler::SetConfig(original_);
  }

  void Start() {
    ASSERT_TRUE(FileUtil::SetContents(path_, "ぬめれそぬめれそ\t架空語甲\t名詞\n").ok());
    config::ConfigHandler::SetConfig(config_);
    auto created = Engine::CreateEngine(std::make_unique<testing::MockDataManager>());
    ASSERT_TRUE(created.ok());
    engine_ = std::move(*created);
    engine_->GetModulesForTesting().GetUserDictionary().WaitForReloader();
    ASSERT_TRUE(Wait("架空語甲", true));
  }

  bool Has(const std::string& value, bool foreground = true) {
    const auto request = ConversionRequestBuilder()
                             .SetContext(context_)
                             .SetConfigView(config_)
                             .SetKey("ぬめれそぬめれそ")
                             .Build();
    Segments segments;
    segments.set_revert_id(173);
    const auto converter = engine_->GetConverter();
    const bool used = foreground &&
        converter->TryStartLocalConversion(request, &segments);
    const bool ok = used || converter->StartConversion(request, &segments);
    EXPECT_TRUE(ok);
    EXPECT_EQ(segments.revert_id(), 173);
    if (!ok || segments.conversion_segments_size() != 1) return false;
    const auto& segment = segments.conversion_segment(0);
    for (size_t i = 0; i < segment.candidates_size(); ++i) {
      if (segment.candidate(i).value == value) return true;
    }
    return false;
  }

  bool Wait(const std::string& value, bool present) {
    for (int i = 0; i < 160; ++i) {
      if (Has(value) == present) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
  }

  std::string path_;
  commands::Context context_;
  config::Config config_;
  config::Config original_;
  std::unique_ptr<Engine> engine_;
};

// Force publication after the foreground request captures its scope. Both
// conversion paths and all version checks still use the real converter.
class PublishingConverter final : public MockConverter {
 public:
  PublishingConverter(std::shared_ptr<const ConverterInterface> real,
                      std::function<void()> publish)
      : real_(std::move(real)), publish_(std::move(publish)) {
    ON_CALL(*this, StartConversion(::testing::_, ::testing::_))
        .WillByDefault([this](const ConversionRequest& req, Segments* out) {
          ++fallbacks;
          return real_->StartConversion(req, out);
        });
  }
  std::shared_ptr<const LocalLexiconScope> CaptureLocalScope(
      const ConversionRequest& req) const override {
    auto scope = real_->CaptureLocalScope(req);
    if (++captures == 1) {
      EXPECT_TRUE(scope);
      publish_();
      if (scope) EXPECT_FALSE(real_->LocalScopeCurrent(*scope, req.config()));
    }
    return scope;
  }
  bool LocalScopeCurrent(const LocalLexiconScope& scope,
                         const config::Config& cfg) const override {
    return real_->LocalScopeCurrent(scope, cfg);
  }
  bool TryStartLocalConversion(const ConversionRequest& req, Segments* out,
                               bool* hit, size_t index, int offset) const override {
    ++attempts;
    const bool ok = real_->TryStartLocalConversion(req, out, hit, index, offset);
    if (attempts == 1) EXPECT_FALSE(ok);
    return ok;
  }

  mutable int captures = 0;
  mutable int attempts = 0;
  int fallbacks = 0;

 private:
  std::shared_ptr<const ConverterInterface> real_;
  std::function<void()> publish_;
};

class LexiconSwapTest : public LexiconFileTest {
 protected:
  void Publish() {
    const std::string next = path_ + ".next";
    ASSERT_TRUE(FileUtil::SetContents(next, "ぬめれそぬめれそ\t架空語乙\t名詞\n").ok());
    ASSERT_TRUE(FileUtil::AtomicRename(next, path_).ok());
    ASSERT_TRUE(Wait("架空語乙", true));
  }

  void Check(std::function<void()> publish, bool expect_new) {
    ASSERT_NO_FATAL_FAILURE(Start());
    auto client = std::make_shared<commands::Request>();
    auto cfg = std::make_shared<config::Config>(config_);
    auto table = std::make_shared<composer::Table>();
    table->InitializeWithRequestAndConfig(*client, *cfg);
    composer::Composer input(table, *client, *cfg);
    input.SetPreeditTextForTestOnly("ぬめれそぬめれそ");
    auto backend = std::make_shared<PublishingConverter>(
        engine_->GetConverter(), std::move(publish));
    engine::EngineConverter session(backend, client, cfg);
    auto prefs = session.conversion_preferences();
    prefs.local_lexicon = true;
    ASSERT_TRUE(session.Convert(input, context_, prefs));
    ASSERT_FALSE(HasFatalFailure());
    commands::Output output;
    session.FillOutput(input, &output);
    bool got_new = false;
    for (const auto& word : output.all_candidate_words().candidates()) {
      EXPECT_NE(word.value(), "架空語甲");
      if (word.value() == "架空語乙") got_new = true;
    }
    if (!HasFailure() && expect_new && !got_new && backend->attempts == 1 &&
        backend->fallbacks == 1 && !session.HasLocalLexiconView()) {
      ADD_FAILURE() << "P10_OLD_SCOPE_DROPPED_BOTH";
    }
    EXPECT_EQ(got_new, expect_new);
    EXPECT_EQ(session.HasLocalLexiconView(), expect_new);
    EXPECT_TRUE(session.LocalLexiconCurrent());
    EXPECT_EQ(backend->attempts, expect_new ? 2 : 1);
    EXPECT_EQ(backend->fallbacks, expect_new ? 0 : 1);
    EXPECT_LE(backend->captures, 2);
  }
};

TEST_F(LexiconSwapTest, LexiconSwapKeepsNewWordOnSpace) {
  Check([this] { Publish(); }, true);
}

TEST_F(LexiconSwapTest, LexiconSwapRejectsReRegistration) {
  Check([this] {
    auto off = config_;
    off.clear_local_lexicon_ids();
    engine_->ApplyConfig(config_, off);
    engine_->ApplyConfig(off, config_);
    Publish();
  }, false);
}

TEST_F(LexiconSwapTest, LexiconSwapRejectsUserIndexChange) {
  Check([this] {
    ASSERT_NO_FATAL_FAILURE(Publish());
    user_dictionary::UserDictionaryStorage storage;
    auto* entry = storage.add_dictionaries()->add_entries();
    entry->set_key("ぬめれそぬめれそ");
    entry->set_value("架空語乙");
    entry->set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
    ASSERT_TRUE(engine_->GetModulesForTesting().GetUserDictionary().Load(storage));
  }, false);
}

TEST_F(LexiconFileTest, Phase11FilePinAffectsOneSegmentAndExpires) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto previous = config_;
  auto* rule = config_.add_local_lexicon_defaults();
  rule->set_id("alpha");
  rule->set_mode("pin");
  EXPECT_FALSE(Has("架空語甲"));  // An old snapshot cannot authorize a new rule.
  engine_->ApplyConfig(previous, config_);
  ASSERT_TRUE(Wait("架空語甲", true));
  auto session = engine_->CreateEngineConverter();
  auto request = std::make_shared<commands::Request>();
  auto cfg = std::make_shared<config::Config>(config_);
  session->SetRequest(request);
  session->SetConfig(cfg);
  auto table = std::make_shared<composer::Table>();
  table->InitializeWithRequestAndConfig(*request, *cfg);
  composer::Composer input(table, *request, *cfg);
  input.SetPreeditTextForTestOnly("ぬめれそぬめれそ");
  auto prefs = session->conversion_preferences();
  prefs.local_lexicon = true;
  ASSERT_TRUE(session->Convert(input, context_, prefs));
  EXPECT_TRUE(session->HasLocalPin("ぬめれそぬめれそ"));
  commands::Output output;
  session->FillOutput(input, &output);
  ASSERT_GT(output.all_candidate_words().candidates_size(), 0);
  EXPECT_EQ(output.all_candidate_words().candidates(0).value(), "架空語甲");
  const auto report = engine_->GetLocalLexiconReport(config_);
  ASSERT_EQ(report.entries_size(), 1);
  EXPECT_EQ(report.entries(0).loaded_rows(), 1);
  engine_->ApplyConfig(config_, previous);
  EXPECT_FALSE(session->LocalLexiconCurrent());
  config_ = previous;
  ASSERT_TRUE(Wait("架空語甲", true));
}

TEST_F(LexiconFileTest, Phase11SuppressAnotherFileAndRecover) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto old = config_;
  const auto path = FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                                       "lexicon-beta.tsv");
  ASSERT_TRUE(FileUtil::SetContents(path, "ぬめれそぬめれそ\t架空語甲\t名詞\n"
      "ぬめれそぬめれそ\t架空語乙\t名詞\tnormal\n").ok());
  config_.add_local_lexicon_ids("beta");
  auto* rule = config_.add_local_lexicon_defaults();
  rule->set_id("beta");
  rule->set_mode("suppress");
  engine_->ApplyConfig(old, config_);
  ASSERT_TRUE(Wait("架空語乙", true));
  EXPECT_FALSE(Has("架空語甲"));
  const auto report = engine_->GetLocalLexiconReport(config_);
  ASSERT_EQ(report.entries_size(), 2);
  EXPECT_EQ(report.entries(1).loaded_rows(), 2);
  engine_->ApplyConfig(config_, old);
  config_ = old;
  ASSERT_TRUE(Wait("架空語甲", true));
  EXPECT_FALSE(Has("架空語乙"));
}

TEST_F(LexiconFileTest, Phase11PersonalSuppressionOutlivesFilePin) {
  auto* rule = config_.add_local_lexicon_defaults();
  rule->set_id("alpha");
  rule->set_mode("pin");
  ASSERT_NO_FATAL_FAILURE(Start());
  user_dictionary::UserDictionaryStorage storage;
  auto* hide = storage.add_dictionaries()->add_entries();
  hide->set_key("ぬめれそぬめれそ");
  hide->set_value("架空語甲");
  hide->set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
  ASSERT_TRUE(engine_->GetModulesForTesting().GetUserDictionary().Load(storage));
  EXPECT_FALSE(Has("架空語甲"));
  const auto converter = engine_->GetConverter();
  EXPECT_TRUE(converter->IsSuppressedPair("ぬめれそぬめれそ", "架空語甲"));
  const auto previous = config_;
  config_.clear_local_lexicon_ids();
  config_.clear_local_lexicon_defaults();
  engine_->ApplyConfig(previous, config_);
  EXPECT_TRUE(converter->IsSuppressedPair("ぬめれそぬめれそ", "架空語甲"));
}

TEST_F(LexiconFileTest, LexiconRequestMustMatchPublishedNames) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto original = config_;
  config_.set_local_lexicon_ids(0, "beta");
  EXPECT_FALSE(Has("架空語甲"));
  config_ = original;
  config_.add_disabled_local_lexicon_ids("alpha");
  EXPECT_FALSE(Has("架空語甲"));
  config_ = original;
  config_.add_local_lexicon_ids("alpha");
  EXPECT_FALSE(Has("架空語甲"));
  config_ = original;
  EXPECT_TRUE(Has("架空語甲"));
}

TEST_F(LexiconFileTest, LexiconResizeRejectsNewSuppressionOnlyIndex) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto converter = engine_->GetConverter();
  const auto base = ConversionRequestBuilder().SetContext(context_)
      .SetConfigView(config_).SetKey("ぬめれそぬめれそ").Build();
  const auto scope = converter->CaptureLocalScope(base);
  ASSERT_TRUE(scope);
  const auto request = ConversionRequestBuilder().SetConversionRequestView(base)
      .Build().WithLocalScope(scope);
  Segments segments;
  segments.set_revert_id(215);
  ASSERT_TRUE(converter->TryStartLocalConversion(request, &segments));
  ASSERT_EQ(segments.conversion_segments_size(), 1);
  user_dictionary::UserDictionaryStorage data;
  auto* hide = data.add_dictionaries()->add_entries();
  hide->set_key("ぬめれそぬめれそ");
  hide->set_value("架空語甲");
  hide->set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
  ASSERT_TRUE(engine_->GetModulesForTesting().GetUserDictionary().Load(data));
  bool hit = true;
  EXPECT_FALSE(converter->TryStartLocalConversion(request, &segments, &hit, 0, -1));
  EXPECT_FALSE(hit);
  EXPECT_EQ(segments.revert_id(), 215);
  ASSERT_EQ(segments.conversion_segments_size(), 1);
  EXPECT_EQ(segments.conversion_segment(0).key(), "ぬめれそぬめれそ");
}

TEST_F(LexiconFileTest, LexiconPredictionScopeCannotAuthorizeConversion) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto converter = engine_->GetConverter();
  const auto prediction = ConversionRequestBuilder().SetContext(context_)
      .SetConfigView(config_).SetRequestType(RequestType::PREDICTION)
      .SetKey("ぬめれそぬめれそ").Build();
  const auto scope = converter->CaptureLocalScope(prediction);
  ASSERT_TRUE(scope);
  const auto conversion = ConversionRequestBuilder().SetContext(context_)
      .SetConfigView(config_).SetKey("ぬめれそぬめれそ").Build()
      .WithLocalScope(scope);
  Segments segments;
  EXPECT_FALSE(converter->TryStartLocalConversion(conversion, &segments));
  EXPECT_EQ(segments.conversion_segments_size(), 0);
}

TEST_F(LexiconFileTest, LexiconResizeRetainsGenerationOnSuccess) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto converter = engine_->GetConverter();
  const auto base = ConversionRequestBuilder().SetContext(context_)
      .SetConfigView(config_).SetKey("ぬめれそぬめれそ").Build();
  const auto scope = converter->CaptureLocalScope(base);
  ASSERT_TRUE(scope);
  const auto request = ConversionRequestBuilder().SetConversionRequestView(base)
      .Build().WithLocalScope(scope);
  Segments segments;
  ASSERT_TRUE(converter->TryStartLocalConversion(request, &segments));
  ASSERT_TRUE(converter->TryStartLocalConversion(request, &segments, nullptr, 0, -1));
  EXPECT_EQ(segments.conversion_segment(0).key(), "ぬめれそぬめれ");
  ASSERT_TRUE(converter->TryStartLocalConversion(request, &segments, nullptr, 0, 1));
  EXPECT_EQ(segments.conversion_segment(0).key(), "ぬめれそぬめれそ");
  EXPECT_TRUE(converter->LocalScopeCurrent(*scope, config_));
}

TEST_F(LexiconFileTest, LexiconRecheckExplicitResizeAndMarker) {
  ASSERT_NO_FATAL_FAILURE(Start());
  auto convert = [&](Segments* segments, bool* hit, int offset) {
    const auto request = ConversionRequestBuilder()
                             .SetContext(context_)
                             .SetConfigView(config_)
                             .SetKey("ぬめれそぬめれそ")
                             .Build();
    return engine_->GetConverter()->TryStartLocalConversion(
        request, segments, hit, 0, offset);
  };
  Segments segments;
  bool hit = false;
  ASSERT_TRUE(convert(&segments, &hit, 0));
  ASSERT_TRUE(hit);
  ASSERT_EQ(segments.conversion_segments_size(), 1);
  context_.clear_local_lexicon_normal_input();
  EXPECT_FALSE(convert(&segments, &hit, -1));
  EXPECT_FALSE(hit);
  ASSERT_EQ(segments.conversion_segments_size(), 1);
  context_.set_local_lexicon_normal_input(true);
  ASSERT_TRUE(convert(&segments, &hit, -1));
  EXPECT_EQ(segments.conversion_segment(0).key(), "ぬめれそぬめれ");
  ASSERT_TRUE(convert(&segments, &hit, 1));
  EXPECT_TRUE(hit);
  EXPECT_EQ(segments.conversion_segment(0).key(), "ぬめれそぬめれそ");
}

TEST_F(LexiconFileTest, LexiconPersonalSurvivesDifferentRequestedSource) {
  ASSERT_NO_FATAL_FAILURE(Start());
  user_dictionary::UserDictionaryStorage storage;
  auto* word = storage.add_dictionaries()->add_entries();
  word->set_key("ぬめれそぬめれそ");
  word->set_value("架空語乙");
  word->set_pos(user_dictionary::UserDictionary::NOUN);
  word->set_contextual(true);
  ASSERT_TRUE(engine_->GetModulesForTesting().GetUserDictionary().Load(storage));
  config_.set_local_lexicon_ids(0, "beta");
  EXPECT_TRUE(Has("架空語乙"));
  EXPECT_FALSE(Has("架空語甲"));
  EXPECT_FALSE(Has("架空語乙", false));
}

TEST_F(LexiconFileTest, LexiconMissDoesNotMarkOrdinaryCandidates) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto request = ConversionRequestBuilder()
                           .SetContext(context_)
                           .SetConfigView(config_)
                           .SetKey("わたし")
                           .Build();
  Segments segments;
  bool matched = true;
  ASSERT_TRUE(engine_->GetConverter()->TryStartLocalConversion(
      request, &segments, &matched));
  EXPECT_FALSE(matched);
  EXPECT_GT(segments.conversion_segments_size(), 0);
}

TEST_F(LexiconFileTest, LexiconPersonalWorksWithoutAnyRegisteredFile) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto previous = config_;
  config_.clear_local_lexicon_ids();
  engine_->ApplyConfig(previous, config_);
  EXPECT_FALSE(Has("架空語甲"));
  user_dictionary::UserDictionaryStorage storage;
  auto* words = storage.add_dictionaries();
  auto* e = words->add_entries();
  e->set_key("ぬめれそぬめれそ");
  e->set_value("架空語乙");
  e->set_pos(user_dictionary::UserDictionary::NOUN);
  e->set_contextual(true);
  auto& user = engine_->GetModulesForTesting().GetUserDictionary();
  ASSERT_TRUE(user.Load(storage));
  EXPECT_TRUE(Has("架空語乙"));
  EXPECT_FALSE(Has("架空語乙", false));
  context_.set_is_private_input(true);
  EXPECT_FALSE(Has("架空語乙"));
  context_.clear_is_private_input();
  config_.set_use_mitsume_unified_ranking(true);
  EXPECT_TRUE(Has("架空語乙"));
  config_.set_use_mitsume_unified_ranking(false);
  EXPECT_TRUE(Has("架空語乙"));
  auto* suppressed = words->add_entries();
  suppressed->set_key("ぬめれそぬめれそ");
  suppressed->set_value("架空語乙");
  suppressed->set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
  ASSERT_TRUE(user.Load(storage));
  EXPECT_FALSE(Has("架空語乙"));
  ASSERT_TRUE(user.Load(user_dictionary::UserDictionaryStorage{}));
  EXPECT_FALSE(Has("架空語乙"));
}

TEST_F(LexiconFileTest, LexiconForegroundOnlyAndPrivateVeto) {
  ASSERT_NO_FATAL_FAILURE(Start());
  EXPECT_FALSE(Has("架空語甲", false));
  context_.clear_local_lexicon_normal_input();
  EXPECT_FALSE(Has("架空語甲"));
  context_.set_local_lexicon_normal_input(true);
  context_.set_is_private_input(true);
  EXPECT_FALSE(Has("架空語甲"));
  context_.clear_is_private_input();
  context_.set_input_field_type(commands::Context::PASSWORD);
  EXPECT_FALSE(Has("架空語甲"));
  context_.clear_input_field_type();
  config_.set_incognito_mode(true);
  EXPECT_FALSE(Has("架空語甲"));
  config_.set_incognito_mode(false);
  config_.set_use_mitsume_unified_ranking(true);
  EXPECT_TRUE(Has("架空語甲"));
  config_.set_use_mitsume_unified_ranking(false);
  config_.set_use_live_conversion(true);
  EXPECT_TRUE(Has("架空語甲"));
  config_.set_use_live_conversion(false);
  config_.set_use_zenz_live_correction(true);
  EXPECT_TRUE(Has("架空語甲"));
  config_.set_use_zenz_live_correction(false);
  EXPECT_TRUE(Has("架空語甲"));
}

TEST_F(LexiconFileTest, LexiconPredictionAndSuggestionAreIndependent) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto converter = engine_->GetConverter();
  const auto capture = [&](RequestType type) {
    const auto req = ConversionRequestBuilder().SetContext(context_)
        .SetConfigView(config_).SetRequestType(type).SetKey("ぬめれそ").Build();
    return converter->CaptureLocalScope(req);
  };
  config_.set_use_dictionary_suggest(false);
  EXPECT_FALSE(capture(RequestType::SUGGESTION));
  EXPECT_TRUE(capture(RequestType::PREDICTION));
  config_.set_use_dictionary_suggest(true);
  EXPECT_TRUE(capture(RequestType::PREDICTION));
  EXPECT_TRUE(capture(RequestType::SUGGESTION));
  EXPECT_FALSE(capture(RequestType::PARTIAL_SUGGESTION));
  EXPECT_FALSE(capture(RequestType::PARTIAL_PREDICTION));
  EXPECT_FALSE(capture(RequestType::REVERSE_CONVERSION));
  context_.set_is_private_input(true);
  EXPECT_FALSE(capture(RequestType::SUGGESTION));
  context_.clear_is_private_input();
  context_.set_input_field_type(commands::Context::PASSWORD);
  EXPECT_FALSE(capture(RequestType::SUGGESTION));
  context_.clear_input_field_type();
  context_.clear_local_lexicon_normal_input();
  EXPECT_FALSE(capture(RequestType::SUGGESTION));
}

TEST_F(LexiconFileTest, LexiconDesktopCompletionNeedsForegroundScope) {
  ASSERT_NO_FATAL_FAILURE(Start());
  commands::Request client;
  auto table = std::make_shared<composer::Table>();
  table->InitializeWithRequestAndConfig(client, config_);
  composer::Composer input(table, client, config_);
  input.SetPreeditTextForTestOnly("ぬめれそぬめれ");
  const auto converter = engine_->GetConverter();
  const auto find = [&](RequestType type, bool grant) {
    const auto base = ConversionRequestBuilder().SetComposer(input)
        .SetRequestView(client).SetContext(context_).SetConfigView(config_)
        .SetRequestType(type).Build();
    const auto request = ConversionRequestBuilder().SetConversionRequestView(base)
        .Build().WithLocalScope(grant ? converter->CaptureLocalScope(base) : nullptr);
    Segments segments;
    if (!converter->StartPrediction(request, &segments)) return false;
    for (const auto& segment : segments.conversion_segments()) {
      for (const auto* candidate : segment.candidates()) {
        if (candidate->value == "架空語甲") return true;
      }
    }
    return false;
  };
  for (const auto type : {RequestType::PREDICTION, RequestType::SUGGESTION}) {
    EXPECT_FALSE(find(type, false));
    EXPECT_TRUE(find(type, true));
  }
  client.set_is_incognito_mode(true);
  EXPECT_FALSE(find(RequestType::SUGGESTION, true));
  client.clear_is_incognito_mode();
  client.set_mixed_conversion(true);
  EXPECT_FALSE(find(RequestType::PREDICTION, true));
}

TEST_F(LexiconFileTest, LexiconPromotedSuggestionStillHonorsSourceVeto) {
  ASSERT_NO_FATAL_FAILURE(Start());
  auto session = engine_->CreateEngineConverter();
  auto request = std::make_shared<commands::Request>();
  config_.set_use_dictionary_suggest(true);
  config_.set_suggestions_size(9);
  auto cfg = std::make_shared<config::Config>(config_);
  session->SetRequest(request);
  session->SetConfig(cfg);
  auto table = std::make_shared<composer::Table>();
  table->InitializeWithRequestAndConfig(*request, *cfg);
  composer::Composer composer(table, *request, *cfg);
  composer.SetPreeditTextForTestOnly("ぬめれそぬめれ");
  auto prefs = session->conversion_preferences();
  prefs.local_lexicon = true;
  ASSERT_TRUE(session->Suggest(composer, context_, prefs));
  ASSERT_TRUE(session->HasLocalLexiconView());
  commands::Output out;
  session->FillOutput(composer, &out);
  ASSERT_GT(out.candidate_window().candidate_size(), 0);
  const auto& item = out.candidate_window().candidate(0);
  ASSERT_TRUE(item.has_id());
  ASSERT_TRUE(session->FocusSuggestionCandidateWithoutPrediction(item.id()));
  config::Config event;
  event.set_use_live_conversion(false);
  EXPECT_TRUE(session->LocalLexiconCurrent(&event));
  event.set_use_dictionary_suggest(false);
  EXPECT_FALSE(session->LocalLexiconCurrent(&event));
  EXPECT_TRUE(session->LocalLexiconCurrent());
  auto revoked = std::make_shared<config::Config>(*cfg);
  revoked->set_use_dictionary_suggest(false);
  session->SetConfig(revoked);
  EXPECT_FALSE(session->LocalLexiconCurrent());
}

TEST_F(LexiconFileTest, LexiconWithdrawAndSuppressionInvalidatePreparedView) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto converter = engine_->GetConverter();
  const auto base = ConversionRequestBuilder().SetContext(context_)
      .SetConfigView(config_).SetKey("ぬめれそぬめれそ").Build();
  const auto initial = converter->CaptureLocalScope(base);
  ASSERT_TRUE(initial);
  EXPECT_TRUE(converter->LocalScopeCurrent(*initial, config_));
  user_dictionary::UserDictionaryStorage storage;
  auto* hidden = storage.add_dictionaries()->add_entries();
  hidden->set_key("ぬめれそぬめれそ");
  hidden->set_value("架空語甲");
  hidden->set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
  ASSERT_TRUE(engine_->GetModulesForTesting().GetUserDictionary().Load(storage));
  EXPECT_FALSE(converter->LocalScopeCurrent(*initial, config_));
  EXPECT_TRUE(converter->IsSuppressedPair("ぬめれそぬめれそ", "架空語甲"));
  const auto next = converter->CaptureLocalScope(base);
  ASSERT_TRUE(next);
  auto off = config_;
  off.clear_local_lexicon_ids();
  engine_->ApplyConfig(config_, off);
  EXPECT_FALSE(converter->LocalScopeCurrent(*next, config_));
}

TEST_F(LexiconFileTest, LexiconMitsumeRequiresMainSwitchAndRetainsPrivateGraph) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto converter = engine_->GetConverter();
  config_.set_use_mitsume_unified_ranking(false);
  const auto base = ConversionRequestBuilder().SetContext(context_)
      .SetConfigView(config_).SetKey("ぬめれそぬめれそ").Build();
  const auto scope = converter->CaptureLocalScope(base);
  ASSERT_TRUE(scope);
  const auto req = ConversionRequestBuilder().SetConversionRequestView(base)
      .Build().WithLocalScope(scope);
  Segments denied;
  EXPECT_FALSE(converter->StartConversionWithAlternatives(req, &denied));
  config_.set_use_mitsume_unified_ranking(true);
  Segments draft;
  draft.set_revert_id(77);
  auto graph = converter->StartConversionWithAlternatives(req, &draft);
  ASSERT_TRUE(graph);
  EXPECT_TRUE(graph->MatchedLocalLexicon());
  EXPECT_EQ(draft.revert_id(), 77);
  EXPECT_FALSE(Has("架空語甲", false));
  EXPECT_TRUE(Has("架空語甲"));
}

TEST_F(LexiconFileTest, LexiconLiveUsesTheExistingConverterAndResets) {
  ASSERT_NO_FATAL_FAILURE(Start());
  auto session = engine_->CreateEngineConverter();
  auto client = std::make_shared<commands::Request>();
  config_.set_use_live_conversion(true);
  config_.set_use_mitsume_unified_ranking(true);
  config_.set_use_zenz_live_correction(true);
  auto cfg = std::make_shared<config::Config>(config_);
  session->SetRequest(client);
  session->SetConfig(cfg);
  auto table = std::make_shared<composer::Table>();
  table->InitializeWithRequestAndConfig(*client, *cfg);
  composer::Composer input(table, *client, *cfg);
  input.SetPreeditTextForTestOnly("ぬめれそぬめれそ");
  auto prefs = session->conversion_preferences();
  prefs.prevent_candidate_only_english_auto_selection = true;
  prefs.prefer_zipcode_literal_top = true;
  prefs.local_lexicon = false;
  ASSERT_TRUE(session->Convert(input, context_, prefs));
  EXPECT_FALSE(session->HasLocalLexiconView());
  session->Cancel();
  prefs.local_lexicon = true;
  ASSERT_TRUE(session->Convert(input, context_, prefs));
  EXPECT_TRUE(session->HasLocalLexiconView());
  EXPECT_TRUE(session->LocalLexiconCurrent());
  auto changed = *cfg;
  changed.clear_local_lexicon_ids();
  engine_->ApplyConfig(*cfg, changed);
  EXPECT_FALSE(session->LocalLexiconCurrent());
  session->Cancel();
  EXPECT_FALSE(session->HasLocalLexiconView());
}

TEST_F(LexiconFileTest, LexiconPrivacyChangeOrStalePredictionCannotPublish) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto converter = engine_->GetConverter();
  const auto base = ConversionRequestBuilder().SetContext(context_)
      .SetConfigView(config_).SetRequestType(RequestType::PREDICTION)
      .SetKey("ぬめれそ").Build();
  const auto scope = converter->CaptureLocalScope(base);
  ASSERT_TRUE(scope);
  EXPECT_TRUE(converter->LocalScopeCurrent(*scope, config_));
  config_.set_incognito_mode(true);
  EXPECT_FALSE(converter->LocalScopeCurrent(*scope, config_));
  config_.set_incognito_mode(false);
  config_.set_presentation_mode(true);
  EXPECT_FALSE(converter->LocalScopeCurrent(*scope, config_));
  config_.set_presentation_mode(false);
  config_.set_use_dictionary_suggest(false);
  EXPECT_TRUE(converter->LocalScopeCurrent(*scope, config_));
  config_.set_use_dictionary_suggest(true);
  auto off = config_;
  off.clear_local_lexicon_ids();
  engine_->ApplyConfig(config_, off);
  Segments result;
  result.set_revert_id(148);
  const auto request = ConversionRequestBuilder().SetConversionRequestView(base)
      .Build().WithLocalScope(scope);
  EXPECT_FALSE(converter->StartPrediction(request, &result));
  EXPECT_EQ(result.conversion_segments_size(), 0);
  EXPECT_EQ(result.revert_id(), 148);
}

TEST_F(LexiconFileTest, LexiconCommitAndUndoUseExistingRevertId) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto converter = engine_->GetConverter();
  const auto base = ConversionRequestBuilder().SetContext(context_)
      .SetConfigView(config_).SetKey("ぬめれそぬめれそ").Build();
  const auto request = ConversionRequestBuilder().SetConversionRequestView(base)
      .Build().WithLocalScope(converter->CaptureLocalScope(base));
  Segments actual;
  ASSERT_TRUE(converter->TryStartLocalConversion(request, &actual));
  EXPECT_EQ(actual.revert_id(), 0);
  ASSERT_EQ(actual.conversion_segments_size(), 1);
  int found = -1;
  const Segment& segment = actual.conversion_segment(0);
  for (int i = 0; i < static_cast<int>(segment.candidates_size()); ++i) {
    if (segment.candidate(i).value == "架空語甲") found = i;
  }
  ASSERT_GE(found, 0);
  ASSERT_TRUE(converter->CommitSegmentValue(&actual, 0, found));
  converter->FinishConversion(request, &actual);
  EXPECT_NE(actual.revert_id(), 0);
  converter->RevertConversion(&actual);
  EXPECT_EQ(actual.revert_id(), 0);
  converter->RevertConversion(&actual);
  EXPECT_EQ(actual.revert_id(), 0);
  EXPECT_TRUE(Has("架空語甲"));
}

TEST_F(LexiconFileTest, Phase14WatchedTwoColumn) {
  auto* rule = config_.add_local_lexicon_defaults();
  rule->set_id("alpha");
  rule->set_file_path(path_);
  rule->set_mode("normal");
  rule->set_text_format("mozc");
  rule->set_charset("utf8");
  rule->set_missing_pos("品詞なし");
  ASSERT_NO_FATAL_FAILURE(Start());
  ASSERT_TRUE(FileUtil::SetContents(path_ + ".next", "ぬめれそぬめれそ\t架空語乙\n").ok());
  ASSERT_TRUE(FileUtil::AtomicRename(path_ + ".next", path_).ok());
  ASSERT_TRUE(Wait("架空語乙", true));
  EXPECT_FALSE(Has("架空語甲"));
}

TEST_F(LexiconFileTest, Phase12WatchedNamedFileUsesApprovedCodec) {
  path_ = FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(), "外部 辞書.txt");
  auto* rule = config_.add_local_lexicon_defaults();
  rule->set_id("alpha");
  rule->set_file_path(path_);
  rule->set_text_format("mozc");
  rule->set_charset("utf8");
  rule->set_mode("normal");
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto replace = [&](const std::string& data) {
    return FileUtil::SetContents(path_ + ".tmp", data).ok() &&
           FileUtil::AtomicRename(path_ + ".tmp", path_).ok();
  };
  ASSERT_TRUE(replace("ぬめれそぬめれそ\t架空語乙\t名詞\t注記\n"));
  ASSERT_TRUE(Wait("架空語乙", true));
  EXPECT_FALSE(Has("架空語甲"));
  ASSERT_TRUE(replace("ぬめれそぬめれそ\t架空語甲\t名詞\nbroken"));
  bool previous = false;
  for (int i = 0; i < 160; ++i) {
    const auto status = engine_->GetLocalLexiconReport(config_);
    if (status.entries_size() && status.entries(0).using_previous()) {
      previous = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  ASSERT_TRUE(previous);
  EXPECT_TRUE(Has("架空語乙"));
  EXPECT_FALSE(Has("架空語甲"));
  ASSERT_TRUE(FileUtil::Unlink(path_).ok());
  ASSERT_TRUE(Wait("架空語乙", false));
}

TEST_F(LexiconFileTest, LexiconWatchedReplaceCorruptionAndDelete) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const std::string replacement = path_ + ".new";
  ASSERT_TRUE(FileUtil::SetContents(replacement, "ぬめれそぬめれそ\t架空語乙\t名詞\n").ok());
  ASSERT_TRUE(FileUtil::AtomicRename(replacement, path_).ok());
  ASSERT_TRUE(Wait("架空語乙", true));
  EXPECT_FALSE(Has("架空語甲"));
  ASSERT_TRUE(FileUtil::SetContents(replacement, "broken\trow").ok());
  ASSERT_TRUE(FileUtil::AtomicRename(replacement, path_).ok());
  ASSERT_TRUE(engine_->Reload());
  ASSERT_TRUE(Wait("架空語乙", true));
  ASSERT_TRUE(FileUtil::Unlink(path_).ok());
  ASSERT_TRUE(Wait("架空語乙", false));
}

TEST_F(LexiconFileTest, Phase15DisableSuggestRejectsPendingResult) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto converter = engine_->GetConverter();
  const auto base = ConversionRequestBuilder().SetContext(context_)
      .SetConfigView(config_).SetRequestType(RequestType::SUGGESTION)
      .SetKey("ぬめれそ").Build();
  const auto scope = converter->CaptureLocalScope(base);
  ASSERT_TRUE(scope);
  config_.set_use_dictionary_suggest(false);
  EXPECT_FALSE(converter->LocalScopeCurrent(*scope, config_));
  Segments result;
  result.set_revert_id(150);
  const auto request = ConversionRequestBuilder().SetConversionRequestView(base)
      .Build().WithLocalScope(scope);
  EXPECT_FALSE(converter->StartPrediction(request, &result));
  EXPECT_EQ(result.conversion_segments_size(), 0);
  EXPECT_EQ(result.revert_id(), 150);
}

TEST_F(LexiconFileTest, Phase15OldVetoCannotBlockMainSuggestion) {
  ASSERT_NO_FATAL_FAILURE(Start());
  std::string wire = config_.SerializeAsString();
  wire.append("\xf0\x5a\x00", 3);
  config::Config loaded;
  ASSERT_TRUE(loaded.ParseFromString(wire));
  const auto req = ConversionRequestBuilder().SetContext(context_)
      .SetConfigView(loaded).SetRequestType(RequestType::SUGGESTION)
      .SetKey("ぬめれそ").Build();
  EXPECT_TRUE(engine_->GetConverter()->CaptureLocalScope(req));
}

TEST_F(LexiconFileTest, Phase15OldAllowCannotBypassMainOrPrivateInput) {
  ASSERT_NO_FATAL_FAILURE(Start());
  config_.set_use_dictionary_suggest(false);
  std::string wire = config_.SerializeAsString();
  wire.append("\xf0\x5a\x01\xe8\x5a\x01", 6);
  config::Config loaded;
  ASSERT_TRUE(loaded.ParseFromString(wire));
  const auto capture = [&](RequestType type) {
    const auto req = ConversionRequestBuilder().SetContext(context_)
        .SetConfigView(loaded).SetRequestType(type).SetKey("ぬめれそ").Build();
    return engine_->GetConverter()->CaptureLocalScope(req);
  };
  EXPECT_FALSE(capture(RequestType::SUGGESTION));
  EXPECT_TRUE(capture(RequestType::PREDICTION));
  loaded.set_use_dictionary_suggest(true);
  context_.set_is_private_input(true);
  EXPECT_FALSE(capture(RequestType::SUGGESTION));
  EXPECT_FALSE(capture(RequestType::PREDICTION));
}

TEST_F(LexiconFileTest, Phase13FollowSettingsPublishesSyncWithoutOpeningModels) {
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto report = engine_->GetLocalLexiconReport(config_);
  ASSERT_EQ(report.entries_size(), 1);
  EXPECT_EQ(report.entries(0).state(), commands::LocalLexiconReport::LOADED);
  EXPECT_GT(report.entries(0).last_sync_unix_ms(), 0);
  EXPECT_EQ(report.entries(0).loaded_rows(), 1);
  EXPECT_FALSE(config_.use_mitsume_unified_ranking());
  EXPECT_FALSE(config_.use_zenz_live_correction());
  EXPECT_FALSE(config_.use_live_conversion());
  EXPECT_TRUE(Has("架空語甲"));
  config_.set_incognito_mode(true);
  EXPECT_FALSE(Has("架空語甲"));
}

TEST_F(LexiconFileTest, LexiconReportTracksLastGoodAndRecovery) {
  using Report = commands::LocalLexiconReport;
  ASSERT_NO_FATAL_FAILURE(Start());
  const auto state = [&](Report::State expected, bool previous) {
    for (int i = 0; i < 160; ++i) {
      const auto report = engine_->GetLocalLexiconReport(config_);
      if (report.entries_size() == 1 && report.entries(0).state() == expected &&
          report.entries(0).using_previous() == previous) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
  };
  ASSERT_TRUE(state(Report::LOADED, false));
  const auto last_sync = [&] {
    const auto report = engine_->GetLocalLexiconReport(config_);
    return report.entries_size() == 1 ? report.entries(0).last_sync_unix_ms() : -1;
  };
  const auto first_sync = last_sync();
  ASSERT_GT(first_sync, 0);
  const auto replace = [&](const std::string& data) {
    return FileUtil::SetContents(path_ + ".tmp", data).ok() &&
           FileUtil::AtomicRename(path_ + ".tmp", path_).ok();
  };
  ASSERT_TRUE(replace("invalid"));
  ASSERT_TRUE(state(Report::INVALID_DATA, true));
  EXPECT_EQ(last_sync(), first_sync);
  EXPECT_TRUE(Has("架空語甲"));
  ASSERT_TRUE(replace(""));
  ASSERT_TRUE(state(Report::EMPTY_SOURCE, false));
  EXPECT_EQ(last_sync(), 0);
  EXPECT_FALSE(Has("架空語甲"));
  ASSERT_TRUE(replace("ぬめれそぬめれそ\t架空語乙\t名詞\n"));
  ASSERT_TRUE(state(Report::LOADED, false));
  EXPECT_GT(last_sync(), first_sync);
  EXPECT_TRUE(Has("架空語乙"));
  ASSERT_TRUE(FileUtil::Unlink(path_).ok());
  ASSERT_TRUE(state(Report::UNAVAILABLE_SOURCE, false));
  EXPECT_EQ(last_sync(), 0);
}

TEST_F(LexiconFileTest, LexiconDisablePauseAndReactivate) {
  using Report = commands::LocalLexiconReport;
  ASSERT_NO_FATAL_FAILURE(Start());
  auto off = config_;
  off.clear_local_lexicon_ids();
  off.add_disabled_local_lexicon_ids("alpha");
  engine_->ApplyConfig(config_, off);
  EXPECT_EQ(engine_->GetLocalLexiconReport(off).entries_size(), 0);
  EXPECT_FALSE(Has("架空語甲"));
  auto paused = config_;
  paused.set_incognito_mode(true);
  engine_->ApplyConfig(off, paused);
  const auto report = engine_->GetLocalLexiconReport(paused);
  ASSERT_EQ(report.entries_size(), 1);
  EXPECT_EQ(report.entries(0).state(), Report::PAUSED_BY_CONFIG);
  EXPECT_FALSE(Has("架空語甲"));
  engine_->ApplyConfig(paused, config_);
  EXPECT_TRUE(Wait("架空語甲", true));
}

TEST_F(LexiconFileTest, LexiconReconfigureWithdrawsPriorView) {
  ASSERT_NO_FATAL_FAILURE(Start());
  auto next = config_;
  next.clear_local_lexicon_ids();
  engine_->ApplyConfig(config_, next);
  EXPECT_FALSE(Has("架空語甲"));
  engine_->ApplyConfig(next, config_);
  ASSERT_TRUE(Wait("架空語甲", true));
  next.add_local_lexicon_ids("../alpha");
  engine_->ApplyConfig(config_, next);
  EXPECT_FALSE(Has("架空語甲"));
}
#endif

}  // namespace
}  // namespace mozc

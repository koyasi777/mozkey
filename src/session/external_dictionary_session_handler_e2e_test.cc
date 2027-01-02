// Copyright 2026 Mozkey contributors.
// SessionHandler-level external-dictionary tests; no installed IME is touched.
#include <cstdint>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "base/file_util.h"
#include "base/file/temp_dir.h"
#include "base/system_util.h"
#include "config/config_handler.h"
#include "data_manager/data_manager.h"
#include "data_manager/testing/mock_data_manager.h"
#include "dictionary/external_dictionary_manager.h"
#include "engine/engine.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "session/session_handler.h"
#include "session/session_handler_test_util.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace {

class ExternalDictionarySessionHandlerE2ETest
    : public session::testing::SessionHandlerTestBase {
 protected:
  void SetUp() override {
    SessionHandlerTestBase::SetUp();
    path_ = FileUtil::JoinPath(dir_.path(), "session_external.tsv");
  }

  void TearDown() override {
    // Release the manager's worker before clearing its temporary data.
    handler_.reset();
    manager_.reset();
    SessionHandlerTestBase::TearDown();
  }

  void Initialize(bool use_oss_data) {
    std::unique_ptr<Engine> engine;
    if (use_oss_data) {
      const std::string data_path = testing::GetSourcePath(
          {"data_manager", "oss", "mozc.data"});
      auto data = DataManager::CreateFromFile(data_path, "\xEFMOZC\r\n");
      ASSERT_TRUE(data.ok()) << data.status();
      auto created = Engine::CreateEngine(std::move(*data));
      ASSERT_TRUE(created.ok()) << created.status();
      engine = std::move(*created);
    } else {
      auto created = Engine::CreateEngine(
          std::make_unique<testing::MockDataManager>());
      ASSERT_TRUE(created.ok()) << created.status();
      engine = std::move(*created);
    }

    manager_ = engine->GetModulesForTesting().GetExternalDictionaryManager();
    ASSERT_NE(manager_, nullptr);
    handler_ = std::make_unique<SessionHandler>(std::move(engine));
    ASSERT_TRUE(handler_->IsAvailable());

    commands::Command create;
    create.mutable_input()->set_type(commands::Input::CREATE_SESSION);
    create.mutable_input()->mutable_capability()->set_text_deletion(
        commands::Capability::DELETE_PRECEDING_TEXT);
    ASSERT_TRUE(handler_->EvalCommand(&create));
    ASSERT_EQ(create.output().error_code(),
              commands::Output::SESSION_SUCCESS);
    session_id_ = create.output().id();
    ASSERT_NE(session_id_, 0u);
  }

  bool SendConfig(bool enabled, const std::string& path,
                  bool allow_prefix = false) {
    config::Config config = config::ConfigHandler::GetCopiedConfig();
    config.set_enable_external_dictionary(enabled);
    config.set_external_dictionary_path(path);
    config.clear_external_dictionary_source_options();
    if (allow_prefix) {
      auto* source = config.add_external_dictionary_source_options();
      source->set_path(path);
      source->set_match_mode(
          config::Config::ExternalDictionarySourceOptions::EXACT_AND_PREFIX);
    }
    config.set_use_live_conversion(false);
    config.set_use_zenz_live_correction(false);
    config.set_show_candidate_window_on_initial_conversion(true);

    commands::Command set;
    set.mutable_input()->set_type(commands::Input::SET_CONFIG);
    *set.mutable_input()->mutable_config() = config;
    if (!handler_->EvalCommand(&set) ||
        set.output().error_code() != commands::Output::SESSION_SUCCESS) {
      ADD_FAILURE() << "SET_CONFIG failed: " << set.DebugString();
      return false;
    }
    commands::Command get;
    get.mutable_input()->set_type(commands::Input::GET_CONFIG);
    if (!handler_->EvalCommand(&get) || !get.output().has_config()) {
      ADD_FAILURE() << "GET_CONFIG failed: " << get.DebugString();
      return false;
    }
    const auto& actual = get.output().config();
    if (actual.enable_external_dictionary() != enabled ||
        actual.external_dictionary_path() != path ||
        actual.external_dictionary_source_options_size() !=
            (allow_prefix ? 1 : 0) ||
        (allow_prefix &&
         (actual.external_dictionary_source_options(0).path() != path ||
          actual.external_dictionary_source_options(0).match_mode() !=
              config::Config::ExternalDictionarySourceOptions::EXACT_AND_PREFIX))) {
      ADD_FAILURE() << "SET_CONFIG round-trip mismatch: "
                    << actual.ShortDebugString();
      return false;
    }
    return true;
  }

  bool SendInput(commands::Input::CommandType type,
                 commands::SessionCommand::CommandType command_type) {
    commands::Command command;
    command.mutable_input()->set_id(session_id_);
    command.mutable_input()->set_type(type);
    command.mutable_input()->mutable_command()->set_type(command_type);
    return handler_->EvalCommand(&command) &&
           command.output().error_code() == commands::Output::SESSION_SUCCESS;
  }

  bool ConvertReading(const std::string& reading, commands::Output* output) {
    // Each request starts from an empty composition in the SAME session.
    if (!SendInput(commands::Input::SEND_COMMAND,
                   commands::SessionCommand::RESET_CONTEXT)) {
      ADD_FAILURE() << "RESET_CONTEXT failed";
      return false;
    }
    commands::Command on;
    on.mutable_input()->set_id(session_id_);
    on.mutable_input()->set_type(commands::Input::SEND_KEY);
    on.mutable_input()->mutable_key()->set_special_key(commands::KeyEvent::ON);
    if (!handler_->EvalCommand(&on)) {
      ADD_FAILURE() << "IME ON failed";
      return false;
    }

    commands::Command update;
    update.mutable_input()->set_id(session_id_);
    update.mutable_input()->set_type(commands::Input::SEND_COMMAND);
    auto* composition = update.mutable_input()->mutable_command();
    composition->set_type(commands::SessionCommand::UPDATE_COMPOSITION);
    auto* event = composition->add_composition_events();
    event->set_composition_string(reading);
    event->set_probability(1.0);
    if (!handler_->EvalCommand(&update) || !update.output().has_preedit()) {
      ADD_FAILURE() << "UPDATE_COMPOSITION failed: " << update.DebugString();
      return false;
    }

    commands::Command convert;
    convert.mutable_input()->set_id(session_id_);
    convert.mutable_input()->set_type(commands::Input::SEND_KEY);
    convert.mutable_input()->mutable_key()->set_special_key(
        commands::KeyEvent::SPACE);
    if (!handler_->EvalCommand(&convert)) {
      ADD_FAILURE() << "SPACE conversion failed";
      return false;
    }
    *output = convert.output();
    if (!output->has_candidate_window() &&
        !output->has_all_candidate_words()) {
      ADD_FAILURE() << "No conversion candidates returned: "
                    << output->ShortDebugString();
      return false;
    }
    return true;
  }

  bool ContainsSurface(const commands::Output& output,
                       const std::string& surface) {
    if (output.has_all_candidate_words()) {
      for (const auto& candidate : output.all_candidate_words().candidates()) {
        if (candidate.value() == surface) {
          EXPECT_GT(candidate.index(), 0u)
              << "External entry must not displace the native top candidate";
          return true;
        }
      }
    }
    if (output.has_candidate_window()) {
      for (const auto& candidate : output.candidate_window().candidate()) {
        if (candidate.value() == surface) {
          EXPECT_GT(candidate.index(), 0u)
              << "External entry must not displace the native top candidate";
          return true;
        }
      }
    }
    return false;
  }

#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
  // Obtain a real displayed ID on synthetic input. A missing positive
  // control or an unavailable dictionary must fail the test.
  void CheckPassiveSubmit(bool revoke_suggestion, bool incognito, bool refocus) {
    const auto file = FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                                        "lexicon-passive.tsv");
    ASSERT_TRUE(FileUtil::SetContents(
        file, "ぬめれそぬめれそ\t架空語戊\t名詞\n").ok());
    Initialize(false);
    ASSERT_NE(handler_, nullptr);
    auto cfg = config::ConfigHandler::GetCopiedConfig();
    cfg.set_use_auto_conversion(false);
    cfg.set_use_live_conversion(true);
    cfg.set_live_conversion_min_key_length(2);
    cfg.set_live_conversion_delay_msec(120);
    cfg.set_use_mitsume_unified_ranking(false);
    cfg.set_use_zenz_live_correction(false);
    cfg.set_use_dictionary_suggest(true);
    cfg.set_suggestions_size(9);
    cfg.set_incognito_mode(false);
    cfg.set_preedit_method(config::Config::ROMAN);
    cfg.clear_local_lexicon_ids();
    cfg.add_local_lexicon_ids("passive");
    const auto publish = [&] {
      commands::Command save;
      save.mutable_input()->set_type(commands::Input::SET_CONFIG);
      *save.mutable_input()->mutable_config() = cfg;
      return handler_->EvalCommand(&save) &&
             save.output().error_code() == commands::Output::SESSION_SUCCESS;
    };
    ASSERT_TRUE(publish());
    int id = -1;
    for (int attempt = 0; attempt < 40 && id < 0; ++attempt) {
      ASSERT_TRUE(SendInput(commands::Input::SEND_COMMAND,
                            commands::SessionCommand::RESET_CONTEXT));
      commands::Command cmd;
      const auto key = [&](int code) {
        cmd.Clear();
        auto* input = cmd.mutable_input();
        input->set_id(session_id_);
        input->set_type(commands::Input::SEND_KEY);
        input->set_request_suggestion(true);
        input->mutable_context()->set_revision(39);
        input->mutable_context()->set_local_lexicon_normal_input(true);
        if (code == 0) input->mutable_key()->set_special_key(commands::KeyEvent::ON);
        else input->mutable_key()->set_key_code(code);
        return handler_->EvalCommand(&cmd) &&
               cmd.output().error_code() == commands::Output::SESSION_SUCCESS;
      };
      ASSERT_TRUE(key(0));
      for (char c : std::string("numeresonumere")) ASSERT_TRUE(key(c));
      const auto& out = cmd.output();
      const auto& window = out.candidate_window();
      if (out.callback().session_command().type() ==
              commands::SessionCommand::APPLY_LIVE_CONVERSION &&
          window.category() == commands::SUGGESTION && !window.has_focused_index()) {
        for (const auto& item : window.candidate()) {
          if (item.has_id() && item.value() == "架空語戊") id = item.id();
        }
      }
      if (id < 0) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    ASSERT_GE(id, 0);
    if (revoke_suggestion || incognito) {
      cfg.set_use_dictionary_suggest(!revoke_suggestion);
      cfg.set_incognito_mode(incognito);
      ASSERT_TRUE(publish());
    }
    commands::Command submit;
    auto* input = submit.mutable_input();
    input->set_id(session_id_);
    input->set_type(commands::Input::SEND_COMMAND);
    input->mutable_command()->set_type(commands::SessionCommand::SUBMIT_CANDIDATE);
    input->mutable_command()->set_id(id);
    if (refocus) input->mutable_context()->set_revision(40);
    ASSERT_TRUE(handler_->EvalCommand(&submit));
    ASSERT_EQ(submit.output().error_code(), commands::Output::SESSION_SUCCESS);
    if (revoke_suggestion || incognito || refocus) {
      EXPECT_FALSE(submit.output().has_result());
    } else {
      ASSERT_TRUE(submit.output().has_result());
      EXPECT_EQ(submit.output().result().value(), "架空語戊");
    }
  }
#endif

  TempDirectory dir_ = testing::MakeTempDirectoryOrDie();
  std::string path_;
  uint64_t session_id_ = 0;
  std::shared_ptr<dictionary::ExternalDictionaryManager> manager_;
  std::unique_ptr<SessionHandler> handler_;
};

TEST_F(ExternalDictionarySessionHandlerE2ETest,
       ExistingSessionConfigEnableReplaceAndDisable) {
  const std::string original = "外部辞書セッション候補甲";
  const std::string replacement = "外部辞書セッション候補乙";
  ASSERT_TRUE(FileUtil::SetContents(path_,
                                    "ぐうぐる\t" + original + "\n").ok());
  Initialize(false);
  ASSERT_NE(handler_, nullptr);

  // SET_CONFIG must apply the effective external sources to the live engine.
  ASSERT_TRUE(SendConfig(true, path_));
  ASSERT_TRUE(manager_->PollOnceForTesting().ok());
  commands::Output out;
  ASSERT_TRUE(ConvertReading("ぐうぐる", &out));
  EXPECT_TRUE(ContainsSurface(out, original)) << out.ShortDebugString();

  // Atomic file replacement is detected without changing the config.
  const std::string next = FileUtil::JoinPath(dir_.path(), "next.tsv");
  ASSERT_TRUE(FileUtil::SetContents(next,
                                    "ぐうぐる\t" + replacement + "\n").ok());
  ASSERT_TRUE(FileUtil::AtomicRename(next, path_).ok());
  ASSERT_TRUE(manager_->PollOnceForTesting().ok());
  ASSERT_TRUE(ConvertReading("ぐうぐる", &out));
  EXPECT_FALSE(ContainsSurface(out, original));
  EXPECT_TRUE(ContainsSurface(out, replacement)) << out.ShortDebugString();

  ASSERT_TRUE(SendConfig(false, path_));
  EXPECT_EQ(manager_->GetStatus().state,
            dictionary::ExternalDictionaryManager::State::kDisabled);
  ASSERT_TRUE(ConvertReading("ぐうぐる", &out));
  EXPECT_FALSE(ContainsSurface(out, replacement)) << out.ShortDebugString();
}

TEST_F(ExternalDictionarySessionHandlerE2ETest,
       ConditionalConfigAppliesOnlyEffectiveExternalSources) {
  ASSERT_TRUE(FileUtil::SetContents(path_, "ぐうぐる\t外部辞書候補\n").ok());
  Initialize(false);
  ASSERT_NE(handler_, nullptr);
  const auto save = [&](const config::Config& requested) {
    commands::Command command;
    auto* input = command.mutable_input();
    input->set_type(commands::Input::COMPARE_AND_SET_CONFIG);
    *input->mutable_expected_config() = config::ConfigHandler::GetCopiedConfig();
    *input->mutable_config() = requested;
    EXPECT_TRUE(handler_->EvalCommand(&command));
    EXPECT_EQ(command.output().error_code(), commands::Output::SESSION_SUCCESS);
    return command.output();
  };
  config::Config requested = config::ConfigHandler::GetCopiedConfig();
  requested.set_enable_external_dictionary(true);
  requested.set_external_dictionary_path(path_);
  requested.clear_external_dictionary_paths();
  requested.clear_external_dictionary_source_options();
  auto* source = requested.add_external_dictionary_source_options();
  source->set_path(path_);
  source->set_display_name("first");
  const auto first = save(requested);
  ASSERT_EQ(first.config_update_result(),
            commands::Output::CONFIG_UPDATE_SUCCESS);
  ASSERT_TRUE(manager_->PollOnceForTesting().ok());
  const auto snapshot = manager_->GetSnapshot();
  ASSERT_FALSE(manager_->LookupExact("ぐうぐる").empty());

  requested = first.config();
  requested.set_use_emoji_conversion(!requested.use_emoji_conversion());
  requested.mutable_external_dictionary_source_options(0)->set_display_name(
      "renamed");
  const auto renamed = save(requested);
  ASSERT_EQ(renamed.config_update_result(),
            commands::Output::CONFIG_UPDATE_SUCCESS);
  EXPECT_EQ(manager_->GetSnapshot(), snapshot);

  // Matching-mode changes are effective even without any file modification.
  requested = renamed.config();
  requested.mutable_external_dictionary_source_options(0)->set_match_mode(
      config::Config::ExternalDictionarySourceOptions::EXACT_AND_PREFIX);
  const auto prefix = save(requested);
  ASSERT_EQ(prefix.config_update_result(),
            commands::Output::CONFIG_UPDATE_SUCCESS);
  EXPECT_NE(manager_->GetSnapshot(), snapshot);
  EXPECT_FALSE(manager_->GetSnapshot()->prefix_entries.empty());
  requested = prefix.config();
  requested.set_enable_external_dictionary(false);
  ASSERT_EQ(save(requested).config_update_result(),
            commands::Output::CONFIG_UPDATE_SUCCESS);
  EXPECT_TRUE(manager_->LookupExact("ぐうぐる").empty());
  EXPECT_EQ(manager_->GetStatus().state,
            dictionary::ExternalDictionaryManager::State::kDisabled);
}

// With the actual OSS dictionary, a short standalone reading can stay within
// a single conversion segment. Exercise the full SessionHandler/Engine/rewriter
// path instead of assuming the mock-data segment boundaries generalize.
TEST_F(ExternalDictionarySessionHandlerE2ETest,
       OssDictionarySingleSegmentSetConfigReachesCandidateOutput) {
  const std::string surface = "外部辞書実辞書候補";
  ASSERT_TRUE(FileUtil::SetContents(path_,
                                    "ぐう\t" + surface + "\n").ok());
  Initialize(true);
  ASSERT_NE(handler_, nullptr);
  ASSERT_TRUE(SendConfig(true, path_));
  ASSERT_TRUE(manager_->PollOnceForTesting().ok());

  commands::Output out;
  ASSERT_TRUE(ConvertReading("ぐう", &out));
  ASSERT_EQ(out.preedit().segment_size(), 1)
      << "OSS dictionary no longer produces a single segment: "
      << out.ShortDebugString();
  EXPECT_TRUE(ContainsSurface(out, surface)) << out.ShortDebugString();
}

// An exact external reading must be selectable even when the native OSS
// converter splits the reading into multiple segments. Native segmentation and
// the first native candidate remain unchanged until explicit selection.
TEST_F(ExternalDictionarySessionHandlerE2ETest,
       OssDictionaryMultiSegmentReadingSelectAndCommit) {
  const std::string surface = "外部辞書複数文節候補";
  ASSERT_TRUE(FileUtil::SetContents(path_,
                                    "ぐうぐる\t" + surface + "\n").ok());
  Initialize(true);
  ASSERT_NE(handler_, nullptr);
  ASSERT_TRUE(SendConfig(true, path_));
  ASSERT_TRUE(manager_->PollOnceForTesting().ok());

  commands::Output out;
  ASSERT_TRUE(ConvertReading("ぐうぐる", &out));
  ASSERT_EQ(out.preedit().segment_size(), 2)
      << "Unexpected native OSS segmentation: " << out.ShortDebugString();
  ASSERT_TRUE(out.has_candidate_window());
  ASSERT_GT(out.candidate_window().candidate_size(), 1);
  EXPECT_NE(out.candidate_window().candidate(0).value(), surface);
  ASSERT_TRUE(ContainsSurface(out, surface)) << out.ShortDebugString();

  int candidate_id = -1;
  for (const auto& candidate : out.candidate_window().candidate()) {
    if (candidate.value() == surface) {
      candidate_id = candidate.id();
      break;
    }
  }
  ASSERT_GE(candidate_id, 1) << out.ShortDebugString();

  // Use exactly the same candidate-submit command as an actual candidate click.
  commands::Command submit;
  submit.mutable_input()->set_id(session_id_);
  submit.mutable_input()->set_type(commands::Input::SEND_COMMAND);
  submit.mutable_input()->mutable_command()->set_type(
      commands::SessionCommand::SUBMIT_CANDIDATE);
  submit.mutable_input()->mutable_command()->set_id(candidate_id);
  ASSERT_TRUE(handler_->EvalCommand(&submit)) << submit.ShortDebugString();
  ASSERT_TRUE(submit.output().has_result()) << submit.ShortDebugString();
  EXPECT_EQ(submit.output().result().key(), "ぐうぐる");
  EXPECT_EQ(submit.output().result().value(), surface);
}

TEST_F(ExternalDictionarySessionHandlerE2ETest,
       OssDictionaryRejectsPrefixOnlyExternalReading) {
  const std::string surface = "外部辞書部分一致禁止候補";
  ASSERT_TRUE(FileUtil::SetContents(path_,
                                    "ぐうぐる\t" + surface + "\n").ok());
  Initialize(true);
  ASSERT_NE(handler_, nullptr);
  ASSERT_TRUE(SendConfig(true, path_));
  ASSERT_TRUE(manager_->PollOnceForTesting().ok());

  commands::Output out;
  ASSERT_TRUE(ConvertReading("ぐうぐるに", &out));
  EXPECT_FALSE(ContainsSurface(out, surface)) << out.ShortDebugString();
}


TEST_F(ExternalDictionarySessionHandlerE2ETest,
       OssPrefixOptInSelectCommitAndDisableInExistingSession) {
  const std::string exact = "外部辞書完全一致候補";
  const std::string prefix = "外部辞書前方一致候補";
  ASSERT_TRUE(FileUtil::SetContents(path_, "ぐうぐる\t" + exact + "\n" +
                                              "ぐうぐるかぶしき\t" + prefix + "\n").ok());
  Initialize(true);
  ASSERT_NE(handler_, nullptr);
  ASSERT_TRUE(SendConfig(true, path_));
  ASSERT_TRUE(manager_->PollOnceForTesting().ok());
  commands::Output out;
  ASSERT_TRUE(ConvertReading("ぐうぐる", &out));
  EXPECT_TRUE(ContainsSurface(out, exact)) << out.ShortDebugString();
  EXPECT_FALSE(ContainsSurface(out, prefix)) << out.ShortDebugString();

  // The existing session must observe a mode-only config change without
  // re-reading the file or replacing the manager.
  ASSERT_TRUE(SendConfig(true, path_, true));
  ASSERT_TRUE(ConvertReading("ぐうぐる", &out));
  ASSERT_EQ(out.preedit().segment_size(), 2) << out.ShortDebugString();
  EXPECT_TRUE(ContainsSurface(out, exact)) << out.ShortDebugString();
  ASSERT_TRUE(ContainsSurface(out, prefix)) << out.ShortDebugString();
  ASSERT_TRUE(out.has_candidate_window());
  int candidate_id = -1;
  for (const auto& candidate : out.candidate_window().candidate()) {
    if (candidate.value() == prefix) {
      candidate_id = candidate.id();
      break;
    }
  }
  ASSERT_GE(candidate_id, 1) << out.ShortDebugString();
  commands::Command submit;
  submit.mutable_input()->set_id(session_id_);
  submit.mutable_input()->set_type(commands::Input::SEND_COMMAND);
  submit.mutable_input()->mutable_command()->set_type(
      commands::SessionCommand::SUBMIT_CANDIDATE);
  submit.mutable_input()->mutable_command()->set_id(candidate_id);
  ASSERT_TRUE(handler_->EvalCommand(&submit)) << submit.ShortDebugString();
  ASSERT_TRUE(submit.output().has_result()) << submit.ShortDebugString();
  EXPECT_EQ(submit.output().result().key(), "ぐうぐる");
  EXPECT_EQ(submit.output().result().value(), prefix);

  ASSERT_TRUE(SendConfig(true, path_));
  ASSERT_TRUE(ConvertReading("ぐうぐる", &out));
  EXPECT_TRUE(ContainsSurface(out, exact)) << out.ShortDebugString();
  EXPECT_FALSE(ContainsSurface(out, prefix)) << out.ShortDebugString();
}

#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
TEST_F(ExternalDictionarySessionHandlerE2ETest, LexiconPassiveDisplayedIdCommits) {
  CheckPassiveSubmit(false, false, false);
}

TEST_F(ExternalDictionarySessionHandlerE2ETest, LexiconPassiveIdCannotRestoreDisabledSuggestion) {
  CheckPassiveSubmit(true, false, false);
}

TEST_F(ExternalDictionarySessionHandlerE2ETest, LexiconPassiveIdCannotLeaveIncognito) {
  CheckPassiveSubmit(false, true, false);
}

TEST_F(ExternalDictionarySessionHandlerE2ETest, LexiconPassiveIdCannotCrossFocus) {
  CheckPassiveSubmit(false, false, true);
}

TEST_F(ExternalDictionarySessionHandlerE2ETest, LexiconLiveTimerNeedsMatchingFocus) {
  const auto file = FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                                      "lexicon-timer.tsv");
  ASSERT_TRUE(FileUtil::SetContents(file, "ぬめれそぬめれそ\t架空語丁\t名詞\n").ok());
  Initialize(false);
  ASSERT_NE(handler_, nullptr);
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_live_conversion(true);
  cfg.set_live_conversion_min_key_length(2);
  cfg.set_live_conversion_delay_msec(120);
  cfg.set_use_mitsume_unified_ranking(false);
  cfg.set_use_zenz_live_correction(false);
  cfg.set_use_dictionary_suggest(false);
  cfg.set_preedit_method(config::Config::ROMAN);
  cfg.clear_local_lexicon_ids();
  cfg.add_local_lexicon_ids("timer");
  cfg.set_use_live_backspace_reading(true);
  cfg.set_resume_live_conversion_after_backspace(true);
  commands::Command save;
  save.mutable_input()->set_type(commands::Input::SET_CONFIG);
  *save.mutable_input()->mutable_config() = cfg;
  ASSERT_TRUE(handler_->EvalCommand(&save));
  ASSERT_EQ(save.output().error_code(), commands::Output::SESSION_SUCCESS);
  const auto convert = [&](int revision, bool restricted) {
    if (!SendInput(commands::Input::SEND_COMMAND,
                   commands::SessionCommand::RESET_CONTEXT)) {
      ADD_FAILURE() << "reset failed";
      return false;
    }
    commands::Command cmd;
    auto key = [&](int code) {
      cmd.Clear();
      auto* in = cmd.mutable_input();
      in->set_type(commands::Input::SEND_KEY);
      in->set_id(session_id_);
      in->mutable_context()->set_revision(39);
      in->mutable_context()->set_local_lexicon_normal_input(true);
      if (code == 0) in->mutable_key()->set_special_key(commands::KeyEvent::ON);
      else in->mutable_key()->set_key_code(code);
      return handler_->EvalCommand(&cmd) &&
             cmd.output().error_code() == commands::Output::SESSION_SUCCESS;
    };
    if (!key(0)) { ADD_FAILURE() << "ON failed"; return false; }
    for (char c : std::string("numeresonumereso")) {
      if (!key(c)) { ADD_FAILURE() << "key failed"; return false; }
    }
    const auto callback = cmd.output().callback().session_command();
    if (callback.type() != commands::SessionCommand::APPLY_LIVE_CONVERSION) {
      ADD_FAILURE() << "missing live callback";
      return false;
    }
    cmd.Clear();
    auto* in = cmd.mutable_input();
    in->set_type(commands::Input::SEND_COMMAND);
    in->set_id(session_id_);
    *in->mutable_command() = callback;
    if (revision) in->mutable_context()->set_revision(revision);
    if (restricted) in->mutable_context()->set_is_private_input(true);
    if (!handler_->EvalCommand(&cmd) ||
        cmd.output().error_code() != commands::Output::SESSION_SUCCESS) {
      ADD_FAILURE() << "callback failed";
      return false;
    }
    for (const auto& seg : cmd.output().preedit().segment())
      if (seg.value() == "架空語丁") return true;
    for (const auto& item : cmd.output().all_candidate_words().candidates())
      if (item.value() == "架空語丁") return true;
    return false;
  };
  bool ready = false;
  for (int i = 0; i < 40 && !ready; ++i) {
    ready = convert(39, false);
    if (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  ASSERT_TRUE(ready);
  EXPECT_FALSE(convert(0, false));
  EXPECT_FALSE(convert(40, false));
  EXPECT_FALSE(convert(39, true));
  EXPECT_TRUE(convert(39, false));
  commands::Command erase;
  auto* input = erase.mutable_input();
  input->set_type(commands::Input::SEND_KEY);
  input->set_id(session_id_);
  input->mutable_context()->set_revision(39);
  input->mutable_context()->set_local_lexicon_normal_input(true);
  input->mutable_key()->set_special_key(commands::KeyEvent::BACKSPACE);
  ASSERT_TRUE(handler_->EvalCommand(&erase));
  ASSERT_EQ(erase.output().error_code(), commands::Output::SESSION_SUCCESS);
  EXPECT_TRUE(erase.output().consumed());
  for (const auto& seg : erase.output().preedit().segment())
    EXPECT_EQ(seg.value().find("架空語丁"), std::string::npos);
  for (const auto& item : erase.output().all_candidate_words().candidates())
    EXPECT_NE(item.value(), "架空語丁");
}

TEST_F(ExternalDictionarySessionHandlerE2ETest, Phase16FocusedReload) {
  // Drive the real decoder, including a prefix crowded by ineligible entries.
  const auto path = FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                                        "lexicon-focus.tsv");
  std::string rows = "ぬめれそぬめれそ\t架空語戊\t名詞\n";
  for (int i = 0; i < 33; ++i)
    rows += "ぬめれそぬめれそと\t架空語" + std::to_string(i) + "\t名詞\tsuggest\n";
  ASSERT_TRUE(FileUtil::SetContents(path, rows).ok());
  Initialize(false);
  ASSERT_NE(handler_, nullptr);
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_auto_conversion(false);
  cfg.set_use_live_conversion(false);
  cfg.set_use_mitsume_unified_ranking(false);
  cfg.set_use_zenz_live_correction(false);
  cfg.set_use_dictionary_suggest(true);
  cfg.set_suggestions_size(9);
  cfg.set_incognito_mode(false);
  cfg.set_presentation_mode(false);
  cfg.set_preedit_method(config::Config::ROMAN);
  cfg.clear_local_lexicon_ids();
  cfg.add_local_lexicon_ids("focus");
  commands::Command cmd;
  cmd.mutable_input()->set_type(commands::Input::SET_CONFIG);
  *cmd.mutable_input()->mutable_config() = cfg;
  ASSERT_TRUE(handler_->EvalCommand(&cmd));
  const auto ready = [&](int count) {
    for (int i = 0; i < 100; ++i) {
      commands::Command query;
      query.mutable_input()->set_type(commands::Input::GET_CONFIG);
      query.mutable_input()->set_request_local_lexicon_report(true);
      if (!handler_->EvalCommand(&query)) return false;
      const auto& report = query.output().local_lexicon_report();
      if (report.entries_size() == 1 && report.entries(0).loaded_rows() ==
          static_cast<uint32_t>(count) && !report.entries(0).using_previous()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
  };
  ASSERT_TRUE(ready(34));
  const auto prepare = [&] {
    cmd.Clear();
    auto* in = cmd.mutable_input();
    in->set_id(session_id_);
    in->mutable_context()->set_revision(39);
    in->mutable_context()->set_local_lexicon_normal_input(true);
    in->set_request_suggestion(true);
    return in;
  };
  const auto key = [&](int code) {
    auto* in = prepare();
    in->set_type(commands::Input::SEND_KEY);
    if (!code) in->mutable_key()->set_special_key(commands::KeyEvent::ON);
    else in->mutable_key()->set_key_code(code);
    return handler_->EvalCommand(&cmd);
  };
  ASSERT_TRUE(key(0));
  for (char c : std::string("numeresonumere")) ASSERT_TRUE(key(c));
  int id = -1;
  for (const auto& item : cmd.output().candidate_window().candidate())
    if (item.has_id() && item.value() == "架空語戊") id = item.id();
  ASSERT_GE(id, 0);
  auto* in = prepare();
  in->set_type(commands::Input::SEND_COMMAND);
  in->mutable_command()->set_type(commands::SessionCommand::HIGHLIGHT_CANDIDATE);
  in->mutable_command()->set_id(id);
  ASSERT_TRUE(handler_->EvalCommand(&cmd));
  ASSERT_TRUE(cmd.output().candidate_window().has_focused_index());
  ASSERT_TRUE(FileUtil::SetContents(path, "るせれも\t架空語乙\t名詞\n").ok());
  ASSERT_TRUE(ready(1));
  const auto submit = [&] {
    auto* input = prepare();
    input->set_type(commands::Input::SEND_COMMAND);
    input->mutable_command()->set_type(commands::SessionCommand::SUBMIT);
    return handler_->EvalCommand(&cmd);
  };
  ASSERT_TRUE(submit());
  EXPECT_FALSE(cmd.output().has_result());
  EXPECT_FALSE(cmd.output().has_candidate_window());
  EXPECT_GT(cmd.output().preedit().segment_size(), 0);
  ASSERT_TRUE(submit());
  EXPECT_EQ(cmd.output().result().value(), "ぬめれそぬめれ");
}

TEST_F(ExternalDictionarySessionHandlerE2ETest, LexiconSpaceUsesCurrentScope) {
  const auto file = FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                                       "lexicon-session.tsv");
  ASSERT_TRUE(FileUtil::SetContents(file, "ぬめれそぬめれそ\t架空語丙\t名詞\n").ok());
  Initialize(false);
  ASSERT_NE(handler_, nullptr);
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_live_conversion(false);
  cfg.set_use_mitsume_unified_ranking(false);
  cfg.set_use_zenz_live_correction(false);
  cfg.set_show_candidate_window_on_initial_conversion(true);
  cfg.set_preedit_method(config::Config::ROMAN);
  cfg.clear_local_lexicon_ids();
  cfg.add_local_lexicon_ids("session");
  commands::Command set;
  set.mutable_input()->set_type(commands::Input::SET_CONFIG);
  *set.mutable_input()->mutable_config() = cfg;
  ASSERT_TRUE(handler_->EvalCommand(&set));
  ASSERT_EQ(set.output().error_code(), commands::Output::SESSION_SUCCESS);

  auto convert = [&](bool first, bool current, bool private_space) {
    if (!SendInput(commands::Input::SEND_COMMAND,
                   commands::SessionCommand::RESET_CONTEXT)) {
      ADD_FAILURE() << "reset failed";
      return false;
    }
    commands::Command cmd;
    auto send = [&](int c, bool allow, bool restricted) {
      cmd.Clear();
      auto* in = cmd.mutable_input();
      in->set_type(commands::Input::SEND_KEY);
      in->set_id(session_id_);
      if (c == 0) {
        in->mutable_key()->set_special_key(commands::KeyEvent::ON);
      } else if (c == ' ') {
        in->mutable_key()->set_special_key(commands::KeyEvent::SPACE);
      } else {
        in->mutable_key()->set_key_code(c);
      }
      if (allow) in->mutable_context()->set_local_lexicon_normal_input(true);
      if (restricted) in->mutable_context()->set_is_private_input(true);
      return handler_->EvalCommand(&cmd) &&
             cmd.output().error_code() == commands::Output::SESSION_SUCCESS;
    };
    if (!send(0, first, false)) {
      ADD_FAILURE() << "ON failed";
      return false;
    }
    for (char c : std::string("numeresonumereso")) {
      if (!send(c, first, false)) {
        ADD_FAILURE() << "key failed";
        return false;
      }
    }
    if (!send(' ', current, private_space)) {
      ADD_FAILURE() << "SPACE failed";
      return false;
    }
    for (const auto& c : cmd.output().all_candidate_words().candidates()) {
      if (c.value() == "架空語丙") return true;
    }
    for (const auto& c : cmd.output().candidate_window().candidate()) {
      if (c.value() == "架空語丙") return true;
    }
    return false;
  };
  bool ready = false;
  for (int i = 0; i < 40 && !ready; ++i) {
    ready = convert(true, true, false);
    if (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  ASSERT_TRUE(ready);
  EXPECT_FALSE(convert(true, false, false));
  EXPECT_FALSE(convert(false, true, false));
  EXPECT_FALSE(convert(true, true, true));
  EXPECT_TRUE(convert(true, true, false));
}
#endif

}  // namespace
}  // namespace mozc

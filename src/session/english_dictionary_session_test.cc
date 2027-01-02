// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
// Synthetic keys and files, isolated profile, real SessionHandler and
// rewriters.
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "base/file_util.h"
#include "base/system_util.h"
#include "config/config_handler.h"
#include "dictionary/english_dictionary_manager.h"
#include "engine/engine.h"
#include "engine/mock_data_engine_factory.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "session/session.h"
#include "session/session_handler.h"
#include "session/session_handler_test_util.h"
#include "testing/gunit.h"

namespace mozc {

class EnglishDictionarySessionTestPeer {
 public:
  static void Poll(SessionHandler& handler) {
    handler.english_dictionary_manager_.PollOnceForTesting();
    handler.english_dictionary_manager_.PollOnceForTesting();
  }
  static const config::Config& Config(SessionHandler& handler, uint64_t id) {
    return (*handler.session_map_->MutableLookup(id))->context().GetConfig();
  }
  static void Update(SessionHandler& handler, commands::Command* command) {
    handler.MaybeUpdateConfig(command);
  }
};

namespace {
using Peer = EnglishDictionarySessionTestPeer;
using commands::Command;
using commands::Input;
using commands::KeyEvent;
using commands::Output;
using commands::SessionCommand;
using config::Config;
using config::ConfigHandler;

std::string Preedit(const Output& output) {
  std::string result;
  for (const auto& segment : output.preedit().segment()) {
    result += segment.value();
  }
  return result;
}

class EnglishDictionarySessionTest
    : public session::testing::SessionHandlerTestBase {
 protected:
  void SetUp() override {
    SessionHandlerTestBase::SetUp();
    path_ = FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                               "spelling.tsv");
    auto cfg = ConfigHandler::GetCopiedConfig();
    cfg.set_session_keymap(Config::MSIME);
    cfg.set_preedit_method(Config::ROMAN);
    cfg.set_auto_switch_composition_mode(false);
    cfg.set_use_auto_conversion(false);
    cfg.set_use_live_conversion(false);
    cfg.set_use_zenz_live_correction(false);
    cfg.set_use_mitsume_unified_ranking(false);
    cfg.set_use_history_suggest(false);
    cfg.set_use_dictionary_suggest(false);
    cfg.set_enable_english_input_exceptions(true);
    cfg.set_auto_update_english_presets(false);
    cfg.clear_english_input_exceptions();
    cfg.add_english_dictionary_sources()->set_path(path_);
    ASSERT_TRUE(ConfigHandler::SetConfig(cfg));
    handler_ = std::make_unique<SessionHandler>(
        MockDataEngineFactory::Create().value());
    ASSERT_NO_FATAL_FAILURE(Publish("GitHub"));
    ASSERT_NO_FATAL_FAILURE(NewSession());
  }

  void TearDown() override {
    handler_.reset();
    SessionHandlerTestBase::TearDown();
  }

  void Publish(const std::string& surface) {
    ASSERT_TRUE(FileUtil::SetContents(
                    path_, "input\tpreferred\tmode\tenabled\ngithub\t" +
                               surface +
                               "\tauto\ttrue\nai\tAI Term\tcandidate\ttrue\n")
                    .ok());
    Peer::Poll(*handler_);
    const auto read = Read(true);
    ASSERT_EQ(read.local_lexicon_report().english_sources_size(), 1);
    const auto& source = read.local_lexicon_report().english_sources(0);
    ASSERT_EQ(source.state(),
              commands::LocalLexiconReport::EnglishSource::READY);
    ASSERT_EQ(source.count(), 2);
    EXPECT_FALSE(source.stale());
    EXPECT_EQ(read.config().english_input_exceptions_size(), 0);
  }

  void NewSession(bool suppress = false) {
    Command command;
    command.mutable_input()->set_type(Input::CREATE_SESSION);
    auto* capability = command.mutable_input()->mutable_capability();
    capability->set_text_deletion(commands::Capability::DELETE_PRECEDING_TEXT);
    capability->set_suppress_live_conversion(suppress);
    ASSERT_TRUE(handler_->EvalCommand(&command));
    id_ = command.output().id();
    ASSERT_NE(id_, 0);
    Key(KeyEvent::ON);
  }

  Output Run(Command command) {
    command.mutable_input()->set_id(id_);
    EXPECT_TRUE(handler_->EvalCommand(&command));
    EXPECT_EQ(command.output().error_code(), Output::SESSION_SUCCESS);
    return command.output();
  }

  Output Read(bool report = false) {
    Command command;
    command.mutable_input()->set_type(Input::GET_CONFIG);
    command.mutable_input()->set_request_local_lexicon_report(report);
    return Run(std::move(command));
  }

  void Save(const Config& cfg) {
    Command command;
    auto* input = command.mutable_input();
    input->set_type(Input::COMPARE_AND_SET_CONFIG);
    *input->mutable_expected_config() = Read().config();
    *input->mutable_config() = cfg;
    const auto output = Run(std::move(command));
    ASSERT_EQ(output.config_update_result(), Output::CONFIG_UPDATE_SUCCESS);
    EXPECT_EQ(output.config().english_input_exceptions_size(), 0);
  }

  Output Key(KeyEvent::SpecialKey key) {
    Command command;
    command.mutable_input()->set_type(Input::SEND_KEY);
    command.mutable_input()->mutable_key()->set_special_key(key);
    return Run(std::move(command));
  }

  Output Type(std::string_view letters, bool is_private = false) {
    Output result;
    for (char letter : letters) {
      Command command;
      auto* input = command.mutable_input();
      input->set_type(Input::SEND_KEY);
      input->mutable_context()->set_is_private_input(is_private);
      input->mutable_key()->set_key_code(letter);
      result = Run(std::move(command));
    }
    return result;
  }

  Output Send(SessionCommand::CommandType type) {
    Command command;
    command.mutable_input()->set_type(Input::SEND_COMMAND);
    command.mutable_input()->mutable_command()->set_type(type);
    return Run(std::move(command));
  }

  const Config& Current() { return Peer::Config(*handler_, id_); }

  std::unique_ptr<SessionHandler> handler_;
  uint64_t id_ = 0;
  std::string path_;
};

TEST_F(EnglishDictionarySessionTest, EditCommitUndoAndNextReading) {
  EXPECT_FALSE(Read().has_local_lexicon_report());
  EXPECT_EQ(Preedit(Type("github")), "GitHub");
  const auto* original = &Current();
  ASSERT_NO_FATAL_FAILURE(Publish("Git Hub"));
  EXPECT_EQ(Preedit(Key(KeyEvent::LEFT)), "GitHub");
  EXPECT_EQ(Preedit(Key(KeyEvent::RIGHT)), "GitHub");
  Key(KeyEvent::BACKSPACE);
  EXPECT_EQ(Preedit(Type("b")), "GitHub");
  EXPECT_EQ(&Current(), original);
  ASSERT_EQ(Key(KeyEvent::ENTER).result().value(), "GitHub");
  // Opening a second client must not invalidate the first client's Undo.
  const auto previous_id = id_;
  ASSERT_NO_FATAL_FAILURE(NewSession());
  EXPECT_EQ(Preedit(Type("github")), "Git Hub");
  id_ = previous_id;
  const auto undo = Send(SessionCommand::UNDO);
  ASSERT_TRUE(undo.has_deletion_range());
  EXPECT_EQ(undo.deletion_range().length(), 6);
  EXPECT_EQ(Preedit(undo), "GitHub");
  EXPECT_EQ(&Current(), original);
  EXPECT_EQ(Key(KeyEvent::ENTER).result().value(), "GitHub");
  EXPECT_EQ(Preedit(Type("korehagithubdesu")), "これはGit Hubです");
  EXPECT_EQ(Key(KeyEvent::ENTER).result().value(), "これはGit Hubです");
}

TEST_F(EnglishDictionarySessionTest, FileErrorAndRecoveryDoNotRewriteReading) {
  ASSERT_EQ(Preedit(Type("github")), "GitHub");
  ASSERT_TRUE(FileUtil::SetContents(path_, "incomplete").ok());
  Peer::Poll(*handler_);
  const auto read = Read(true);
  ASSERT_EQ(read.local_lexicon_report().english_sources_size(), 1);
  const auto& source = read.local_lexicon_report().english_sources(0);
  EXPECT_TRUE(source.stale());
  EXPECT_EQ(source.state(),
            commands::LocalLexiconReport::EnglishSource::READ_ERROR);
  EXPECT_EQ(Key(KeyEvent::ENTER).result().value(), "GitHub");
  EXPECT_EQ(Preedit(Type("github")), "GitHub");
  ASSERT_NO_FATAL_FAILURE(Publish("New Hub"));
  Send(SessionCommand::RESET_CONTEXT);
  EXPECT_EQ(Preedit(Type("github")), "New Hub");
}

TEST_F(EnglishDictionarySessionTest, CandidateOnlyAndImplicitNextComposition) {
  EXPECT_EQ(Preedit(Type("ai")), "あい");
  ASSERT_NO_FATAL_FAILURE(Publish("New Hub"));
  const auto conversion = Key(KeyEvent::SPACE);
  EXPECT_EQ(Preedit(conversion), "AI Term");
  const auto next = Type("g");
  ASSERT_EQ(next.result().value(), "AI Term");
  ASSERT_EQ(Current().english_input_exceptions_size(), 2);
  EXPECT_EQ(Current().english_input_exceptions(0).preferred(), "New Hub");
  EXPECT_EQ(Preedit(Type("ithub")), "New Hub");
}

TEST_F(EnglishDictionarySessionTest,
       CandidateOnlySuggestionUsesPinnedSpelling) {
  auto cfg = Read().config();
  cfg.set_use_dictionary_suggest(true);
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  auto update = [&](const std::string& word) {
    ASSERT_TRUE(FileUtil::SetContents(
                    path_, "input\tpreferred\tmode\tenabled\nchatgpt\t" + word +
                               "\tcandidate\ttrue\n")
                    .ok());
    Peer::Poll(*handler_);
  };
  update("ChatGPT");
  Type("chatgp");
  update("Another GPT");
  auto out = Type("t");
  EXPECT_NE(Preedit(out), "ChatGPT");
  ASSERT_GT(out.candidate_window().candidate_size(), 0);
  EXPECT_EQ(out.candidate_window().candidate(0).value(), "ChatGPT");
  Send(SessionCommand::RESET_CONTEXT);
  out = Type("chatgpt");
  EXPECT_NE(Preedit(out), "Another GPT");
  ASSERT_GT(out.candidate_window().candidate_size(), 0);
  EXPECT_EQ(out.candidate_window().candidate(0).value(), "Another GPT");
}

TEST_F(EnglishDictionarySessionTest,
       ImmediateLiveNeverAutoAdoptsCandidateOnly) {
  auto cfg = Read().config();
  cfg.set_use_live_conversion(true);
  cfg.set_live_conversion_min_key_length(2);
  cfg.set_live_conversion_delay_msec(0);
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  const auto out = Type("ai");
  EXPECT_TRUE(out.live_conversion());
  EXPECT_NE(Preedit(out), "AI Term");
  ASSERT_NO_FATAL_FAILURE(Publish("Other Hub"));
  EXPECT_EQ(Current().english_input_exceptions(0).preferred(), "GitHub");
  const auto committed = Key(KeyEvent::ENTER);
  EXPECT_NE(committed.result().value(), "AI Term");
  Type("g");
  EXPECT_EQ(Current().english_input_exceptions(0).preferred(), "Other Hub");
}

#if defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
TEST_F(EnglishDictionarySessionTest, ManualConversionIsFrozenPerReading) {
  auto cfg = Read().config();
  cfg.set_use_live_conversion(true);
  cfg.set_live_conversion_min_key_length(2);
  cfg.set_live_conversion_delay_msec(0);
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  const auto manual = [&](char letter) {
    Command command;
    auto* input = command.mutable_input();
    input->set_type(Input::SEND_KEY);
    input->mutable_context()->set_linux_manual_conversion(true);
    input->mutable_key()->set_key_code(letter);
    return Run(std::move(command));
  };
  manual('a');
  auto out = Type("i");
  EXPECT_FALSE(out.live_conversion());
  EXPECT_FALSE(out.has_callback());
  EXPECT_EQ(Preedit(out), "あい");
  EXPECT_TRUE(Current().use_live_conversion());
  EXPECT_TRUE(Read().config().use_live_conversion());
  EXPECT_TRUE(Key(KeyEvent::SPACE).consumed());
  EXPECT_TRUE(Key(KeyEvent::ENTER).has_result());
  Type("a");
  EXPECT_TRUE(manual('i').live_conversion());
  Key(KeyEvent::ENTER);
  EXPECT_TRUE(Type("ai").live_conversion());
  Key(KeyEvent::ENTER);
  // A transient override can never turn on a disabled capability.
  NewSession(true);
  EXPECT_FALSE(Type("ai").live_conversion());
}
#endif

TEST_F(EnglishDictionarySessionTest, PreferenceSaveCannotAdvancePinnedRows) {
  ASSERT_EQ(Preedit(Type("github")), "GitHub");
  ASSERT_NO_FATAL_FAILURE(Publish("Other Hub"));
  auto cfg = Read().config();
  cfg.set_use_emoji_conversion(!cfg.use_emoji_conversion());
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  EXPECT_EQ(Current().use_emoji_conversion(), cfg.use_emoji_conversion());
  EXPECT_EQ(Preedit(Key(KeyEvent::LEFT)), "GitHub");
  EXPECT_EQ(Preedit(Key(KeyEvent::RIGHT)), "GitHub");
  EXPECT_EQ(Key(KeyEvent::ENTER).result().value(), "GitHub");
  EXPECT_EQ(Preedit(Send(SessionCommand::UNDO)), "GitHub");
  EXPECT_EQ(Key(KeyEvent::ENTER).result().value(), "GitHub");
  EXPECT_EQ(Preedit(Type("github")), "Other Hub");
}

TEST_F(EnglishDictionarySessionTest,
       UnlinkAndOtherEditPreserveOnlyRuntimeRows) {
  Type("git");
  auto cfg = Read().config();
  cfg.clear_english_dictionary_sources();
  cfg.set_use_emoji_conversion(!cfg.use_emoji_conversion());
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  EXPECT_EQ(Current().use_emoji_conversion(), cfg.use_emoji_conversion());
  EXPECT_EQ(Preedit(Type("hub")), "GitHub");
  Command mode;
  mode.mutable_input()->set_type(Input::SEND_COMMAND);
  *mode.mutable_output()->mutable_config() = Current();
  mode.mutable_output()->mutable_config()->set_use_emoji_conversion(
      !cfg.use_emoji_conversion());
  Peer::Update(*handler_, &mode);
  EXPECT_NE(mode.output().config().use_emoji_conversion(),
            cfg.use_emoji_conversion());
  EXPECT_TRUE(Read().config().english_input_exceptions().empty());
  EXPECT_TRUE(Read().config().english_dictionary_sources().empty());
  EXPECT_EQ(Key(KeyEvent::ENTER).result().value(), "GitHub");
  EXPECT_NE(Preedit(Type("github")), "GitHub");
}

TEST_F(EnglishDictionarySessionTest, UnlinkDefersButNeverLeaksIntoSettings) {
  ASSERT_EQ(Preedit(Type("github")), "GitHub");
  auto cfg = Read().config();
  cfg.clear_english_dictionary_sources();
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  EXPECT_EQ(Preedit(Key(KeyEvent::LEFT)), "GitHub");
  // Model the command-candidate output constructed by EngineConverter.
  Command mode;
  mode.mutable_input()->set_type(Input::SEND_KEY);
  *mode.mutable_output()->mutable_config() = Current();
  ASSERT_EQ(mode.output().config().english_input_exceptions_size(), 2);
  mode.mutable_output()->mutable_config()->set_incognito_mode(true);
  Peer::Update(*handler_, &mode);
  EXPECT_TRUE(mode.output().config().incognito_mode());
  EXPECT_TRUE(mode.output().config().english_input_exceptions().empty());
  EXPECT_TRUE(mode.output().config().english_dictionary_sources().empty());
  EXPECT_TRUE(
      ConfigHandler::GetCopiedConfig().english_input_exceptions().empty());
  EXPECT_TRUE(
      ConfigHandler::GetCopiedConfig().english_dictionary_sources().empty());
  EXPECT_TRUE(Current().incognito_mode());
  Send(SessionCommand::RESET_CONTEXT);
  EXPECT_NE(Preedit(Type("github")), "GitHub");
}

TEST_F(EnglishDictionarySessionTest, DisableDefersAndMasterPolicyWins) {
  Type("git");
  auto cfg = Read().config();
  cfg.mutable_english_dictionary_sources(0)->set_enabled(false);
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  EXPECT_EQ(Preedit(Type("hub")), "GitHub");
  EXPECT_EQ(Key(KeyEvent::ENTER).result().value(), "GitHub");
  EXPECT_NE(Preedit(Type("github")), "GitHub");
  Send(SessionCommand::RESET_CONTEXT);
  cfg.mutable_english_dictionary_sources(0)->set_enabled(true);
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  Peer::Poll(*handler_);
  EXPECT_EQ(Preedit(Type("github")), "GitHub");
  ASSERT_NO_FATAL_FAILURE(Publish("Next"));
  Key(KeyEvent::LEFT);
  cfg.set_enable_english_input_exceptions(false);
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  EXPECT_FALSE(Current().enable_english_input_exceptions());
  Send(SessionCommand::RESET_CONTEXT);
  EXPECT_NE(Preedit(Type("github")), "Next");
  EXPECT_FALSE(Current().enable_english_input_exceptions());
}

TEST_F(EnglishDictionarySessionTest,
       CreationTimeLiveSuppressionSurvivesUpdate) {
  auto cfg = Read().config();
  cfg.set_use_live_conversion(true);
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  ASSERT_NO_FATAL_FAILURE(NewSession(true));
  ASSERT_NO_FATAL_FAILURE(Publish("Private Term"));
  const auto out = Type("github", /*is_private=*/true);
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
  EXPECT_NE(Preedit(out), "Private Term");
  EXPECT_TRUE(Current().english_input_exceptions().empty());
#else
  EXPECT_EQ(Preedit(out), "Private Term");
#endif
  EXPECT_FALSE(out.live_conversion());
  EXPECT_FALSE(out.live_conversion_pending());
  EXPECT_FALSE(Current().use_live_conversion());
  EXPECT_TRUE(Read().config().use_live_conversion());
}

#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
TEST_F(EnglishDictionarySessionTest, RestrictCompositionDoesNotSplitRomanInput) {
  const auto key = [this](char letter, bool privacy) {
    Command cmd;
    auto* in = cmd.mutable_input();
    in->set_type(Input::SEND_KEY);
    in->mutable_context()->set_revision(9);
    in->mutable_context()->set_is_private_input(privacy);
    in->mutable_key()->set_key_code(letter);
    return Run(std::move(cmd));
  };
  const auto change = [this](bool privacy) {
    Command cmd;
    auto* in = cmd.mutable_input();
    in->set_type(Input::SEND_COMMAND);
    in->mutable_context()->set_revision(9);
    in->mutable_context()->set_is_private_input(privacy);
    in->mutable_command()->set_type(SessionCommand::RESTRICT_COMPOSITION);
    return Run(std::move(cmd));
  };
  const auto control = Preedit(Type("github", true));
  ASSERT_FALSE(control.empty());
  ASSERT_NE(control, "GitHub");
  Send(SessionCommand::RESET_CONTEXT);
  for (bool privacy : {false, true}) {
    SCOPED_TRACE(privacy);
    key('g', privacy);
    key('i', privacy);
    const auto partial = Preedit(key('t', privacy));
    ASSERT_FALSE(partial.empty());
    const auto out = change(!privacy);
    ASSERT_TRUE(out.consumed());
    EXPECT_EQ(Preedit(out), partial);
    EXPECT_FALSE(out.has_result());
    EXPECT_FALSE(out.has_callback());
    EXPECT_FALSE(out.has_deletion_range());
    EXPECT_FALSE(out.has_candidate_window());
    EXPECT_TRUE(Current().english_input_exceptions().empty());
    key('h', !privacy);
    key('u', !privacy);
    EXPECT_EQ(Preedit(key('b', !privacy)), control);
    EXPECT_EQ(Key(KeyEvent::ENTER).result().value(), control);
    EXPECT_EQ(Preedit(Type("github")), "GitHub");
    Send(SessionCommand::RESET_CONTEXT);
  }
  // After a complete AUTO_ASCII match the Composer already holds the
  // literal spelling. Remove only the preferred surface. Re-typing in
  // hiragana would change both the user's reading and cursor position.
  for (const char c : std::string_view("githu")) key(c, false);
  ASSERT_EQ(Preedit(key('b', false)), "GitHub");
  ASSERT_FALSE(Current().english_input_exceptions().empty());
  const auto restricted = change(true);
  ASSERT_TRUE(restricted.consumed());
  EXPECT_EQ(Preedit(restricted), "github");
  EXPECT_EQ(restricted.preedit().cursor(), 6);
  EXPECT_TRUE(Current().english_input_exceptions().empty());
  EXPECT_EQ(Preedit(change(false)), "github");
  EXPECT_EQ(Key(KeyEvent::ENTER).result().value(), "github");
  EXPECT_EQ(Preedit(Type("github")), "GitHub");
  Send(SessionCommand::RESET_CONTEXT);

  // One key accepts the private conversion and starts a public reading.
  // Neither the current key nor a second permission update may reinterpret
  // that previous conversion using the external candidate-only dictionary.
  ASSERT_TRUE(key('a', true).has_preedit());
  ASSERT_TRUE(change(false).consumed());
  EXPECT_EQ(Preedit(key('i', false)), "あい");
  const auto prior = Preedit(Key(KeyEvent::SPACE));
  ASSERT_FALSE(prior.empty());
  EXPECT_NE(prior, "AI Term");
  const auto next = key('g', false);
  EXPECT_EQ(next.result().value(), prior);
  EXPECT_EQ(Preedit(Type("ithub")), "GitHub");
}

TEST_F(EnglishDictionarySessionTest, RestrictCompositionSurvivesPolicyReload) {
  const auto control = Preedit(Type("github", true));
  ASSERT_FALSE(control.empty());
  ASSERT_NE(control, "GitHub");
  Send(SessionCommand::RESET_CONTEXT);
  for (bool master : {false, true}) {
    SCOPED_TRACE(master);
    Command start;
    auto* in = start.mutable_input();
    in->set_type(Input::SEND_KEY);
    in->mutable_context()->set_revision(42);
    in->mutable_context()->set_is_private_input(true);
    in->mutable_key()->set_key_code('g');
    ASSERT_TRUE(Run(std::move(start)).has_preedit());
    Command transition;
    in = transition.mutable_input();
    in->set_type(Input::SEND_COMMAND);
    in->mutable_command()->set_type(SessionCommand::RESTRICT_COMPOSITION);
    in->mutable_context()->set_revision(42);
    in->mutable_context()->set_input_field_type(commands::Context::NORMAL);
    in->mutable_context()->set_is_private_input(false);
    ASSERT_TRUE(Run(std::move(transition)).consumed());
    Type("it");
    auto cfg = Read().config();
    for (bool enabled : {false, true}) {
      if (master) {
        cfg.set_enable_english_input_exceptions(enabled);
      } else {
        cfg.set_incognito_mode(!enabled);
      }
      ASSERT_NO_FATAL_FAILURE(Save(cfg));
      EXPECT_EQ(Current().enable_english_input_exceptions(),
                cfg.enable_english_input_exceptions());
      EXPECT_EQ(Current().incognito_mode(), cfg.incognito_mode());
      EXPECT_TRUE(Current().english_input_exceptions().empty());
    }
    ASSERT_NO_FATAL_FAILURE(Publish("Replacement"));
    EXPECT_EQ(Preedit(Type("hub")), control);
    EXPECT_TRUE(Current().english_input_exceptions().empty());
    EXPECT_EQ(Key(KeyEvent::ENTER).result().value(), control);
    EXPECT_EQ(Preedit(Type("github")), "Replacement");
    Send(SessionCommand::RESET_CONTEXT);
  }
}

TEST_F(EnglishDictionarySessionTest, PrivateFieldWithdrawsPinnedGeneration) {
  ASSERT_EQ(Preedit(Type("github")), "GitHub");
  ASSERT_NO_FATAL_FAILURE(Publish("New Hub"));
  Command cmd;
  auto* input = cmd.mutable_input();
  input->set_type(Input::SEND_KEY);
  input->mutable_key()->set_special_key(KeyEvent::LEFT);
  input->mutable_context()->set_is_private_input(true);
  const auto out = Run(std::move(cmd));
  EXPECT_FALSE(out.has_result());
  EXPECT_FALSE(Preedit(out).empty());
  EXPECT_NE(Preedit(out), "GitHub");
  EXPECT_TRUE(Current().english_input_exceptions().empty());
  Key(KeyEvent::RIGHT);
  EXPECT_TRUE(Current().english_input_exceptions().empty());
  Send(SessionCommand::RESET_CONTEXT);
  EXPECT_EQ(Preedit(Type("github")), "New Hub");
}

TEST_F(EnglishDictionarySessionTest, PrivateReadingStaysInternalUntilBoundary) {
  Type("git", true);
  ASSERT_NO_FATAL_FAILURE(Publish("New Hub"));
  auto rest = Type("hub");
  EXPECT_FALSE(Preedit(rest).empty());
  EXPECT_TRUE(Current().english_input_exceptions().empty());
  EXPECT_NE(Preedit(rest), "New Hub");
  Send(SessionCommand::RESET_CONTEXT);
  EXPECT_EQ(Preedit(Type("github")), "New Hub");
}

TEST_F(EnglishDictionarySessionTest, UnlinkDuringReadingThenPrivateCommand) {
  ASSERT_EQ(Preedit(Type("github")), "GitHub");
  auto cfg = Read().config();
  cfg.clear_english_dictionary_sources();
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  ASSERT_FALSE(Current().english_input_exceptions().empty());
  Command cmd;
  auto* input = cmd.mutable_input();
  input->set_type(Input::SEND_COMMAND);
  input->mutable_command()->set_type(SessionCommand::GET_STATUS);
  input->mutable_context()->set_is_private_input(true);
  EXPECT_FALSE(Run(std::move(cmd)).has_result());
  EXPECT_TRUE(Current().english_input_exceptions().empty());
  EXPECT_NE(Preedit(Key(KeyEvent::LEFT)), "GitHub");
}
#endif

TEST_F(EnglishDictionarySessionTest, PrivacyPolicySupersedesQueuedGeneration) {
  for (bool incognito : {false, true}) {
    SCOPED_TRACE(incognito);
    ASSERT_EQ(Preedit(Type("github")), "GitHub");
    ASSERT_NO_FATAL_FAILURE(Publish("External"));
    Key(KeyEvent::LEFT);  // Stage a new generation while editing.
    auto cfg = Read().config();
    cfg.set_incognito_mode(incognito);
    cfg.set_presentation_mode(!incognito);
    ASSERT_NO_FATAL_FAILURE(Save(cfg));
    EXPECT_TRUE(Current().english_input_exceptions().empty());
    Peer::Poll(*handler_);
    Send(SessionCommand::RESET_CONTEXT);
    EXPECT_NE(Preedit(Type("github")), "External");
    EXPECT_TRUE(Current().english_input_exceptions().empty());
    Send(SessionCommand::RESET_CONTEXT);
    cfg.set_incognito_mode(false);
    cfg.set_presentation_mode(false);
    ASSERT_NO_FATAL_FAILURE(Save(cfg));
    ASSERT_NO_FATAL_FAILURE(Publish("GitHub"));
  }
}

TEST_F(EnglishDictionarySessionTest,
       RequestIncognitoWithdrawsPinnedAndQueuedRows) {
  auto privacy = [&](bool enabled) {
    Command command;
    command.mutable_input()->set_type(Input::SET_REQUEST);
    command.mutable_input()->mutable_request()->set_is_incognito_mode(enabled);
    Run(std::move(command));
  };
  auto cfg = Read().config();
  cfg.set_use_live_conversion(true);
  cfg.set_live_conversion_min_key_length(2);
  cfg.set_live_conversion_delay_msec(228);
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  const auto first = Type("github");
  ASSERT_EQ(Preedit(first), "GitHub");
  const auto timer = first.callback().session_command();
  ASSERT_EQ(timer.type(), SessionCommand::APPLY_LIVE_CONVERSION);
  ASSERT_NO_FATAL_FAILURE(Publish("Other Hub"));
  privacy(true);
  EXPECT_FALSE(Current().incognito_mode());  // No persisted policy change.
  EXPECT_TRUE(Current().english_input_exceptions().empty());
  Command stale;
  stale.mutable_input()->set_type(Input::SEND_COMMAND);
  *stale.mutable_input()->mutable_command() = timer;
  const auto replay = Run(std::move(stale));
  EXPECT_FALSE(replay.live_conversion_pending());
  EXPECT_FALSE(replay.live_conversion());
  EXPECT_FALSE(replay.has_result());
  EXPECT_TRUE(Current().english_input_exceptions().empty());

  Send(SessionCommand::RESET_CONTEXT);
  EXPECT_NE(Preedit(Type("github")), "Other Hub");
  EXPECT_TRUE(Current().english_input_exceptions().empty());
  ASSERT_NO_FATAL_FAILURE(Publish("Third Hub"));
  ASSERT_NO_FATAL_FAILURE(NewSession());
  ASSERT_TRUE(Current().english_input_exceptions().empty());
  Type("git");
  privacy(false);
  EXPECT_NE(Preedit(Type("hub")), "Third Hub");
  EXPECT_TRUE(Current().english_input_exceptions().empty());
  Send(SessionCommand::RESET_CONTEXT);
  EXPECT_EQ(Preedit(Type("github")), "Third Hub");
}

TEST_F(EnglishDictionarySessionTest, PrivacyChangeInvalidatesPendingTimer) {
  auto cfg = Read().config();
  cfg.set_use_live_conversion(true);
  cfg.set_live_conversion_min_key_length(2);
  cfg.set_live_conversion_delay_msec(228);
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  const auto pending = Type("github");
  const auto timer = pending.callback().session_command();
  ASSERT_EQ(timer.type(), SessionCommand::APPLY_LIVE_CONVERSION);
  ASSERT_NO_FATAL_FAILURE(Publish("Other Hub"));
  cfg.set_incognito_mode(true);
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  Command stale;
  stale.mutable_input()->set_type(Input::SEND_COMMAND);
  *stale.mutable_input()->mutable_command() = timer;
  const auto replay = Run(std::move(stale));
  EXPECT_TRUE(Current().incognito_mode());
  EXPECT_TRUE(Current().english_input_exceptions().empty());
  EXPECT_FALSE(replay.live_conversion_pending());
  EXPECT_FALSE(replay.live_conversion());
  EXPECT_FALSE(replay.has_result());
  EXPECT_NE(Preedit(replay), "Other Hub");
}

TEST_F(EnglishDictionarySessionTest, DelayedCallbackCannotCrossGenerations) {
  auto cfg = Read().config();
  cfg.set_use_live_conversion(true);
  cfg.set_live_conversion_min_key_length(2);
  cfg.set_live_conversion_delay_msec(228);
  ASSERT_NO_FATAL_FAILURE(Save(cfg));
  const auto first = Type("github");
  ASSERT_EQ(Preedit(first), "GitHub");
  const auto timer = first.callback().session_command();
  ASSERT_EQ(timer.type(), SessionCommand::APPLY_LIVE_CONVERSION);
  ASSERT_NO_FATAL_FAILURE(Publish("New Hub"));
  ASSERT_EQ(Key(KeyEvent::ENTER).result().value(), "GitHub");
  ASSERT_EQ(Preedit(Type("github")), "New Hub");
  Command stale;
  stale.mutable_input()->set_type(Input::SEND_COMMAND);
  *stale.mutable_input()->mutable_command() = timer;
  const auto replay = Run(std::move(stale));
  EXPECT_EQ(Preedit(replay), "New Hub");
  EXPECT_FALSE(replay.has_result());
  EXPECT_TRUE(replay.live_conversion_pending());
  EXPECT_EQ(Key(KeyEvent::ENTER).result().value(), "New Hub");
}

TEST_F(EnglishDictionarySessionTest, PasswordAndLiteralModeStayLiteral) {
  const auto switch_field = [&](commands::Context::InputFieldType type) {
    Command command;
    auto* input = command.mutable_input();
    input->set_type(Input::SEND_COMMAND);
    input->mutable_command()->set_type(SessionCommand::SWITCH_INPUT_FIELD_TYPE);
    input->mutable_context()->set_input_field_type(type);
    Run(std::move(command));
  };
  switch_field(commands::Context::PASSWORD);
  ASSERT_NO_FATAL_FAILURE(Publish("Secret Marker"));
  const auto out = Type("github");
  EXPECT_NE(Preedit(out), "Secret Marker");
  EXPECT_NE(out.result().value(), "Secret Marker");
  EXPECT_FALSE(out.zenz_live_correction_pending());
  Send(SessionCommand::RESET_CONTEXT);
  switch_field(commands::Context::NORMAL);
  Command mode;
  mode.mutable_input()->set_type(Input::SEND_COMMAND);
  auto* request = mode.mutable_input()->mutable_command();
  request->set_type(SessionCommand::SWITCH_COMPOSITION_MODE);
  request->set_composition_mode(commands::HALF_ASCII);
  Run(std::move(mode));
  EXPECT_EQ(Preedit(Type("github")), "github");
}

}  // namespace
}  // namespace mozc

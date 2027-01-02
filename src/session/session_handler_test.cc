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

#include "session/session_handler.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/log/check.h"
#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "base/clock.h"
#include "base/clock_mock.h"
#include "base/port.h"
#include "config/config_handler.h"
#include "data_manager/data_manager.h"
#include "data_manager/testing/mock_data_manager.h"
#include "engine/engine.h"
#include "engine/engine_interface.h"
#include "engine/engine_mock.h"
#include "engine/mock_data_engine_factory.h"
#include "mitsume/worker.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "protocol/engine_builder.pb.h"
#include "session/keymap.h"
#include "session/nagamochi_history.h"
#include "session/session.h"
#include "session/session_handler.h"
#include "session/session_handler_test_util.h"
#include "session/zenz_feedback_store.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/test_peer.h"

#ifdef __APPLE__
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <libproc.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <string_view>

#include "ipc/macos_dictionary_cost_socket.h"
#include "session/macos_dictionary_cost_service.h"
#endif  // TARGET_OS_OSX
#endif  // __APPLE__

ABSL_DECLARE_FLAG(int32_t, max_session_size);
ABSL_DECLARE_FLAG(int32_t, create_session_min_interval);
ABSL_DECLARE_FLAG(int32_t, last_command_timeout);
ABSL_DECLARE_FLAG(int32_t, last_create_session_timeout);

namespace mozc {

namespace session {
class SessionHistoryTestPeer {
 public:
  static NagamochiHistory& History(Session& session) {
    return session.nagamochi_history_;
  }

  static ZenzFeedbackStore& Feedback(Session& session) {
    return session.zenz_feedback_store_;
  }

  static void SetPendingTicket(Session& session,
                               mitsume::Worker::Ticket ticket) {
    session.pending_mitsume_.emplace().ticket = ticket;
  }
};
}  // namespace session

class EngineReloadAccessorTestPeer : public testing::TestPeer<SessionHandler> {
 public:
  explicit EngineReloadAccessorTestPeer(SessionHandler& handler)
      : testing::TestPeer<SessionHandler>(handler) {}

  PEER_METHOD(IsEngineReloadPathAllowed);
};

class KeyMapManagerAccessorTestPeer : public testing::TestPeer<SessionHandler> {
 public:
  explicit KeyMapManagerAccessorTestPeer(SessionHandler& handler)
      : testing::TestPeer<SessionHandler>(handler) {}

  PEER_VARIABLE(key_map_manager_);
  PEER_VARIABLE(mitsume_worker_);
  PEER_VARIABLE(session_map_);
  PEER_METHOD(MaybeUpdateConfig);
};

namespace {

using ::mozc::session::testing::SessionHandlerTestBase;
using ::testing::Return;

// Observe the handler's synchronous Reset requests independently of any
// installed model, child process or worker thread.
class HandlerMitsumeWorker : public mitsume::Worker {
 public:
  MOCK_METHOD(Ticket, Submit, (mitsume::Query), (override));
  MOCK_METHOD(std::shared_ptr<const mitsume::Evidence>, Take,
              (Ticket, Deadline), (override));
  MOCK_METHOD(void, Discard, (Ticket), (override));
  MOCK_METHOD(void, Expedite, (Ticket, Deadline, Deadline), (override));
  MOCK_METHOD(bool, Settled, (Ticket), (override));
  void PrepareFirstClient(mitsume::Model model) override {
    ++first_clients;
    last = model;
  }
  void Reset() override { ++resets; }
  int first_clients = 0;
  void ResetAndPrepare(mitsume::Model model) override {
    Reset();
    ++prepared;
    last = model;
  }
  bool IsModelAvailable(mitsume::Model) const override { return available; }
  bool available = true;
  int resets = 0;
  int prepared = 0;
  mitsume::Model last = mitsume::Model::kNano;
};

EngineReloadResponse::Status SendMockEngineReloadRequest(
    SessionHandler& handler, const EngineReloadRequest& request) {
  commands::Command command;
  command.mutable_input()->set_type(
      commands::Input::SEND_ENGINE_RELOAD_REQUEST);
  *command.mutable_input()->mutable_engine_reload_request() = request;
  handler.EvalCommand(&command);
  return command.output().engine_reload_response().status();
}

bool CreateSession(SessionHandler& handler, uint64_t* id) {
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::CREATE_SESSION);
  command.mutable_input()->mutable_capability()->set_text_deletion(
      commands::Capability::DELETE_PRECEDING_TEXT);
  handler.EvalCommand(&command);
  if (id != nullptr) {
    *id = command.has_output() ? command.output().id() : 0;
  }
  return (command.output().error_code() == commands::Output::SESSION_SUCCESS);
}

bool DeleteSession(SessionHandler& handler, uint64_t id) {
  commands::Command command;
  command.mutable_input()->set_id(id);
  command.mutable_input()->set_type(commands::Input::DELETE_SESSION);
  return handler.EvalCommand(&command);
}

bool CleanUp(SessionHandler& handler, uint64_t id) {
  commands::Command command;
  command.mutable_input()->set_id(id);
  command.mutable_input()->set_type(commands::Input::CLEANUP);
  return handler.EvalCommand(&command);
}

bool IsGoodSession(SessionHandler& handler, uint64_t id) {
  commands::Command command;
  command.mutable_input()->set_id(id);
  command.mutable_input()->set_type(commands::Input::SEND_KEY);
  command.mutable_input()->mutable_key()->set_special_key(
      commands::KeyEvent::SPACE);
  handler.EvalCommand(&command);
  return (command.output().error_code() == commands::Output::SESSION_SUCCESS);
}

constexpr absl::string_view kMockMagicNumber = "MOCK";
constexpr absl::string_view kOssMagicNumber = "\xEFMOZC\x0D\x0A";
}  // namespace

class SessionHandlerTest : public SessionHandlerTestBase {
 protected:
  SessionHandlerTest() {
    const std::string mock_path =
        testing::GetSourcePath({"data_manager", "testing", "mock_mozc.data"});
    mock_request_.set_file_path(mock_path);
    mock_request_.set_magic_number(kMockMagicNumber);

    const std::string oss_path =
        testing::GetSourcePath({"data_manager", "oss", "mozc.data"});
    oss_request_.set_file_path(oss_path);
    oss_request_.set_magic_number(kOssMagicNumber);

    const std::string invalid_path =
        testing::GetSourcePath({"data_manager", "invalid", "mozc.data"});
    invalid_path_request_.set_file_path(invalid_path);
    invalid_path_request_.set_magic_number(kOssMagicNumber);

    invalid_data_request_.set_file_path(mock_path);
    invalid_data_request_.set_magic_number(kOssMagicNumber);

    mock_version_ = DataManager::CreateFromFile(mock_request_.file_path(),
                                                mock_request_.magic_number())
                        .value()
                        ->GetDataVersion();

    oss_version_ = DataManager::CreateFromFile(oss_request_.file_path(),
                                               oss_request_.magic_number())
                       .value()
                       ->GetDataVersion();
  }

  void SetUp() override {
    SessionHandlerTestBase::SetUp();
    Clock::SetClockForUnitTest(nullptr);

    std::unique_ptr<Engine> engine = Engine::CreateEngine();
    engine->SetAlwaysWaitForTesting(true);
    handler_ = std::make_unique<SessionHandler>(std::move(engine));
  }

  void TearDown() override {
    Clock::SetClockForUnitTest(nullptr);
    SessionHandlerTestBase::TearDown();
  }

  void ClearState() override {
    if (handler_) {
      commands::Command command;
      command.mutable_input()->set_type(commands::Input::CLEAR_USER_PREDICTION);
      handler_->EvalCommand(&command);
    }
    SessionHandlerTestBase::ClearState();
  }

  static std::unique_ptr<Engine> CreateMockDataEngine() {
    return MockDataEngineFactory::Create().value();
  }

  std::unique_ptr<SessionHandler> handler_;

  std::string mock_version_;
  std::string oss_version_;

  EngineReloadRequest mock_request_;
  EngineReloadRequest oss_request_;
  EngineReloadRequest invalid_path_request_;
  EngineReloadRequest invalid_data_request_;
};

TEST_F(SessionHandlerTest, MaxSessionSizeTest) {
  uint32_t expected_session_created_num = 0;
  const int32_t interval_time = 10;  // 10 sec
  absl::SetFlag(&FLAGS_create_session_min_interval, interval_time);
  ClockMock clock(absl::FromUnixSeconds(1000));
  Clock::SetClockForUnitTest(&clock);

  // The oldest item is removed
  const size_t session_size = 3;
  absl::SetFlag(&FLAGS_max_session_size, static_cast<int32_t>(session_size));
  {
    SessionHandler handler(CreateMockDataEngine());

    // Create session_size + 1 sessions
    std::vector<uint64_t> ids;
    for (size_t i = 0; i <= session_size; ++i) {
      uint64_t id = 0;
      EXPECT_TRUE(CreateSession(handler, &id));
      ++expected_session_created_num;
      ids.push_back(id);
      clock.Advance(absl::Seconds(interval_time));
    }

    for (int i = static_cast<int>(ids.size() - 1); i >= 0; --i) {
      if (i > 0) {  // this id is alive
        EXPECT_TRUE(IsGoodSession(handler, ids[i]));
      } else {  // the first id should be removed
        EXPECT_FALSE(IsGoodSession(handler, ids[i]));
      }
    }
  }

  absl::SetFlag(&FLAGS_max_session_size, static_cast<int32_t>(session_size));
  {
    SessionHandler handler(CreateMockDataEngine());

    // Create session_size sessions
    std::vector<uint64_t> ids;
    for (size_t i = 0; i < session_size; ++i) {
      uint64_t id = 0;
      EXPECT_TRUE(CreateSession(handler, &id));
      ++expected_session_created_num;
      ids.push_back(id);
      clock.Advance(absl::Seconds(interval_time));
    }

    absl::BitGen urbg;
    std::shuffle(ids.begin(), ids.end(), urbg);
    const uint64_t oldest_id = ids[0];
    for (size_t i = 0; i < session_size; ++i) {
      EXPECT_TRUE(IsGoodSession(handler, ids[i]));
    }

    // Create new session
    uint64_t id = 0;
    EXPECT_TRUE(CreateSession(handler, &id));
    ++expected_session_created_num;

    // the oldest id no longer exists
    EXPECT_FALSE(IsGoodSession(handler, oldest_id));
  }

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(SessionHandlerTest, CreateSession_ConfigTest) {
  // Setting ATOK to ConfigHandler before all other initializations.
  //  Not using SET_CONFIG command
  // because we're emulating the behavior of initial launch of Mozc
  // decoder, where SET_CONFIG isn't sent.
  config::Config config;
  config.set_session_keymap(config::Config::ATOK);
  config::ConfigHandler::SetConfig(config);

  SessionHandler handler(CreateMockDataEngine());

  // The created session should be using ATOK keymap.
  uint64_t session_id = 0;
  EXPECT_TRUE(CreateSession(handler, &session_id));
  {
    // Move to PRECOMPOSITION mode.
    // On Windows, its initial mode is DIRECT.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::ON);
    EXPECT_TRUE(handler.EvalCommand(&command));
  }
  {
    // Check if the config in ConfigHandler is respected
    // even without SET_CONFIG command.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::F7);
    input->mutable_key()->add_modifier_keys(commands::KeyEvent::CTRL);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().launch_tool_mode(),
              commands::Output::WORD_REGISTER_DIALOG);
  }
}

TEST_F(SessionHandlerTest, CreateSessionMinIntervalTest) {
  constexpr absl::Duration kIntervalTime = absl::Seconds(10);
  absl::SetFlag(&FLAGS_create_session_min_interval,
                absl::ToInt64Seconds(kIntervalTime));
  ClockMock clock(absl::FromUnixSeconds(1000));
  Clock::SetClockForUnitTest(&clock);

  SessionHandler handler(CreateMockDataEngine());

  uint64_t id = 0;
  EXPECT_TRUE(CreateSession(handler, &id));
  EXPECT_FALSE(CreateSession(handler, &id));

  clock.Advance(kIntervalTime - absl::Seconds(1));
  EXPECT_FALSE(CreateSession(handler, &id));

  clock.Advance(absl::Seconds(1));
  EXPECT_TRUE(CreateSession(handler, &id));

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(SessionHandlerTest, CreateSessionNegativeIntervalTest) {
  absl::SetFlag(&FLAGS_create_session_min_interval, 0);
  ClockMock clock(absl::FromTimeT(1000));
  Clock::SetClockForUnitTest(&clock);

  SessionHandler handler(CreateMockDataEngine());

  uint64_t id = 0;
  EXPECT_TRUE(CreateSession(handler, &id));

  // A user can modify their system clock.
  clock.Advance(-absl::Seconds(1));
  EXPECT_TRUE(CreateSession(handler, &id));

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(SessionHandlerTest, LastCreateSessionTimeoutTest) {
  constexpr absl::Duration kTimeout = absl::Seconds(10);
  absl::SetFlag(&FLAGS_last_create_session_timeout,
                absl::ToInt64Seconds(kTimeout));
  ClockMock clock(absl::FromUnixSeconds(1000));
  Clock::SetClockForUnitTest(&clock);

  SessionHandler handler(CreateMockDataEngine());

  uint64_t id = 0;
  EXPECT_TRUE(CreateSession(handler, &id));

  clock.Advance(kTimeout);
  EXPECT_TRUE(CleanUp(handler, id));

  // the session is removed by server
  EXPECT_FALSE(IsGoodSession(handler, id));

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(SessionHandlerTest, LastCommandTimeoutTest) {
  const int32_t timeout = 10;  // 10 sec
  absl::SetFlag(&FLAGS_last_command_timeout, timeout);
  ClockMock clock(absl::FromUnixSeconds(1000));
  Clock::SetClockForUnitTest(&clock);

  SessionHandler handler(CreateMockDataEngine());

  uint64_t id = 0;
  EXPECT_TRUE(CreateSession(handler, &id));

  EXPECT_TRUE(CleanUp(handler, id));
  EXPECT_TRUE(IsGoodSession(handler, id));

  clock.Advance(absl::Seconds(timeout));
  EXPECT_TRUE(CleanUp(handler, id));
  EXPECT_FALSE(IsGoodSession(handler, id));

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(SessionHandlerTest, ShutdownTest) {
  SessionHandler handler(CreateMockDataEngine());

  uint64_t session_id = 0;
  EXPECT_TRUE(CreateSession(handler, &session_id));

  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SHUTDOWN);
    // EvalCommand returns false since the session no longer exists.
    EXPECT_FALSE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().id(), session_id);
  }

  {  // Any command should be rejected after shutdown.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::NO_OPERATION);
    EXPECT_FALSE(handler.EvalCommand(&command));
  }
}

TEST_F(SessionHandlerTest, LinuxClientReconnectKeepsModelLoaded) {
  absl::SetFlag(&FLAGS_create_session_min_interval, 0);
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_mitsume_unified_ranking(true);
  cfg.set_mitsume_model(config::Config::MITSUME_MEDIUM);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(cfg));
  SessionHandler handler(CreateMockDataEngine());
  KeyMapManagerAccessorTestPeer peer(handler);
  auto worker = std::make_shared<::testing::StrictMock<HandlerMitsumeWorker>>();
  peer.mitsume_worker_() = worker;

  // Client::EnsureSession resends the same nonempty request on reconnect.
  // Only Linux keeps the worker warm during unchanged initialization.
  commands::Request request;
  request.add_additional_renderable_character_groups(
      commands::Request::EMOJI_14_0);
  constexpr int kInitializationResets = port::IsLinux() ? 0 : 1;
  int expected = 0;
  for (const bool reconnect : {false, true}) {
    SCOPED_TRACE(reconnect);
    uint64_t id = 0;
    ASSERT_TRUE(CreateSession(handler, &id));
    ASSERT_NE(id, 0);
    expected += kInitializationResets;
    EXPECT_EQ(worker->resets, expected);
    auto* slot = peer.session_map_()->MutableLookup(id);
    ASSERT_NE(slot, nullptr);
    ASSERT_NE(slot->get(), nullptr);
    const auto& context = (*slot)->context();
    EXPECT_TRUE(context.GetConfig().use_mitsume_unified_ranking());
    EXPECT_EQ(context.GetConfig().mitsume_model(),
              config::Config::MITSUME_MEDIUM);
    EXPECT_EQ(&context.GetKeyMapManager(), peer.key_map_manager_().get());
    if (reconnect) {
      EXPECT_EQ(context.GetRequest().SerializeAsString(),
                request.SerializeAsString());
      // Reusing the process must never preserve an obsolete input ticket.
      constexpr mitsume::Worker::Ticket kTicket = 7;
      session::SessionHistoryTestPeer::SetPendingTicket(**slot, kTicket);
      EXPECT_CALL(*worker, Discard(kTicket)).Times(1);
    }

    commands::Command set;
    set.mutable_input()->set_id(id);
    set.mutable_input()->set_type(commands::Input::SET_REQUEST);
    *set.mutable_input()->mutable_request() = request;
    ASSERT_TRUE(handler.EvalCommand(&set));
    ASSERT_EQ(set.output().error_code(), commands::Output::SESSION_SUCCESS);
    expected += reconnect ? kInitializationResets : 1;
    EXPECT_EQ(worker->resets, expected);
    EXPECT_EQ(worker->prepared, port::IsLinux() ? 1 : 0);
    if (port::IsLinux()) {
      EXPECT_EQ(worker->last, mitsume::Model::kMedium);
    }
    EXPECT_EQ(context.GetRequest().SerializeAsString(),
              request.SerializeAsString());
    ASSERT_TRUE(::testing::Mock::VerifyAndClearExpectations(worker.get()));
    ASSERT_TRUE(DeleteSession(handler, id));
    EXPECT_FALSE(peer.session_map_()->HasKey(id));
    EXPECT_EQ(worker->resets, expected);
  }
}

TEST_F(SessionHandlerTest, LinuxFirstClientPreparationHasNoQuery) {
  absl::SetFlag(&FLAGS_create_session_min_interval, 0);
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_mitsume_unified_ranking(true);
  cfg.set_use_auto_conversion(false);
  cfg.set_incognito_mode(false);
  cfg.set_presentation_mode(false);
  cfg.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  cfg.set_mitsume_model(config::Config::MITSUME_NANO);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(cfg));
  SessionHandler handler(CreateMockDataEngine());
  KeyMapManagerAccessorTestPeer peer(handler);
  auto worker = std::make_shared<::testing::StrictMock<HandlerMitsumeWorker>>();
  peer.mitsume_worker_() = worker;
  auto create = [&](bool capability, bool privacy, bool incognito,
                    commands::Context::InputFieldType field) {
    commands::Command cmd;
    auto* input = cmd.mutable_input();
    input->set_type(commands::Input::CREATE_SESSION);
    if (capability) {
      input->mutable_capability()->set_text_deletion(
          commands::Capability::DELETE_PRECEDING_TEXT);
    }
    input->mutable_context()->set_is_private_input(privacy);
    input->mutable_context()->set_input_field_type(field);
    input->mutable_request()->set_is_incognito_mode(incognito);
    ASSERT_TRUE(handler.EvalCommand(&cmd));
    ASSERT_NE(cmd.output().id(), 0);
    ASSERT_TRUE(DeleteSession(handler, cmd.output().id()));
  };
  create(false, false, false, commands::Context::NORMAL);
  create(true, true, false, commands::Context::NORMAL);
  create(true, false, true, commands::Context::NORMAL);
  create(true, false, false, commands::Context::PASSWORD);
  worker->available = false;
  create(true, false, false, commands::Context::NORMAL);
  EXPECT_EQ(worker->first_clients, 0);
  worker->available = true;
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));
  ASSERT_TRUE(CreateSession(handler, &id));
  EXPECT_EQ(worker->first_clients, port::IsLinux() ? 1 : 0);
  EXPECT_EQ(worker->last, mitsume::Model::kNano);
}

TEST_F(SessionHandlerTest, LinuxMediumStartupHonorsBothSetupVetoes) {
  absl::SetFlag(&FLAGS_create_session_min_interval, 0);
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_mitsume_unified_ranking(true);
  cfg.set_use_auto_conversion(false);
  cfg.set_incognito_mode(false);
  cfg.set_presentation_mode(false);
  cfg.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  cfg.set_mitsume_model(config::Config::MITSUME_MEDIUM);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(cfg));
  for (bool privacy : {true, false}) {
    SessionHandler handler(CreateMockDataEngine());
    KeyMapManagerAccessorTestPeer peer(handler);
    auto worker = std::make_shared<::testing::StrictMock<HandlerMitsumeWorker>>();
    peer.mitsume_worker_() = worker;
    commands::Command cmd;
    auto* input = cmd.mutable_input();
    input->set_type(commands::Input::CREATE_SESSION);
    input->mutable_capability()->set_text_deletion(
        commands::Capability::DELETE_PRECEDING_TEXT);
    input->mutable_context()->set_is_private_input(privacy);
    ASSERT_TRUE(handler.EvalCommand(&cmd));
    const uint64_t id = cmd.output().id();
    ASSERT_NE(id, 0);
    const int starts = port::IsLinux() && !privacy ? 1 : 0;
    EXPECT_EQ(worker->first_clients, starts);
    if (starts) EXPECT_EQ(worker->last, mitsume::Model::kMedium);
    cmd.Clear();
    input = cmd.mutable_input();
    input->set_type(commands::Input::SET_REQUEST);
    input->set_id(id);
    input->mutable_context()->set_is_private_input(privacy);
    input->mutable_request()->add_additional_renderable_character_groups(
        commands::Request::EMOJI_13_0);
    ASSERT_TRUE(handler.EvalCommand(&cmd));
    EXPECT_EQ(worker->prepared, starts);
    if (starts) EXPECT_EQ(worker->last, mitsume::Model::kMedium);
  }
}

TEST_F(SessionHandlerTest, LinuxModelPreparationRequiresAllowedClient) {
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_mitsume_unified_ranking(false);
  cfg.set_use_auto_conversion(false);
  cfg.set_incognito_mode(false);
  cfg.set_presentation_mode(false);
  cfg.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  cfg.set_mitsume_model(config::Config::MITSUME_NANO);
  config::ConfigHandler::SetConfig(cfg);
  SessionHandler handler(CreateMockDataEngine());
  KeyMapManagerAccessorTestPeer peer(handler);
  auto worker = std::make_shared<::testing::StrictMock<HandlerMitsumeWorker>>();
  peer.mitsume_worker_() = worker;
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));

  int expected = 0;
  const auto save = [&](bool prepare = false) {
    commands::Command command;
    command.mutable_input()->set_type(commands::Input::SET_CONFIG);
    *command.mutable_input()->mutable_config() = cfg;
    ASSERT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().error_code(), commands::Output::SESSION_SUCCESS);
    if (port::IsLinux() && prepare) ++expected;
    EXPECT_EQ(worker->prepared, expected);
  };
  const auto connect = [&](bool incognito, bool prepare = false) {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SET_REQUEST);
    command.mutable_input()->mutable_request()->set_is_incognito_mode(incognito);
    ASSERT_TRUE(handler.EvalCommand(&command));
    if (port::IsLinux() && prepare) ++expected;
    EXPECT_EQ(worker->prepared, expected);
  };
  connect(false);  // Feature disabled.
  connect(true);
  cfg.set_use_mitsume_unified_ranking(true);
  save();  // Still in an incognito request.
  connect(false, true);
  EXPECT_EQ(worker->last, mitsume::Model::kNano);
  cfg.set_mitsume_model(config::Config::MITSUME_MEDIUM);
  save(true);
  if (port::IsLinux()) {
    EXPECT_EQ(worker->last, mitsume::Model::kMedium);
  }
  cfg.set_history_learning_level(config::Config::READ_ONLY);
  save();
  connect(true);
  connect(false);
  cfg.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  cfg.set_presentation_mode(true);
  save();
  connect(true);
  connect(false);
  cfg.set_presentation_mode(false);
  cfg.set_incognito_mode(true);
  save();
  connect(true);
  connect(false);
  cfg.set_incognito_mode(false);
  cfg.set_use_auto_conversion(true);
  save();
  connect(true);
  connect(false);
  cfg.set_use_auto_conversion(false);
  save();
  worker->available = false;
  connect(true);
  connect(false);
}

TEST_F(SessionHandlerTest, LinuxPublicSetupAfterVetoRestartsOnlyOnce) {
  if (!port::IsLinux()) return;
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_mitsume_unified_ranking(true);
  cfg.set_use_auto_conversion(false);
  cfg.set_incognito_mode(false);
  cfg.set_presentation_mode(false);
  cfg.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(cfg));
  SessionHandler handler(CreateMockDataEngine());
  KeyMapManagerAccessorTestPeer peer(handler);
  auto worker = std::make_shared<::testing::StrictMock<HandlerMitsumeWorker>>();
  peer.mitsume_worker_() = worker;
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));
  // Only Context changes. The renderer capability bytes remain identical.
  const auto setup = [&](bool restricted, bool password) {
    commands::Command cmd;
    auto* input = cmd.mutable_input();
    input->set_id(id);
    input->set_type(commands::Input::SET_REQUEST);
    input->mutable_request()->add_additional_renderable_character_groups(
        commands::Request::EMOJI_14_0);
    auto* ctx = input->mutable_context();
    ctx->set_is_private_input(restricted && !password);
    if (restricted && password) ctx->set_input_field_type(commands::Context::PASSWORD);
    ASSERT_TRUE(handler.EvalCommand(&cmd));
  };
  for (bool password : {false, true}) {
    const int before = worker->prepared;
    setup(true, password);
    setup(true, password);
    EXPECT_EQ(worker->prepared, before);
    setup(false, password);
    EXPECT_EQ(worker->prepared, before + 1);
    const int resets = worker->resets;
    setup(false, password);
    EXPECT_EQ(worker->resets, resets);
    EXPECT_EQ(worker->prepared, before + 1);
  }
  setup(true, false);
  cfg.set_incognito_mode(true);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(cfg));
  const int before = worker->prepared;
  setup(false, false);
  EXPECT_EQ(worker->prepared, before);
}

TEST_F(SessionHandlerTest, ContextVetoRevokesIdenticalRequestPreparation) {
  SessionHandler handler(CreateMockDataEngine());
  KeyMapManagerAccessorTestPeer peer(handler);
  auto worker = std::make_shared<::testing::StrictMock<HandlerMitsumeWorker>>();
  peer.mitsume_worker_() = worker;
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));
  commands::Command command;
  auto* input = command.mutable_input();
  input->set_id(id);
  input->set_type(commands::Input::SET_REQUEST);
  input->mutable_request()->add_additional_renderable_character_groups(
      commands::Request::EMOJI_14_0);
  ASSERT_TRUE(handler.EvalCommand(&command));
  for (bool password : {false, true}) {
    const int before = worker->resets;
    const int prepares = worker->prepared;
    auto* context = command.mutable_input()->mutable_context();
    context->set_is_private_input(!password);
    context->set_input_field_type(password ? commands::Context::PASSWORD
                                           : commands::Context::NORMAL);
    ASSERT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(worker->resets, before + 1);
    EXPECT_EQ(worker->prepared, prepares);
  }
}

TEST_F(SessionHandlerTest, ModelResetOnRealChangesAndExplicitClears) {
  SessionHandler handler(CreateMockDataEngine());
  KeyMapManagerAccessorTestPeer peer(handler);
  auto worker = std::make_shared<::testing::StrictMock<HandlerMitsumeWorker>>();
  peer.mitsume_worker_() = worker;
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));
  ASSERT_NE(id, 0);
  const auto check = [&](commands::Command& command, int resets) {
    SCOPED_TRACE(command.input().type());
    const int before = worker->resets;
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().error_code(), commands::Output::SESSION_SUCCESS);
    EXPECT_EQ(worker->resets - before, resets);
  };

  commands::Command request;
  request.mutable_input()->set_id(id);
  request.mutable_input()->set_type(commands::Input::SET_REQUEST);
  request.mutable_input()->mutable_request()->set_is_incognito_mode(true);
  check(request, 1);
  auto* slot = peer.session_map_()->MutableLookup(id);
  ASSERT_NE(slot, nullptr);
  ASSERT_NE(slot->get(), nullptr);
  EXPECT_TRUE((*slot)->context().GetRequest().is_incognito_mode());

  commands::Command save;
  save.mutable_input()->set_type(commands::Input::SET_CONFIG);
  auto* cfg = save.mutable_input()->mutable_config();
  *cfg = config::ConfigHandler::GetCopiedConfig();
  const bool incognito = !cfg->incognito_mode();
  cfg->set_incognito_mode(incognito);
  check(save, 1);
  ASSERT_TRUE(save.output().has_config_update_result());
  ASSERT_EQ(save.output().config_update_result(),
            commands::Output::CONFIG_UPDATE_SUCCESS);
  EXPECT_EQ((*slot)->context().GetConfig().incognito_mode(), incognito);
  commands::Command unchanged;
  unchanged.mutable_input()->set_type(commands::Input::SET_CONFIG);
  *unchanged.mutable_input()->mutable_config() = save.output().config();
  check(unchanged, 0);

  for (const auto type : {commands::Input::RELOAD,
                          commands::Input::RELOAD_AND_WAIT,
                          commands::Input::CLEAR_USER_HISTORY,
                          commands::Input::CLEAR_USER_PREDICTION,
                          commands::Input::CLEAR_UNUSED_USER_PREDICTION}) {
    commands::Command command;
    command.mutable_input()->set_type(type);
    check(command, 1);
  }
}

TEST_F(SessionHandlerTest, ClearNagamochiHistoryOnlyAcrossAllSessions) {
  absl::SetFlag(&FLAGS_create_session_min_interval, 0);
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_nagamochi_history(true);
  cfg.set_nagamochi_reference_text("登録した文例");
  ASSERT_TRUE(config::ConfigHandler::SetConfig(cfg));
  const auto before = config::ConfigHandler::GetSharedConfig();
  auto converters = CreateMockDataEngine();
  auto engine = std::make_unique<MockEngine>();
  EXPECT_CALL(*engine, CreateEngineConverter()).WillRepeatedly(
      [&] { return converters->CreateEngineConverter(); });
  EXPECT_CALL(*engine, ClearUserHistory()).Times(0);
  EXPECT_CALL(*engine, ClearUserPrediction()).Times(0);
  EXPECT_CALL(*engine, ClearUnusedUserPrediction()).Times(0);
  SessionHandler handler(std::move(engine));
  KeyMapManagerAccessorTestPeer peer(handler);
  uint64_t ids[2] = {};
  for (auto& id : ids) {
    ASSERT_TRUE(CreateSession(handler, &id));
  }
  ASSERT_NE(ids[0], ids[1]);
  for (const auto id : ids) {
    auto* slot = peer.session_map_()->MutableLookup(id);
    ASSERT_NE(slot, nullptr);
    ASSERT_NE(slot->get(), nullptr);
    auto& history = session::SessionHistoryTestPeer::History(**slot);
    ASSERT_NE(history.Record("前の確定"), 0);
  }

  // The settings dialog has no input session of its own.
  commands::Command clear;
  clear.mutable_input()->set_type(commands::Input::CLEAR_NAGAMOCHI_HISTORY);
  ASSERT_TRUE(handler.EvalCommand(&clear));
  ASSERT_TRUE(clear.output().has_error_code());
  EXPECT_EQ(clear.output().error_code(), commands::Output::SESSION_SUCCESS);
  EXPECT_EQ(config::ConfigHandler::GetSharedConfig(), before);
  for (const auto id : ids) {
    auto* slot = peer.session_map_()->MutableLookup(id);
    ASSERT_NE(slot, nullptr);
    ASSERT_NE(slot->get(), nullptr);
    EXPECT_TRUE(session::SessionHistoryTestPeer::History(**slot).empty());
    EXPECT_TRUE((*slot)->context().GetConfig().use_nagamochi_history());
    EXPECT_EQ((*slot)->context().GetConfig().nagamochi_reference_text(),
              "登録した文例");
  }
}

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
TEST_F(SessionHandlerTest, LinuxFeedbackFollowsFocusNotDocumentGeneration) {
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_linux_session_feedback(true);
  cfg.set_use_zenz_feedback_recording(true);
  cfg.set_use_zenz_feedback_reuse(true);
  cfg.set_use_zenz_mozc_history_learning(false);
  cfg.set_use_live_conversion(false);
  cfg.set_use_auto_conversion(false);
  cfg.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(cfg));
  SessionHandler handler(CreateMockDataEngine());
  KeyMapManagerAccessorTestPeer peer(handler);
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));
  auto* slot = peer.session_map_()->MutableLookup(id);
  ASSERT_NE(slot, nullptr);
  ASSERT_NE(slot->get(), nullptr);
  auto& feedback = session::SessionHistoryTestPeer::Feedback(**slot);

  commands::Context document;
  document.set_revision(42);
  document.set_preceding_text("");
  document.set_following_text("");
  document.set_linux_session_feedback_eligible(true);
  auto key = [&](bool enter) {
    commands::Command cmd;
    auto* input = cmd.mutable_input();
    input->set_id(id);
    input->set_type(commands::Input::SEND_KEY);
    *input->mutable_context() = document;
    if (enter) {
      input->mutable_key()->set_special_key(commands::KeyEvent::ENTER);
    } else {
      input->mutable_key()->set_key_code('a');
    }
    EXPECT_TRUE(handler.EvalCommand(&cmd));
    EXPECT_EQ(cmd.output().error_code(), commands::Output::SESSION_SUCCESS);
    EXPECT_TRUE(cmd.output().consumed());
    return cmd.output().result().value();
  };
  ASSERT_TRUE(key(false).empty());
  ASSERT_TRUE(feedback.RecordAccepted("あ", "empty", "亜"));
  ASSERT_EQ(key(true), "あ");
  // An Enter release is filtered by the frontends. A probe or status query
  // before the new notification must not retire the prior field's memory.
  commands::Command probe;
  probe.mutable_input()->set_id(id);
  probe.mutable_input()->set_type(commands::Input::TEST_SEND_KEY);
  probe.mutable_input()->mutable_key()->set_key_code('a');
  ASSERT_TRUE(handler.EvalCommand(&probe));
  commands::Command status;
  status.mutable_input()->set_id(id);
  status.mutable_input()->set_type(commands::Input::SEND_COMMAND);
  status.mutable_input()->mutable_context()->set_revision(42);
  status.mutable_input()->mutable_command()->set_type(
      commands::SessionCommand::GET_STATUS);
  ASSERT_TRUE(handler.EvalCommand(&status));
  document.set_preceding_text("あ");
  ASSERT_TRUE(key(false).empty());
  EXPECT_EQ(feedback.Decide("あ", "japanese_only", "亜").accepted_count, 1);
  ASSERT_EQ(key(true), "あ");
  // Without fresh surrounding data the key still works, but is not a grant.
  document.clear_linux_session_feedback_eligible();
  document.clear_preceding_text();
  document.clear_following_text();
  ASSERT_TRUE(key(false).empty());
  EXPECT_FALSE(feedback.CanUseSessionMemory());
  EXPECT_TRUE(feedback.ListEntries().empty());
  EXPECT_EQ(key(true), "あ");
  document.set_preceding_text("あああ");
  document.set_following_text("");
  document.set_linux_session_feedback_eligible(true);
  ASSERT_TRUE(key(false).empty());
  EXPECT_TRUE(feedback.CanUseSessionMemory());
  EXPECT_TRUE(feedback.ListEntries().empty());
}

TEST_F(SessionHandlerTest, ProfileFeedbackClearInvalidatesAllReaders) {
  absl::SetFlag(&FLAGS_create_session_min_interval, 0);
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_linux_profile_feedback(true);
  cfg.set_use_live_conversion(false);
  cfg.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(cfg));
  SessionHandler handler(CreateMockDataEngine());
  KeyMapManagerAccessorTestPeer peer(handler);
  uint64_t ids[2] = {};
  for (auto& id : ids) {
    ASSERT_TRUE(CreateSession(handler, &id));
    commands::Command key;
    auto& input = *key.mutable_input();
    input.set_id(id);
    input.set_type(commands::Input::SEND_KEY);
    input.mutable_context()->set_revision(42);
    input.mutable_context()->set_linux_session_feedback_eligible(true);
    input.mutable_key()->set_key_code('a');
    ASSERT_TRUE(handler.EvalCommand(&key));
    auto& store = session::SessionHistoryTestPeer::Feedback(
        **peer.session_map_()->MutableLookup(id));
    ASSERT_TRUE(store.UsingProfile());
    ASSERT_TRUE(store.RecordAccepted("はし", "empty", "橋"));
  }
  for (auto type : {commands::Input::CLEAR_ZENZ_SESSION_OBSERVATIONS,
                    commands::Input::CLEAR_ZENZ_SESSION_FEEDBACK,
                    commands::Input::CLEAR_LINUX_PROFILE_FEEDBACK}) {
    commands::Command clear;
    clear.mutable_input()->set_type(type);
    ASSERT_TRUE(handler.EvalCommand(&clear));
    const bool erase = type == commands::Input::CLEAR_LINUX_PROFILE_FEEDBACK;
    EXPECT_EQ(clear.output().linux_profile_feedback_cleared(), erase);
    EXPECT_EQ(clear.output().error_code(), commands::Output::SESSION_SUCCESS);
    for (auto id : ids) {
      auto& store = session::SessionHistoryTestPeer::Feedback(
          **peer.session_map_()->MutableLookup(id));
      EXPECT_EQ(store.CanUseSessionMemory(), !erase);
      EXPECT_EQ(store.Decide("はし", "", "橋").accepted_count, erase ? 0 : 2);
    }
  }
}

TEST_F(SessionHandlerTest, SavedObservationEraseRetiresReadersAndRetainsBlocks) {
  absl::SetFlag(&FLAGS_create_session_min_interval, 0);
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_linux_session_feedback(false);
  cfg.set_use_linux_profile_feedback(true);
  cfg.set_use_live_conversion(false);
  cfg.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(cfg));
  SessionHandler handler(CreateMockDataEngine());
  KeyMapManagerAccessorTestPeer peer(handler);
  auto inspect = [&](int used, int blocked) {
    commands::Command cmd;
    cmd.mutable_input()->set_type(
        commands::Input::GET_LINUX_PROFILE_FEEDBACK_STATUS);
    ASSERT_TRUE(handler.EvalCommand(&cmd));
    ASSERT_EQ(cmd.output().error_code(), commands::Output::SESSION_SUCCESS);
    const auto& status = cmd.output().linux_profile_feedback_status();
    EXPECT_EQ(status.used(), used);
    EXPECT_EQ(status.capacity(), 128);
    EXPECT_EQ(status.manual_blocks(), blocked);
    EXPECT_FALSE(cmd.output().has_config());
    EXPECT_FALSE(cmd.output().has_result());
  };
  inspect(0, 0);
  uint64_t ids[2] = {};
  for (auto& id : ids) {
    ASSERT_TRUE(CreateSession(handler, &id));
    commands::Command key;
    auto& input = *key.mutable_input();
    input.set_id(id);
    input.set_type(commands::Input::SEND_KEY);
    input.mutable_context()->set_revision(42);
    input.mutable_context()->set_linux_session_feedback_eligible(true);
    input.mutable_key()->set_key_code('a');
    ASSERT_TRUE(handler.EvalCommand(&key));
    auto& store = session::SessionHistoryTestPeer::Feedback(
        **peer.session_map_()->MutableLookup(id));
    ASSERT_TRUE(store.UsingProfile());
    ASSERT_TRUE(store.RecordAccepted("はし", "empty", "橋"));
    ASSERT_TRUE(store.RecordManualBlock("はし", "empty", "端"));
  }
  inspect(2, 1);
  commands::Command cmd;
  cmd.mutable_input()->set_type(commands::Input::CLEAR_LINUX_PROFILE_OBSERVATIONS);
  ASSERT_TRUE(handler.EvalCommand(&cmd));
  EXPECT_TRUE(cmd.output().linux_profile_observations_cleared());
  EXPECT_FALSE(cmd.output().has_linux_profile_feedback_cleared());
  inspect(1, 1);
  for (auto id : ids) {
    const auto& store = session::SessionHistoryTestPeer::Feedback(
        **peer.session_map_()->MutableLookup(id));
    EXPECT_FALSE(store.UsingProfile());
    EXPECT_FALSE(store.CanUseSessionMemory());
  }
  cmd.Clear();
  cmd.mutable_input()->set_type(commands::Input::CLEAR_LINUX_PROFILE_FEEDBACK);
  ASSERT_TRUE(handler.EvalCommand(&cmd));
  inspect(0, 0);
}

TEST_F(SessionHandlerTest, TemporaryFeedbackEraseIsIsolatedAcrossAllSessions) {
  absl::SetFlag(&FLAGS_create_session_min_interval, 0);
  auto cfg = config::ConfigHandler::GetCopiedConfig();
  cfg.set_use_linux_session_feedback(true);
  cfg.set_use_nagamochi_history(true);
  cfg.set_use_live_conversion(false);
  cfg.set_use_auto_conversion(false);
  cfg.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(cfg));
  const auto before = config::ConfigHandler::GetSharedConfig();

  for (const auto type : {commands::Input::CLEAR_ZENZ_SESSION_OBSERVATIONS,
                          commands::Input::CLEAR_ZENZ_SESSION_FEEDBACK,
                          commands::Input::CLEAR_NAGAMOCHI_HISTORY,
                          commands::Input::CLEAR_USER_HISTORY,
                          commands::Input::CLEAR_USER_PREDICTION}) {
    SCOPED_TRACE(static_cast<int>(type));
    SessionHandler handler(CreateMockDataEngine());
    KeyMapManagerAccessorTestPeer peer(handler);
    uint64_t ids[2] = {};
    for (auto& id : ids) {
      ASSERT_TRUE(CreateSession(handler, &id));
      commands::Command key;
      key.mutable_input()->set_id(id);
      key.mutable_input()->set_type(commands::Input::SEND_KEY);
      key.mutable_input()->mutable_context()->set_revision(42);
      key.mutable_input()->mutable_context()->set_linux_session_feedback_eligible(true);
      key.mutable_input()->mutable_key()->set_key_code('a');
      ASSERT_TRUE(handler.EvalCommand(&key));
      auto* slot = peer.session_map_()->MutableLookup(id);
      ASSERT_NE(slot, nullptr);
      ASSERT_NE(slot->get(), nullptr);
      auto& feedback = session::SessionHistoryTestPeer::Feedback(**slot);
      EXPECT_TRUE(feedback.ListEntries().empty());
      ASSERT_TRUE(feedback.RecordAccepted("はし", "empty", "橋"));
      ASSERT_TRUE(feedback.RecordManualBlock("はし", "empty", "端"));
      auto& history = session::SessionHistoryTestPeer::History(**slot);
      ASSERT_NE(history.Record("前の確定"), 0);
    }
    ASSERT_NE(ids[0], ids[1]);
    commands::Command clear;
    clear.mutable_input()->set_type(type);
    ASSERT_TRUE(handler.EvalCommand(&clear));
    EXPECT_EQ(clear.output().error_code(), commands::Output::SESSION_SUCCESS);
    const bool feedback_only = type == commands::Input::CLEAR_ZENZ_SESSION_FEEDBACK;
    EXPECT_EQ(clear.output().zenz_session_feedback_cleared(), feedback_only);
    const bool selective =
        type == commands::Input::CLEAR_ZENZ_SESSION_OBSERVATIONS;
    EXPECT_EQ(clear.output().zenz_session_observations_cleared(), selective);
    if (feedback_only || selective) {
      EXPECT_TRUE(clear.output().has_error_code());
    }
    EXPECT_EQ(config::ConfigHandler::GetSharedConfig(), before);
    for (const auto id : ids) {
      auto* slot = peer.session_map_()->MutableLookup(id);
      ASSERT_NE(slot, nullptr);
      ASSERT_NE(slot->get(), nullptr);
      const auto& feedback = session::SessionHistoryTestPeer::Feedback(**slot);
      const bool kept = type == commands::Input::CLEAR_NAGAMOCHI_HISTORY;
      EXPECT_EQ(feedback.ListEntries().size(), kept ? 2u : selective ? 1u : 0u);
      EXPECT_EQ(feedback.IsManuallyBlocked("はし", "empty", "端"),
                kept || selective);
      EXPECT_EQ(session::SessionHistoryTestPeer::History(**slot).empty(),
                !feedback_only && !selective);
    }
  }
}
#endif

TEST_F(SessionHandlerTest, ClearHistoryTest) {
  SessionHandler handler(CreateMockDataEngine());

  uint64_t session_id = 0;
  EXPECT_TRUE(CreateSession(handler, &session_id));

  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::CLEAR_USER_HISTORY);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().id(), session_id);
  }

  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::CLEAR_USER_PREDICTION);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().id(), session_id);
  }

  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::CLEAR_UNUSED_USER_PREDICTION);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().id(), session_id);
  }
}

TEST_F(SessionHandlerTest, ElapsedTimeTest) {
  SessionHandler handler(CreateMockDataEngine());

  uint64_t id = 0;

  ClockMock clock(absl::FromUnixSeconds(1000));
  Clock::SetClockForUnitTest(&clock);
  EXPECT_TRUE(CreateSession(handler, &id));
  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(SessionHandlerTest, LexiconReportRequiresExplicitConfigRequest) {
  SessionHandler handler(CreateMockDataEngine());
  commands::Command plain;
  plain.mutable_input()->set_type(commands::Input::GET_CONFIG);
  ASSERT_TRUE(handler.EvalCommand(&plain));
  EXPECT_FALSE(plain.output().has_local_lexicon_report());
  commands::Command query;
  query.mutable_input()->set_type(commands::Input::GET_CONFIG);
  query.mutable_input()->set_request_local_lexicon_report(true);
  ASSERT_TRUE(handler.EvalCommand(&query));
  ASSERT_TRUE(query.output().has_local_lexicon_report());
  EXPECT_EQ(plain.output().config().SerializeAsString(),
            query.output().config().SerializeAsString());
}

TEST_F(SessionHandlerTest, CompareAndSetConfigRoundTrip) {
  SessionHandler handler(CreateMockDataEngine());
  commands::Command read;
  read.mutable_input()->set_type(commands::Input::GET_CONFIG);
  ASSERT_TRUE(handler.EvalCommand(&read));
  ASSERT_TRUE(read.output().has_config());
  const config::Config initial = read.output().config();
  config::Config pending = initial;
  pending.set_use_emoji_conversion(!initial.use_emoji_conversion());
  const auto save = [&](const config::Config& expected,
                        const config::Config& requested) {
    commands::Command command;
    auto* input = command.mutable_input();
    input->set_type(commands::Input::COMPARE_AND_SET_CONFIG);
    *input->mutable_expected_config() = expected;
    *input->mutable_config() = requested;
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().error_code(), commands::Output::SESSION_SUCCESS);
    return command.output();
  };
  const auto first = save(initial, pending);
  ASSERT_EQ(first.config_update_result(), commands::Output::CONFIG_UPDATE_SUCCESS);
  ASSERT_TRUE(first.has_config());
  EXPECT_EQ(first.config().SerializeAsString(),
            config::ConfigHandler::GetCopiedConfig().SerializeAsString());
  const auto stale = save(initial, initial);
  EXPECT_EQ(stale.config_update_result(), commands::Output::CONFIG_UPDATE_CONFLICT);
  EXPECT_FALSE(stale.has_config());
  const auto second = save(first.config(), initial);
  ASSERT_EQ(second.config_update_result(), commands::Output::CONFIG_UPDATE_SUCCESS);
  ASSERT_TRUE(second.has_config());
  EXPECT_EQ(second.config().use_emoji_conversion(), initial.use_emoji_conversion());
  EXPECT_EQ(second.config().SerializeAsString(),
            config::ConfigHandler::GetCopiedConfig().SerializeAsString());

  commands::Command malformed;
  malformed.mutable_input()->set_type(commands::Input::COMPARE_AND_SET_CONFIG);
  *malformed.mutable_input()->mutable_config() = pending;
  EXPECT_TRUE(handler.EvalCommand(&malformed));
  EXPECT_EQ(malformed.output().error_code(), commands::Output::SESSION_FAILURE);
  EXPECT_EQ(config::ConfigHandler::GetCopiedConfig().SerializeAsString(),
            second.config().SerializeAsString());
}

TEST_F(SessionHandlerTest, LegacyConfigFailurePreservesRuntimeAndSession) {
  using config::ConfigHandler;
  const std::string filename = ConfigHandler::GetConfigFileNameForTesting();
  struct RestoreFilename {
    std::string filename;
    ~RestoreFilename() { ConfigHandler::SetConfigFileNameForTesting(filename); }
  } restore{filename};
  // ConfigFileStream explicitly rejects writes to system:// resources.
  ConfigHandler::SetConfigFileNameForTesting(
      "system://mozkey_config_save_failure_test.db");
  SessionHandler handler(CreateMockDataEngine());
  commands::Command save;
  save.mutable_input()->set_type(commands::Input::SET_CONFIG);
  auto* requested = save.mutable_input()->mutable_config();
  *requested = ConfigHandler::GetCopiedConfig();
  requested->set_incognito_mode(false);
  requested->set_use_emoji_conversion(!requested->use_emoji_conversion());
  ASSERT_TRUE(handler.EvalCommand(&save));
  EXPECT_EQ(save.output().error_code(), commands::Output::SESSION_SUCCESS);
  ASSERT_TRUE(save.output().has_config_update_result());
  EXPECT_EQ(save.output().config_update_result(),
            commands::Output::CONFIG_UPDATE_FAILED);
  EXPECT_EQ(save.output().config().use_emoji_conversion(),
            requested->use_emoji_conversion());
  EXPECT_FALSE(ConfigHandler::GetCopiedConfig().incognito_mode());

  // Exercise the same helper used after SEND_KEY and SEND_COMMAND with a
  // synthetic mode-change output; the consumed key must not become a failure.
  commands::Command mode;
  mode.mutable_input()->set_type(commands::Input::SEND_KEY);
  mode.mutable_output()->set_consumed(true);
  *mode.mutable_output()->mutable_config() = ConfigHandler::GetCopiedConfig();
  mode.mutable_output()->mutable_config()->set_incognito_mode(true);
  KeyMapManagerAccessorTestPeer peer(handler);
  peer.MaybeUpdateConfig(&mode);
  EXPECT_TRUE(mode.output().consumed());
  EXPECT_EQ(mode.output().error_code(), commands::Output::SESSION_SUCCESS);
  ASSERT_TRUE(mode.output().has_config_update_result());
  EXPECT_EQ(mode.output().config_update_result(),
            commands::Output::CONFIG_UPDATE_FAILED);
  EXPECT_TRUE(ConfigHandler::GetCopiedConfig().incognito_mode());
  EXPECT_TRUE(mode.output().config().incognito_mode());
}

class ConfigApplyingMockEngine : public MockEngine {
 public:
  MOCK_METHOD(void, ApplyConfig,
              (const config::Config&, const config::Config&), (override));
};

TEST_F(SessionHandlerTest, ConfigSaveDoesNotReloadUserData) {
  auto engine = std::make_unique<ConfigApplyingMockEngine>();
  auto* engine_ptr = engine.get();
  EXPECT_CALL(*engine_ptr, Reload()).Times(0);
  EXPECT_CALL(*engine_ptr, ReloadAndWait()).Times(0);
  EXPECT_CALL(*engine_ptr, ApplyConfig(::testing::_, ::testing::_)).Times(2);
  SessionHandler handler(std::move(engine));
  const auto save = [&](commands::Input::CommandType type,
                        const config::Config& expected,
                        const config::Config& requested) {
    commands::Command command;
    auto* input = command.mutable_input();
    input->set_type(type);
    *input->mutable_config() = requested;
    if (type == commands::Input::COMPARE_AND_SET_CONFIG) {
      *input->mutable_expected_config() = expected;
    }
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().error_code(), commands::Output::SESSION_SUCCESS);
    return command.output();
  };
  const config::Config initial = config::ConfigHandler::GetCopiedConfig();
  config::Config changed = initial;
  changed.set_use_emoji_conversion(!initial.use_emoji_conversion());
  const auto first = save(commands::Input::COMPARE_AND_SET_CONFIG, initial,
                          changed);
  ASSERT_EQ(first.config_update_result(),
            commands::Output::CONFIG_UPDATE_SUCCESS);
  const auto unchanged = save(commands::Input::COMPARE_AND_SET_CONFIG,
                              first.config(), first.config());
  EXPECT_EQ(unchanged.config_update_result(),
            commands::Output::CONFIG_UPDATE_SUCCESS);
  const auto stale = save(commands::Input::COMPARE_AND_SET_CONFIG, initial,
                          initial);
  EXPECT_EQ(stale.config_update_result(),
            commands::Output::CONFIG_UPDATE_CONFLICT);
  commands::Command get;
  get.mutable_input()->set_type(commands::Input::GET_CONFIG);
  ASSERT_TRUE(handler.EvalCommand(&get));
  EXPECT_EQ(get.output().config().SerializeAsString(),
            first.config().SerializeAsString());

  // The legacy accessor still applies settings, without reloading user data.
  save(commands::Input::SET_CONFIG, first.config(), initial);
  EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(engine_ptr));
  EXPECT_CALL(*engine_ptr, ApplyConfig(::testing::_, ::testing::_)).Times(0);
  EXPECT_CALL(*engine_ptr, Reload()).WillOnce(Return(true));
  EXPECT_CALL(*engine_ptr, ReloadAndWait()).WillOnce(Return(true));
  commands::Command reload;
  reload.mutable_input()->set_type(commands::Input::RELOAD);
  EXPECT_TRUE(handler.EvalCommand(&reload));
  commands::Command reload_wait;
  reload_wait.mutable_input()->set_type(commands::Input::RELOAD_AND_WAIT);
  EXPECT_TRUE(handler.EvalCommand(&reload_wait));
}

TEST_F(SessionHandlerTest, ConfigTest) {
  config::Config config = config::ConfigHandler::GetCopiedConfig();
  SessionHandler handler(CreateMockDataEngine());

  {
    // Set KOTOERI keymap
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_type(commands::Input::SET_CONFIG);
    config.set_session_keymap(config::Config::KOTOERI);
    *input->mutable_config() = config;
    EXPECT_TRUE(handler.EvalCommand(&command));
    config = config::ConfigHandler::GetCopiedConfig();
    EXPECT_EQ(command.output().config().session_keymap(),
              config::Config::KOTOERI);
  }

  uint64_t session_id = 0;
  EXPECT_TRUE(CreateSession(handler, &session_id));
  {
    // Move to PRECOMPOSITION mode.
    // On Windows, its initial mode is DIRECT.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::ON);
    EXPECT_TRUE(handler.EvalCommand(&command));
  }
  {
    // KOTOERI doesn't assign anything to ctrl+shift+space (precomposition) so
    // SEND_KEY shouldn't consume it.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::SPACE);
    input->mutable_key()->add_modifier_keys(commands::KeyEvent::SHIFT);
    input->mutable_key()->add_modifier_keys(commands::KeyEvent::CTRL);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_FALSE(command.output().consumed());
  }
  {
    // Set ATOK keymap
    // The existing Session should apply it immediately.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SET_CONFIG);
    config.set_session_keymap(config::Config::ATOK);
    *input->mutable_config() = config;
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().id(), command.input().id());
    config = config::ConfigHandler::GetCopiedConfig();
    EXPECT_EQ(command.output().config().session_keymap(), config::Config::ATOK);
  }
  {
    // ATOK assigns a function to ctrl+f7 (precomposition) (KOTOERI doesn't) so
    // TEST_SEND_KEY should consume it.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::F7);
    input->mutable_key()->add_modifier_keys(commands::KeyEvent::CTRL);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().launch_tool_mode(),
              commands::Output::WORD_REGISTER_DIALOG);
  }
}

TEST_F(SessionHandlerTest, UpdateComposition) {
  config::Config config = config::ConfigHandler::GetCopiedConfig();
  config::ConfigHandler::SetConfig(config);
  SessionHandler handler(CreateMockDataEngine());

  uint64_t session_id = 0;
  EXPECT_TRUE(CreateSession(handler, &session_id));
  {
    // Move to PRECOMPOSITION mode.
    // On Windows, its initial mode is DIRECT.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::ON);
    EXPECT_TRUE(handler.EvalCommand(&command));
  }
  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_COMMAND);
    input->mutable_command()->set_type(
        commands::SessionCommand::UPDATE_COMPOSITION);
    commands::SessionCommand::CompositionEvent* composition_event =
        input->mutable_command()->add_composition_events();
    composition_event->set_composition_string("かん字");
    composition_event->set_probability(1.0);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_TRUE(command.output().consumed());
    EXPECT_EQ(command.output().preedit().segment(0).value(), "かん字");
  }
}

TEST_F(SessionHandlerTest, SuppressLiveConversionIsSessionLocal) {
  absl::SetFlag(&FLAGS_create_session_min_interval, 0);
  config::Config config = config::ConfigHandler::GetCopiedConfig();
  config.set_use_auto_conversion(false);
  config.set_use_live_conversion(true);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(config));
  SessionHandler handler(CreateMockDataEngine());

  commands::Command create;
  create.mutable_input()->set_type(commands::Input::CREATE_SESSION);
  create.mutable_input()->mutable_capability()->set_suppress_live_conversion(
      true);
  ASSERT_TRUE(handler.EvalCommand(&create));
  ASSERT_EQ(create.output().error_code(), commands::Output::SESSION_SUCCESS);
  const uint64_t suppressed_id = create.output().id();
  uint64_t normal_id = 0;
  ASSERT_TRUE(CreateSession(handler, &normal_id));
  ASSERT_NE(suppressed_id, normal_id);

  KeyMapManagerAccessorTestPeer peer(handler);
  auto* suppressed = peer.session_map_()->MutableLookup(suppressed_id);
  auto* normal = peer.session_map_()->MutableLookup(normal_id);
  ASSERT_NE(suppressed, nullptr);
  ASSERT_NE(normal, nullptr);
  ASSERT_NE(suppressed->get(), nullptr);
  ASSERT_NE(normal->get(), nullptr);
  EXPECT_FALSE((*suppressed)->context().GetConfig().use_live_conversion());
  EXPECT_TRUE((*normal)->context().GetConfig().use_live_conversion());

  // A per-key capability update must not erase the creation-time policy.
  commands::Command key;
  key.mutable_input()->set_id(suppressed_id);
  key.mutable_input()->set_type(commands::Input::SEND_KEY);
  key.mutable_input()->mutable_key()->set_special_key(commands::KeyEvent::ON);
  key.mutable_input()->mutable_capability()->set_text_deletion(
      commands::Capability::DELETE_PRECEDING_TEXT);
  ASSERT_TRUE(handler.EvalCommand(&key));

  // Reapply the global configuration through the real handler path.
  for (const bool enabled : {false, true}) {
    config.set_use_live_conversion(enabled);
    commands::Command update;
    update.mutable_input()->set_type(commands::Input::SET_CONFIG);
    *update.mutable_input()->mutable_config() = config;
    ASSERT_TRUE(handler.EvalCommand(&update));
    EXPECT_EQ(update.output().config().use_live_conversion(), enabled);
    EXPECT_EQ(config::ConfigHandler::GetCopiedConfig().use_live_conversion(),
              enabled);
    EXPECT_FALSE((*suppressed)->context().GetConfig().use_live_conversion());
    EXPECT_EQ((*normal)->context().GetConfig().use_live_conversion(), enabled);
  }
}

// Exercise the complete configuration lifecycle against an already-created
// Session.  The fixture isolates ConfigHandler storage in a temporary profile.
// Changing CUSTOM table content (without changing SessionKeymap::CUSTOM) must
// replace the manager owned by that same Session, including after RELOAD.
TEST_F(SessionHandlerTest, CustomLiveConversionTableUpdatesExistingSession) {
  SessionHandler handler(CreateMockDataEngine());
  uint64_t session_id = 0;
  ASSERT_TRUE(CreateSession(handler, &session_id));

  KeyMapManagerAccessorTestPeer peer(handler);
  auto* existing_session = peer.session_map_()->MutableLookup(session_id);
  ASSERT_NE(existing_session, nullptr);
  ASSERT_NE(existing_session->get(), nullptr);
  const session::Session* const original_session = existing_session->get();

  const auto make_custom_config = [](const std::string& live_action) {
    config::Config config = config::ConfigHandler::GetCopiedConfig();
    config.set_session_keymap(config::Config::CUSTOM);
    config.set_use_live_conversion(true);
    config.set_custom_keymap_table(
        "status\tkey\tcommand\n"
        "Conversion\tSpace\tConvertNext\n"
        "LiveConversion\tSpace\t" + live_action + "\n"
        "ZenzConversion\tSpace\tRevertZenzToMozc\n");
    return config;
  };

  const auto send_config = [&](const config::Config& config) {
    commands::Command command;
    command.mutable_input()->set_type(commands::Input::SET_CONFIG);
    *command.mutable_input()->mutable_config() = config;
    ASSERT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().error_code(),
              commands::Output::SESSION_SUCCESS);
  };

  commands::KeyEvent space;
  space.set_special_key(commands::KeyEvent::SPACE);
  const auto verify_existing_session = [&](const std::string& live_action) {
    auto* slot = peer.session_map_()->MutableLookup(session_id);
    ASSERT_NE(slot, nullptr);
    ASSERT_NE(slot->get(), nullptr);
    EXPECT_EQ(slot->get(), original_session);

    const keymap::KeyMapManager& active =
        (*slot)->context().GetKeyMapManager();
    EXPECT_EQ(&active, peer.key_map_manager_().get());
    EXPECT_EQ((*slot)->context().GetConfig().session_keymap(),
              config::Config::CUSTOM);

    keymap::CommandSequence sequence;
    ASSERT_TRUE(active.GetCommandSequenceConversion(space, &sequence));
    EXPECT_EQ(sequence, (keymap::CommandSequence{"ConvertNext"}));
    ASSERT_TRUE(active.GetCommandSequenceLiveConversion(space, &sequence));
    EXPECT_EQ(sequence, (keymap::CommandSequence{live_action}));
    bool specialized_override = false;
    ASSERT_TRUE(active.GetCommandSequenceZenzLiveConversion(
        space, &sequence, &specialized_override));
    EXPECT_TRUE(specialized_override);
    EXPECT_EQ(sequence, (keymap::CommandSequence{"RevertZenzToMozc"}));
  };

  // GUI-equivalent IPC SET_CONFIG of the first CUSTOM table.
  send_config(make_custom_config("Commit"));
  const std::shared_ptr<keymap::KeyMapManager> first_manager =
      peer.key_map_manager_();
  verify_existing_session("Commit");

  // Changing only the table must rebuild the manager and update the existing
  // Session; do not rely on the enum changing from CUSTOM to another keymap.
  send_config(make_custom_config("Cancel"));
  const std::shared_ptr<keymap::KeyMapManager> second_manager =
      peer.key_map_manager_();
  EXPECT_NE(first_manager.get(), second_manager.get());
  verify_existing_session("Cancel");

  // Re-sending exactly the current config should not rebuild the manager.
  send_config(config::ConfigHandler::GetCopiedConfig());
  EXPECT_EQ(peer.key_map_manager_().get(), second_manager.get());
  verify_existing_session("Cancel");

  // A config change made outside of this handler must be seen on RELOAD and
  // propagated to the same Session, without creating a new Session object.
  config::ConfigHandler::SetConfig(make_custom_config("Commit"));
  commands::Command reload;
  reload.mutable_input()->set_type(commands::Input::RELOAD);
  ASSERT_TRUE(handler.EvalCommand(&reload));
  EXPECT_EQ(reload.output().error_code(),
            commands::Output::SESSION_SUCCESS);
  EXPECT_NE(peer.key_map_manager_().get(), second_manager.get());
  verify_existing_session("Commit");
}

TEST_F(SessionHandlerTest, KeyMapTest) {
  const keymap::KeyMapManager* msime_keymap;

  SessionHandler handler(CreateMockDataEngine());

  uint64_t session_id = 0;
  EXPECT_TRUE(CreateSession(handler, &session_id));

  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SET_CONFIG);
    input->mutable_config()->set_session_keymap(config::Config::MSIME);
    EXPECT_TRUE(handler.EvalCommand(&command));
    msime_keymap =
        KeyMapManagerAccessorTestPeer(handler).key_map_manager_().get();
  }
  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SET_CONFIG);
    input->mutable_config()->set_session_keymap(config::Config::KOTOERI);
    EXPECT_TRUE(handler.EvalCommand(&command));
    // As different keymap is set, the handler's keymap manager should be
    // updated.
    EXPECT_NE(KeyMapManagerAccessorTestPeer(handler).key_map_manager_().get(),
              msime_keymap);
  }
}

TEST_F(SessionHandlerTest, VerifySyncIsCalledTest) {
  // Tests if sync is called for the following input commands.
  commands::Input::CommandType command_types[] = {
      commands::Input::DELETE_SESSION,
      commands::Input::CLEANUP,
  };
  for (size_t i = 0; i < std::size(command_types); ++i) {
    auto engine = std::make_unique<MockEngine>();
    EXPECT_CALL(*engine, Sync()).WillOnce(Return(true));

    // Set up a session handler and a input command.
    SessionHandler handler(std::move(engine));
    commands::Command command;
    command.mutable_input()->set_id(0);
    command.mutable_input()->set_type(command_types[i]);

    handler.EvalCommand(&command);
  }
}

TEST_F(SessionHandlerTest, SyncDataTest) {
  auto engine = std::make_unique<MockEngine>();
  EXPECT_CALL(*engine, Sync()).WillOnce(Return(true));
  EXPECT_CALL(*engine, Wait()).WillOnce(Return(true));

  // Set up a session handler and a input command.
  SessionHandler handler(std::move(engine));
  commands::Command command;
  command.mutable_input()->set_id(0);
  command.mutable_input()->set_type(commands::Input::SYNC_DATA);

  handler.EvalCommand(&command);
}

// Tests the interaction with DataLoader for successful Engine reload event.
TEST_F(SessionHandlerTest, EngineReloadSuccessfulScenarioTest) {
  handler_->SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, mock_request_),
            EngineReloadResponse::ACCEPTED);

  // A new engine should be built on create session event because the session
  // handler currently holds no session.
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::CREATE_SESSION);
  handler_->EvalCommand(&command);
  EXPECT_EQ(command.output().error_code(), commands::Output::SESSION_SUCCESS);
  EXPECT_TRUE(command.output().has_engine_reload_response());
  EXPECT_EQ(command.output().engine_reload_response().status(),
            EngineReloadResponse::RELOADED);
  EXPECT_NE(command.output().id(), 0);

  // When the engine is created first, we wait until the engine gets ready.
  EXPECT_EQ(handler_->GetDataVersion(), mock_version_);

  // New session is created, but Build is not called as the id is the same.
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, mock_request_),
            EngineReloadResponse::ACCEPTED);

  uint64_t id = 0;
  ASSERT_TRUE(DeleteSession(*handler_, id));
  ASSERT_TRUE(CreateSession(*handler_, &id));
  EXPECT_EQ(handler_->GetDataVersion(), mock_version_);
}

// Tests situations to handle multiple new requests.
TEST_F(SessionHandlerTest, EngineUpdateSuccessfulScenarioTest) {
  handler_->SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  // engine_id = 1
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, mock_request_),
            EngineReloadResponse::ACCEPTED);

  // build request is called one per new engine reload request.
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(*handler_, &id));
  EXPECT_EQ(handler_->GetDataVersion(), mock_version_);

  // engine_id = 2
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, oss_request_),
            EngineReloadResponse::ACCEPTED);

  ASSERT_TRUE(DeleteSession(*handler_, id));
  ASSERT_TRUE(CreateSession(*handler_, &id));
  EXPECT_EQ(handler_->GetDataVersion(), oss_version_);
}

// Tests the interaction with DataLoader in the situation where requested data
// is broken.
TEST_F(SessionHandlerTest, EngineReloadInvalidDataTest) {
  handler_->SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  const absl::string_view initial_version = handler_->GetDataVersion();

  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, invalid_path_request_),
            EngineReloadResponse::ACCEPTED);

  // Build() is called, but it returns invalid data, so new data is not used.
  EXPECT_EQ(handler_->GetDataVersion(), initial_version);

  // CreateSession does not contain engine_reload_response.
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::CREATE_SESSION);
  handler_->EvalCommand(&command);
  EXPECT_EQ(command.output().error_code(), commands::Output::SESSION_SUCCESS);
  EXPECT_FALSE(command.output().has_engine_reload_response());
  EXPECT_NE(command.output().id(), 0);

  EXPECT_EQ(handler_->GetDataVersion(), initial_version);

  // Sends the same request again, but the request is already marked as
  // unregistered.
  uint64_t id = 0;
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, invalid_path_request_),
            EngineReloadResponse::ACCEPTED);
  ASSERT_TRUE(DeleteSession(*handler_, id));
  ASSERT_TRUE(CreateSession(*handler_, &id));
  EXPECT_EQ(handler_->GetDataVersion(), initial_version);
}

// Tests the rollback scenario
TEST_F(SessionHandlerTest, EngineRollbackDataTest) {
  handler_->SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  // Sends multiple requests three times.
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, mock_request_),
            EngineReloadResponse::ACCEPTED);
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, invalid_path_request_),
            EngineReloadResponse::ACCEPTED);
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, invalid_data_request_),
            EngineReloadResponse::ACCEPTED);

  for (int i = 0; i < 3; ++i) {
    // Engine of 3, and 2 are unregistered.
    // The second best id (2, and 1) are used.
    uint64_t id = 0;
    ASSERT_TRUE(CreateSession(*handler_, &id));
    ASSERT_TRUE(DeleteSession(*handler_, id));
  }

  // Finally rollback to the new engine with the first request.
  EXPECT_EQ(handler_->GetDataVersion(), mock_version_);
}

// Tests the interaction with DataLoader in the situation where
// sessions exist in create session event.
TEST_F(SessionHandlerTest, EngineReloadSessionExistsTest) {
  handler_->SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  const absl::string_view initial_version = handler_->engine().GetDataVersion();

  const EngineInterface* old_engine_ptr = &(handler_->engine());

  // As a session is created before data is loaded, engine is not reloaded yet.
  uint64_t id1 = 0;
  ASSERT_TRUE(CreateSession(*handler_, &id1));
  EXPECT_EQ(handler_->GetDataVersion(), initial_version);
  EXPECT_EQ(&handler_->engine(), old_engine_ptr);

  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, mock_request_),
            EngineReloadResponse::ACCEPTED);

  // Another session is created. Since the handler already holds one session
  // (id1), new data manager is not used.
  uint64_t id2 = 0;
  ASSERT_TRUE(CreateSession(*handler_, &id2));
  EXPECT_EQ(&handler_->engine(), old_engine_ptr);
  EXPECT_EQ(handler_->GetDataVersion(), initial_version);
  EXPECT_NE(handler_->GetDataVersion(), mock_version_);

  // All the sessions were deleted.
  ASSERT_TRUE(DeleteSession(*handler_, id1));
  ASSERT_TRUE(DeleteSession(*handler_, id2));

  // A new session is created. Since the handler holds no session, engine
  // reloads the new data manager.
  uint64_t id3 = 0;
  ASSERT_TRUE(CreateSession(*handler_, &id3));
  // New data is reloaded, but the engine is the same object.
  EXPECT_EQ(&handler_->engine(), old_engine_ptr);
  EXPECT_EQ(handler_->GetDataVersion(), mock_version_);
}

TEST_F(SessionHandlerTest, GetServerVersionTest) {
  auto engine = std::make_unique<MockEngine>();
  EXPECT_CALL(*engine, GetDataVersion())
      .WillRepeatedly(Return("24.20240101.01"));

  SessionHandler handler(std::move(engine));
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::GET_SERVER_VERSION);
  handler.EvalCommand(&command);
  EXPECT_EQ(command.output().server_version().data_version(), "24.20240101.01");
}

TEST_F(SessionHandlerTest, ReloadFromMinimalEngine) {
  std::unique_ptr<Engine> engine = Engine::CreateEngine();

  auto data_manager = std::make_unique<testing::MockDataManager>();
  absl::string_view data_version = "ReloadFromMinimalEngine";
  EXPECT_CALL(*data_manager, GetDataVersion())
      .WillRepeatedly(Return(data_version));

  SessionHandler handler(std::move(engine));
  handler.SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  EXPECT_NE(handler.GetDataVersion(), mock_version_);

  ASSERT_EQ(SendMockEngineReloadRequest(handler, mock_request_),
            EngineReloadResponse::ACCEPTED);

  // CreateSession updates the Engine including the Predictor.
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));
  EXPECT_EQ(handler.GetDataVersion(), mock_version_);
}

namespace {
class ReloadMockEngine : public MockEngine {
 public:
  MOCK_METHOD(bool, SendEngineReloadRequest,
              (const EngineReloadRequest& request), (override));
  MOCK_METHOD(bool, SendSupplementalModelReloadRequest,
              (const EngineReloadRequest& request), (override));
};
}  // namespace

TEST_F(SessionHandlerTest, EngineReloadDefaultPlatformBehavior) {
  auto engine = std::make_unique<::testing::StrictMock<ReloadMockEngine>>();
  constexpr bool kAllowsReloadByDefault = port::IsAndroid() || port::IsIos();
  if constexpr (kAllowsReloadByDefault) {
    EXPECT_CALL(*engine, SendEngineReloadRequest(::testing::Property(
                             &EngineReloadRequest::file_path,
                             mock_request_.file_path())))
        .WillOnce(Return(true));
    EXPECT_CALL(*engine, SendSupplementalModelReloadRequest(::testing::Property(
                             &EngineReloadRequest::file_path,
                             mock_request_.file_path())))
        .WillOnce(Return(true));
  } else {
    EXPECT_CALL(*engine, SendEngineReloadRequest).Times(0);
    EXPECT_CALL(*engine, SendSupplementalModelReloadRequest).Times(0);
  }

  SessionHandler handler(std::move(engine));
  EXPECT_EQ(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
                mock_request_.file_path()),
            kAllowsReloadByDefault);

  commands::Command reload_command;
  reload_command.mutable_input()->set_id(42);
  reload_command.mutable_input()->set_type(
      commands::Input::SEND_ENGINE_RELOAD_REQUEST);
  *reload_command.mutable_input()->mutable_engine_reload_request() =
      mock_request_;
  EXPECT_TRUE(handler.EvalCommand(&reload_command));
  EXPECT_EQ(reload_command.output().id(), 42);
  if constexpr (kAllowsReloadByDefault) {
    EXPECT_EQ(reload_command.output().engine_reload_response().status(),
              EngineReloadResponse::ACCEPTED);
  } else {
    EXPECT_FALSE(reload_command.output().has_error_code());
    EXPECT_FALSE(reload_command.output().has_engine_reload_response());
  }

  commands::Command supplemental_command;
  supplemental_command.mutable_input()->set_id(99);
  supplemental_command.mutable_input()->set_type(
      commands::Input::RELOAD_SUPPLEMENTAL_MODEL);
  *supplemental_command.mutable_input()->mutable_engine_reload_request() =
      mock_request_;
  EXPECT_TRUE(handler.EvalCommand(&supplemental_command));
  EXPECT_EQ(supplemental_command.output().id(), 99);
  if constexpr (kAllowsReloadByDefault) {
    EXPECT_EQ(supplemental_command.output().engine_reload_response().status(),
              EngineReloadResponse::ACCEPTED);
  } else {
    EXPECT_FALSE(supplemental_command.output().has_error_code());
    EXPECT_FALSE(supplemental_command.output().has_engine_reload_response());
  }
}

TEST_F(SessionHandlerTest, EngineReloadPathValidationAndErrorHandling) {
  auto engine = std::make_unique<::testing::StrictMock<ReloadMockEngine>>();
  ReloadMockEngine* engine_ptr = engine.get();
  SessionHandler handler(std::move(engine));

  // Missing engine_reload_request fails before path checking.
  commands::Command missing_reload;
  missing_reload.mutable_input()->set_id(10);
  missing_reload.mutable_input()->set_type(
      commands::Input::SEND_ENGINE_RELOAD_REQUEST);
  EXPECT_TRUE(handler.EvalCommand(&missing_reload));
  EXPECT_EQ(missing_reload.output().id(), 0);
  EXPECT_EQ(missing_reload.output().error_code(),
            commands::Output::SESSION_FAILURE);

  commands::Command missing_supplemental;
  missing_supplemental.mutable_input()->set_id(11);
  missing_supplemental.mutable_input()->set_type(
      commands::Input::RELOAD_SUPPLEMENTAL_MODEL);
  EXPECT_TRUE(handler.EvalCommand(&missing_supplemental));
  EXPECT_EQ(missing_supplemental.output().id(), 0);
  EXPECT_EQ(missing_supplemental.output().error_code(),
            commands::Output::SESSION_FAILURE);

  // Empty allow-list makes reload requests no-ops without invoking
  // EngineInterface.
  handler.SetAllowedEngineReloadPaths({});
  EXPECT_FALSE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      mock_request_.file_path()));

  commands::Command rejected_reload;
  rejected_reload.mutable_input()->set_id(12);
  rejected_reload.mutable_input()->set_type(
      commands::Input::SEND_ENGINE_RELOAD_REQUEST);
  *rejected_reload.mutable_input()->mutable_engine_reload_request() =
      mock_request_;
  EXPECT_TRUE(handler.EvalCommand(&rejected_reload));
  EXPECT_EQ(rejected_reload.output().id(), 12);
  EXPECT_FALSE(rejected_reload.output().has_error_code());
  EXPECT_FALSE(rejected_reload.output().has_engine_reload_response());

  commands::Command rejected_supplemental;
  rejected_supplemental.mutable_input()->set_id(13);
  rejected_supplemental.mutable_input()->set_type(
      commands::Input::RELOAD_SUPPLEMENTAL_MODEL);
  *rejected_supplemental.mutable_input()->mutable_engine_reload_request() =
      mock_request_;
  EXPECT_TRUE(handler.EvalCommand(&rejected_supplemental));
  EXPECT_EQ(rejected_supplemental.output().id(), 13);
  EXPECT_FALSE(rejected_supplemental.output().has_error_code());
  EXPECT_FALSE(rejected_supplemental.output().has_engine_reload_response());

  // Specific allowed paths accept only matching paths and reject others.
  handler.SetAllowedEngineReloadPaths({mock_request_.file_path()});
  EXPECT_TRUE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      mock_request_.file_path()));
  EXPECT_FALSE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      "disallowed_path"));

  commands::Command unallowed_path_command;
  unallowed_path_command.mutable_input()->set_id(14);
  unallowed_path_command.mutable_input()->set_type(
      commands::Input::SEND_ENGINE_RELOAD_REQUEST);
  unallowed_path_command.mutable_input()
      ->mutable_engine_reload_request()
      ->set_file_path("disallowed_path");
  EXPECT_TRUE(handler.EvalCommand(&unallowed_path_command));
  EXPECT_EQ(unallowed_path_command.output().id(), 14);
  EXPECT_FALSE(unallowed_path_command.output().has_error_code());
  EXPECT_FALSE(unallowed_path_command.output().has_engine_reload_response());

  EXPECT_CALL(*engine_ptr,
              SendEngineReloadRequest(::testing::Property(
                  &EngineReloadRequest::file_path, mock_request_.file_path())))
      .WillOnce(Return(true))
      .WillOnce(Return(false));
  EXPECT_CALL(*engine_ptr,
              SendSupplementalModelReloadRequest(::testing::Property(
                  &EngineReloadRequest::file_path, mock_request_.file_path())))
      .WillOnce(Return(true))
      .WillOnce(Return(false));

  commands::Command accepted_reload;
  accepted_reload.mutable_input()->set_id(20);
  accepted_reload.mutable_input()->set_type(
      commands::Input::SEND_ENGINE_RELOAD_REQUEST);
  *accepted_reload.mutable_input()->mutable_engine_reload_request() =
      mock_request_;
  EXPECT_TRUE(handler.EvalCommand(&accepted_reload));
  EXPECT_EQ(accepted_reload.output().id(), 20);
  EXPECT_EQ(accepted_reload.output().engine_reload_response().status(),
            EngineReloadResponse::ACCEPTED);

  commands::Command failed_reload = accepted_reload;
  failed_reload.mutable_output()->Clear();
  EXPECT_TRUE(handler.EvalCommand(&failed_reload));
  EXPECT_EQ(failed_reload.output().id(), 0);
  EXPECT_EQ(failed_reload.output().error_code(),
            commands::Output::SESSION_FAILURE);

  commands::Command accepted_supplemental;
  accepted_supplemental.mutable_input()->set_id(21);
  accepted_supplemental.mutable_input()->set_type(
      commands::Input::RELOAD_SUPPLEMENTAL_MODEL);
  *accepted_supplemental.mutable_input()->mutable_engine_reload_request() =
      mock_request_;
  EXPECT_TRUE(handler.EvalCommand(&accepted_supplemental));
  EXPECT_EQ(accepted_supplemental.output().id(), 21);
  EXPECT_EQ(accepted_supplemental.output().engine_reload_response().status(),
            EngineReloadResponse::ACCEPTED);

  commands::Command failed_supplemental = accepted_supplemental;
  failed_supplemental.mutable_output()->Clear();
  EXPECT_TRUE(handler.EvalCommand(&failed_supplemental));
  EXPECT_EQ(failed_supplemental.output().id(), 0);
  EXPECT_EQ(failed_supplemental.output().error_code(),
            commands::Output::SESSION_FAILURE);

  // Replacing allowed paths clears previously allowed entries.
  handler.SetAllowedEngineReloadPaths({"other_allowed_path"});
  EXPECT_FALSE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      mock_request_.file_path()));
  EXPECT_TRUE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      "other_allowed_path"));

  // Wildcard kAllowAllEngineReloadPaths allows any path.
  handler.SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  EXPECT_TRUE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      mock_request_.file_path()));
  EXPECT_TRUE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      "arbitrary_path"));
}

TEST_F(SessionHandlerTest, AddUserHistoryRespectsPrivacySettings) {
  auto engine = std::make_unique<MockEngine>();
  // The normal configuration permits the command; disabled modes must not
  // reach the engine even when explicitly requested by the client.
  EXPECT_CALL(*engine, AddUserHistory("とうきょう", "東京"))
      .Times(2)
      .WillRepeatedly(Return(true));
  EXPECT_CALL(*engine, Reload()).WillRepeatedly(Return(true));
  SessionHandler handler(std::move(engine));

  commands::Command add_command;
  add_command.mutable_input()->set_type(commands::Input::ADD_USER_HISTORY);
  add_command.mutable_input()->mutable_user_history_data()->set_key(
      "とうきょう");
  add_command.mutable_input()->mutable_user_history_data()->set_value("東京");

  auto add_history = [&]() {
    add_command.mutable_output()->Clear();
    EXPECT_TRUE(handler.EvalCommand(&add_command));
    return add_command.output().error_code();
  };
  auto update_config = [&](const config::Config& new_config) {
    commands::Command command;
    command.mutable_input()->set_type(commands::Input::SET_CONFIG);
    *command.mutable_input()->mutable_config() = new_config;
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().error_code(),
              commands::Output::SESSION_SUCCESS);
  };

  config::Config config;
  config::ConfigHandler::GetDefaultConfig(&config);
  config.set_incognito_mode(false);
  config.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  config.set_use_history_suggest(true);
  update_config(config);
  EXPECT_EQ(add_history(), commands::Output::SESSION_SUCCESS);

  // Incognito suppresses explicit user-history additions.
  config.set_incognito_mode(true);
  update_config(config);
  EXPECT_EQ(add_history(), commands::Output::SESSION_FAILURE);

  // Disabling learning suppresses explicit user-history additions.
  config.set_incognito_mode(false);
  config.set_history_learning_level(config::Config::NO_HISTORY);
  update_config(config);
  EXPECT_EQ(add_history(), commands::Output::SESSION_FAILURE);

  // User history suggestions disabled: no explicit history additions.
  config.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  config.set_use_history_suggest(false);
  update_config(config);
  EXPECT_EQ(add_history(), commands::Output::SESSION_FAILURE);

  // Re-enabling all three settings restores the normal behavior.
  config.set_use_history_suggest(true);
  update_config(config);
  EXPECT_EQ(add_history(), commands::Output::SESSION_SUCCESS);
}

TEST_F(SessionHandlerTest, DictionaryCostLookupReadOnlyIPC) {
  SessionHandler handler(CreateMockDataEngine());
  commands::Command query;
  query.mutable_input()->set_type(
      commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES);
  query.mutable_input()->mutable_dictionary_cost_lookup_request()->set_reading(
      "きょうと");
  query.mutable_input()
      ->mutable_dictionary_cost_lookup_request()
      ->set_max_entries_per_source(1);
  EXPECT_TRUE(handler.EvalCommand(&query));
  EXPECT_EQ(query.output().error_code(), commands::Output::SESSION_SUCCESS);
  ASSERT_TRUE(query.output().has_dictionary_cost_lookup_result());
  const auto& entries = query.output().dictionary_cost_lookup_result().entries();
  ASSERT_FALSE(entries.empty());
  EXPECT_LE(entries.size(), 2);  // independently bounded by source
  EXPECT_EQ(entries.Get(0).source(), commands::DictionaryCostEntry::SYSTEM);
  EXPECT_EQ(entries.Get(0).reading(), "きょうと");

  // Invalid input fails without asking the engine to perform a lookup.
  query.mutable_output()->Clear();
  query.mutable_input()->mutable_dictionary_cost_lookup_request()->set_reading(
      "");
  EXPECT_TRUE(handler.EvalCommand(&query));
  EXPECT_EQ(query.output().error_code(), commands::Output::SESSION_FAILURE);

  query.mutable_output()->Clear();
  query.mutable_input()->mutable_dictionary_cost_lookup_request()->set_reading(
      "きょうと");
  query.mutable_input()
      ->mutable_dictionary_cost_lookup_request()
      ->set_max_entries_per_source(0);
  EXPECT_TRUE(handler.EvalCommand(&query));
  EXPECT_EQ(query.output().error_code(), commands::Output::SESSION_FAILURE);

  // Reject malformed UTF-8 before reaching the dictionary.
  query.mutable_output()->Clear();
  query.mutable_input()->mutable_dictionary_cost_lookup_request()->set_reading(
      std::string("\xC0\xAF", 2));
  query.mutable_input()
      ->mutable_dictionary_cost_lookup_request()
      ->set_max_entries_per_source(1);
  EXPECT_TRUE(handler.EvalCommand(&query));
  EXPECT_EQ(query.output().error_code(), commands::Output::SESSION_FAILURE);
  EXPECT_FALSE(query.output().has_dictionary_cost_lookup_result());

  query.mutable_output()->Clear();
  query.mutable_input()->mutable_dictionary_cost_lookup_request()->set_reading(
      std::string(301, 'a'));
  EXPECT_TRUE(handler.EvalCommand(&query));
  EXPECT_EQ(query.output().error_code(), commands::Output::SESSION_FAILURE);

  query.mutable_output()->Clear();
  query.mutable_input()->mutable_dictionary_cost_lookup_request()->set_reading(
      "きょうと");
  query.mutable_input()
      ->mutable_dictionary_cost_lookup_request()
      ->set_max_entries_per_source(0xFFFFFFFFu);
  EXPECT_TRUE(handler.EvalCommand(&query));
  EXPECT_EQ(query.output().error_code(), commands::Output::SESSION_SUCCESS);
  ASSERT_TRUE(query.output().has_dictionary_cost_lookup_result());
  EXPECT_LE(query.output().dictionary_cost_lookup_result().entries_size(), 512);
  EXPECT_LE(query.output().dictionary_cost_lookup_result().ByteSizeLong(),
            256u * 1024u);

  // A mock EngineInterface must decline without a vtable extension.
  SessionHandler mock_handler(std::make_unique<MockEngine>());
  commands::Command mock_query;
  mock_query.mutable_input()->set_type(
      commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES);
  mock_query.mutable_input()
      ->mutable_dictionary_cost_lookup_request()
      ->set_reading("きょうと");
  EXPECT_TRUE(mock_handler.EvalCommand(&mock_query));
  EXPECT_EQ(mock_query.output().error_code(),
            commands::Output::SESSION_FAILURE);
}

TEST_F(SessionHandlerTest, DictionaryCostDedicatedRequestParity) {
  SessionHandler handler(CreateMockDataEngine());
  uint64_t session_id = 0;
  ASSERT_TRUE(CreateSession(handler, &session_id));
  ASSERT_NE(session_id, 0);

  commands::Input input;
  input.set_type(commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES);
  auto* request = input.mutable_dictionary_cost_lookup_request();
  request->set_reading("きょうと");
  request->set_max_entries_per_source(1);
  commands::Command ordinary;
  *ordinary.mutable_input() = input;
  ASSERT_TRUE(handler.EvalCommand(&ordinary));
  ASSERT_EQ(ordinary.output().error_code(), commands::Output::SESSION_SUCCESS);
  ASSERT_TRUE(ordinary.output().has_dictionary_cost_lookup_result());
  ASSERT_GT(ordinary.output().dictionary_cost_lookup_result().entries_size(), 0);

  std::string response;
  ASSERT_TRUE(handler.ProcessDictionaryCostRequest(input.SerializeAsString(),
                                                   &response));
  commands::Output output;
  ASSERT_TRUE(output.ParseFromString(response));
  EXPECT_EQ(output.error_code(), commands::Output::SESSION_SUCCESS);
  ASSERT_TRUE(output.has_dictionary_cost_lookup_result());
  EXPECT_EQ(output.dictionary_cost_lookup_result().SerializeAsString(),
            ordinary.output()
                .dictionary_cost_lookup_result()
                .SerializeAsString());
  EXPECT_FALSE(output.has_id());
  EXPECT_FALSE(output.has_config());
  EXPECT_TRUE(handler.IsAvailable());
  EXPECT_TRUE(IsGoodSession(handler, session_id));
}

TEST_F(SessionHandlerTest, DictionaryCostDedicatedRequestRejectsOtherCommands) {
  SessionHandler handler(CreateMockDataEngine());
  uint64_t session_id = 0;
  ASSERT_TRUE(CreateSession(handler, &session_id));
  ASSERT_NE(session_id, 0);
  const std::string before =
      config::ConfigHandler::GetSharedConfig()->SerializeAsString();
  for (const auto type : {commands::Input::SHUTDOWN,
                          commands::Input::RELOAD,
                          commands::Input::SET_CONFIG,
                          commands::Input::CREATE_SESSION,
                          commands::Input::DELETE_SESSION,
                          commands::Input::CLEAR_ZENZ_SESSION_OBSERVATIONS,
                          commands::Input::CLEAR_ZENZ_SESSION_FEEDBACK,
                          commands::Input::CLEAR_NAGAMOCHI_HISTORY,
                          commands::Input::CLEAR_USER_HISTORY,
                          commands::Input::IMPORT_USER_DICTIONARY,
                          commands::Input::SEND_KEY}) {
    SCOPED_TRACE(static_cast<int>(type));
    commands::Input input;
    input.set_type(type);
    input.set_id(session_id);
    auto* request = input.mutable_dictionary_cost_lookup_request();
    request->set_reading("きょうと");
    request->set_max_entries_per_source(1);
    std::string response;
    ASSERT_TRUE(handler.ProcessDictionaryCostRequest(input.SerializeAsString(),
                                                     &response));
    commands::Output output;
    ASSERT_TRUE(output.ParseFromString(response));
    EXPECT_EQ(output.error_code(), commands::Output::SESSION_FAILURE);
    EXPECT_FALSE(output.has_dictionary_cost_lookup_result());
    EXPECT_FALSE(output.has_config());
    EXPECT_TRUE(handler.IsAvailable());
  }
  EXPECT_EQ(before,
            config::ConfigHandler::GetSharedConfig()->SerializeAsString());
  EXPECT_TRUE(IsGoodSession(handler, session_id));
}

TEST_F(SessionHandlerTest, DictionaryCostDedicatedRequestRejectsInvalidFields) {
  SessionHandler handler(CreateMockDataEngine());
  commands::Input valid;
  valid.set_type(commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES);
  auto* request = valid.mutable_dictionary_cost_lookup_request();
  request->set_reading("きょうと");
  request->set_max_entries_per_source(1);

  // Reuse the response buffer to ensure failure clears prior results.
  std::string response;
  ASSERT_TRUE(handler.ProcessDictionaryCostRequest(valid.SerializeAsString(),
                                                   &response));
  const auto expect_rejected = [&](absl::string_view bytes) {
    ASSERT_TRUE(handler.ProcessDictionaryCostRequest(bytes, &response));
    commands::Output output;
    ASSERT_TRUE(output.ParseFromString(response));
    EXPECT_EQ(output.error_code(), commands::Output::SESSION_FAILURE);
    EXPECT_FALSE(output.has_dictionary_cost_lookup_result());
    EXPECT_FALSE(output.has_config());
  };
  expect_rejected("");
  expect_rejected(std::string("\x08", 1));  // Truncated varint.
  expect_rejected(std::string(4097, 'a'));
  commands::Input input = valid;
  input.clear_dictionary_cost_lookup_request();
  expect_rejected(input.SerializeAsString());
  input = valid;
  input.set_id(0);  // Even an explicitly supplied default is not allowlisted.
  expect_rejected(input.SerializeAsString());
  input = valid;
  input.mutable_config();
  expect_rejected(input.SerializeAsString());
  input = valid;
  input.mutable_dictionary_cost_lookup_request()
      ->clear_max_entries_per_source();
  expect_rejected(input.SerializeAsString());
  input = valid;
  input.mutable_dictionary_cost_lookup_request()->set_max_entries_per_source(0);
  expect_rejected(input.SerializeAsString());
  input = valid;
  input.mutable_dictionary_cost_lookup_request()
      ->set_max_entries_per_source(257);
  expect_rejected(input.SerializeAsString());
  input = valid;
  input.mutable_dictionary_cost_lookup_request()->clear_reading();
  expect_rejected(input.SerializeAsString());
  input.mutable_dictionary_cost_lookup_request()->set_reading("");
  expect_rejected(input.SerializeAsString());
  input.mutable_dictionary_cost_lookup_request()->set_reading(
      std::string(301, 'a'));
  expect_rejected(input.SerializeAsString());
  input.mutable_dictionary_cost_lookup_request()->set_reading(
      std::string("a\0b", 3));
  expect_rejected(input.SerializeAsString());
  // Field 50000, varint 1, is unknown in both messages.
  const std::string unknown("\x80\xb5\x18\x01", 4);
  expect_rejected(valid.SerializeAsString() + unknown);
  // Corrupt a known two-byte reading on the wire, without serializing bad UTF-8.
  input = valid;
  input.mutable_dictionary_cost_lookup_request()->set_reading("ab");
  std::string bad_utf8 = input.SerializeAsString();
  const size_t offset = bad_utf8.find("ab");
  ASSERT_NE(offset, std::string::npos);
  bad_utf8.replace(offset, 2, "\xc0\xaf", 2);
  expect_rejected(bad_utf8);
  input = valid;
  const std::string nested = request->SerializeAsString() + unknown;
  ASSERT_TRUE(input.mutable_dictionary_cost_lookup_request()->ParseFromString(
      nested));
  expect_rejected(input.SerializeAsString());

  ASSERT_TRUE(handler.ProcessDictionaryCostRequest(valid.SerializeAsString(),
                                                   &response));
  commands::Output output;
  ASSERT_TRUE(output.ParseFromString(response));
  EXPECT_EQ(output.error_code(), commands::Output::SESSION_SUCCESS);
  EXPECT_TRUE(output.has_dictionary_cost_lookup_result());
  input = valid;
  input.mutable_dictionary_cost_lookup_request()->set_reading(
      std::string(300, 'a'));
  input.mutable_dictionary_cost_lookup_request()
      ->set_max_entries_per_source(256);
  ASSERT_TRUE(handler.ProcessDictionaryCostRequest(input.SerializeAsString(),
                                                   &response));
  ASSERT_TRUE(output.ParseFromString(response));
  EXPECT_EQ(output.error_code(), commands::Output::SESSION_SUCCESS);
  EXPECT_TRUE(output.has_dictionary_cost_lookup_result());
}

TEST_F(SessionHandlerTest, DictionaryCostDedicatedRequestUnavailableEngine) {
  commands::Input input;
  input.set_type(commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES);
  auto* request = input.mutable_dictionary_cost_lookup_request();
  request->set_reading("きょうと");
  request->set_max_entries_per_source(1);
  const std::string bytes = input.SerializeAsString();
  SessionHandler unavailable(std::unique_ptr<EngineInterface>{});
  SessionHandler mock_handler(std::make_unique<MockEngine>());
  EXPECT_FALSE(unavailable.IsAvailable());
  for (const auto* handler : {&unavailable, &mock_handler}) {
    std::string response;
    ASSERT_TRUE(handler->ProcessDictionaryCostRequest(bytes, &response));
    commands::Output output;
    ASSERT_TRUE(output.ParseFromString(response));
    EXPECT_EQ(output.error_code(), commands::Output::SESSION_FAILURE);
    EXPECT_FALSE(output.has_dictionary_cost_lookup_result());
  }
  EXPECT_FALSE(mock_handler.ProcessDictionaryCostRequest(bytes, nullptr));
}


#if defined(__APPLE__) && TARGET_OS_OSX
namespace {
// Keep this endpoint completely separate from the installed Converter. The
// existing gunit_main provides a temporary profile for the dictionary engine.
struct PrivateCostEndpoint {
  std::string directory;
  std::string path;

  bool Create() {
    char pattern[] = "/private/tmp/mozkey-cost-oss.XXXXXX";
    const char* created = mkdtemp(pattern);
    if (created == nullptr) return false;
    directory = created;
    path = directory + "/session.sock";
    return true;
  }

  ~PrivateCostEndpoint() {
    if (directory.empty()) return;
    unlink(path.c_str());
    unlink((path + ".lock").c_str());
    rmdir(directory.c_str());
  }
};
}  // namespace

TEST_F(SessionHandlerTest, DictionaryCostDedicatedSocketOssIntegration) {
  using namespace std::chrono_literals;
  namespace cost = ipc::dictionary_cost;

  // Load the actual OSS dataset built by Bazel (not MockDataEngineFactory).
  auto data = DataManager::CreateFromFile(oss_request_.file_path(),
                                          oss_request_.magic_number());
  ASSERT_TRUE(data.ok()) << data.status();
  auto engine = Engine::CreateEngine(std::move(data.value()));
  ASSERT_TRUE(engine.ok()) << engine.status();
  SessionHandler handler(std::move(engine.value()));
  ASSERT_EQ(handler.GetDataVersion(), oss_version_);

  PrivateCostEndpoint endpoint;
  ASSERT_TRUE(endpoint.Create());
  char image[PROC_PIDPATHINFO_MAXSIZE] = {};
  ASSERT_GT(proc_pidpath(getpid(), image, sizeof(image)), 0);
  const cost::Peer peer{image, getpid()};
  // Destruction order: stop/join the worker before the endpoint and handler.
  MacDictionaryCostService service;
  ASSERT_TRUE(service.Start(
      endpoint.path, peer,
      [&handler](std::string_view request, std::string* response) {
        return handler.ProcessDictionaryCostRequest(request, response);
      }));

  uint64_t id = 0;
  ASSERT_TRUE(service.RunOrdinary([&] { return CreateSession(handler, &id); }));
  ASSERT_NE(id, 0);
  const std::string config_before =
      config::ConfigHandler::GetSharedConfig()->SerializeAsString();

  // Check actual protobuf results, not a synthetic echo or mere success code.
  // In particular, every cost, reading, value, source, lid/rid, attributes,
  // ordering and truncation flag must be identical to the ordinary dispatcher.
  auto query = [&](const std::string& reading, uint32_t limit,
                   commands::DictionaryCostLookupResult* result) {
    SCOPED_TRACE(reading);
    SCOPED_TRACE(limit);
    commands::Input input;
    input.set_type(commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES);
    auto* request = input.mutable_dictionary_cost_lookup_request();
    request->set_reading(reading);
    request->set_max_entries_per_source(limit);
    commands::Command ordinary;
    *ordinary.mutable_input() = input;
    ASSERT_TRUE(service.RunOrdinary([&] { return handler.EvalCommand(&ordinary); }));
    ASSERT_EQ(ordinary.output().error_code(), commands::Output::SESSION_SUCCESS);
    ASSERT_TRUE(ordinary.output().has_dictionary_cost_lookup_result());
    std::string bytes;
    ASSERT_EQ(cost::Exchange(endpoint.path, peer, input.SerializeAsString(),
                             3s, &bytes), cost::Status::kOk);
    commands::Output output;
    ASSERT_TRUE(output.ParseFromString(bytes));
    ASSERT_EQ(output.error_code(), commands::Output::SESSION_SUCCESS);
    ASSERT_TRUE(output.has_dictionary_cost_lookup_result());
    EXPECT_FALSE(output.has_id());
    EXPECT_FALSE(output.has_config());
    *result = output.dictionary_cost_lookup_result();
    EXPECT_EQ(result->SerializeAsString(),
              ordinary.output().dictionary_cost_lookup_result().SerializeAsString());
    EXPECT_LE(result->ByteSizeLong(), 256u * 1024u);
    int system_count = 0;
    int user_count = 0;
    for (const auto& entry : result->entries()) {
      EXPECT_TRUE(entry.has_source());
      EXPECT_EQ(entry.reading(), reading);
      EXPECT_FALSE(entry.value().empty());
      EXPECT_TRUE(entry.has_cost());
      EXPECT_TRUE(entry.has_lid());
      EXPECT_TRUE(entry.has_rid());
      EXPECT_TRUE(entry.has_attributes());
      if (entry.source() == commands::DictionaryCostEntry::SYSTEM) {
        ++system_count;
      } else {
        EXPECT_EQ(entry.source(), commands::DictionaryCostEntry::USER);
        ++user_count;
      }
    }
    EXPECT_LE(system_count, static_cast<int>(limit));
    EXPECT_LE(user_count, static_cast<int>(limit));
  };

  commands::DictionaryCostLookupResult kyoto;
  ASSERT_NO_FATAL_FAILURE(query("きょうと", 256, &kyoto));
  ASSERT_FALSE(kyoto.entries().empty());
  EXPECT_TRUE(std::any_of(kyoto.entries().begin(), kyoto.entries().end(),
                          [](const auto& entry) {
                            return entry.source() == commands::DictionaryCostEntry::SYSTEM &&
                                   entry.value() == "京都";
                          }));
  commands::DictionaryCostLookupResult homophones;
  ASSERT_NO_FATAL_FAILURE(query("こうしょう", 256, &homophones));
  ASSERT_GT(std::count_if(homophones.entries().begin(), homophones.entries().end(),
                         [](const auto& entry) {
                           return entry.source() == commands::DictionaryCostEntry::SYSTEM;
                         }), 1);
  commands::DictionaryCostLookupResult bounded;
  ASSERT_NO_FATAL_FAILURE(query("こうしょう", 1, &bounded));
  EXPECT_TRUE(bounded.system_truncated());
  commands::DictionaryCostLookupResult missing;
  ASSERT_NO_FATAL_FAILURE(query(std::string(200, 'z'), 256, &missing));
  EXPECT_TRUE(missing.entries().empty());
  EXPECT_FALSE(missing.system_truncated());
  EXPECT_FALSE(missing.user_truncated());

  // The transport must not turn a forbidden command into ordinary IPC.
  commands::Input forbidden;
  forbidden.set_type(commands::Input::SHUTDOWN);
  std::string bytes;
  ASSERT_EQ(cost::Exchange(endpoint.path, peer, forbidden.SerializeAsString(),
                           3s, &bytes), cost::Status::kOk);
  commands::Output rejected;
  ASSERT_TRUE(rejected.ParseFromString(bytes));
  EXPECT_EQ(rejected.error_code(), commands::Output::SESSION_FAILURE);
  EXPECT_FALSE(rejected.has_dictionary_cost_lookup_result());
  EXPECT_FALSE(rejected.has_config());
  EXPECT_EQ(config_before,
            config::ConfigHandler::GetSharedConfig()->SerializeAsString());
  ASSERT_TRUE(service.RunOrdinary([&] { return IsGoodSession(handler, id); }));

  // Exercise real dictionary reload through the ordinary dispatch gate.
  commands::Command reload;
  reload.mutable_input()->set_type(commands::Input::RELOAD_AND_WAIT);
  ASSERT_TRUE(service.RunOrdinary([&] { return handler.EvalCommand(&reload); }));
  ASSERT_EQ(reload.output().error_code(), commands::Output::SESSION_SUCCESS);
  commands::DictionaryCostLookupResult after_reload;
  ASSERT_NO_FATAL_FAILURE(query("きょうと", 256, &after_reload));
  EXPECT_EQ(kyoto.SerializeAsString(), after_reload.SerializeAsString());
  ASSERT_TRUE(service.RunOrdinary([&] { return IsGoodSession(handler, id); }));

  // An actual ordinary shutdown must stop admission to the auxiliary service.
  commands::Command shutdown;
  shutdown.mutable_input()->set_type(commands::Input::SHUTDOWN);
  shutdown.mutable_input()->set_id(id);
  EXPECT_FALSE(service.RunOrdinary([&] { return handler.EvalCommand(&shutdown); }));
  EXPECT_FALSE(handler.IsAvailable());
  commands::Input lookup;
  lookup.set_type(commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES);
  lookup.mutable_dictionary_cost_lookup_request()->set_reading("きょうと");
  EXPECT_NE(cost::Exchange(endpoint.path, peer, lookup.SerializeAsString(),
                           3s, &bytes), cost::Status::kOk);
  service.Stop();
  EXPECT_EQ(cost::Exchange(endpoint.path, peer, lookup.SerializeAsString(),
                           1s, &bytes), cost::Status::kUnavailable);
  EXPECT_NE(access(endpoint.path.c_str(), F_OK), 0);
}
#endif  // __APPLE__ && TARGET_OS_OSX

}  // namespace mozc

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

#include "client/client.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/log/log.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "base/const.h"
#include "base/file_util.h"
#include "base/number_util.h"
#include "base/strings/assign.h"
#include "base/system_util.h"
#include "base/version.h"
#include "base/vlog.h"
#include "client/character_renderability.h"
#include "client/client_interface.h"
#include "composer/key_parser.h"
#include "config/config_handler.h"
#include "ipc/ipc.h"
#include "ipc/ipc_mock.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/test_peer.h"

#ifdef _WIN32
#include <windows.h>
#endif  // _WIN32

namespace mozc {
namespace client {

class ClientTestPeer : public testing::TestPeer<Client> {
 public:
  explicit ClientTestPeer(Client& client) : testing::TestPeer<Client>(client) {}

  PEER_METHOD(GetHistoryInputs);
  PEER_METHOD(CreateSession);
};

namespace {

constexpr char kPrecedingText[] = "preceding_text";
constexpr char kFollowingText[] = "following_text";
constexpr bool kSuppressSuggestion = true;

std::string UpdateVersion(int diff) {
  std::vector<std::string> tokens =
      absl::StrSplit(Version::GetMozcVersion(), '.', absl::SkipEmpty());
  EXPECT_EQ(tokens.size(), 4);
  tokens[3] = absl::StrCat(NumberUtil::SimpleAtoi(tokens[3]) + diff);
  return absl::StrJoin(tokens, ".");
}

}  // namespace

class TestServerLauncher : public ServerLauncherInterface {
 public:
  explicit TestServerLauncher(IPCClientFactoryMock* factory)
      : factory_(factory),
        start_server_result_(false),
        start_server_called_(false),
        force_terminate_server_result_(false),
        force_terminate_server_called_(false),
        server_protocol_version_(IPC_PROTOCOL_VERSION) {}

  virtual void Ready() {}
  virtual void Wait() {}
  virtual void Error() {}

  bool StartServer(ClientInterface* client) override {
    if (!response_.empty()) {
      factory_->SetMockResponse(response_);
    }
    if (!product_version_after_start_server_.empty()) {
      factory_->SetServerProductVersion(product_version_after_start_server_);
    }
    factory_->SetServerProtocolVersion(server_protocol_version_);
    start_server_called_ = true;
    return start_server_result_;
  }

  bool ForceTerminateServer(const absl::string_view name) override {
    force_terminate_server_called_ = true;
    return force_terminate_server_result_;
  }

  bool WaitServer(uint32_t pid) override { return true; }

  void OnFatal(ServerLauncherInterface::ServerErrorType type) override {
    LOG(ERROR) << static_cast<int>(type);
    error_map_[static_cast<int>(type)]++;
  }

  int error_count(ServerLauncherInterface::ServerErrorType type) {
    return error_map_[static_cast<int>(type)];
  }

  bool start_server_called() const { return start_server_called_; }

  void set_start_server_called(bool start_server_called) {
    start_server_called_ = start_server_called;
  }

  bool force_terminate_server_called() const {
    return force_terminate_server_called_;
  }

  void set_force_terminate_server_called(bool force_terminate_server_called) {
    force_terminate_server_called_ = force_terminate_server_called;
  }

  std::string server_program() const override {
    return placeholder_server_program_path_;
  }

  void set_suppress_error_dialog(bool suppress) override {}

  void set_start_server_result(const bool result) {
    start_server_result_ = result;
  }

  void set_force_terminate_server_result(const bool result) {
    force_terminate_server_result_ = result;
  }

  void set_server_protocol_version(uint32_t server_protocol_version) {
    server_protocol_version_ = server_protocol_version;
  }

  void set_mock_after_start_server(const commands::Output& mock_output) {
    mock_output.SerializeToString(&response_);
  }

  void set_product_version_after_start_server(const absl::string_view version) {
    strings::Assign(product_version_after_start_server_, version);
  }

 private:
  const std::string placeholder_server_program_path_;
  IPCClientFactoryMock* factory_;
  bool start_server_result_;
  bool start_server_called_;
  bool force_terminate_server_result_;
  bool force_terminate_server_called_;
  uint32_t server_protocol_version_;
  std::string response_;
  std::string product_version_after_start_server_;
  absl::flat_hash_map<int, int> error_map_;
};

class ClientTest : public testing::TestWithTempUserProfile {
 protected:
  ClientTest() : version_diff_(0) {}
  ClientTest(const ClientTest&) = delete;
  ClientTest& operator=(const ClientTest&) = delete;

  void SetUp() override {
    client_factory_ = std::make_unique<IPCClientFactoryMock>();
    client_ = std::make_unique<Client>();
    client_->SetIPCClientFactory(client_factory_.get());

    auto server_launcher =
        std::make_unique<TestServerLauncher>(client_factory_.get());
    server_launcher_ = server_launcher.get();
    client_->SetServerLauncher(std::move(server_launcher));
  }

  void TearDown() override {
    client_.reset();
    client_factory_.reset();
  }

  void SetMockOutput(const commands::Output& mock_output) {
    std::string response;
    mock_output.SerializeToString(&response);
    client_factory_->SetMockResponse(response);
  }

  void GetGeneratedInput(commands::Input* input) {
    input->ParseFromString(client_factory_->GetGeneratedRequest());
    if (input->type() != commands::Input::CREATE_SESSION) {
      ASSERT_TRUE(input->has_id());
    }
  }

  void SetupProductVersion(int version_diff) { version_diff_ = version_diff; }

  bool SetupConnection(const int id) {
    client_factory_->SetConnection(true);
    client_factory_->SetResult(true);
    if (version_diff_ == 0) {
      client_factory_->SetServerProductVersion(Version::GetMozcVersion());
    } else {
      client_factory_->SetServerProductVersion(UpdateVersion(version_diff_));
    }
    server_launcher_->set_start_server_result(true);

    // TODO(komatsu): Due to the limitation of the testing mock,
    // EnsureConnection should be explicitly called before calling
    // SendKey.  Fix the testing mock.
    commands::Output mock_output;
    mock_output.set_id(id);
    SetMockOutput(mock_output);
    return client_->EnsureConnection();
  }

  std::unique_ptr<IPCClientFactoryMock> client_factory_;
  std::unique_ptr<Client> client_;
  TestServerLauncher* server_launcher_;
  int version_diff_;
};

#ifdef _WIN32
TEST_F(ClientTest, SuppressLiveConversionOnlyForMarkedProcess) {
  // Restore the process environment even if an assertion fails.
  struct RestoreMarker {
    std::wstring value;
    bool present = false;
    RestoreMarker() {
      wchar_t buffer[32768] = {};
      const DWORD size = ::GetEnvironmentVariableW(
          kSuppressLiveConversionProcessEnv, buffer, 32768);
      present = size > 0 && size < 32768;
      if (present) {
        value.assign(buffer, size);
      }
    }
    ~RestoreMarker() {
      ::SetEnvironmentVariableW(kSuppressLiveConversionProcessEnv,
                                present ? value.c_str() : nullptr);
    }
  } restore_marker;

  ASSERT_TRUE(SetupConnection(123));
  ClientTestPeer peer(*client_);
  const auto expect_create = [&](bool expected) {
    ASSERT_TRUE(peer.CreateSession());
    commands::Input input;
    GetGeneratedInput(&input);
    ASSERT_EQ(input.type(), commands::Input::CREATE_SESSION);
    EXPECT_EQ(input.capability().suppress_live_conversion(), expected);
  };

  // Simulate a marker inherited from a different process.
  ASSERT_TRUE(::SetEnvironmentVariableW(kSuppressLiveConversionProcessEnv,
                                       L"0"));
  expect_create(false);
  ASSERT_TRUE(::SetEnvironmentVariableW(kSuppressLiveConversionProcessEnv,
                                       nullptr));
  expect_create(false);
  ASSERT_TRUE(::SetEnvironmentVariableW(
      kSuppressLiveConversionProcessEnv,
      std::to_wstring(::GetCurrentProcessId()).c_str()));
  expect_create(true);
}
#endif  // _WIN32

TEST_F(ClientTest, ConnectionError) {
  client_factory_->SetConnection(false);
  server_launcher_->set_start_server_result(false);
  EXPECT_FALSE(client_->EnsureConnection());

  commands::KeyEvent key;
  commands::Output output;
  EXPECT_FALSE(client_->SendKey(key, &output));

  key.Clear();
  output.Clear();
  EXPECT_FALSE(client_->TestSendKey(key, &output));

  commands::SessionCommand command;
  output.Clear();
  EXPECT_FALSE(client_->SendCommand(command, &output));
}

TEST_F(ClientTest, SendKey) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::KeyEvent key_event;
  key_event.set_special_key(commands::KeyEvent::ENTER);

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);

  commands::Output output;
  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_EQ(input.id(), mock_id);
  EXPECT_EQ(input.type(), commands::Input::SEND_KEY);
}

TEST_F(ClientTest, SendKeyWithContext) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::KeyEvent key_event;
  key_event.set_special_key(commands::KeyEvent::ENTER);

  commands::Context context;
  context.set_preceding_text(kPrecedingText);
  context.set_following_text(kFollowingText);
  context.set_suppress_suggestion(kSuppressSuggestion);
  context.set_vertical_writing(true);

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);

  commands::Output output;
  EXPECT_TRUE(client_->SendKeyWithContext(key_event, context, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_EQ(input.id(), mock_id);
  EXPECT_EQ(input.type(), commands::Input::SEND_KEY);
  EXPECT_EQ(input.context().preceding_text(), kPrecedingText);
  EXPECT_EQ(input.context().following_text(), kFollowingText);
  EXPECT_EQ(input.context().suppress_suggestion(), kSuppressSuggestion);
  EXPECT_TRUE(input.context().vertical_writing());
}

#if defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
TEST_F(ClientTest, SelectionVetoCannotTurnIntoReplayedSpace) {
  ASSERT_TRUE(SetupConnection(123));
  commands::KeyEvent key;
  key.set_special_key(commands::KeyEvent::SPACE);
  commands::Context ctx;
  ctx.set_suppress_selection_space_fallback(true);
  commands::Output reply;
  reply.set_id(123);
  reply.set_consumed(true);
  reply.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
  SetMockOutput(reply);
  commands::Output output;
  ASSERT_TRUE(client_->SendKeyWithContext(key, ctx, &output));
  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_TRUE(input.context().suppress_selection_space_fallback());
  std::vector<commands::Input> history;
  ClientTestPeer(*client_).GetHistoryInputs(&history);
  for (const auto& event : history) {
    EXPECT_NE(event.type(), commands::Input::SEND_KEY);
  }
  ASSERT_TRUE(client_->TestSendKeyWithContext(key, ctx, &output));
  GetGeneratedInput(&input);
  EXPECT_FALSE(input.context().has_suppress_selection_space_fallback());
  reply.clear_callback();
  SetMockOutput(reply);
  key.clear_special_key();
  key.set_key_code('a');
  ASSERT_TRUE(client_->SendKeyWithContext(key, ctx, &output));
  history.clear();
  ClientTestPeer(*client_).GetHistoryInputs(&history);
  ASSERT_FALSE(history.empty());
  EXPECT_FALSE(history.back().context().has_suppress_selection_space_fallback());
}
TEST_F(ClientTest, DelayedSequenceVetoIsScopedToOriginalSession) {
  ASSERT_TRUE(SetupConnection(123));
  commands::Context ctx;
  ctx.set_suppress_selection_space_fallback(true);
  ctx.set_linux_session_feedback_eligible(true);
  commands::Output reply, out;
  reply.set_id(123);
  reply.set_consumed(true);
  reply.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
  SetMockOutput(reply);
  commands::SessionCommand resume;
  resume.set_type(commands::SessionCommand::RESUME_COMMAND_SEQUENCE);
  resume.set_command_sequence_generation(17);
  // A continuation is invalid until a physical key starts a session.
  commands::KeyEvent key;
  key.set_key_code('a');
  *reply.mutable_callback()->mutable_session_command() = resume;
  SetMockOutput(reply);
  ASSERT_TRUE(client_->SendKey(key, &out));
  reply.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
  SetMockOutput(reply);
  ASSERT_TRUE(client_->SendCommandWithContext(resume, ctx, &out));
  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_TRUE(input.context().suppress_selection_space_fallback());
  EXPECT_FALSE(input.context().has_linux_session_feedback_eligible());
  std::vector<commands::Input> history;
  ClientTestPeer(*client_).GetHistoryInputs(&history);
  for (const auto& event : history) {
    EXPECT_NE(event.command().type(), resume.type());
  }
  commands::SessionCommand status;
  status.set_type(commands::SessionCommand::GET_STATUS);
  ASSERT_TRUE(client_->SendCommandWithContext(status, ctx, &out));
  GetGeneratedInput(&input);
  EXPECT_FALSE(input.context().has_suppress_selection_space_fallback());

  reply.set_id(456);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->SendCommandWithContext(resume, ctx, &out));
  EXPECT_FALSE(out.has_callback());
  GetGeneratedInput(&input);
  EXPECT_EQ(input.id(), 123);
  EXPECT_EQ(input.command().type(), resume.type());
}
#endif

TEST_F(ClientTest, TypingSoundRequestOnlyOnRealSendKey) {
  ASSERT_TRUE(SetupConnection(123));
  commands::KeyEvent key;
  key.set_key_code('a');
  commands::Context context;
  context.set_request_typing_sound(true);
  context.set_linux_session_feedback_eligible(true);
  context.set_preceding_text(kPrecedingText);
  commands::Output mock_output;
  mock_output.set_id(123);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);
  commands::Output output;
  ASSERT_TRUE(client_->SendKeyWithContext(key, context, &output));
  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_TRUE(input.context().request_typing_sound());
  EXPECT_TRUE(input.context().linux_session_feedback_eligible());
  EXPECT_EQ(input.context().preceding_text(), kPrecedingText);
  std::vector<commands::Input> history;
  ClientTestPeer(*client_).GetHistoryInputs(&history);
  ASSERT_FALSE(history.empty());
  for (const auto& saved : history) {
    EXPECT_FALSE(saved.context().has_request_typing_sound());
    EXPECT_FALSE(saved.context().has_linux_session_feedback_eligible());
  }
  ASSERT_TRUE(client_->TestSendKeyWithContext(key, context, &output));
  GetGeneratedInput(&input);
  EXPECT_FALSE(input.context().has_request_typing_sound());
  EXPECT_FALSE(input.context().has_linux_session_feedback_eligible());
  EXPECT_EQ(input.context().preceding_text(), kPrecedingText);
}

TEST_F(ClientTest, TestSendKey) {
  const int mock_id = 512;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::KeyEvent key_event;
  key_event.set_special_key(commands::KeyEvent::ENTER);

  commands::Output mock_output;
  mock_output.Clear();
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);

  commands::Output output;
  EXPECT_TRUE(client_->TestSendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_EQ(input.id(), mock_id);
  EXPECT_EQ(input.type(), commands::Input::TEST_SEND_KEY);
}

TEST_F(ClientTest, TestSendKeyWithContext) {
  const int mock_id = 512;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::KeyEvent key_event;
  key_event.set_special_key(commands::KeyEvent::ENTER);

  commands::Context context;
  context.set_preceding_text(kPrecedingText);
  context.set_following_text(kFollowingText);
  context.set_suppress_suggestion(kSuppressSuggestion);
  context.set_vertical_writing(true);

  commands::Output mock_output;
  mock_output.Clear();
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);

  commands::Output output;
  EXPECT_TRUE(client_->TestSendKeyWithContext(key_event, context, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_EQ(input.id(), mock_id);
  EXPECT_EQ(input.type(), commands::Input::TEST_SEND_KEY);
  EXPECT_EQ(input.context().preceding_text(), kPrecedingText);
  EXPECT_EQ(input.context().following_text(), kFollowingText);
  EXPECT_EQ(input.context().suppress_suggestion(), kSuppressSuggestion);
  EXPECT_TRUE(input.context().vertical_writing());
}

TEST_F(ClientTest, SendCommand) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::SessionCommand session_command;
  session_command.set_type(commands::SessionCommand::SUBMIT);

  commands::Output mock_output;
  mock_output.Clear();
  mock_output.set_id(mock_id);
  SetMockOutput(mock_output);

  commands::Output output;
  EXPECT_TRUE(client_->SendCommand(session_command, &output));

  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_EQ(input.id(), mock_id);
  EXPECT_EQ(input.type(), commands::Input::SEND_COMMAND);
}

TEST_F(ClientTest, SendCommandWithContext) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::SessionCommand session_command;
  session_command.set_type(commands::SessionCommand::SUBMIT);

  commands::Context context;
  context.set_preceding_text(kPrecedingText);
  context.set_following_text(kFollowingText);
  context.set_suppress_suggestion(kSuppressSuggestion);
  context.set_vertical_writing(true);

  commands::Output mock_output;
  mock_output.Clear();
  mock_output.set_id(mock_id);
  SetMockOutput(mock_output);

  commands::Output output;
  EXPECT_TRUE(
      client_->SendCommandWithContext(session_command, context, &output));

  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_EQ(input.id(), mock_id);
  EXPECT_EQ(input.type(), commands::Input::SEND_COMMAND);
  EXPECT_EQ(input.context().preceding_text(), kPrecedingText);
  EXPECT_EQ(input.context().following_text(), kFollowingText);
  EXPECT_EQ(input.context().suppress_suggestion(), kSuppressSuggestion);
  EXPECT_TRUE(input.context().vertical_writing());
}

TEST_F(ClientTest, IsDirectModeCommandPresetTest) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);

  config::Config config = config::ConfigHandler::DefaultConfig();
  config.set_session_keymap(config::Config::ATOK);
  client_->SetConfig(config);
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("HENKAN", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("EISU", &key);
    EXPECT_FALSE(client_->IsDirectModeCommand(key));
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("ON", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }
  {
    // Reconcersion
    commands::KeyEvent key;
    KeyParser::ParseKey("Shift HENKAN", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }

  config.set_session_keymap(config::Config::MSIME);
  client_->SetConfig(config);
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("HENKAN", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("EISU", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("ON", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }

  config.set_session_keymap(config::Config::KOTOERI);
  client_->SetConfig(config);
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("HENKAN", &key);
    EXPECT_FALSE(client_->IsDirectModeCommand(key));
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("EISU", &key);
    EXPECT_FALSE(client_->IsDirectModeCommand(key));
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("ON", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }
  {
    // Reconcersion
    commands::KeyEvent key;
    KeyParser::ParseKey("Ctrl Shift r", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }
}

TEST_F(ClientTest, IsDirectModeCommandDefaultTest) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);

  config::Config config = config::ConfigHandler::DefaultConfig();
  config.set_session_keymap(config::Config::NONE);
  client_->SetConfig(config);
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("HENKAN", &key);
    // HENKAN key in MSIME is TurnOn key while it's not in KOTOERI.
    if (config::ConfigHandler::GetDefaultKeyMap() == config::Config::MSIME) {
      EXPECT_TRUE(client_->IsDirectModeCommand(key));
    } else {
      EXPECT_FALSE(client_->IsDirectModeCommand(key));
    }
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("EISU", &key);
    if (config::ConfigHandler::GetDefaultKeyMap() == config::Config::MSIME) {
      EXPECT_TRUE(client_->IsDirectModeCommand(key));
    } else {
      EXPECT_FALSE(client_->IsDirectModeCommand(key));
    }
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("ON", &key);
    key.set_special_key(commands::KeyEvent::ON);
    if (config::ConfigHandler::GetDefaultKeyMap() == config::Config::CHROMEOS) {
      EXPECT_FALSE(client_->IsDirectModeCommand(key));
    } else {
      EXPECT_TRUE(client_->IsDirectModeCommand(key));
    }
  }
}

TEST_F(ClientTest, IsDirectModeCommandFailureTest) {
  // As SetupConnection is not called, SetConfig fails to update the config.

  config::Config config = config::ConfigHandler::DefaultConfig();
  const bool is_kotoeri = (config.session_keymap() == config::Config::KOTOERI);
  config.set_session_keymap(config::Config::ATOK);
  // SetConfig should be failed.
  EXPECT_FALSE(client_->SetConfig(config));
  {
    commands::KeyEvent key;
    KeyParser::ParseKey(is_kotoeri ? "Ctrl Shift r" : "HENKAN", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }
  {
    // Make sure that the keymap is not updated with no connections.
    // "Shift HENKAN" is not a direct mode command in the default keymap.
    commands::KeyEvent key;
    KeyParser::ParseKey("Shift HENKAN", &key);
    EXPECT_FALSE(client_->IsDirectModeCommand(key));
  }
}

TEST_F(ClientTest, IsDirectModeCommandCustomTest) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);

  config::Config config = config::ConfigHandler::DefaultConfig();

  const std::string custom_keymap_table =
      "status\tkey\tcommand\n"
      "DirectInput\tHenkan\tIMEOn\n"
      "DirectInput\tCtrl j\tIMEOn\n"
      "DirectInput\tCtrl k\tIMEOff\n"
      "DirectInput\tCtrl l\tLaunchWordRegisterDialog\n"
      "Precomposition\tCtrl m\tIMEOn\n";

  config.set_session_keymap(config::Config::CUSTOM);
  config.set_custom_keymap_table(custom_keymap_table);
  client_->SetConfig(config);
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("HENKAN", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("EISU", &key);
    EXPECT_FALSE(client_->IsDirectModeCommand(key));
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("ctrl j", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("ctrl k", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("ctrl l", &key);
    EXPECT_TRUE(client_->IsDirectModeCommand(key));
  }
  {
    commands::KeyEvent key;
    KeyParser::ParseKey("ctrl m", &key);
    EXPECT_FALSE(client_->IsDirectModeCommand(key));
  }
}

TEST_F(ClientTest, SetConfig) {
  const int mock_id = 0;
  EXPECT_TRUE(SetupConnection(mock_id));

  config::Config config;
  EXPECT_TRUE(client_->SetConfig(config));
}

TEST_F(ClientTest, SetConfigReportsPersistenceFailure) {
  ASSERT_TRUE(SetupConnection(0));
  config::Config config;
  config.set_incognito_mode(true);
  commands::Output reply;
  reply.set_id(0);
  *reply.mutable_config() = config;
  reply.set_config_update_result(commands::Output::CONFIG_UPDATE_FAILED);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->SetConfig(config));
  reply.set_config_update_result(commands::Output::CONFIG_UPDATE_SUCCESS);
  SetMockOutput(reply);
  EXPECT_TRUE(client_->SetConfig(config));
  reply.set_error_code(commands::Output::SESSION_FAILURE);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->SetConfig(config));
}

TEST_F(ClientTest, ClearNagamochiHistoryRequiresServerAcknowledgement) {
  ASSERT_TRUE(SetupConnection(123));
  commands::Output reply;
  reply.set_id(0);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearNagamochiHistory());
  reply.set_error_code(commands::Output::SESSION_FAILURE);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearNagamochiHistory());
  reply.set_error_code(commands::Output::SESSION_SUCCESS);
  SetMockOutput(reply);
  ASSERT_TRUE(client_->ClearNagamochiHistory());
  commands::Input generated;
  GetGeneratedInput(&generated);
  EXPECT_EQ(generated.type(), commands::Input::CLEAR_NAGAMOCHI_HISTORY);
  EXPECT_FALSE(generated.has_config());
}

TEST_F(ClientTest, TemporaryFeedbackErasureRequiresSpecificAcknowledgement) {
  ASSERT_TRUE(SetupConnection(123));
  commands::Output reply;
  reply.set_id(0);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearZenzSessionFeedback());
  reply.set_error_code(commands::Output::SESSION_SUCCESS);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearZenzSessionFeedback());
  reply.set_zenz_session_feedback_cleared(false);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearZenzSessionFeedback());
  reply.set_zenz_session_feedback_cleared(true);
  reply.set_error_code(commands::Output::SESSION_FAILURE);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearZenzSessionFeedback());
  reply.clear_error_code();
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearZenzSessionFeedback());
  reply.set_error_code(commands::Output::SESSION_SUCCESS);
  SetMockOutput(reply);
  ASSERT_TRUE(client_->ClearZenzSessionFeedback());
  commands::Input generated;
  GetGeneratedInput(&generated);
  EXPECT_EQ(generated.type(), commands::Input::CLEAR_ZENZ_SESSION_FEEDBACK);
  EXPECT_FALSE(generated.has_config());
}

TEST_F(ClientTest, ProfileFeedbackErasureRequiresSpecificAcknowledgement) {
  ASSERT_TRUE(SetupConnection(123));
  commands::Output reply;
  reply.set_id(0);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearLinuxProfileFeedback());
  reply.set_error_code(commands::Output::SESSION_SUCCESS);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearLinuxProfileFeedback());
  reply.set_linux_profile_feedback_cleared(false);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearLinuxProfileFeedback());
  reply.set_linux_profile_feedback_cleared(true);
  reply.set_error_code(commands::Output::SESSION_FAILURE);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearLinuxProfileFeedback());
  reply.clear_error_code();
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearLinuxProfileFeedback());
  reply.set_error_code(commands::Output::SESSION_SUCCESS);
  SetMockOutput(reply);
  ASSERT_TRUE(client_->ClearLinuxProfileFeedback());
  commands::Input generated;
  GetGeneratedInput(&generated);
  EXPECT_EQ(generated.type(), commands::Input::CLEAR_LINUX_PROFILE_FEEDBACK);
  EXPECT_FALSE(generated.has_config());
}

TEST_F(ClientTest, ProfileUsageRequiresConsistentCounters) {
  ASSERT_TRUE(SetupConnection(123));
  commands::Output reply;
  reply.set_id(0);
  reply.set_error_code(commands::Output::SESSION_SUCCESS);
  commands::LinuxProfileFeedbackStatus result;
  result.set_used(123);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->GetLinuxProfileFeedbackStatus(&result));
  EXPECT_FALSE(result.has_used());
  auto* status = reply.mutable_linux_profile_feedback_status();
  status->set_capacity(128);
  status->set_used(128);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->GetLinuxProfileFeedbackStatus(&result));
  status->set_manual_blocks(129);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->GetLinuxProfileFeedbackStatus(&result));
  status->set_used(129);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->GetLinuxProfileFeedbackStatus(&result));
  status->set_used(128);
  status->set_manual_blocks(17);
  SetMockOutput(reply);
  ASSERT_TRUE(client_->GetLinuxProfileFeedbackStatus(&result));
  EXPECT_EQ(result.used(), 128);
  EXPECT_EQ(result.manual_blocks(), 17);
  commands::Input generated;
  GetGeneratedInput(&generated);
  EXPECT_EQ(generated.type(), commands::Input::GET_LINUX_PROFILE_FEEDBACK_STATUS);
  EXPECT_FALSE(generated.has_context());
  reply.set_error_code(commands::Output::SESSION_FAILURE);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->GetLinuxProfileFeedbackStatus(&result));
  EXPECT_FALSE(result.has_used());
}

TEST_F(ClientTest, SavedObservationEraseCannotFallBackToFullErase) {
  ASSERT_TRUE(SetupConnection(123));
  commands::Output reply;
  reply.set_id(0);
  reply.set_error_code(commands::Output::SESSION_SUCCESS);
  reply.set_linux_profile_feedback_cleared(true);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearLinuxProfileObservations());
  reply.clear_linux_profile_feedback_cleared();
  reply.set_linux_profile_observations_cleared(true);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearLinuxProfileFeedback());
  SetMockOutput(reply);
  EXPECT_TRUE(client_->ClearLinuxProfileObservations());
  commands::Input generated;
  GetGeneratedInput(&generated);
  EXPECT_EQ(generated.type(), commands::Input::CLEAR_LINUX_PROFILE_OBSERVATIONS);
  reply.set_error_code(commands::Output::SESSION_FAILURE);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearLinuxProfileObservations());
}

TEST_F(ClientTest, SelectiveFeedbackEraseRequiresItsOwnAcknowledgement) {
  ASSERT_TRUE(SetupConnection(123));
  commands::Output reply;
  reply.set_id(0);
  reply.set_error_code(commands::Output::SESSION_SUCCESS);
  reply.set_zenz_session_feedback_cleared(true);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearZenzSessionObservations());
  reply.clear_zenz_session_feedback_cleared();
  reply.set_zenz_session_observations_cleared(true);
  reply.set_error_code(commands::Output::SESSION_FAILURE);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->ClearZenzSessionObservations());
  reply.set_error_code(commands::Output::SESSION_SUCCESS);
  SetMockOutput(reply);
  ASSERT_TRUE(client_->ClearZenzSessionObservations());
  commands::Input generated;
  GetGeneratedInput(&generated);
  EXPECT_EQ(generated.type(), commands::Input::CLEAR_ZENZ_SESSION_OBSERVATIONS);
  EXPECT_FALSE(generated.has_config());
  EXPECT_FALSE(generated.has_context());
}

TEST_F(ClientTest, CompareAndSetConfigRequiresExplicitAcknowledgement) {
  ASSERT_TRUE(SetupConnection(0));
  config::Config expected;
  config::Config pending;
  pending.set_use_emoji_conversion(true);
  config::Config committed;
  committed.set_verbose_level(42);
  commands::Output reply;
  reply.set_id(0);
  *reply.mutable_config() = pending;
  reply.mutable_config()->mutable_general_config()->set_last_modified_time(123);
  SetMockOutput(reply);
  EXPECT_EQ(client_->CompareAndSetConfig(expected, pending, &committed),
            commands::Output::CONFIG_UPDATE_UNKNOWN);
  EXPECT_EQ(committed.verbose_level(), 42);
  reply.set_config_update_result(commands::Output::CONFIG_UPDATE_FAILED);
  SetMockOutput(reply);
  EXPECT_EQ(client_->CompareAndSetConfig(expected, pending, &committed),
            commands::Output::CONFIG_UPDATE_FAILED);
  EXPECT_EQ(committed.verbose_level(), 42);
  reply.set_config_update_result(commands::Output::CONFIG_UPDATE_CONFLICT);
  SetMockOutput(reply);
  EXPECT_EQ(client_->CompareAndSetConfig(expected, pending, &committed),
            commands::Output::CONFIG_UPDATE_CONFLICT);
  EXPECT_EQ(committed.verbose_level(), 42);
  reply.set_config_update_result(commands::Output::CONFIG_UPDATE_SUCCESS);
  SetMockOutput(reply);
  ASSERT_EQ(client_->CompareAndSetConfig(expected, pending, &committed),
            commands::Output::CONFIG_UPDATE_SUCCESS);
  EXPECT_EQ(committed.SerializeAsString(), reply.config().SerializeAsString());
  commands::Input generated;
  GetGeneratedInput(&generated);
  EXPECT_EQ(generated.type(), commands::Input::COMPARE_AND_SET_CONFIG);
  ASSERT_TRUE(generated.has_expected_config());
  EXPECT_EQ(generated.expected_config().SerializeAsString(),
            expected.SerializeAsString());
  EXPECT_EQ(generated.config().SerializeAsString(), pending.SerializeAsString());
  reply.clear_config();
  SetMockOutput(reply);
  EXPECT_EQ(client_->CompareAndSetConfig(expected, pending, &committed),
            commands::Output::CONFIG_UPDATE_UNKNOWN);
}

TEST_F(ClientTest, GetConfig) {
  const int mock_id = 0;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.mutable_config()->set_verbose_level(2);
  mock_output.mutable_config()->set_incognito_mode(true);
  SetMockOutput(mock_output);

  config::Config config;
  EXPECT_TRUE(client_->GetConfig(&config));

  EXPECT_EQ(config.verbose_level(), 2);
  EXPECT_EQ(config.incognito_mode(), true);
}

TEST_F(ClientTest, DictionaryCostLookupFailureClearsOldResults) {
  commands::DictionaryCostLookupResult result;
  result.add_entries()->set_value("stale");
  EXPECT_FALSE(client_->LookupDictionaryCostEntries("", 1, &result));
  EXPECT_EQ(result.entries_size(), 0);

  result.add_entries()->set_value("stale");
  EXPECT_FALSE(client_->LookupDictionaryCostEntries(
      std::string("\xC0\xAF", 2), 1, &result));
  EXPECT_EQ(result.entries_size(), 0);

  result.add_entries()->set_value("stale");
  EXPECT_FALSE(client_->LookupDictionaryCostEntries(
      std::string(301, 'a'), 1, &result));
  EXPECT_EQ(result.entries_size(), 0);

  result.add_entries()->set_value("stale");
  EXPECT_FALSE(client_->LookupDictionaryCostEntries("きょうと", 0, &result));
  EXPECT_EQ(result.entries_size(), 0);
  EXPECT_FALSE(client_->LookupDictionaryCostEntries("きょうと", 1, nullptr));
}

TEST_F(ClientTest, DictionaryCostLookupAcceptsValidBoundedResponse) {
  const int mock_id = 123;
  ASSERT_TRUE(SetupConnection(mock_id));
  commands::Output mock_output;
  mock_output.set_id(mock_id);
  auto* entry = mock_output.mutable_dictionary_cost_lookup_result()
                    ->add_entries();
  entry->set_source(commands::DictionaryCostEntry::SYSTEM);
  entry->set_reading("きょうと");
  entry->set_value("京都");
  entry->set_cost(4000);
  SetMockOutput(mock_output);

  commands::DictionaryCostLookupResult result;
  ASSERT_TRUE(client_->LookupDictionaryCostEntries("きょうと", 1, &result));
  ASSERT_EQ(result.entries_size(), 1);
  EXPECT_EQ(result.entries(0).value(), "京都");
  EXPECT_EQ(result.entries(0).cost(), 4000);
  commands::Input generated;
  GetGeneratedInput(&generated);
  EXPECT_EQ(generated.type(), commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES);
  EXPECT_EQ(generated.dictionary_cost_lookup_request().reading(), "きょうと");
  EXPECT_EQ(
      generated.dictionary_cost_lookup_request().max_entries_per_source(), 1);

  // Simulate a missing reply payload and verify stale results are discarded.
  mock_output.clear_dictionary_cost_lookup_result();
  SetMockOutput(mock_output);
  EXPECT_FALSE(client_->LookupDictionaryCostEntries("きょうと", 1, &result));
  EXPECT_EQ(result.entries_size(), 0);
}

TEST_F(ClientTest, DictionaryCostLookupRejectsOversizedResponse) {
  const int mock_id = 123;
  ASSERT_TRUE(SetupConnection(mock_id));
  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.mutable_dictionary_cost_lookup_result()
      ->add_entries()
      ->set_value(std::string(300 * 1024, 'x'));
  SetMockOutput(mock_output);

  commands::DictionaryCostLookupResult result;
  result.add_entries()->set_value("stale");
  EXPECT_FALSE(client_->LookupDictionaryCostEntries("きょうと", 1, &result));
  EXPECT_EQ(result.entries_size(), 0);
}

TEST_F(ClientTest, EnableCascadingWindow) {
  const int mock_id = 0;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  SetMockOutput(mock_output);
  EXPECT_TRUE(client_->EnsureConnection());

  client_->NoOperation();
  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_FALSE(input.has_config());

  client_->EnableCascadingWindow(false);
  client_->NoOperation();
  GetGeneratedInput(&input);
  ASSERT_TRUE(input.has_config());
  ASSERT_TRUE(input.config().has_use_cascading_window());
  EXPECT_FALSE(input.config().use_cascading_window());

  client_->EnableCascadingWindow(true);
  client_->NoOperation();
  GetGeneratedInput(&input);
  ASSERT_TRUE(input.has_config());
  ASSERT_TRUE(input.config().has_use_cascading_window());
  EXPECT_TRUE(input.config().use_cascading_window());

  client_->NoOperation();
  GetGeneratedInput(&input);
  ASSERT_TRUE(input.has_config());
  EXPECT_TRUE(input.config().has_use_cascading_window());
}

TEST_F(ClientTest, VersionMismatch) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::KeyEvent key_event;
  key_event.set_special_key(commands::KeyEvent::ENTER);

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);

  // Suddenly, connects to a different server
  client_factory_->SetServerProtocolVersion(IPC_PROTOCOL_VERSION + 1);
  commands::Output output;
  EXPECT_FALSE(client_->SendKey(key_event, &output));
  EXPECT_FALSE(client_->EnsureConnection());
  EXPECT_EQ(1, server_launcher_->error_count(
                   ServerLauncherInterface::SERVER_VERSION_MISMATCH));
}

TEST_F(ClientTest, ProtocolUpdate) {
  server_launcher_->set_start_server_result(true);

  const int mock_id = 0;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  SetMockOutput(mock_output);
  EXPECT_TRUE(client_->EnsureConnection());

  server_launcher_->set_force_terminate_server_called(false);
  server_launcher_->set_force_terminate_server_result(true);
  server_launcher_->set_start_server_called(false);

  // Now connecting to an old server
  client_factory_->SetServerProtocolVersion(IPC_PROTOCOL_VERSION - 1);
  // after start server, protocol version becomes the same
  server_launcher_->set_server_protocol_version(IPC_PROTOCOL_VERSION);

  EXPECT_TRUE(client_->EnsureSession());
  EXPECT_TRUE(server_launcher_->start_server_called());
  EXPECT_TRUE(server_launcher_->force_terminate_server_called());
}

TEST_F(ClientTest, ProtocolUpdateFailSameBinary) {
  server_launcher_->set_start_server_result(true);

  const int mock_id = 0;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  SetMockOutput(mock_output);
  EXPECT_TRUE(client_->EnsureConnection());

  server_launcher_->set_force_terminate_server_called(false);
  server_launcher_->set_force_terminate_server_result(true);
  server_launcher_->set_start_server_called(false);

  EXPECT_FALSE(server_launcher_->start_server_called());

  // version is updated after restart the server
  client_factory_->SetServerProtocolVersion(IPC_PROTOCOL_VERSION - 1);
  // even after server reboot, protocol version is old
  server_launcher_->set_server_protocol_version(IPC_PROTOCOL_VERSION - 1);
  server_launcher_->set_mock_after_start_server(mock_output);
  EXPECT_FALSE(client_->EnsureSession());
  EXPECT_TRUE(server_launcher_->start_server_called());
  EXPECT_TRUE(server_launcher_->force_terminate_server_called());
  EXPECT_FALSE(client_->EnsureConnection());
  EXPECT_EQ(1, server_launcher_->error_count(
                   ServerLauncherInterface::SERVER_BROKEN_MESSAGE));
}

TEST_F(ClientTest, ProtocolUpdateFailOnTerminate) {
  server_launcher_->set_start_server_result(true);

  const int mock_id = 0;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  SetMockOutput(mock_output);
  EXPECT_TRUE(client_->EnsureConnection());

  server_launcher_->set_force_terminate_server_called(false);
  server_launcher_->set_force_terminate_server_result(false);
  server_launcher_->set_start_server_called(false);

  EXPECT_FALSE(server_launcher_->start_server_called());

  // version is updated after restart the server
  client_factory_->SetServerProtocolVersion(IPC_PROTOCOL_VERSION - 1);
  // even after server reboot, protocol version is old
  server_launcher_->set_server_protocol_version(IPC_PROTOCOL_VERSION);
  server_launcher_->set_mock_after_start_server(mock_output);
  EXPECT_FALSE(client_->EnsureSession());
  EXPECT_FALSE(server_launcher_->start_server_called());
  EXPECT_TRUE(server_launcher_->force_terminate_server_called());
  EXPECT_FALSE(client_->EnsureConnection());
  EXPECT_EQ(1, server_launcher_->error_count(
                   ServerLauncherInterface::SERVER_BROKEN_MESSAGE));
}

TEST_F(ClientTest, ServerUpdate) {
  SetupProductVersion(-1);  // old version
  server_launcher_->set_start_server_result(true);

  const int mock_id = 0;
  EXPECT_TRUE(SetupConnection(mock_id));

  LOG(ERROR) << Version::GetMozcVersion();

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  SetMockOutput(mock_output);
  EXPECT_TRUE(client_->EnsureConnection());

  server_launcher_->set_start_server_called(false);
  EXPECT_FALSE(server_launcher_->start_server_called());

  // version is updated after restart the server
  server_launcher_->set_product_version_after_start_server(
      Version::GetMozcVersion());
  EXPECT_TRUE(client_->EnsureSession());
  EXPECT_TRUE(server_launcher_->start_server_called());
}

TEST_F(ClientTest, ServerUpdateToNewer) {
  SetupProductVersion(1);  // new version
  server_launcher_->set_start_server_result(true);

  const int mock_id = 0;
  EXPECT_TRUE(SetupConnection(mock_id));

  LOG(ERROR) << Version::GetMozcVersion();

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  SetMockOutput(mock_output);
  EXPECT_TRUE(client_->EnsureConnection());
  server_launcher_->set_start_server_called(false);
  EXPECT_TRUE(client_->EnsureSession());
  EXPECT_FALSE(server_launcher_->start_server_called());
}

TEST_F(ClientTest, ServerUpdateFail) {
  SetupProductVersion(-1);  // old
  server_launcher_->set_start_server_result(true);

  const int mock_id = 0;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  SetMockOutput(mock_output);
  EXPECT_TRUE(client_->EnsureConnection());

  server_launcher_->set_start_server_called(false);
  EXPECT_FALSE(server_launcher_->start_server_called());

  // version is not updated after restart the server
  server_launcher_->set_mock_after_start_server(mock_output);
  EXPECT_FALSE(client_->EnsureSession());
  EXPECT_TRUE(server_launcher_->start_server_called());
  EXPECT_FALSE(client_->EnsureConnection());
  EXPECT_EQ(1, server_launcher_->error_count(
                   ServerLauncherInterface::SERVER_BROKEN_MESSAGE));
}

TEST_F(ClientTest, TranslateProtoBufToMozcToolArgTest) {
  commands::Output output;
  std::string mode = "";

  // If no value is set, we expect to return false
  EXPECT_FALSE(client::Client::TranslateProtoBufToMozcToolArg(output, &mode));
  EXPECT_EQ(mode, "");

  // If NO_TOOL is set, we  expect to return false
  output.set_launch_tool_mode(commands::Output::NO_TOOL);
  EXPECT_FALSE(client::Client::TranslateProtoBufToMozcToolArg(output, &mode));
  EXPECT_EQ(mode, "");

  output.set_launch_tool_mode(commands::Output::CONFIG_DIALOG);
  EXPECT_TRUE(client::Client::TranslateProtoBufToMozcToolArg(output, &mode));
  EXPECT_EQ(mode, "config_dialog");

  output.set_launch_tool_mode(commands::Output::DICTIONARY_TOOL);
  EXPECT_TRUE(client::Client::TranslateProtoBufToMozcToolArg(output, &mode));
  EXPECT_EQ(mode, "dictionary_tool");

  output.set_launch_tool_mode(commands::Output::WORD_REGISTER_DIALOG);
  EXPECT_TRUE(client::Client::TranslateProtoBufToMozcToolArg(output, &mode));
  EXPECT_EQ(mode, "word_register_dialog");
}

TEST_F(ClientTest, DefaultRequestHasRenderableCharacterGroupsTest) {
  const int mock_id = 1;
  EXPECT_TRUE(SetupConnection(mock_id));
  EXPECT_TRUE(client_->EnsureSession());

  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_TRUE(input.has_request());
  EXPECT_EQ(input.request().additional_renderable_character_groups_size(),
            CharacterRenderability::GetSupportedGroups().size());
}

TEST_F(ClientTest, InitRequestForSvsJapaneseTest) {
  const int mock_id = 1;
  EXPECT_TRUE(SetupConnection(mock_id));

  client_->InitRequestForSvsJapanese(true);
  EXPECT_TRUE(client_->EnsureSession());

  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_TRUE(input.has_request());
  EXPECT_TRUE(
      input.request().decoder_experiment_params().variation_character_types() &
      commands::DecoderExperimentParams::SVS_JAPANESE);
}

TEST_F(ClientTest, NoInitRequestForSvsJapaneseTest) {
  const int mock_id = 1;
  EXPECT_TRUE(SetupConnection(mock_id));

  client_->InitRequestForSvsJapanese(false);
  EXPECT_TRUE(client_->EnsureSession());

  commands::Input input;
  GetGeneratedInput(&input);
  EXPECT_TRUE(input.has_request());
  EXPECT_FALSE(
      input.request().decoder_experiment_params().variation_character_types() &
      commands::DecoderExperimentParams::SVS_JAPANESE);
}

#if defined(_WIN32) && !defined(GOOGLE_JAPANESE_INPUT_BUILD) || \
    defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
namespace {

// Only retain observations about synthetic markers, never the log text.
class PlaybackLogProbe final : public absl::LogSink {
 public:
  PlaybackLogProbe() {
    absl::AddLogSink(this);
    mozc::internal::SetConfigVLogLevel(2);
  }
  ~PlaybackLogProbe() override {
    mozc::internal::SetConfigVLogLevel(old_level_);
    absl::RemoveLogSink(this);
  }
  void Send(const absl::LogEntry& entry) override {
    Inspect(entry.text_message());
  }
  void Inspect(absl::string_view text) {
    if (text.find("S1_CANARY_") != absl::string_view::npos) exposed = true;
    if (text.find("Playback failed.") != absl::string_view::npos) error = true;
    if (text.find("Response type: ") != absl::string_view::npos) verbose = true;
  }

  std::atomic<bool> exposed{false};
  std::atomic<bool> error{false};
  std::atomic<bool> verbose{false};

 private:
  const int old_level_ = mozc::internal::GetVLogLevel();
};

// Accept 'a', invalidate the session on 'b', fail replay of 'a', then
// complete or fail the retry of 'b'. Route by command, not IPC call index.
class PlaybackFaultFactory final : public IPCClientFactoryMock {
 public:
  using IPCClientFactoryMock::NewClient;
  std::unique_ptr<IPCClientInterface> NewClient(absl::string_view,
                                                 absl::string_view) override {
    return std::make_unique<Connection>(*this);
  }
  bool fail_retry = true;
  std::string sent;
  std::vector<commands::Input> setup;
  bool retry_control = false;
  std::vector<commands::Input> controls;

 private:
  class Connection final : public IPCClientMock {
   public:
    explicit Connection(PlaybackFaultFactory& factory)
        : IPCClientMock(&factory), factory_(factory) {
      set_connection(true);
      set_server_protocol_version(IPC_PROTOCOL_VERSION);
    }
    bool Call(absl::string_view request, std::string* response,
              absl::Duration) override {
      commands::Input input;
      if (!input.ParseFromString(request)) return false;
      commands::Output output;
      if (input.type() == commands::Input::CREATE_SESSION ||
          input.type() == commands::Input::SET_REQUEST) {
        factory_.setup.push_back(input);
      }
      if (input.type() == commands::Input::CREATE_SESSION) ++factory_.session_;
      output.set_id(factory_.session_);
      if (input.type() == commands::Input::SEND_COMMAND) {
        factory_.controls.push_back(input);
        if (factory_.retry_control && factory_.session_ == 1) output.set_id(0);
      }
      if (input.type() == commands::Input::SEND_KEY) {
        const auto key = static_cast<char>(input.key().key_code());
        factory_.sent.push_back(key);
        EXPECT_EQ(input.id(), factory_.session_);
        EXPECT_EQ(input.key().key_string(), "S1_CANARY_reading");
        EXPECT_EQ(input.context().preceding_text(), "S1_CANARY_context");
        EXPECT_EQ(input.context().following_text(), "S1_CANARY_following");
        if (factory_.session_ == 1 && key == 'b') {
          output.set_id(0);
        } else if (factory_.session_ == 2 &&
                   (key == 'a' || factory_.fail_retry)) {
          return false;
        } else {
          output.set_consumed(true);
          output.mutable_all_candidate_words()->add_candidates()->set_value(
              "S1_CANARY_candidate");
          if (key == 'b') {
            output.mutable_result()->set_type(commands::Result::STRING);
            output.mutable_result()->set_value("S1_CANARY_result");
          }
        }
      }
      if (input.type() == commands::Input::SET_CONFIG) {
        EXPECT_EQ(input.config().nagamochi_reference_text(),
                  "S1_CANARY_reference");
        *output.mutable_config() = input.config();
      }
      return output.SerializeToString(response);
    }

   private:
    PlaybackFaultFactory& factory_;
  };
  uint64_t session_ = 0;
};

class PlaybackPrivacyTest : public testing::TestWithTempUserProfile {
 protected:
  void ExerciseRetry(bool fail_retry) {
    PlaybackFaultFactory factory;
    factory.fail_retry = fail_retry;
    Client client;
    client.SetIPCClientFactory(&factory);
    auto launcher = std::make_unique<TestServerLauncher>(&factory);
    launcher->set_start_server_result(true);
    client.SetServerLauncher(std::move(launcher));
    PlaybackLogProbe logs;
    // Exercise the detector without printing even a synthetic control.
    logs.Inspect("prefix S1_CANARY_positive suffix");
    ASSERT_TRUE(logs.exposed.exchange(false));
    commands::Context context;
    // Exercise the replay path with a replayable key. Linux separately
    // requires private input to bypass this path altogether.
#if !defined(__linux__) || defined(__ANDROID__) || defined(GOOGLE_JAPANESE_INPUT_BUILD)
    context.set_is_private_input(true);
#endif
    context.set_preceding_text("S1_CANARY_context");
    context.set_following_text("S1_CANARY_following");
    commands::KeyEvent key;
    key.set_key_code('a');
    key.set_key_string("S1_CANARY_reading");
    commands::Output output;
    ASSERT_TRUE(client.SendKeyWithContext(key, context, &output));
    ASSERT_EQ(output.all_candidate_words().candidates_size(), 1);
    EXPECT_EQ(output.all_candidate_words().candidates(0).value(),
              "S1_CANARY_candidate");
    config::Config cfg;
    cfg.set_nagamochi_reference_text("S1_CANARY_reference");
    ASSERT_TRUE(client.SetConfig(cfg));
    std::vector<commands::Input> history;
    ClientTestPeer(client).GetHistoryInputs(&history);
    ASSERT_EQ(history.size(), 1);
    key.set_key_code('b');
    EXPECT_EQ(client.SendKeyWithContext(key, context, &output), !fail_retry);
    EXPECT_EQ(factory.sent, "abab");
    if (!fail_retry) {
      EXPECT_EQ(output.result().value(), "S1_CANARY_result");
    }
    ClientTestPeer(client).GetHistoryInputs(&history);
    EXPECT_TRUE(history.empty());
    EXPECT_FALSE(logs.exposed.load());
    // release_build strips logging. Check positive controls in opt and debug.
#if !defined(ABSL_MIN_LOG_LEVEL) || ABSL_MIN_LOG_LEVEL <= 2
    EXPECT_TRUE(logs.error.load());
#endif
#if !defined(ABSL_MIN_LOG_LEVEL) || ABSL_MIN_LOG_LEVEL <= 0
    EXPECT_TRUE(logs.verbose.load());
#endif
  }
};

#if defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
TEST_F(PlaybackPrivacyTest, FieldControlsDeferPreparationEvenOnReconnect) {
  for (auto type : {commands::SessionCommand::TURN_ON_IME,
                    commands::SessionCommand::TURN_OFF_IME,
                    commands::SessionCommand::RESET_CONTEXT}) {
    PlaybackFaultFactory factory;
    factory.retry_control = true;
    Client client;
    client.SetIPCClientFactory(&factory);
    auto launcher = std::make_unique<TestServerLauncher>(&factory);
    launcher->set_start_server_result(true);
    client.SetServerLauncher(std::move(launcher));
    commands::SessionCommand command;
    command.set_type(type);
    commands::Output out;
    ASSERT_TRUE(client.SendCommand(command, &out));
    ASSERT_EQ(factory.controls.size(), 2);
    for (const auto& input : factory.controls) {
      EXPECT_EQ(input.command().type(), type);
      EXPECT_FALSE(input.context().has_is_private_input());
    }
    ASSERT_EQ(factory.setup.size(), 4);
    commands::Context veto;
    veto.set_is_private_input(true);
    for (const auto& input : factory.setup) {
      EXPECT_EQ(input.context().SerializeAsString(), veto.SerializeAsString());
    }
  }
}

TEST_F(PlaybackPrivacyTest, PrivateFirstKeyNeverStoredOrReplayed) {
  for (bool password : {false, true}) {
    PlaybackFaultFactory factory;
    factory.fail_retry = false;
    Client client;
    client.SetIPCClientFactory(&factory);
    auto launcher = std::make_unique<TestServerLauncher>(&factory);
    launcher->set_start_server_result(true);
    client.SetServerLauncher(std::move(launcher));
    PlaybackLogProbe logs;
    commands::Context context;
    if (password) {
      context.set_input_field_type(commands::Context::PASSWORD);
    } else {
      context.set_is_private_input(true);
    }
    // Synthetic transport markers, never a real field or password.
    context.set_preceding_text("S1_CANARY_context");
    context.set_following_text("S1_CANARY_following");
    context.set_revision(9);
    commands::KeyEvent key;
    key.set_key_code('a');
    key.set_key_string("S1_CANARY_reading");
    commands::Output out;
    ASSERT_TRUE(client.SendKeyWithContext(key, context, &out));
    ASSERT_EQ(factory.setup.size(), 2);
    EXPECT_EQ(factory.setup.front().type(), commands::Input::CREATE_SESSION);
    EXPECT_EQ(factory.setup.back().type(), commands::Input::SET_REQUEST);
    commands::Context veto;
    veto.set_is_private_input(true);
    for (const auto& input : factory.setup) {
      EXPECT_EQ(input.context().SerializeAsString(), veto.SerializeAsString());
      EXPECT_FALSE(input.has_key());
    }
    std::vector<commands::Input> history;
    ClientTestPeer(client).GetHistoryInputs(&history);
    EXPECT_TRUE(history.empty());
    key.set_key_code('b');
    EXPECT_FALSE(client.SendKeyWithContext(key, context, &out));
    EXPECT_EQ(factory.sent, "ab");
    EXPECT_EQ(factory.setup.size(), 2);
    EXPECT_FALSE(out.has_result());
    ClientTestPeer(client).GetHistoryInputs(&history);
    EXPECT_TRUE(history.empty());
    EXPECT_FALSE(logs.exposed.load());
  }
}
#endif

TEST_F(PlaybackPrivacyTest, SecurityS1FailedRetryDoesNotCreateSnapshot) {
  const std::string path = FileUtil::JoinPath(
      SystemUtil::GetUserProfileDirectory(), "query_of_death.log");
  ASSERT_TRUE(absl::IsNotFound(FileUtil::FileExists(path)));
  ExerciseRetry(/*fail_retry=*/true);
  EXPECT_TRUE(absl::IsNotFound(FileUtil::FileExists(path)));
}

TEST_F(PlaybackPrivacyTest, SecurityS1FailedRetryPreservesExistingSnapshot) {
  const std::string path = FileUtil::JoinPath(
      SystemUtil::GetUserProfileDirectory(), "query_of_death.log");
  ASSERT_TRUE(absl::IsNotFound(FileUtil::FileExists(path)));
  ASSERT_TRUE(FileUtil::SetContents(path, "synthetic sentinel").ok());
  ExerciseRetry(/*fail_retry=*/true);
  const auto bytes = FileUtil::GetContents(path);
  ASSERT_TRUE(bytes.ok());
  EXPECT_EQ(*bytes, "synthetic sentinel");
}

TEST_F(PlaybackPrivacyTest, SecurityS1SuccessfulRetryPreservesCommit) {
  ExerciseRetry(/*fail_retry=*/false);
  EXPECT_TRUE(absl::IsNotFound(FileUtil::FileExists(FileUtil::JoinPath(
      SystemUtil::GetUserProfileDirectory(), "query_of_death.log"))));
}

}  // namespace
#endif  // Windows and desktop Linux OSS

#if defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
namespace {
class SelectionTransport final : public IPCClientFactoryMock {
 public:
  using IPCClientFactoryMock::NewClient;
  std::unique_ptr<IPCClientInterface> NewClient(absl::string_view,
                                                 absl::string_view) override {
    ++connections;
    return std::make_unique<Connection>(*this);
  }
  int connections = 0;
  int selections = 0;
  int keys = 0;
  int deleted = 0;
  int requests = 0;
  uint64_t session = 0;
  bool busy = true;
  bool wrong_id = false;
  bool fail_request = false;
  bool key_timeout = false;
  bool broken = false;
  absl::Duration edit_limit = absl::ZeroDuration();
  absl::Duration key_limit = absl::ZeroDuration();

 private:
  class Connection final : public IPCClientMock {
   public:
    explicit Connection(SelectionTransport& f) : IPCClientMock(&f), f_(f) {
      set_connection(true);
      set_server_protocol_version(IPC_PROTOCOL_VERSION);
    }
    bool WaitingForReply() const override { return f_.busy; }
    IPCErrorType GetLastIPCError() const override { return IPC_TIMEOUT_ERROR; }
    bool Call(absl::string_view request, std::string* response,
              absl::Duration limit) override {
      using Input = commands::Input;
      Input in;
      if (!in.ParseFromString(request)) return false;
      if (in.type() == Input::CREATE_SESSION) ++f_.session;
      commands::Output out;
      out.set_id(f_.session);
      out.set_consumed(true);
      switch (in.type()) {
        case Input::SET_REQUEST:
          ++f_.requests;
          if (f_.fail_request) return false;
          break;
        case Input::SEND_KEY:
          ++f_.keys;
          f_.key_limit = limit;
          EXPECT_EQ(in.id(), f_.session);
          if (f_.key_timeout) return false;
          break;
        case Input::DELETE_SESSION:
          EXPECT_EQ(in.id(), f_.session);
          ++f_.deleted;
          break;
        case Input::SEND_COMMAND:
          if (in.command().type() == commands::SessionCommand::CONVERT_REVERSE) {
            f_.edit_limit = limit;
            ++f_.selections;
            if (f_.broken) {
              *response = std::string(1, '\xff');
              return true;
            }
            if (f_.busy) return false;
            if (f_.wrong_id) out.set_id(0);
          }
          break;
        default:
          break;
      }
      return out.SerializeToString(response);
    }

   private:
    SelectionTransport& f_;
  };
};

class SelectionRecoveryTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    testing::TestWithTempUserProfile::SetUp();
    client.SetIPCClientFactory(&transport);
    auto launcher = std::make_unique<TestServerLauncher>(&transport);
    launcher->set_start_server_result(true);
    client.SetServerLauncher(std::move(launcher));
    client.set_timeout(absl::Seconds(27));
  }
  bool Key() {
    commands::KeyEvent key;
    key.set_key_code('a');
    return client.SendKey(key, &out);
  }
  bool Edit() {
    commands::SessionCommand command;
    command.set_type(commands::SessionCommand::CONVERT_REVERSE);
    command.set_text("仮名");
    return client.SendCommand(command, &out);
  }
  size_t HistorySize() {
    std::vector<commands::Input> history;
    ClientTestPeer(client).GetHistoryInputs(&history);
    return history.size();
  }
  SelectionTransport transport;
  Client client;
  commands::Output out;
};

TEST_F(SelectionRecoveryTest, DiscardLateReplyBeforeNewSessionWithoutReplay) {
  ASSERT_TRUE(Key());
  ASSERT_EQ(HistorySize(), 1);
  EXPECT_FALSE(Edit());
  EXPECT_FALSE(out.has_consumed());
  EXPECT_EQ(transport.edit_limit, absl::Seconds(3));
  EXPECT_EQ(HistorySize(), 0);
  const int connections = transport.connections;
  for (int i = 0; i < 32; ++i) {
    EXPECT_FALSE(client.EnsureConnection());
    EXPECT_FALSE(client.PingServer());
    EXPECT_FALSE(Key());
  }
  EXPECT_EQ(transport.connections, connections);
  transport.busy = false;
  ASSERT_TRUE(Key());
  EXPECT_EQ(transport.selections, 1);
  EXPECT_EQ(transport.keys, 2);
  EXPECT_EQ(transport.deleted, 1);
  EXPECT_EQ(transport.session, 2);
  EXPECT_EQ(transport.requests, 2);
  EXPECT_EQ(transport.key_limit, absl::Seconds(27));
  EXPECT_EQ(out.id(), 2);
}

TEST_F(SelectionRecoveryTest, IdleSelectionDoesNotEnterPlayback) {
  transport.busy = false;
  ASSERT_TRUE(Key());
  const size_t before = HistorySize();
  ASSERT_GT(before, 0);
  // This transport returns only a consumed acknowledgement.
  ASSERT_TRUE(Edit());
  EXPECT_EQ(HistorySize(), before);
}

TEST_F(SelectionRecoveryTest, SmallerCallerBudgetWins) {
  client.set_timeout(absl::Milliseconds(80));
  EXPECT_FALSE(Edit());
  EXPECT_EQ(transport.edit_limit, absl::Milliseconds(80));
}

TEST_F(SelectionRecoveryTest, InvalidSelectionSessionNeverRetries) {
  transport.busy = false;
  transport.wrong_id = true;
  EXPECT_FALSE(Edit());
  EXPECT_EQ(transport.selections, 1);
  EXPECT_FALSE(out.has_consumed());
  EXPECT_TRUE(Key());
  EXPECT_EQ(transport.session, 2);
  EXPECT_EQ(transport.selections, 1);
}

TEST_F(SelectionRecoveryTest, FieldBoundaryDiscardsSelectionHistory) {
  transport.busy = false;
  for (auto type : {commands::SessionCommand::RESET_CONTEXT,
                    commands::SessionCommand::REVERT}) {
    ASSERT_TRUE(Edit());
    commands::SessionCommand reset;
    reset.set_type(type);
    ASSERT_TRUE(client.SendCommand(reset, &out));
    EXPECT_EQ(HistorySize(), 0);
  }
}

TEST_F(SelectionRecoveryTest, BrokenReplyStaysFatal) {
  transport.broken = true;
  ASSERT_FALSE(Edit());
  EXPECT_FALSE(Key());
  EXPECT_EQ(transport.keys, 0);
}

TEST_F(SelectionRecoveryTest, OrdinaryKeyTimeoutStaysFatal) {
  transport.key_timeout = true;
  ASSERT_FALSE(Key());
  transport.key_timeout = false;
  EXPECT_FALSE(Key());
  EXPECT_EQ(transport.keys, 1);
}

TEST_F(SelectionRecoveryTest, FailedSessionRequestCannotEnableKeys) {
  transport.fail_request = true;
  EXPECT_FALSE(Key());
  EXPECT_EQ(transport.keys, 0);
}
}  // namespace
#endif  // Linux desktop OSS

class SessionPlaybackTestServerLauncher : public ServerLauncherInterface {
 public:
  explicit SessionPlaybackTestServerLauncher(IPCClientFactoryMock* factory)
      : factory_(factory),
        start_server_result_(false),
        start_server_called_(false),
        force_terminate_server_result_(false),
        force_terminate_server_called_(false),
        server_protocol_version_(IPC_PROTOCOL_VERSION) {}

  virtual void Ready() {}
  virtual void Wait() {}
  virtual void Error() {}

  bool StartServer(ClientInterface* client) override {
    if (!response_.empty()) {
      factory_->SetMockResponse(response_);
    }
    if (!product_version_after_start_server_.empty()) {
      factory_->SetServerProductVersion(product_version_after_start_server_);
    }
    factory_->SetServerProtocolVersion(server_protocol_version_);
    start_server_called_ = true;
    return start_server_result_;
  }

  bool ForceTerminateServer(const absl::string_view name) override {
    force_terminate_server_called_ = true;
    return force_terminate_server_result_;
  }

  bool WaitServer(uint32_t pid) override { return true; }

  void OnFatal(ServerLauncherInterface::ServerErrorType type) override {}

  void set_suppress_error_dialog(bool suppress) override {}

  void set_start_server_result(const bool result) {
    start_server_result_ = result;
  }

  std::string server_program() const override { return ""; }

 private:
  IPCClientFactoryMock* factory_;
  bool start_server_result_;
  bool start_server_called_;
  bool force_terminate_server_result_;
  bool force_terminate_server_called_;
  uint32_t server_protocol_version_;
  std::string response_;
  std::string product_version_after_start_server_;
  absl::flat_hash_map<int, int> error_map_;
};

class SessionPlaybackTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ipc_client_factory_ = std::make_unique<IPCClientFactoryMock>();
    ipc_client_ = ipc_client_factory_->NewClient("");
    client_ = std::make_unique<Client>();
    client_->SetIPCClientFactory(ipc_client_factory_.get());
    auto server_launcher = std::make_unique<SessionPlaybackTestServerLauncher>(
        ipc_client_factory_.get());
    server_launcher_ = server_launcher.get();
    client_->SetServerLauncher(std::move(server_launcher));
  }

  void TearDown() override {
    client_.reset();
    ipc_client_factory_.reset();
  }

  bool SetupConnection(const int id) {
    ipc_client_factory_->SetConnection(true);
    ipc_client_factory_->SetResult(true);
    ipc_client_factory_->SetServerProductVersion(Version::GetMozcVersion());
    server_launcher_->set_start_server_result(true);

    // TODO(komatsu): Due to the limitation of the testing mock,
    // EnsureConnection should be explicitly called before calling
    // SendKey.  Fix the testing mock.
    commands::Output mock_output;
    mock_output.set_id(id);
    SetMockOutput(mock_output);
    return client_->EnsureConnection();
  }

  void SetMockOutput(const commands::Output& mock_output) {
    std::string response;
    mock_output.SerializeToString(&response);
    ipc_client_factory_->SetMockResponse(response);
  }

  ClientTestPeer client_peer() { return ClientTestPeer(*client_); }

  std::unique_ptr<IPCClientFactoryMock> ipc_client_factory_;
  std::unique_ptr<IPCClientInterface> ipc_client_;
  std::unique_ptr<Client> client_;
  SessionPlaybackTestServerLauncher* server_launcher_;
};

// b/2797557
TEST_F(SessionPlaybackTest, PushAndResetHistoryWithNoModeTest) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::KeyEvent key_event;
  key_event.set_special_key(commands::KeyEvent::ENTER);

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);

  commands::Output output;
  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  std::vector<commands::Input> history;
  client_peer().GetHistoryInputs(&history);
  EXPECT_EQ(history.size(), 1);

  mock_output.Clear();
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  mock_output.mutable_result()->set_type(commands::Result::STRING);
  mock_output.mutable_result()->set_value("output");
  EXPECT_FALSE(mock_output.has_mode());
  SetMockOutput(mock_output);
  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  // history should be reset.
  client_peer().GetHistoryInputs(&history);
  EXPECT_EQ(history.size(), 0);
}

// b/2797557
TEST_F(SessionPlaybackTest, PushAndResetHistoryWithModeTest) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::KeyEvent key_event;
  key_event.set_special_key(commands::KeyEvent::ENTER);
  key_event.set_mode(commands::HIRAGANA);
  key_event.set_activated(true);

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  mock_output.set_mode(commands::HIRAGANA);
  SetMockOutput(mock_output);

  commands::Output output;
  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());
  EXPECT_TRUE(output.has_mode());
  EXPECT_EQ(output.mode(), commands::HIRAGANA);

  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());
  EXPECT_TRUE(output.has_mode());
  EXPECT_EQ(output.mode(), commands::HIRAGANA);

  std::vector<commands::Input> history;
  client_peer().GetHistoryInputs(&history);
  EXPECT_EQ(history.size(), 2);

  mock_output.Clear();
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  mock_output.mutable_result()->set_type(commands::Result::STRING);
  mock_output.mutable_result()->set_value("output");
  SetMockOutput(mock_output);
  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());
  client_peer().GetHistoryInputs(&history);
#ifdef __APPLE__
  // history is reset, but initializer should be added because the last mode
  // is not DIRECT.
  // TODO(team): fix b/10250883 to remove this special treatment.
  EXPECT_EQ(history.size(), 1);
  // Implicit IMEOn key must be added. See b/2797557 and b/>10250883.
  EXPECT_EQ(history[0].type(), commands::Input::SEND_KEY);
  EXPECT_EQ(history[0].key().special_key(), commands::KeyEvent::ON);
  EXPECT_EQ(history[0].key().mode(), commands::HIRAGANA);
#else   // __APPLE__
  // history is reset, but initializer is not required.
  EXPECT_EQ(history.size(), 0);
#endif  // __APPLE__
}

// b/2797557
TEST_F(SessionPlaybackTest, PushAndResetHistoryWithDirectTest) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::KeyEvent key_event;
  key_event.set_special_key(commands::KeyEvent::ENTER);

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  mock_output.set_mode(commands::DIRECT);
  SetMockOutput(mock_output);

  commands::Output output;
  // Send key twice
  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());
  EXPECT_TRUE(output.has_mode());
  EXPECT_EQ(output.mode(), commands::DIRECT);

  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());
  EXPECT_TRUE(output.has_mode());
  EXPECT_EQ(output.mode(), commands::DIRECT);

  std::vector<commands::Input> history;
  client_peer().GetHistoryInputs(&history);
  EXPECT_EQ(history.size(), 2);

  mock_output.Clear();
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  mock_output.mutable_result()->set_type(commands::Result::STRING);
  mock_output.mutable_result()->set_value("output");
  SetMockOutput(mock_output);
  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  // history is reset, and initializer should not be added.
  client_peer().GetHistoryInputs(&history);
  EXPECT_EQ(history.size(), 0);
}

#if defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
TEST_F(SessionPlaybackTest, PrivacyChangeForgetsKeysEvenOnLostSession) {
  ASSERT_TRUE(SetupConnection(123));
  commands::KeyEvent key;
  key.set_key_code('g');
  commands::Context context;
  context.set_revision(11);
  commands::Output reply;
  reply.set_id(123);
  reply.set_consumed(true);
  reply.mutable_preedit()->set_cursor(0);
  commands::SessionCommand change;
  change.set_type(commands::SessionCommand::RESTRICT_COMPOSITION);
  std::vector<commands::Input> history;
  for (bool lose_session : {false, true}) {
    SetMockOutput(reply);
    commands::Output out;
    ASSERT_TRUE(client_->SendKeyWithContext(key, context, &out));
    client_peer().GetHistoryInputs(&history);
    EXPECT_EQ(history.size(), lose_session ? 0 : 1);
    if (lose_session) {
      reply.set_id(456);
      SetMockOutput(reply);
    }
    context.set_is_private_input(!lose_session);
    EXPECT_EQ(client_->SendCommandWithContext(change, context, &out),
              !lose_session);
    EXPECT_EQ(out.has_preedit(), !lose_session);
    client_peer().GetHistoryInputs(&history);
    EXPECT_TRUE(history.empty());
    commands::Input last;
    ASSERT_TRUE(last.ParseFromString(ipc_client_factory_->GetGeneratedRequest()));
    EXPECT_EQ(last.id(), 123);
    EXPECT_EQ(last.command().type(),
              commands::SessionCommand::RESTRICT_COMPOSITION);
  }
}

TEST_F(SessionPlaybackTest, PrivateKeyRetiresHistoryUntilCompositionEnds) {
  ASSERT_TRUE(SetupConnection(123));
  commands::Context ctx;
  commands::Output reply, out;
  reply.set_id(123);
  reply.set_consumed(true);
  reply.mutable_preedit()->set_cursor(1);
  SetMockOutput(reply);
  commands::KeyEvent key;
  key.set_key_code('g');
  std::vector<commands::Input> history;
  const auto send = [&](bool privacy, int count) {
    ctx.set_is_private_input(privacy);
    ASSERT_TRUE(client_->SendKeyWithContext(key, ctx, &out));
    client_peer().GetHistoryInputs(&history);
    EXPECT_EQ(history.size(), count);
  };
  send(false, 1);
  send(true, 0);
  send(false, 0);  // Still the same private preedit.
  reply.clear_preedit();
  reply.mutable_result()->set_type(commands::Result::STRING);
  reply.mutable_result()->set_value("あ");
  SetMockOutput(reply);
  send(false, 0);
  reply.clear_result();
  reply.mutable_preedit()->set_cursor(1);
  SetMockOutput(reply);
  send(false, 1);  // New public composition can recover normally.
}

TEST_F(SessionPlaybackTest, RestrictedSuffixIsNotReplayedAfterPublicHint) {
  ASSERT_TRUE(SetupConnection(123));
  commands::Context ctx;
  ctx.set_revision(12);
  ctx.set_is_private_input(false);
  commands::Output reply, out;
  reply.set_id(123);
  reply.set_consumed(true);
  reply.mutable_preedit()->set_cursor(1);
  SetMockOutput(reply);
  commands::KeyEvent key;
  key.set_key_code('g');
  ctx.set_is_private_input(true);
  ASSERT_TRUE(client_->SendKeyWithContext(key, ctx, &out));
  ctx.set_is_private_input(false);
  commands::SessionCommand change;
  change.set_type(commands::SessionCommand::RESTRICT_COMPOSITION);
  ASSERT_TRUE(client_->SendCommandWithContext(change, ctx, &out));
  key.set_key_code('h');
  ASSERT_TRUE(client_->SendKeyWithContext(key, ctx, &out));
  std::vector<commands::Input> history;
  client_peer().GetHistoryInputs(&history);
  EXPECT_TRUE(history.empty());
  reply.set_id(456);
  SetMockOutput(reply);
  EXPECT_FALSE(client_->SendKeyWithContext(key, ctx, &out));
  EXPECT_FALSE(out.has_preedit());
  client_peer().GetHistoryInputs(&history);
  EXPECT_TRUE(history.empty());
}
#endif

TEST_F(SessionPlaybackTest, SuppressionOnlyReplaysTheReturnToReading) {
  using Cmd = commands::SessionCommand;
  ASSERT_TRUE(SetupConnection(123));
  Cmd hide;
  hide.set_type(Cmd::SUPPRESS_CANDIDATE);
  hide.set_id(1);
  hide.set_text("哀願");
  hide.set_pin_reading("あいがん");
  hide.set_candidate_page_generation(45);
  commands::Context context;
  context.set_preceding_text("前文");
  commands::Output reply;
  reply.set_id(123);
  reply.set_consumed(true);
  reply.mutable_preedit()->set_cursor(0);
  commands::Output output;
  SetMockOutput(reply);
  ASSERT_TRUE(client_->SendCommandWithContext(hide, context, &output));
  std::vector<commands::Input> history;
  client_peer().GetHistoryInputs(&history);
  EXPECT_TRUE(history.empty());

  reply.set_candidate_suppressed(true);
  SetMockOutput(reply);
  ASSERT_TRUE(client_->SendCommandWithContext(hide, context, &output));
  client_peer().GetHistoryInputs(&history);
  ASSERT_EQ(history.size(), 1);
  const auto& recovery = history.front();
  EXPECT_FALSE(recovery.has_context());
  EXPECT_EQ(recovery.type(), commands::Input::SEND_COMMAND);
  EXPECT_EQ(recovery.command().type(), Cmd::RESTORE_SUPPRESSED_READING);
  EXPECT_EQ(recovery.command().pin_reading(), "あいがん");
  EXPECT_FALSE(recovery.command().has_id());
  EXPECT_FALSE(recovery.command().has_text());
  EXPECT_FALSE(recovery.command().has_candidate_page_generation());

  reply.set_id(456);  // Simulate loss of the original session.
  SetMockOutput(reply);
  ASSERT_TRUE(client_->SendCommandWithContext(hide, context, &output));
  commands::Input last;
  ASSERT_TRUE(last.ParseFromString(ipc_client_factory_->GetGeneratedRequest()));
  EXPECT_EQ(last.type(), commands::Input::SEND_COMMAND);
  EXPECT_EQ(last.command().type(), Cmd::NONE);
  EXPECT_FALSE(last.command().has_text());
  EXPECT_FALSE(last.command().has_candidate_page_generation());
}

TEST_F(SessionPlaybackTest, TypingSoundRequestNotRetriedOrReplayed) {
  ASSERT_TRUE(SetupConnection(123));
  commands::KeyEvent key;
  key.set_key_code('a');
  commands::Context context;
  context.set_request_typing_sound(true);
  context.set_linux_session_feedback_eligible(true);
  commands::Output mock_output;
  mock_output.set_id(123);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);
  commands::Output output;
  ASSERT_TRUE(client_->SendKeyWithContext(key, context, &output));
  mock_output.set_id(456);  // The existing invalid-session retry path.
  SetMockOutput(mock_output);
  ASSERT_TRUE(client_->SendKeyWithContext(key, context, &output));
  commands::Input last;
  ASSERT_TRUE(last.ParseFromString(ipc_client_factory_->GetGeneratedRequest()));
  EXPECT_EQ(last.type(), commands::Input::SEND_KEY);
  EXPECT_FALSE(last.context().has_request_typing_sound());
  EXPECT_FALSE(last.context().has_linux_session_feedback_eligible());
  std::vector<commands::Input> history;
  client_peer().GetHistoryInputs(&history);
  ASSERT_FALSE(history.empty());
  for (const auto& saved : history) {
    EXPECT_FALSE(saved.context().has_request_typing_sound());
    EXPECT_FALSE(saved.context().has_linux_session_feedback_eligible());
  }
}

TEST_F(SessionPlaybackTest, PlaybackHistoryTest) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::KeyEvent key_event;
  key_event.set_special_key(commands::KeyEvent::ENTER);

  // On Windows, mode initializer should be added if the output contains mode.
  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);

  commands::Output output;
  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  std::vector<commands::Input> history;
  client_peer().GetHistoryInputs(&history);
  EXPECT_EQ(history.size(), 2);

  // Invalid id
  const int new_id = 456;
  mock_output.set_id(new_id);
  SetMockOutput(mock_output);
  EXPECT_TRUE(client_->SendKey(key_event, &output));

#ifndef DEBUG
  // PlaybackHistory and push history
  client_peer().GetHistoryInputs(&history);
  EXPECT_EQ(history.size(), 3);
#else   // DEBUG
  // PlaybackHistory, dump history(including reset), and add last input
  client_peer().GetHistoryInputs(&history);
  EXPECT_EQ(history.size(), 1);
#endif  // DEBUG
}

// b/2797557
TEST_F(SessionPlaybackTest, SetModeInitializerTest) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::KeyEvent key_event;
  key_event.set_special_key(commands::KeyEvent::ENTER);

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  mock_output.set_mode(commands::HIRAGANA);
  SetMockOutput(mock_output);

  commands::Output output;
  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  mock_output.set_mode(commands::DIRECT);
  SetMockOutput(mock_output);

  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());
  EXPECT_TRUE(output.has_mode());
  EXPECT_EQ(output.mode(), commands::DIRECT);

  mock_output.set_mode(commands::FULL_KATAKANA);
  SetMockOutput(mock_output);

  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());
  EXPECT_TRUE(output.has_mode());
  EXPECT_EQ(output.mode(), commands::FULL_KATAKANA);

  std::vector<commands::Input> history;
  client_peer().GetHistoryInputs(&history);
  EXPECT_EQ(history.size(), 3);

  mock_output.Clear();
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  mock_output.mutable_result()->set_type(commands::Result::STRING);
  mock_output.mutable_result()->set_value("output");
  SetMockOutput(mock_output);
  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());
  client_peer().GetHistoryInputs(&history);
#ifdef __APPLE__
  // history is reset, but initializer should be added.
  // TODO(team): fix b/10250883 to remove this special treatment.
  EXPECT_EQ(history.size(), 1);
  EXPECT_EQ(history[0].type(), commands::Input::SEND_KEY);
  EXPECT_EQ(history[0].key().special_key(), commands::KeyEvent::ON);
  EXPECT_EQ(history[0].key().mode(), commands::FULL_KATAKANA);
#else   // __APPLE__
  // history is reset, but initializer is not required.
  EXPECT_EQ(history.size(), 0);
#endif  // __APPLE__
}

TEST_F(SessionPlaybackTest, ConsumedTest) {
  const int mock_id = 123;
  EXPECT_TRUE(SetupConnection(mock_id));

  commands::KeyEvent key_event;
  key_event.set_special_key(commands::KeyEvent::ENTER);

  commands::Output mock_output;
  mock_output.set_id(mock_id);
  mock_output.set_consumed(true);
  SetMockOutput(mock_output);

  commands::Output output;
  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  std::vector<commands::Input> history;
  client_peer().GetHistoryInputs(&history);
  EXPECT_EQ(history.size(), 2);

  mock_output.set_consumed(false);
  SetMockOutput(mock_output);

  EXPECT_TRUE(client_->SendKey(key_event, &output));
  EXPECT_EQ(output.consumed(), mock_output.consumed());

  // Do not push unconsumed input
  client_peer().GetHistoryInputs(&history);
  EXPECT_EQ(history.size(), 2);
}
}  // namespace client
}  // namespace mozc

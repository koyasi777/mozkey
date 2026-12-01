// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "gui/dictionary_cost_inspector/query_client.h"

#include <libproc.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <thread>

#include "absl/time/time.h"
#include "ipc/macos_dictionary_cost_socket.h"
#include "protocol/commands.pb.h"
#include "protocol/dictionary_cost_limits.h"
#include "testing/gunit.h"

namespace mozc::gui::cost_inspector {
namespace {
namespace cost = ipc::dictionary_cost;
using namespace std::chrono_literals;

class MacQueryClientTest : public ::testing::Test {
 protected:
  void SetUp() override {
    char executable[PROC_PIDPATHINFO_MAXSIZE] = {};
    ASSERT_GT(proc_pidpath(getpid(), executable, sizeof(executable)), 0);
    char pattern[] = "/private/tmp/mozkey-cost-client.XXXXXX";
    const char* directory = mkdtemp(pattern);
    ASSERT_NE(directory, nullptr);
    directory_ = directory;
    target_ = {directory_ + "/session.sock", executable, 0};
  }

  void TearDown() override {
    if (directory_.empty()) return;
    unlink((target_.channel + ".lock").c_str());
    rmdir(directory_.c_str());
  }

  QueryOutcome RoundTrip(const QueryTarget& target, const std::string& reply,
                         bool* invoked, std::string* request = nullptr) {
    cost::Listener listener;
    if (!listener.Open(target_.channel)) {
      ADD_FAILURE() << "Private listener initialization failed";
      return {};
    }
    *invoked = false;
    cost::Status server_status = cost::Status::kIoError;
    std::thread worker([&] {
      server_status = listener.ServeOne(
          {target_.server_path, getpid()}, 3s, 3s,
          [&](std::string_view input, std::string* output) {
            *invoked = true;
            if (request != nullptr) *request = std::string(input);
            *output = reply;
            return true;
          });
    });
    QueryOutcome outcome =
        QueryDictionaryCosts(target, "きょうと", 17, absl::Seconds(3));
    worker.join();
    if (outcome.ok()) EXPECT_EQ(server_status, cost::Status::kOk);
    return outcome;
  }

  QueryTarget target_;
  std::string directory_;
};

TEST_F(MacQueryClientTest, InvalidInputAndTarget) {
  for (const std::string& reading : {std::string(), std::string("\xff", 1),
                                     std::string("a\0b", 3), std::string(301, 'a')}) {
    EXPECT_EQ(QueryDictionaryCosts(target_, reading, 1, absl::Seconds(1)).status,
              QueryStatus::kInvalidInput);
  }
  EXPECT_EQ(QueryDictionaryCosts(target_, "あ", 0, absl::Seconds(1)).status,
            QueryStatus::kInvalidInput);
  EXPECT_EQ(QueryDictionaryCosts(target_, "あ", 257, absl::Seconds(1)).status,
            QueryStatus::kInvalidInput);
  EXPECT_EQ(QueryDictionaryCosts(target_, "あ", 1, absl::ZeroDuration()).status,
            QueryStatus::kInvalidInput);
  EXPECT_EQ(QueryDictionaryCosts(target_, "あ", 1, absl::Seconds(11)).status,
            QueryStatus::kInvalidInput);
  auto invalid = target_;
  invalid.channel = "relative.sock";
  EXPECT_EQ(QueryDictionaryCosts(invalid, "あ", 1, absl::Seconds(1)).status,
            QueryStatus::kInvalidTarget);
  invalid = target_;
  invalid.server_path = "relative";
  EXPECT_EQ(QueryDictionaryCosts(invalid, "あ", 1, absl::Seconds(1)).status,
            QueryStatus::kInvalidTarget);
  invalid = target_;
  invalid.expected_pid = std::numeric_limits<uint32_t>::max();
  EXPECT_EQ(QueryDictionaryCosts(invalid, "あ", 1, absl::Seconds(1)).status,
            QueryStatus::kInvalidTarget);
}

TEST_F(MacQueryClientTest, MissingPrivateServer) {
  const auto outcome =
      QueryDictionaryCosts(target_, "あ", 1, absl::Seconds(1));
  EXPECT_EQ(outcome.status, QueryStatus::kServerUnavailable);
  EXPECT_EQ(outcome.connected_server_pid, 0u);
  EXPECT_NE(access(target_.channel.c_str(), F_OK), 0);
  EXPECT_NE(access((target_.channel + ".lock").c_str(), F_OK), 0);
}

TEST_F(MacQueryClientTest, AuthenticatedRequestAndResult) {
  commands::Output reply;
  reply.set_error_code(commands::Output::SESSION_SUCCESS);
  auto* result = reply.mutable_dictionary_cost_lookup_result();
  auto* entry = result->add_entries();
  entry->set_reading("きょうと");
  entry->set_value("京都");
  entry->set_cost(1234);
  entry->set_lid(11);
  entry->set_rid(12);
  entry->set_attributes(1);
  entry->set_source(commands::DictionaryCostEntry::SYSTEM);
  result->set_system_truncated(true);
  bool invoked = false;
  std::string request;
  const auto outcome = RoundTrip(target_, reply.SerializeAsString(), &invoked,
                                 &request);
  ASSERT_TRUE(outcome.ok());
  EXPECT_TRUE(invoked);
  EXPECT_EQ(outcome.connected_server_pid, static_cast<uint32_t>(getpid()));
  EXPECT_EQ(outcome.result.SerializeAsString(), result->SerializeAsString());
  commands::Input expected;
  expected.set_type(commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES);
  expected.mutable_dictionary_cost_lookup_request()->set_reading("きょうと");
  expected.mutable_dictionary_cost_lookup_request()->set_max_entries_per_source(17);
  EXPECT_EQ(request, expected.SerializeAsString());
}

TEST_F(MacQueryClientTest, WrongPeerRejectedBeforeRequest) {
  bool invoked = false;
  auto wrong = target_;
  wrong.server_path = "/nonexistent/mozkey-cost-client";
  auto outcome = RoundTrip(wrong, "unused", &invoked);
  EXPECT_EQ(outcome.status, QueryStatus::kPeerMismatch);
  EXPECT_EQ(outcome.connected_server_pid, 0u);
  EXPECT_FALSE(invoked);
  wrong = target_;
  wrong.expected_pid = getpid() == 1 ? 2 : 1;
  outcome = RoundTrip(wrong, "unused", &invoked);
  EXPECT_EQ(outcome.status, QueryStatus::kPeerMismatch);
  EXPECT_EQ(outcome.connected_server_pid, 0u);
  EXPECT_FALSE(invoked);
}

TEST_F(MacQueryClientTest, EmptyResultAndRejectedResponse) {
  bool invoked = false;
  commands::Output reply;
  reply.set_error_code(commands::Output::SESSION_SUCCESS);
  reply.mutable_dictionary_cost_lookup_result();
  auto outcome = RoundTrip(target_, reply.SerializeAsString(), &invoked);
  EXPECT_TRUE(outcome.ok());
  EXPECT_EQ(outcome.result.entries_size(), 0);
  reply.clear_dictionary_cost_lookup_result();
  outcome = RoundTrip(target_, reply.SerializeAsString(), &invoked);
  EXPECT_EQ(outcome.status, QueryStatus::kServerRejected);
  reply.set_error_code(commands::Output::SESSION_FAILURE);
  outcome = RoundTrip(target_, reply.SerializeAsString(), &invoked);
  EXPECT_EQ(outcome.status, QueryStatus::kServerRejected);
}

TEST_F(MacQueryClientTest, MalformedAndOversizedResult) {
  bool invoked = false;
  auto outcome = RoundTrip(target_, std::string("\x80", 1), &invoked);
  EXPECT_EQ(outcome.status, QueryStatus::kMalformedResponse);
  EXPECT_EQ(outcome.result.entries_size(), 0);
  commands::Output reply;
  reply.set_error_code(commands::Output::SESSION_SUCCESS);
  reply.mutable_dictionary_cost_lookup_result()->add_entries()->set_value(
      std::string(commands::kDictionaryCostMaxResponseBytes, 'x'));
  ASSERT_GT(reply.dictionary_cost_lookup_result().ByteSizeLong(),
            commands::kDictionaryCostMaxResponseBytes);
  ASSERT_LE(reply.ByteSizeLong(), cost::kMaxReplyBytes);
  outcome = RoundTrip(target_, reply.SerializeAsString(), &invoked);
  EXPECT_EQ(outcome.status, QueryStatus::kMalformedResponse);
  EXPECT_EQ(outcome.result.entries_size(), 0);
}

}  // namespace
}  // namespace mozc::gui::cost_inspector

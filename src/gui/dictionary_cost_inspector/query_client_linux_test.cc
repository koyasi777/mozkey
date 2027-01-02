// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "gui/dictionary_cost_inspector/query_client.h"

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>

#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "ipc/ipc.h"
#include "protocol/commands.pb.h"
#include "protocol/dictionary_cost_limits.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc::gui::cost_inspector {
namespace {

constexpr char kChannel[] = "cost_linux_test";

class TestPeer final : public IPCServer {
 public:
  TestPeer() : IPCServer(kChannel, 8, absl::Seconds(2)) {}

  bool Process(absl::string_view request, std::string* reply) override {
    reply->clear();
    if (request.empty()) return true;  // Peer assertion closed before send.
    if (request == "stop") return false;
    ++queries;
    commands::Input in;
    if (!in.ParseFromString(request) ||
        in.type() != commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES ||
        !in.has_dictionary_cost_lookup_request() || in.has_id()) {
      return true;
    }
    const auto& reading = in.dictionary_cost_lookup_request().reading();
    if (reading == "slow") {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    } else if (reading == "large") {
      reply->assign(commands::kDictionaryCostMaxResponseBytes + 4097, 'x');
      return true;
    } else if (reading == "bad") {
      *reply = "invalid";
      return true;
    }
    commands::Output out;
    if (reading == "reject") {
      out.set_error_code(commands::Output::SESSION_FAILURE);
    } else {
      out.set_error_code(commands::Output::SESSION_SUCCESS);
      out.mutable_dictionary_cost_lookup_result();
    }
    return out.SerializeToString(reply);
  }
  std::atomic<int> queries = 0;
};

class LinuxQueryTest : public testing::TestWithTempUserProfile {};

TEST_F(LinuxQueryTest, NeverSendToUnpinnedPeerAndBoundReply) {
  const QueryTarget peer{kChannel, std::filesystem::read_symlink("/proc/self/exe").string(),
                         static_cast<uint32_t>(getpid())};
  const auto query = [](const QueryTarget& target, absl::string_view text) {
    return QueryDictionaryCosts(target, text, 1, absl::Seconds(3));
  };
  EXPECT_EQ(query(peer, "none").status, QueryStatus::kServerUnavailable);
  EXPECT_EQ(query(peer, "").status, QueryStatus::kInvalidInput);
  TestPeer server;
  ASSERT_TRUE(server.Connected());
  server.LoopAndReturn();
  QueryTarget wrong = peer;
  ++wrong.expected_pid;
  EXPECT_EQ(query(wrong, "pid").status, QueryStatus::kPeerMismatch);
  wrong = peer;
  wrong.server_path += ".different";
  EXPECT_EQ(query(wrong, "image").status, QueryStatus::kPeerMismatch);
  const auto success = query(peer, "はし");
  EXPECT_TRUE(success.ok());
  EXPECT_EQ(success.connected_server_pid, peer.expected_pid);
  EXPECT_EQ(server.queries.load(), 1);
  EXPECT_EQ(query(peer, "reject").status, QueryStatus::kServerRejected);
  EXPECT_EQ(query(peer, "bad").status, QueryStatus::kMalformedResponse);
  EXPECT_EQ(query(peer, "large").status, QueryStatus::kMalformedResponse);
  EXPECT_EQ(QueryDictionaryCosts(peer, "slow", 1, absl::Milliseconds(30)).status,
            QueryStatus::kTransportError);
  EXPECT_TRUE(query(peer, "after").ok());
  IPCClient stop(peer.channel, peer.server_path);
  std::string unused;
  stop.Call("stop", &unused, absl::Seconds(3));
  server.Wait();
}

}  // namespace
}  // namespace mozc::gui::cost_inspector

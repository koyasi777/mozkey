// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/worker.h"

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <utility>

#include "mitsume/protocol.h"
#include "testing/gunit.h"

namespace mozc::mitsume {
namespace {

constexpr char kReply[] =
    R"({"version":2,"id":7,"surfaces":["橋","箸"],"scores":[-3.2,-6]})";

TEST(MitsumeProtocolTest, OnlyExactSurfacesAndApprovedContext) {
  EXPECT_TRUE(ParseReady(
      R"({"version":2,"event":"ready","model":"mitsume-v1-nano","backend":"cpu"})"));
  EXPECT_FALSE(ParseReady(
      R"({"version":1,"event":"ready","model":"mitsume-v1-nano","backend":"cpu"})"));
  EXPECT_FALSE(ParseReady(
      R"({"version":2,"event":"ready","model":"other","backend":"cpu"})"));
  const Query q{"はし", "川に架かる", {"橋", "箸"}};
  const auto request = MakeRequest(7, q);
  ASSERT_FALSE(request.empty());
  EXPECT_EQ(request.back(), '\n');
  for (auto name :
       {"personalization", "user_lexicon", "reading", "はし", "limit"}) {
    EXPECT_EQ(request.find(name), std::string::npos);
  }
  EXPECT_TRUE(MakeRequest(0, q).empty());
  EXPECT_TRUE(MakeRequest(7, {"はs", "", q.surfaces}).empty());
  EXPECT_TRUE(
      MakeRequest(7, {"はし", std::string(25, 'x'), q.surfaces}).empty());
  for (auto paths : std::vector<std::vector<std::string>>{
           {},
           {"橋"},
           {"橋", "橋"},
           {"橋", ""},
           {"橋", "x\ny"},
           {"橋", std::string(65, 'x')},
           {"橋", std::string("x\0y", 3)},
           {"a", "b", "c", "d", "e", "f", "g", "h", "i"}})
    EXPECT_TRUE(MakeRequest(7, {"はし", "", paths}).empty());
  const auto result = ParseEvidence(kReply, 7, q);
  ASSERT_NE(result, nullptr);
  EXPECT_TRUE(result->Matches(q.reading, q.surfaces));
  EXPECT_EQ(result->scores.at(0), -3.2);
  EXPECT_EQ(result->scores.at(1), -6);
}

TEST(MitsumeProtocolTest, QuantityInsideKanaReading) {
  for (const auto* key : {"くるま1だい", "くるま１０だい", "ほん123さつ"})
    EXPECT_FALSE(MakeRequest(7, {key, "", {"車1台", "車1代"}}).empty());
  for (const auto* key :
       {"1", "1だい", "くるま1", "くるま1dai", "くるま1２だい",
        "くるま1だい2こ", "くるま1234だい", "あ1.5い", "あ1-2い"})
    EXPECT_TRUE(MakeRequest(7, {key, "", {"車1台", "車1代"}}).empty());
}

TEST(MitsumeProtocolTest, MalformedOrUnrelatedResponses) {
  const Query q{"はし", "", {"橋", "箸"}};
  EXPECT_FALSE(ParseEvidence(kReply, 8, q));
  EXPECT_FALSE(ParseEvidence(kReply, 7, {"はし", "", {"箸", "橋"}}));
  EXPECT_FALSE(ParseEvidence(std::string(kMaxResponseBytes + 1, 'x'), 7, q));
  auto invalid = [&](std::string from, std::string to) {
    std::string response = kReply;
    const auto pos = response.find(from);
    ASSERT_NE(pos, std::string::npos);
    response.replace(pos, from.size(), to);
    EXPECT_FALSE(ParseEvidence(response, 7, q));
  };
  invalid("-3.2,-6", "-3.2");
  invalid("-3.2,-6", "-3.2,null");
  invalid("-3.2", "\"NaN\"");
  invalid("-3.2", "1e999");
  invalid("橋", "箸");
  invalid("箸", "端");
  invalid("2,\"id\"", "1,\"id\"");
  invalid("7,", "7,\"command\":123,");
}

// Deterministically hold the first conversion across a take and two edits.
// The late result must not become visible through either session's ticket.
struct BarrierBackend final : Backend {
  std::promise<void> entered;
  std::promise<void> release;
  std::promise<std::string> next;
  int calls = 0;

  bool Start() override { return true; }
  void Stop() override {}
  std::shared_ptr<const Evidence> Convert(const Query& query) override {
    if (++calls == 1) {
      entered.set_value();
      release.get_future().wait_for(std::chrono::seconds(5));
    } else if (calls == 2) {
      next.set_value(query.left);
    }
    return std::make_shared<Evidence>(
        Evidence{query.reading, query.surfaces, {0, -1}});
  }
};

TEST(MitsumeWorkerTest, OnlyLatestCanRunAndMissConsumesTicket) {
  auto backend = std::make_unique<BarrierBackend>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend));
  auto first = worker->Submit({"はし", "川", {"橋", "箸"}});
  ASSERT_EQ(gate->entered.get_future().wait_for(std::chrono::seconds(5)),
            std::future_status::ready);
  EXPECT_FALSE(worker->Take(first));
  auto second = worker->Submit({"はし", "橋脚", {"橋", "箸"}});
  auto third = worker->Submit({"はし", "食事", {"橋", "箸"}});
  worker->Discard(second);
  auto next = gate->next.get_future();
  gate->release.set_value();
  ASSERT_EQ(next.wait_for(std::chrono::seconds(5)), std::future_status::ready);
  EXPECT_EQ(next.get(), "食事");
  EXPECT_FALSE(worker->Take(first));
  EXPECT_FALSE(worker->Take(second));
  worker->Reset();
  EXPECT_FALSE(worker->Take(third));
}

TEST(MitsumeWorkerTest, ResetDiscardsInFlightAndPendingWork) {
  auto backend = std::make_unique<BarrierBackend>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend));
  auto first = worker->Submit({"はし", "川", {"橋", "箸"}});
  ASSERT_EQ(gate->entered.get_future().wait_for(std::chrono::seconds(5)),
            std::future_status::ready);
  auto pending = worker->Submit({"はし", "食事", {"橋", "箸"}});
  worker->Reset();
  EXPECT_FALSE(worker->Take(first));
  EXPECT_FALSE(worker->Take(pending));
  auto next = gate->next.get_future();
  worker->Submit({"はし", "新規", {"橋", "箸"}});
  gate->release.set_value();
  ASSERT_EQ(next.wait_for(std::chrono::seconds(5)), std::future_status::ready);
  EXPECT_EQ(next.get(), "新規");
}
}  // namespace
}  // namespace mozc::mitsume

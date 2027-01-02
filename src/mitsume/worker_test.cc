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
           {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m",
            "n", "o", "p", "q"}})
    EXPECT_TRUE(MakeRequest(7, {"はし", "", paths}).empty());
  const auto result = ParseEvidence(kReply, 7, q);
  ASSERT_NE(result, nullptr);
  EXPECT_TRUE(result->Matches(q.reading, q.surfaces));
  EXPECT_EQ(result->scores.at(0), -3.2);
  EXPECT_EQ(result->scores.at(1), -6);
}

TEST(MitsumeProtocolTest, ShiftLiteralStaysServerSide) {
  Query q{"きょうGPT", "", {"今日GPT", "京GPT"}, Model::kNano,
          {{3, "GPT", "GPT"}}};
  const auto wire = MakeRequest(7, q);
  ASSERT_FALSE(wire.empty());
  for (auto* field : {"reading", "きょう", "literals", "start", "spans"})
    EXPECT_EQ(wire.find(field), std::string::npos);
  const auto reply =
      R"({"version":2,"id":7,"surfaces":["今日GPT","京GPT"],"scores":[0,1]})";
  ASSERT_TRUE(ParseEvidence(reply, 7, q));
  q.surfaces[1] = "京GPあT";
  EXPECT_TRUE(MakeRequest(7, q).empty());
  q.surfaces[1] = "京GPT4";
  EXPECT_TRUE(MakeRequest(7, q).empty());
  q.surfaces[1] = "京ＧＰＴ";
  EXPECT_TRUE(MakeRequest(7, q).empty());
  EXPECT_FALSE(ParseEvidence(reply, 7, q));
  q.surfaces = {"今日ＧＰＴ", "京ＧＰＴ"};
  q.literals.front().value = "ＧＰＴ";
  EXPECT_FALSE(MakeRequest(7, q).empty());
  EXPECT_FALSE(ParseEvidence(reply, 7, q));
  q.literals.clear();
  EXPECT_TRUE(MakeRequest(7, q).empty());
}

TEST(MitsumeProtocolTest, MixedReadingsRequireExactProvenance) {
  EXPECT_TRUE(ValidReading("あGいGPT", {{1, "G", "Ｇ"}, {3, "GPT", "GPT"}}));
  EXPECT_TRUE(ValidReading("3Dをみる", {{0, "3D", "３Ｄ"}}));
  EXPECT_FALSE(ValidReading("あGPTk", {{1, "GPT", "GPT"}}));
  EXPECT_FALSE(ValidReading("あGPT", {{1, "GPT", "Gpt"}}));
  EXPECT_FALSE(ValidReading("あGPT", {{1, "G", "G"}, {1, "GPT", "GPT"}}));
  EXPECT_FALSE(ValidReading("あGPT", {{1, "GPT", "GPT"}, {4, "", ""}}));
  EXPECT_FALSE(ValidReading("GPT", {{0, "GPT", "GPT"}}));
  EXPECT_FALSE(ValidReading("あGPT", {{3, "GPT", "GPT"}}));
  EXPECT_FALSE(ValidReading("あGいG", {{3, "G", "G"}, {1, "G", "G"}}));
  EXPECT_FALSE(ValidReading("あG1い", {{1, "G", "G"}}));
  EXPECT_FALSE(ValidReading("あ1Gい", {{2, "G", "G"}}));
  EXPECT_FALSE(ValidReading("あG\n", {{1, "G\n", "G\n"}}));
  EXPECT_FALSE(ValidReading("あい", {{0, "あ", "あ"}}));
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
TEST(MitsumeProtocolTest, StagedScoresBelongToOneMediumQuery) {
  constexpr char ready[] =
      R"({"version":2,"event":"ready","model":"mitsume-v1-medium","backend":"cpu"})";
  EXPECT_TRUE(ParseReady(ready, Model::kMedium));
  EXPECT_FALSE(ParseReady(ready));
  const Query q{"はし", "", {"橋", "箸"}, Model::kMedium};
  constexpr char first[] =
      R"({"version":2,"id":7,"surfaces":["橋","箸"],"scores":[0,1],"more":true})";
  EXPECT_FALSE(ParseEvidence(first, 7, q));
  for (bool reverse : {true, false}) {
    int calls = 0;
    auto result = ScoreQuery(
        7, q,
        [&](auto f) {
          EXPECT_EQ(f->scores[1], 1);
          return reverse;
        },
        [&](std::string& request, std::string* response) {
          if (++calls == 1) {
            *response = first;
          } else {
            EXPECT_EQ(request,
                      reverse ? "{\"version\":2,\"id\":7,\"reverse\":true}\n"
                              : "{\"version\":2,\"id\":7,\"reverse\":false}\n");
            EXPECT_EQ(response != nullptr, reverse);
            if (response) *response = kReply;
          }
          return true;
        });
    ASSERT_TRUE(result);
    EXPECT_EQ(calls, 2);
    EXPECT_EQ(result->scores[1], reverse ? -6 : 1);
  }
  for (auto model : {Model::kNano, Model::kMedium}) {
    auto batch = q;
    batch.model = model;
    int calls = 0;
    EXPECT_FALSE(
        ScoreQuery(7, batch, {}, [&](std::string&, std::string* reply) {
          ++calls;
          *reply = first;
          return true;
        }));
    EXPECT_EQ(calls, model == Model::kNano ? 1 : 2);
  }
}

struct StagedBackend final : Backend {
  std::promise<void> published;
  std::promise<void> release;
  Model running = Model::kNano;
  bool active = false;
  bool Start(Model model) override {
    EXPECT_FALSE(active && running != model);
    active = true;
    running = model;
    return true;
  }
  void Stop() override { active = false; }
  std::shared_ptr<const Evidence> Convert(
      const Query& query, const PublishForward& publish) override {
    EXPECT_EQ(query.model, running);
    if (query.model == Model::kMedium) {
      EXPECT_TRUE(publish(std::make_shared<Evidence>(
          Evidence{query.reading, query.surfaces, {0, -1}})));
      published.set_value();
      release.get_future().wait_for(std::chrono::seconds(5));
    }
    return std::make_shared<Evidence>(
        Evidence{query.reading, query.surfaces, {-1, 0}});
  }
};

TEST(MitsumeWorkerTest, MixedSupersessionRejectsLateReverseWithSameReading) {
  auto backend = std::make_unique<StagedBackend>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend));
  const auto old = worker->Submit(
      {"はしGPT", "", {"橋GPT", "箸GPT"}, Model::kMedium, {{2, "GPT", "GPT"}}});
  ASSERT_NE(old, 0);
  worker->Expedite(old, {});
  ASSERT_EQ(gate->published.get_future().wait_for(std::chrono::seconds(5)),
            std::future_status::ready);
  const Query now{"はしGPT", "", {"橋ＧＰＴ", "箸ＧＰＴ"}, Model::kNano,
                  {{2, "GPT", "ＧＰＴ"}}};
  const auto fresh = worker->Submit(now);
  gate->release.set_value();
  EXPECT_FALSE(worker->Take(old));
  auto result = worker->Take(fresh, Worker::Clock::now() + std::chrono::seconds(3));
  ASSERT_TRUE(result);
  EXPECT_TRUE(result->Matches(now.reading, now.surfaces));
  EXPECT_FALSE(worker->Take(fresh));
}

TEST(MitsumeWorkerTest, DeadlineFreezesOneResultAcrossModelSwitch) {
  for (bool complete : {true, false}) {
    auto backend = std::make_unique<StagedBackend>();
    auto* gate = backend.get();
    auto worker = MakeWorker(std::move(backend));
    auto first = worker->Submit({"はし", "", {"橋", "箸"}, Model::kMedium});
    ASSERT_EQ(gate->published.get_future().wait_for(std::chrono::seconds(5)),
              std::future_status::ready);
    if (complete) gate->release.set_value();
    const auto deadline =
        Worker::Clock::now() +
        (complete ? std::chrono::seconds(3) : std::chrono::milliseconds(5));
    auto result = worker->Take(first, deadline);
    if (!complete) gate->release.set_value();
    ASSERT_TRUE(result);
    EXPECT_EQ(result->scores[0], complete ? -1 : 0);
    auto next = worker->Submit({"はし", "", {"橋", "箸"}});
    EXPECT_FALSE(worker->Take(first));
    ASSERT_TRUE(
        worker->Take(next, Worker::Clock::now() + std::chrono::seconds(3)));
    EXPECT_FALSE(worker->Take(next));
  }
}

struct BarrierBackend final : Backend {
  std::promise<void> entered;
  std::promise<void> release;
  std::promise<std::string> next;
  int calls = 0;

  bool Start(Model) override { return true; }
  void Stop() override {}
  std::shared_ptr<const Evidence> Convert(const Query& query,
                                          const PublishForward&) override {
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

TEST(MitsumeWorkerTest, SupersededForwardCannotStartReverse) {
  struct Superseded final : Backend {
    std::promise<void> entered;
    std::promise<void> release;
    bool Start(Model) override { return true; }
    void Stop() override {}
    std::shared_ptr<const Evidence> Convert(
        const Query& query, const PublishForward& publish) override {
      auto value = std::make_shared<Evidence>(
          Evidence{query.reading, query.surfaces, {0, -1}});
      if (query.model == Model::kMedium) {
        entered.set_value();
        release.get_future().wait_for(std::chrono::seconds(5));
        EXPECT_FALSE(publish(value));
      }
      return value;
    }
  };
  auto backend = std::make_unique<Superseded>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend));
  auto first = worker->Submit({"はし", "", {"橋", "箸"}, Model::kMedium});
  ASSERT_EQ(gate->entered.get_future().wait_for(std::chrono::seconds(5)),
            std::future_status::ready);
  auto next = worker->Submit({"あい", "", {"愛", "藍"}});
  gate->release.set_value();
  EXPECT_FALSE(worker->Take(first));
  auto result =
      worker->Take(next, Worker::Clock::now() + std::chrono::seconds(3));
  ASSERT_TRUE(result);
  EXPECT_EQ(result->reading, "あい");
}

TEST(MitsumeWorkerTest, PollingDoesNotConsumeOrResurrectWork) {
  auto backend = std::make_unique<BarrierBackend>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend));
  const auto first = worker->Submit({"はし", "川", {"橋", "箸"}});
  worker->Expedite(first, Worker::Clock::now());
  ASSERT_EQ(gate->entered.get_future().wait_for(std::chrono::seconds(5)),
            std::future_status::ready);
  EXPECT_FALSE(worker->Settled(first));
  const auto second = worker->Submit({"はし", "食事", {"橋", "箸"}});
  worker->Expedite(first, Worker::Clock::now());
  EXPECT_TRUE(worker->Settled(first));
  EXPECT_FALSE(worker->Settled(second));
  gate->release.set_value();
  EXPECT_TRUE(
      worker->Take(second, Worker::Clock::now() + std::chrono::seconds(5)));
  EXPECT_TRUE(worker->Settled(second));
  EXPECT_FALSE(worker->Take(first));
  EXPECT_FALSE(worker->Take(second));
}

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

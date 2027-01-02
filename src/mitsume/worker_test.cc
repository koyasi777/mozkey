// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/worker.h"

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>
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
  q.left.assign(kMaxLeftContext + 1, 'x');
  EXPECT_FALSE(q.Valid());
  EXPECT_TRUE(MakeRequest(7, q).empty());
  EXPECT_FALSE(ParseEvidence(reply, 7, q));
  q.left.clear();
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

struct InterruptibleStartup final : Backend {
  std::promise<void> checking;
  std::promise<void> inspect;
  std::promise<bool> revoked;
  bool recheck = false;
  std::promise<void> resume;
  std::promise<bool> still_revoked;
  std::promise<void> replacement;
  int launches = 0;
  bool Start(Model) override { return false; }
  bool StartWithCancel(Model, const std::function<bool()>& cancelled) override {
    if (++launches == 1) {
      checking.set_value();
      inspect.get_future().wait_for(std::chrono::seconds(5));
      const bool stop = cancelled();
      revoked.set_value(stop);
      if (recheck) {
        resume.get_future().wait_for(std::chrono::seconds(5));
        still_revoked.set_value(cancelled());
      }
      return !stop;
    }
    if (launches == 2) replacement.set_value();
    return true;
  }
  void Stop() override {}
  std::shared_ptr<const Evidence> Convert(
      const Query& q, const PublishForward&) override {
    return std::make_shared<Evidence>(Evidence{q.reading, q.surfaces, {0, -1}});
  }
};

TEST(MitsumeWorkerTest, OnlyBackendRevocationInterruptsStartup) {
  for (int scenario : {0, 1, 2}) {
    SCOPED_TRACE(scenario);
    auto owner = std::make_unique<InterruptibleStartup>();
    auto* gate = owner.get();
    auto worker = MakeWorker(std::move(owner));
    auto checking = gate->checking.get_future();
    auto revoked = gate->revoked.get_future();
    auto replacement = gate->replacement.get_future();
    worker->PrepareFirstClient(Model::kMedium);
    ASSERT_EQ(checking.wait_for(std::chrono::seconds(5)),
              std::future_status::ready);
    Model model = Model::kMedium;
    if (scenario == 0) {
      worker->Reset();
    } else if (scenario == 1) {
      model = Model::kNano;
      worker->ResetAndPrepare(model);
    } else {
      const auto old = worker->Submit({"はし", "", {"箸", "橋"}, model});
      worker->Discard(old);
    }
    gate->inspect.set_value();
    ASSERT_EQ(revoked.wait_for(std::chrono::seconds(5)),
              std::future_status::ready);
    EXPECT_EQ(revoked.get(), scenario != 2);
    if (scenario == 1) {
      ASSERT_EQ(replacement.wait_for(std::chrono::seconds(5)),
                std::future_status::ready);
      worker->ResetAndPrepare(model);
    }
    const auto ticket = worker->Submit({"はし", "", {"橋", "箸"}, model});
    ASSERT_TRUE(worker->Take(ticket, Worker::Clock::now() + std::chrono::seconds(3)));
  }
}

struct InterruptibleConversion final : Backend {
  std::promise<void> started;
  std::promise<void> release;
  std::promise<bool> interrupted;
  bool first = true;

  bool Start(Model) override { return true; }
  void Stop() override {}
  std::shared_ptr<const Evidence> Convert(
      const Query& q, const PublishForward&) override {
    return std::make_shared<Evidence>(Evidence{q.reading, q.surfaces, {0, -1}});
  }
  std::shared_ptr<const Evidence> ConvertWithCancel(
      const Query& q, const PublishForward& publish,
      const std::function<bool()>& cancelled) override {
    if (first) {
      first = false;
      started.set_value();
      release.get_future().wait_for(std::chrono::seconds(5));
      const bool revoked = cancelled();
      interrupted.set_value(revoked);
      if (revoked) return nullptr;
    }
    return Convert(q, publish);
  }
};

TEST(MitsumeWorkerTest, RevocationInterruptsActiveTransportButEditsDoNot) {
  using namespace std::chrono_literals;
  for (bool reset : {false, true}) {
    auto owned = std::make_unique<InterruptibleConversion>();
    auto* gate = owned.get();
    auto worker = MakeWorker(std::move(owned));
    const auto old = worker->Submit({"はし", "川", {"橋", "箸"}});
    ASSERT_EQ(gate->started.get_future().wait_for(5s), std::future_status::ready);
    if (reset) worker->ResetAndPrepare(Model::kMedium);
    auto next = worker->Submit({"はし", "", {"箸", "橋"},
                                reset ? Model::kMedium : Model::kNano});
    gate->release.set_value();
    auto observed = gate->interrupted.get_future();
    ASSERT_EQ(observed.wait_for(5s), std::future_status::ready);
    EXPECT_EQ(observed.get(), reset);
    EXPECT_FALSE(worker->Take(old));
    EXPECT_TRUE(worker->Take(next, Worker::Clock::now() + 1s));
  }
}

TEST(MitsumeWorkerTest, ModelSwitchInterruptsSupersededStartupWithoutBackoff) {
  using namespace std::chrono_literals;
  auto owner = std::make_unique<InterruptibleStartup>();
  auto* gate = owner.get();
  auto worker = MakeWorker(std::move(owner));
  worker->PrepareFirstClient(Model::kMedium);
  ASSERT_EQ(gate->checking.get_future().wait_for(5s), std::future_status::ready);
  const auto next = worker->Submit({"はし", "", {"橋", "箸"}, Model::kNano});
  gate->inspect.set_value();
  EXPECT_TRUE(gate->revoked.get_future().get());
  ASSERT_TRUE(worker->Take(next, Worker::Clock::now() + 5s));
  const auto back = worker->Submit({"あめ", "", {"雨", "飴"}, Model::kMedium});
  EXPECT_TRUE(worker->Take(back, Worker::Clock::now() + 5s));
}

TEST(MitsumeWorkerTest, ModelSwitchBackAfterCancellationUsesFreshBackend) {
  using namespace std::chrono_literals;
  auto owner = std::make_unique<InterruptibleStartup>();
  auto* gate = owner.get();
  gate->recheck = true;
  auto worker = MakeWorker(std::move(owner));
  worker->PrepareFirstClient(Model::kMedium);
  ASSERT_EQ(gate->checking.get_future().wait_for(5s), std::future_status::ready);
  const auto stale = worker->Submit({"はし", "", {"橋", "箸"}, Model::kNano});
  gate->inspect.set_value();
  EXPECT_TRUE(gate->revoked.get_future().get());
  const auto fresh = worker->Submit({"あめ", "", {"雨", "飴"}, Model::kMedium});
  gate->resume.set_value();
  EXPECT_TRUE(gate->still_revoked.get_future().get());
  EXPECT_FALSE(worker->Take(stale));
  EXPECT_TRUE(worker->Take(fresh, Worker::Clock::now() + 5s));
}

TEST(MitsumeWorkerTest, ModelSwitchRetiresTransportWithoutPoisoningRetry) {
  using namespace std::chrono_literals;
  auto owner = std::make_unique<InterruptibleConversion>();
  auto* gate = owner.get();
  auto worker = MakeWorker(std::move(owner));
  const auto first = worker->Submit({"あめ", "", {"雨", "飴"}, Model::kNano});
  ASSERT_EQ(gate->started.get_future().wait_for(5s), std::future_status::ready);
  const auto next = worker->Submit({"はし", "", {"橋", "箸"}, Model::kMedium});
  gate->release.set_value();
  EXPECT_TRUE(gate->interrupted.get_future().get());
  EXPECT_FALSE(worker->Take(first));
  ASSERT_TRUE(worker->Take(next, Worker::Clock::now() + 5s));
  const auto back = worker->Submit({"あめ", "", {"雨", "飴"}, Model::kNano});
  EXPECT_TRUE(worker->Take(back, Worker::Clock::now() + 5s));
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

TEST(MitsumeWorkerTest, LatePreviewCannotRequestReverseOrPublishToPoller) {
  using namespace std::chrono_literals;
  struct LateForward final : Backend {
    std::promise<void> entered, release;
    std::promise<bool> reverse;
    bool Start(Model) override { return true; }
    void Stop() override {}
    std::shared_ptr<const Evidence> Convert(
        const Query& query, const PublishForward& publish) override {
      auto first = std::make_shared<Evidence>(
          Evidence{query.reading, query.surfaces, {0, -1}});
      entered.set_value();
      release.get_future().wait_for(5s);
      reverse.set_value(publish(first));
      return first;
    }
  };
  auto backend = std::make_unique<LateForward>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend));
  const auto ticket = worker->Submit({"はし", "", {"橋", "箸"}, Model::kMedium});
  ASSERT_EQ(gate->entered.get_future().wait_for(5s), std::future_status::ready);
  // A callback delayed by the scheduler has not yet called Take(). The
  // earlier debounce already fired so this must update more than due_.
  const auto now = Worker::Clock::now();
  worker->Expedite(ticket, now - 2ms, now - 1ms);
  auto reverse = gate->reverse.get_future();
  gate->release.set_value();
  ASSERT_EQ(reverse.wait_for(5s), std::future_status::ready);
  EXPECT_FALSE(reverse.get());
  EXPECT_FALSE(worker->Take(ticket));
  EXPECT_FALSE(worker->Take(ticket, Worker::Clock::now() + 5s));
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

struct LoadingBackend final : Backend {
  std::promise<void> loading, resume;
  int starts = 0;
  int stops = 0;
  int conversions = 0;
  Model active = Model::kNano;
  bool Start(Model model) override {
    active = model;
    if (++starts == 1) {
      loading.set_value();
      resume.get_future().wait_for(std::chrono::seconds(5));
    }
    return true;
  }
  void Stop() override { ++stops; }
  std::shared_ptr<const Evidence> Convert(
      const Query& query, const PublishForward&) override {
    ++conversions;
    EXPECT_EQ(query.model, active);
    EXPECT_EQ(query.left, "新規");
    return std::make_shared<Evidence>(
        Evidence{query.reading, query.surfaces, {-1, 0}});
  }
};

TEST(MitsumeWorkerTest, PreparationHasNoQueryAndSharesOnlyCurrentModel) {
  using namespace std::chrono_literals;
  for (bool reset : {false, true}) {
    for (auto model : {Model::kNano, Model::kMedium}) {
      auto backend = std::make_unique<LoadingBackend>();
      auto* gate = backend.get();
      auto worker = MakeWorker(std::move(backend));
      worker->ResetAndPrepare(Model::kNano);
      ASSERT_EQ(gate->loading.get_future().wait_for(5s),
                std::future_status::ready);
      if (reset) worker->Reset();
      const auto next = worker->Submit({"あめ", "新規", {"飴", "雨"}, model});
      gate->resume.set_value();
      ASSERT_TRUE(worker->Take(next, Worker::Clock::now() + 5s));
      EXPECT_EQ(gate->starts, reset || model != Model::kNano ? 2 : 1);
      EXPECT_EQ(gate->conversions, 1);
    }
  }
}

TEST(MitsumeWorkerTest, InputPreparationSharesLoadButCannotCrossReset) {
  using namespace std::chrono_literals;
  for (bool reset : {false, true}) {
    auto backend = std::make_unique<LoadingBackend>();
    auto* gate = backend.get();
    auto worker = MakeWorker(std::move(backend));
    worker->PrepareForInput(Model::kMedium);
    ASSERT_EQ(gate->loading.get_future().wait_for(5s), std::future_status::ready);
    EXPECT_EQ(gate->active, Model::kMedium);
    EXPECT_EQ(gate->conversions, 0);
    worker->PrepareForInput(Model::kNano);
    if (reset) worker->Reset();
    const auto next = worker->Submit({"あめ", "新規", {"飴", "雨"}, Model::kMedium});
    worker->PrepareForInput(Model::kNano);
    gate->resume.set_value();
    ASSERT_TRUE(worker->Take(next, Worker::Clock::now() + 5s));
    EXPECT_EQ(gate->starts, reset ? 2 : 1);
    EXPECT_EQ(gate->stops, reset ? 1 : 0);
    EXPECT_EQ(gate->conversions, 1);
  }
}

TEST(MitsumeWorkerTest, InputPreparationAfterResetBeforeFirstDispatch) {
  using namespace std::chrono_literals;
  for (bool reset_during_load : {false, true}) {
    auto backend = std::make_unique<LoadingBackend>();
    auto* gate = backend.get();
    auto worker = MakeWorker(std::move(backend));
    // A reload without any previous work revokes speculative startup.
    // The next authorized edit has its own independent permission.
    worker->Reset();
    worker->Reset();
    worker->PrepareFirstClient(Model::kNano);
    worker->PrepareForInput(Model::kMedium);
    ASSERT_EQ(gate->loading.get_future().wait_for(5s), std::future_status::ready);
    EXPECT_EQ(gate->active, Model::kMedium);
    EXPECT_EQ(gate->stops, 0);
    EXPECT_EQ(gate->conversions, 0);

    if (reset_during_load) worker->Reset();
    const auto next =
        worker->Submit({"あめ", "新規", {"飴", "雨"}, Model::kMedium});
    gate->resume.set_value();
    ASSERT_TRUE(worker->Take(next, Worker::Clock::now() + 5s));
    EXPECT_EQ(gate->starts, reset_during_load ? 2 : 1);
    EXPECT_EQ(gate->stops, reset_during_load ? 1 : 0);
    EXPECT_EQ(gate->conversions, 1);
  }
}

TEST(MitsumeWorkerTest, FirstClientSharesOnlyUntouchedModelLoad) {
  using namespace std::chrono_literals;
  enum class Action { kPublicRequest, kPrivateReset, kChangeModel, kPriorInput };
  for (const auto action : {Action::kPublicRequest, Action::kPrivateReset,
                            Action::kChangeModel, Action::kPriorInput}) {
    auto backend = std::make_unique<LoadingBackend>();
    auto* gate = backend.get();
    auto worker = MakeWorker(std::move(backend));
    worker->PrepareFirstClient(Model::kNano);
    ASSERT_EQ(gate->loading.get_future().wait_for(5s), std::future_status::ready);
    // No subsequent client may replace a running load or orphan a ticket.
    worker->PrepareFirstClient(Model::kMedium);
    if (action == Action::kPrivateReset) worker->Reset();
    if (action == Action::kPriorInput) {
      const auto old = worker->Submit({"あめ", "旧", {"飴", "雨"}, Model::kNano});
      ASSERT_NE(old, 0);
      worker->Discard(old);
    }
    const auto model =
        action == Action::kChangeModel ? Model::kMedium : Model::kNano;
    worker->ResetAndPrepare(model);
    const auto next = worker->Submit({"あめ", "新規", {"飴", "雨"}, model});
    gate->resume.set_value();
    ASSERT_TRUE(worker->Take(next, Worker::Clock::now() + 5s));
    EXPECT_EQ(gate->starts, action == Action::kPublicRequest ? 1 : 2);
    EXPECT_EQ(gate->conversions, 1);
  }
}

TEST(MitsumeWorkerTest, CapabilityBurstsReuseOnlyUntouchedPreparation) {
  using namespace std::chrono_literals;
  enum Boundary { kNone, kReset, kDiscarded, kModel };
  for (bool first : {false, true}) {
    for (auto boundary : {kNone, kReset, kDiscarded, kModel}) {
      auto backend = std::make_unique<LoadingBackend>();
      auto* gate = backend.get();
      auto worker = MakeWorker(std::move(backend));
      if (first) worker->PrepareFirstClient(Model::kMedium);
      worker->ResetAndPrepare(Model::kMedium);
      ASSERT_EQ(gate->loading.get_future().wait_for(5s),
                std::future_status::ready);
      worker->ResetAndPrepare(Model::kMedium);
      if (boundary == kReset) worker->Reset();
      if (boundary == kDiscarded) {
        const auto ticket =
            worker->Submit({"あめ", "旧", {"飴", "雨"}, Model::kMedium});
        ASSERT_NE(ticket, 0);
        worker->Discard(ticket);
      }
      const auto model = boundary == kModel ? Model::kNano : Model::kMedium;
      worker->ResetAndPrepare(model);
      const auto next = worker->Submit({"あめ", "新規", {"飴", "雨"}, model});
      gate->resume.set_value();
      ASSERT_TRUE(worker->Take(next, Worker::Clock::now() + 5s));
      EXPECT_EQ(gate->starts, boundary == kNone ? 1 : 2);
      EXPECT_EQ(gate->conversions, 1);
    }
  }
}

TEST(MitsumeWorkerTest, FailedPreparationReleasesFirstTicketBeforeReap) {
  using namespace std::chrono_literals;
  struct Failed final : Backend {
    std::promise<void> loading, resume, reaping, finish;
    bool started = false;
    bool Start(Model) override {
      started = true;
      loading.set_value();
      resume.get_future().wait_for(5s);
      return false;
    }
    void Stop() override {
      if (!std::exchange(started, false)) return;
      reaping.set_value();
      finish.get_future().wait_for(5s);
    }
    std::shared_ptr<const Evidence> Convert(const Query&,
                                            const PublishForward&) override {
      ADD_FAILURE() << "Failed preparation must not trigger scoring";
      return nullptr;
    }
  };
  auto backend = std::make_unique<Failed>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend));
  worker->ResetAndPrepare(Model::kNano);
  ASSERT_EQ(gate->loading.get_future().wait_for(5s), std::future_status::ready);
  const auto ticket = worker->Submit({"あめ", "", {"飴", "雨"}});
  gate->resume.set_value();
  ASSERT_EQ(gate->reaping.get_future().wait_for(5s), std::future_status::ready);
  EXPECT_TRUE(worker->Settled(ticket));
  EXPECT_FALSE(worker->Take(ticket));
  gate->finish.set_value();
}

TEST(MitsumeWorkerTest, StartupServesOnlyLatestAndRespectsResetAndModel) {
  using namespace std::chrono_literals;
  for (bool reset : {false, true}) {
    for (auto model : {Model::kNano, Model::kMedium}) {
      auto backend = std::make_unique<LoadingBackend>();
      auto* gate = backend.get();
      auto worker = MakeWorker(std::move(backend));
      const auto old = worker->Submit({"はし", "川", {"橋", "箸"}});
      ASSERT_EQ(gate->loading.get_future().wait_for(5s),
                std::future_status::ready);
      if (reset) worker->Reset();
      const auto next = worker->Submit({"あめ", "新規", {"飴", "雨"}, model});
      gate->resume.set_value();
      ASSERT_TRUE(worker->Take(next, Worker::Clock::now() + 5s));
      EXPECT_FALSE(worker->Take(old));
      EXPECT_FALSE(worker->Take(next));
      const bool restart = reset || model != Model::kNano;
      EXPECT_EQ(gate->starts, restart ? 2 : 1);
      EXPECT_EQ(gate->stops, restart ? 1 : 0);
      EXPECT_EQ(gate->conversions, 1);
    }
  }
}

TEST(MitsumeWorkerTest, InvalidContextCannotDisplacePendingTicket) {
  using namespace std::chrono_literals;
  auto backend = std::make_unique<LoadingBackend>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend));
  const auto first = worker->Submit({"はし", "新規", {"橋", "箸"}});
  ASSERT_EQ(gate->loading.get_future().wait_for(5s), std::future_status::ready);
  Query q{"あめ", "", {"飴", "雨"}};
  for (size_t i = 0; i < kMaxLeftContext; ++i) q.left += "𠮷";
  EXPECT_FALSE(MakeRequest(7, q).empty());
  for (const auto& text : {q.left + "字", std::string(kMaxLeftContext + 1, 'x'),
                           std::string("a\0b", 3), std::string("\xff")}) {
    q.left = text;
    EXPECT_TRUE(MakeRequest(7, q).empty());
    EXPECT_EQ(worker->Submit(q), 0);
  }
  gate->resume.set_value();
  ASSERT_TRUE(worker->Take(first, Worker::Clock::now() + 5s));
  EXPECT_EQ(gate->conversions, 1);
}

TEST(MitsumeWorkerTest, FailedStageSettlesBeforeReapingChild) {
  using namespace std::chrono_literals;
  struct FailedBackend final : Backend {
    std::promise<void> reaping, resume;
    bool started = false;
    bool stopped = false;
    bool Start(Model model) override {
      started = model == Model::kMedium;
      return started;
    }
    void Stop() override {
      if (stopped) return;
      stopped = true;
      reaping.set_value();
      resume.get_future().wait_for(5s);
    }
    std::shared_ptr<const Evidence> Convert(
        const Query& query, const PublishForward& publish) override {
      EXPECT_TRUE(started);
      EXPECT_TRUE(publish(std::make_shared<Evidence>(
          Evidence{query.reading, query.surfaces, {0, -1}})));
      return nullptr;
    }
  };
  for (auto model : {Model::kNano, Model::kMedium}) {
    auto backend = std::make_unique<FailedBackend>();
    auto* gate = backend.get();
    auto worker = MakeWorker(std::move(backend));
    const auto ticket = worker->Submit({"はし", "", {"橋", "箸"}, model});
    worker->Expedite(ticket, Worker::Clock::now());
    ASSERT_EQ(gate->reaping.get_future().wait_for(5s),
              std::future_status::ready);
    EXPECT_TRUE(worker->Settled(ticket));
    EXPECT_EQ(worker->Take(ticket) != nullptr, model == Model::kMedium);
    EXPECT_FALSE(worker->Take(ticket));
    gate->resume.set_value();
    const auto retry = worker->Submit({"はし", "", {"橋", "箸"}, model});
    EXPECT_FALSE(worker->Take(retry, Worker::Clock::now() + 5s));
  }
}

TEST(MitsumeWorkerTest, ExpiredTakeDoesNotExpediteDebouncedWork) {
  using namespace std::chrono_literals;
  constexpr int kRounds = 32;
  struct CountingBackend final : Backend {
    int starts = 0;
    int premature = 0;
    std::promise<void> started[kRounds];
    Worker::Deadline submitted[kRounds];
    bool Start(Model) override {
      if (++starts <= kRounds) started[starts - 1].set_value();
      return true;
    }
    void Stop() override {}
    std::shared_ptr<const Evidence> Convert(
        const Query& query, const PublishForward&) override {
      // Count only calls before the normal 70 ms debounce. A preempted
      // caller may legitimately see an independently started conversion.
      if (starts <= kRounds &&
          Worker::Clock::now() < submitted[starts - 1] + 70ms) {
        ++premature;
      }
      return std::make_shared<Evidence>(
          Evidence{query.reading, query.surfaces, {0, -1}});
    }
  };
  auto backend = std::make_unique<CountingBackend>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend));
  for (int i = 0; i < kRounds; ++i) {
    gate->submitted[i] = Worker::Clock::now();
    auto ticket = worker->Submit({"はし", "", {"橋", "箸"}});
    ASSERT_EQ(gate->started[i].get_future().wait_for(5s),
              std::future_status::ready);
    EXPECT_FALSE(worker->Take(ticket, gate->submitted[i] - 1s));
    EXPECT_TRUE(worker->Settled(ticket));
    // Give the next iteration and the final expedited control their own
    // Start barriers. Otherwise a fresh request may share this load.
    worker->Reset();
  }
  auto fresh = worker->Submit({"あい", "", {"愛", "藍"}});
  ASSERT_TRUE(worker->Take(fresh, Worker::Clock::now() + 5s));
  EXPECT_EQ(gate->premature, 0);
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

class IdleBackend final : public Backend {
 public:
  std::promise<void> retiring, resume;
  std::promise<Model> restarted;
  std::promise<int> retired_again;
  int starts = 0;
  int conversions = 0;
  bool active = false;

  bool Start(Model model) override {
    if (!active && ++starts == 2) restarted.set_value(model);
    active = true;
    return true;
  }
  std::shared_ptr<const Evidence> Convert(
      const Query& query, const PublishForward&) override {
    EXPECT_TRUE(active);
    ++conversions;
    return std::make_shared<Evidence>(
        Evidence{query.reading, query.surfaces, {-1, 0}});
  }
  void Stop() override {
    if (!active) return;
    active = false;
    if (starts == 1) {
      retiring.set_value();
      resume.get_future().wait_for(std::chrono::seconds(5));
    } else if (starts == 2) {
      retired_again.set_value(conversions);
    }
  }
};

TEST(MitsumeWorkerTest, ModelSwitchRechecksPendingTicketAfterReaping) {
  using namespace std::chrono_literals;
  for (bool superseded : {false, true}) {
    auto backend = std::make_unique<IdleBackend>();
    auto* gate = backend.get();
    auto worker = MakeWorker(std::move(backend));
    const auto first = worker->Submit({"はし", "", {"橋", "箸"}});
    ASSERT_TRUE(worker->Take(first, Worker::Clock::now() + 5s));
    const auto next = worker->Submit({"はし", "", {"橋", "箸"}, Model::kMedium});
    ASSERT_EQ(gate->retiring.get_future().wait_for(5s),
              std::future_status::ready);
    const auto now = Worker::Clock::now();
    if (superseded) {
      worker->Discard(next);
    } else {
      worker->Expedite(next, now - 2ms, now - 1ms);
    }
    gate->resume.set_value();
    const auto limit = Worker::Clock::now() + 5s;
    while (!worker->Settled(next) && Worker::Clock::now() < limit) {
      std::this_thread::sleep_for(1ms);
    }
    EXPECT_TRUE(worker->Settled(next));
    EXPECT_FALSE(worker->Take(next));
    const auto last = worker->Submit({"あめ", "", {"飴", "雨"}});
    ASSERT_TRUE(worker->Take(last, Worker::Clock::now() + 5s));
    EXPECT_EQ(gate->starts, 2);
  }
}

TEST(MitsumeWorkerTest, IdleReleasePreservesUnconsumedResult) {
  using namespace std::chrono_literals;
  auto backend = std::make_unique<IdleBackend>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend), 15ms);
  auto first = worker->Submit({"はし", "川", {"橋", "箸"}});
  ASSERT_EQ(gate->retiring.get_future().wait_for(5s), std::future_status::ready);
  EXPECT_TRUE(worker->Settled(first));
  EXPECT_TRUE(worker->Take(first));
  EXPECT_FALSE(worker->Take(first));
  gate->resume.set_value();
}

TEST(MitsumeWorkerTest, InputRestartsOnlyAfterTicketIsConsumedAndIdlesAgain) {
  using namespace std::chrono_literals;
  auto backend = std::make_unique<IdleBackend>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend), 15ms);
  const auto first = worker->Submit({"はし", "川", {"橋", "箸"}});
  ASSERT_EQ(gate->retiring.get_future().wait_for(5s), std::future_status::ready);
  // One session's unconsumed result still owns the worker. Only the first
  // edit after its consumption may schedule model-only preparation.
  worker->PrepareForInput(Model::kNano);
  ASSERT_TRUE(worker->Take(first));
  worker->PrepareForInput(Model::kMedium);
  worker->Discard(0);
  worker->PrepareForInput(Model::kNano);
  auto restart = gate->restarted.get_future();
  auto idle = gate->retired_again.get_future();
  gate->resume.set_value();
  ASSERT_EQ(restart.wait_for(5s), std::future_status::ready);
  EXPECT_EQ(restart.get(), Model::kMedium);
  ASSERT_EQ(idle.wait_for(5s), std::future_status::ready);
  EXPECT_EQ(idle.get(), 1);
  EXPECT_FALSE(worker->Take(first));
}

TEST(MitsumeWorkerTest, ResetCancelsInputQueuedDuringIdleRelease) {
  using namespace std::chrono_literals;
  auto backend = std::make_unique<IdleBackend>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend), 15ms);
  worker->PrepareForInput(Model::kNano);
  ASSERT_EQ(gate->retiring.get_future().wait_for(5s), std::future_status::ready);
  worker->PrepareForInput(Model::kMedium);
  worker->Reset();
  worker->PrepareForInput(Model::kMedium);
  auto restart = gate->restarted.get_future();
  gate->resume.set_value();
  EXPECT_EQ(restart.wait_for(100ms), std::future_status::timeout);
  const auto ticket = worker->Submit({"はし", "", {"橋", "箸"}});
  ASSERT_TRUE(worker->Take(ticket, Worker::Clock::now() + 5s));
  ASSERT_EQ(restart.wait_for(5s), std::future_status::ready);
  EXPECT_EQ(restart.get(), Model::kNano);
}

TEST(MitsumeWorkerTest, SubmissionDuringIdleReleaseRestartsModel) {
  using namespace std::chrono_literals;
  auto backend = std::make_unique<IdleBackend>();
  auto* gate = backend.get();
  auto worker = MakeWorker(std::move(backend), 15ms);
  auto first = worker->Submit({"はし", "川", {"橋", "箸"}});
  ASSERT_EQ(gate->retiring.get_future().wait_for(5s), std::future_status::ready);
  auto second = worker->Submit({"あめ", "空", {"飴", "雨"}});
  EXPECT_FALSE(worker->Take(first));
  gate->resume.set_value();
  auto result = worker->Take(second, Worker::Clock::now() + 5s);
  ASSERT_TRUE(result);
  EXPECT_EQ(result->reading, "あめ");
  EXPECT_EQ(gate->starts, 2);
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

#include "session/zenz_live_corrector.h"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "testing/gunit.h"

namespace mozc {
namespace session {
namespace {

class BlockingZenzClient final : public ZenzClient {
 public:
  bool IsAvailable() const override { return true; }

  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override {
    ScopedInterrupt interrupt(*this, [this] { cv_.notify_all(); });
    {
      std::unique_lock<std::mutex> lock(mu_);
      entered_.push_back(request.generation);
      scopes_.push_back(request.history_scope);
      const bool first_call = entered_.size() == 1;
      cv_.notify_all();
      cv_.wait(lock, [&] {
        return IsStopRequested() ||
               (first_call ? release_first_ : release_second_);
      });
    }
    ZenzLiveResponse response;
    response.generation = request.generation;
    response.key = request.key;
    response.ok = !IsStopRequested();
    response.value = "synthetic-result";
    if (request.history_scope != 0) response.debug = "ok_prepare";
    return response;
  }

  bool WaitForEntries(std::size_t count) {
    std::unique_lock<std::mutex> lock(mu_);
    return cv_.wait_for(lock, std::chrono::seconds(5), [&] {
      return entered_.size() >= count;
    });
  }
  std::vector<uint64_t> Scopes() {
    std::lock_guard lock(mu_);
    return scopes_;
  }
  size_t Calls() {
    std::lock_guard<std::mutex> lock(mu_);
    return entered_.size();
  }
  void ReleaseFirst() {
    std::lock_guard<std::mutex> lock(mu_);
    release_first_ = true;
    cv_.notify_all();
  }
  void ReleaseSecond() {
    std::lock_guard<std::mutex> lock(mu_);
    release_second_ = true;
    cv_.notify_all();
  }

 private:
  std::mutex mu_;
  std::condition_variable cv_;
  bool release_first_ = false;
  bool release_second_ = false;
  std::vector<uint32_t> entered_;
  std::vector<uint64_t> scopes_;
};

ZenzLiveRequest SyntheticRequest(uint32_t generation) {
  ZenzLiveRequest request;
  request.generation = generation;
  request.key = "test-only";
  return request;
}

std::optional<ZenzLiveResponse> WaitForResult(ZenzLiveCorrector* corrector,
                                               uint32_t generation) {
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    auto response = corrector->TakeResult(generation);
    if (response) {
      return response;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return std::nullopt;
}

class PreparingClient final : public ZenzClient {
 public:
  bool IsAvailable() const override { return true; }
  void PrepareRuntime() override {
    ScopedInterrupt wake(*this, [this] { cv.notify_all(); });
    std::unique_lock lock(mu);
    ++starts;
    cv.notify_all();
    cv.wait_for(lock, std::chrono::seconds(5),
                [this] { return IsCancelRequested() || IsStopRequested(); });
    interrupted = IsCancelRequested() || IsStopRequested();
  }
  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override {
    ++calls;
    ZenzLiveResponse response;
    response.generation = request.generation;
    response.ok = true;
    return response;
  }
  bool Entered() {
    std::unique_lock lock(mu);
    return cv.wait_for(lock, std::chrono::seconds(5),
                       [this] { return starts > 0; });
  }
  std::mutex mu;
  std::condition_variable cv;
  int starts = 0;
  int calls = 0;
  bool interrupted = false;
};

TEST(ZenzLiveCorrectorTest, StartupIgnoresOnlyPreviousLifetimeCancellation) {
  auto client = std::make_unique<PreparingClient>();
  auto* fake = client.get();
  ZenzLiveCorrector corrector(std::move(client));
  for (int n = 1; n <= 2; ++n) {
    corrector.CancelPending();
    corrector.Start(/*prepare_runtime=*/true);
    {
      std::unique_lock lock(fake->mu);
      ASSERT_TRUE(fake->cv.wait_for(lock, std::chrono::seconds(5),
                                    [&] { return fake->starts == n; }));
    }
    corrector.CancelPending();
    corrector.Start(/*prepare_runtime=*/true);
    EXPECT_TRUE(fake->IsCancelRequested());
    corrector.Stop();
    EXPECT_TRUE(fake->interrupted);
    EXPECT_EQ(fake->starts, n);
    EXPECT_EQ(fake->calls, 0);
    EXPECT_FALSE(corrector.TakeResult(0));
  }
}

TEST(ZenzLiveCorrectorTest, RuntimeStartupIsOnceAndNeverPublishesAResult) {
  for (bool submit : {false, true}) {
    auto owner = std::make_unique<PreparingClient>();
    auto* fake = owner.get();
    ZenzLiveCorrector corrector(std::move(owner));
    corrector.Start(true);
    ASSERT_TRUE(fake->Entered());
    corrector.Start(true);
    EXPECT_FALSE(corrector.TakeResult(0));
    if (submit) {
      corrector.Submit(SyntheticRequest(37));
      ASSERT_TRUE(WaitForResult(&corrector, 37));
    }
    corrector.Stop();
    EXPECT_TRUE(fake->interrupted);
    EXPECT_EQ(fake->starts, 1);
    EXPECT_EQ(fake->calls, submit ? 1 : 0);
  }
}

TEST(ZenzLiveCorrectorTest, ExpiredQueueEntryNeverReachesClient) {
  auto client = std::make_unique<BlockingZenzClient>();
  auto* fake = client.get();
  ZenzLiveCorrector corrector(std::move(client));
  corrector.Submit(SyntheticRequest(91));
  ASSERT_TRUE(fake->WaitForEntries(1));
  auto queued = SyntheticRequest(92);
  queued.adoption_deadline = std::chrono::steady_clock::now();
  corrector.Submit(queued);
  fake->ReleaseFirst();
  fake->ReleaseSecond();
  const auto result = WaitForResult(&corrector, 92);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->timeout);
  EXPECT_FALSE(result->ok);
  EXPECT_TRUE(result->value.empty());
  EXPECT_EQ(fake->Calls(), 1);

  // An expired generation must not disable the worker.
  corrector.Submit(SyntheticRequest(93));
  const auto fresh = WaitForResult(&corrector, 93);
  ASSERT_TRUE(fresh.has_value());
  EXPECT_TRUE(fresh->ok);
  EXPECT_EQ(fake->Calls(), 2);
}

TEST(ZenzLiveCorrectorTest, DiscardsLateSuccessWithoutWaitingForPoll) {
  auto client = std::make_unique<BlockingZenzClient>();
  auto* fake = client.get();
  ZenzLiveCorrector corrector(std::move(client));
  auto request = SyntheticRequest(94);
  request.adoption_deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
  corrector.Submit(request);
  ASSERT_TRUE(fake->WaitForEntries(1));
  std::this_thread::sleep_until(request.adoption_deadline);
  fake->ReleaseFirst();
  const auto result = WaitForResult(&corrector, 94);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->timeout);
  EXPECT_FALSE(result->ok);
  EXPECT_TRUE(result->value.empty());
}

TEST(ZenzLiveCorrectorTest, CancelledInFlightResultIsNotRepublished) {
  auto client = std::make_unique<BlockingZenzClient>();
  BlockingZenzClient* fake = client.get();
  ZenzLiveCorrector corrector(std::move(client));
  corrector.Submit(SyntheticRequest(1));
  ASSERT_TRUE(fake->WaitForEntries(1));

  corrector.CancelPending();
  corrector.Submit(SyntheticRequest(2));
  fake->ReleaseFirst();

  // Entry into the second Convert() proves the first Convert() has returned
  // and its worker publication step has completed.
  ASSERT_TRUE(fake->WaitForEntries(2));
  EXPECT_FALSE(corrector.TakeResult(1).has_value());

  fake->ReleaseSecond();
  auto result = WaitForResult(&corrector, 2);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->ok);
  EXPECT_EQ(result->generation, 2);
}

TEST(ZenzLiveCorrectorTest, SupersededSameGenerationIsNotRepublished) {
  auto client = std::make_unique<BlockingZenzClient>();
  BlockingZenzClient* fake = client.get();
  ZenzLiveCorrector corrector(std::move(client));
  corrector.Submit(SyntheticRequest(1));
  ASSERT_TRUE(fake->WaitForEntries(1));

  // Generation 1 is deliberately reused. Session normally increments its
  // generation, but the worker should invalidate by submission identity.
  corrector.Submit(SyntheticRequest(1));
  fake->ReleaseFirst();
  ASSERT_TRUE(fake->WaitForEntries(2));
  EXPECT_FALSE(corrector.TakeResult(1).has_value());

  fake->ReleaseSecond();
  auto result = WaitForResult(&corrector, 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->ok);
}

// Models a transport whose blocking receive is interrupted through the
// client's ScopedInterrupt, as in ZenzUnixSocketClient::Convert(). No model,
// process or system socket is used.
class CancelAwareZenzClient final : public ZenzClient {
 public:
  bool IsAvailable() const override { return true; }

  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override {
    ScopedInterrupt interrupt(*this, [this] { cv_.notify_all(); });
    std::unique_lock<std::mutex> lock(mu_);
    entered_.push_back(request.generation);
    cv_.notify_all();
    if (entered_.size() == 1) {
      // Bounded wait also prevents test teardown from hanging after a failure.
      cv_.wait_for(lock, std::chrono::seconds(4), [this] {
        return IsStopRequested() || IsCancelRequested();
      });
      first_interrupted_ = IsCancelRequested();
    }
    ZenzLiveResponse response;
    response.generation = request.generation;
    response.key = request.key;
    response.ok = !IsStopRequested() && !IsCancelRequested();
    response.value = "synthetic-result";
    return response;
  }

  bool WaitForEntries(size_t count) {
    std::unique_lock<std::mutex> lock(mu_);
    return cv_.wait_for(lock, std::chrono::seconds(3), [&] {
      return entered_.size() >= count;
    });
  }
  bool FirstWasInterrupted() {
    std::lock_guard<std::mutex> lock(mu_);
    return first_interrupted_;
  }

 private:
  std::mutex mu_;
  std::condition_variable cv_;
  std::vector<uint32_t> entered_;
  bool first_interrupted_ = false;
};

TEST(ZenzLiveCorrectorTest, CancelPendingInterruptsActiveConversion) {
  auto client = std::make_unique<CancelAwareZenzClient>();
  CancelAwareZenzClient* fake = client.get();
  ZenzLiveCorrector corrector(std::move(client));
  corrector.Submit(SyntheticRequest(101));
  ASSERT_TRUE(fake->WaitForEntries(1));

  corrector.CancelPending();
  // The next request can complete without explicitly releasing the first.
  corrector.Submit(SyntheticRequest(102));
  ASSERT_TRUE(fake->WaitForEntries(2));
  EXPECT_TRUE(fake->FirstWasInterrupted());
  auto result = WaitForResult(&corrector, 102);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->ok);  // Non-sticky cancel must not affect request B.
  EXPECT_EQ(result->generation, 102);
}

TEST(ZenzLiveCorrectorTest, NewSubmitInterruptsSupersededConversion) {
  auto client = std::make_unique<CancelAwareZenzClient>();
  CancelAwareZenzClient* fake = client.get();
  ZenzLiveCorrector corrector(std::move(client));
  corrector.Submit(SyntheticRequest(201));
  ASSERT_TRUE(fake->WaitForEntries(1));

  // No explicit CancelPending(): Submit itself invalidates the active A.
  corrector.Submit(SyntheticRequest(202));
  ASSERT_TRUE(fake->WaitForEntries(2));
  EXPECT_TRUE(fake->FirstWasInterrupted());
  auto result = WaitForResult(&corrector, 202);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->ok);
}

// Test the race where a client is cancelled after the worker dequeues a
// request, but just before the transport registers its wakeup callback.
class LateRegisterZenzClient final : public ZenzClient {
 public:
  bool IsAvailable() const override { return true; }
  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override {
    {
      std::unique_lock<std::mutex> lock(mu_);
      before_registration_ = true;
      cv_.notify_all();
      cv_.wait_for(lock, std::chrono::seconds(4), [this] {
        return allow_registration_ || IsStopRequested();
      });
    }
    ScopedInterrupt interrupt(*this, [this] {
      std::lock_guard<std::mutex> lock(mu_);
      notified_ = true;
      cv_.notify_all();
    });
    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait_for(lock, std::chrono::seconds(3), [this] {
        return notified_ || IsStopRequested();
      });
    }
    ZenzLiveResponse response;
    response.generation = request.generation;
    response.ok = !IsStopRequested() && !IsCancelRequested();
    return response;
  }
  void WaitForRegistrationPoint() {
    std::unique_lock<std::mutex> lock(mu_);
    EXPECT_TRUE(cv_.wait_for(lock, std::chrono::seconds(3), [this] {
      return before_registration_;
    }));
  }
  void AllowRegistration() {
    std::lock_guard<std::mutex> lock(mu_);
    allow_registration_ = true;
    cv_.notify_all();
  }
  bool WasNotified() {
    std::lock_guard<std::mutex> lock(mu_);
    return notified_;
  }
 private:
  std::mutex mu_;
  std::condition_variable cv_;
  bool before_registration_ = false;
  bool allow_registration_ = false;
  bool notified_ = false;
};

TEST(ZenzLiveCorrectorTest, CancelBeforeTransportRegistrationIsNotLost) {
  auto client = std::make_unique<LateRegisterZenzClient>();
  LateRegisterZenzClient* fake = client.get();
  ZenzLiveCorrector corrector(std::move(client));
  corrector.Submit(SyntheticRequest(301));
  fake->WaitForRegistrationPoint();
  corrector.CancelPending();
  fake->AllowRegistration();
  // Wait until the original conversion has returned. Cancellation must be
  // delivered even when the callback was registered after CancelPending().
  corrector.Submit(SyntheticRequest(302));
  auto second = WaitForResult(&corrector, 302);
  ASSERT_TRUE(second.has_value());
  EXPECT_TRUE(fake->WasNotified());
}

class HistoryPreparingClient final : public ZenzClient {
 public:
  bool IsAvailable() const override { return true; }

  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override {
    ZenzLiveResponse response;
    response.generation = request.generation;
    response.ok = true;
    if (!request.prepare_history) {
      response.debug = "ok_prepare";
      response.value = request.key;
      return response;
    }

    ScopedInterrupt interrupt(*this, [this] {
      std::lock_guard<std::mutex> lock(mu_);
      cv_.notify_all();
    });
    std::unique_lock<std::mutex> lock(mu_);
    preparations_.push_back(request);
    cv_.notify_all();
    cv_.wait_for(lock, std::chrono::seconds(5),
                 [this] { return IsCancelRequested() || IsStopRequested(); });
    if (IsCancelRequested()) ++cancelled_;
    response.value = "must-never-be-published";
    return response;
  }

  std::optional<ZenzLiveRequest> WaitForPreparation(size_t count) {
    std::unique_lock<std::mutex> lock(mu_);
    if (!cv_.wait_for(lock, std::chrono::seconds(5),
                      [&] { return preparations_.size() >= count; })) {
      return std::nullopt;
    }
    return preparations_[count - 1];
  }

  int cancelled() const { return cancelled_; }  // Only after Stop() joins.

 private:
  std::mutex mu_;
  std::condition_variable cv_;
  std::vector<ZenzLiveRequest> preparations_;
  int cancelled_ = 0;
};

TEST(ZenzLiveCorrectorTest, PublishesBeforePreparingOnlySelectedHistory) {
  auto client = std::make_unique<HistoryPreparingClient>();
  auto* fake = client.get();
  ZenzLiveCorrector corrector(std::move(client));
  const std::string eos(1, '\0');
  const std::string history = "前文" + eos + "\uEE00カナエ\uEE01佳苗" + eos;
  auto request = SyntheticRequest(401);
  request.history_scope = 123;
  request.pipe_name = "test-pipe";
  request.timeout_msec = 250;
  request.adoption_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  request.prompt = history + "\uEE04見本\uEE02左\uEE07右\uEE00カナエサン\uEE01";
  corrector.Submit(request);

  const auto warm = fake->WaitForPreparation(1);
  ASSERT_TRUE(warm.has_value());
  const auto result = corrector.TakeResult(request.generation);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->value, request.key);
  EXPECT_EQ(warm->prompt, history);
  EXPECT_EQ(warm->history_scope, request.history_scope);
  EXPECT_EQ(warm->pipe_name, request.pipe_name);
  EXPECT_EQ(warm->timeout_msec, request.timeout_msec);
  EXPECT_TRUE(warm->adoption_deadline == request.adoption_deadline);
  EXPECT_TRUE(warm->key.empty());

  // A new submission must interrupt preparation even with a reused generation.
  corrector.CancelPending();  // Same-as-Mozc cleanup after taking the result.
  EXPECT_FALSE(fake->IsCancelRequested());
  request.key = "next";
  corrector.Submit(request);
  ASSERT_TRUE(fake->WaitForPreparation(2).has_value());
  const auto next = corrector.TakeResult(request.generation);
  ASSERT_TRUE(next.has_value());
  EXPECT_EQ(next->value, request.key);
  corrector.Stop();
  EXPECT_EQ(fake->cancelled(), 1);
}

TEST(ZenzLiveCorrectorTest, RevocationWhileConvertingPreventsLatePreparation) {
  auto client = std::make_unique<BlockingZenzClient>();
  auto* fake = client.get();
  ZenzLiveCorrector corrector(std::move(client));
  auto request = SyntheticRequest(403);
  request.history_scope = 125;
  request.prompt.assign("a\0b", 3);
  corrector.Submit(request);
  ASSERT_TRUE(fake->WaitForEntries(1));
  corrector.CancelPreparation();
  EXPECT_FALSE(fake->IsCancelRequested());
  fake->ReleaseFirst();
  const auto result = WaitForResult(&corrector, 403);
  ASSERT_TRUE(result && result->ok);
  // The next submission reuses the generation. Entry into both of its
  // phases proves the earlier cancellation was scoped to one submission.
  fake->ReleaseSecond();
  request.history_scope = 126;
  corrector.Submit(request);
  ASSERT_TRUE(fake->WaitForEntries(3));
  corrector.Stop();
  EXPECT_EQ(fake->Calls(), 3);
  EXPECT_EQ(fake->Scopes(), (std::vector<uint64_t>{125, 126, 126}));
}

TEST(ZenzLiveCorrectorTest, StalePollCannotDiscardNewerPublishedResult) {
  auto client = std::make_unique<HistoryPreparingClient>();
  auto* fake = client.get();
  ZenzLiveCorrector corrector(std::move(client));
  auto request = SyntheticRequest(405);
  request.history_scope = 127;
  request.prompt.assign("a\0b", 3);
  corrector.Submit(request);
  ASSERT_TRUE(fake->WaitForPreparation(1));
  EXPECT_FALSE(corrector.TakeResult(404));
  EXPECT_TRUE(corrector.TakeResult(405));
  EXPECT_FALSE(corrector.TakeResult(405));
}

TEST(ZenzLiveCorrectorTest, DisablingHistoryKeepsPublishedResult) {
  auto client = std::make_unique<HistoryPreparingClient>();
  auto* fake = client.get();
  ZenzLiveCorrector corrector(std::move(client));
  auto request = SyntheticRequest(402);
  request.history_scope = 124;
  request.prompt.assign("a\0b", 3);
  corrector.Submit(request);
  ASSERT_TRUE(fake->WaitForPreparation(1).has_value());
  corrector.CancelPreparation();
  const auto result = corrector.TakeResult(request.generation);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->value, request.key);
  corrector.Stop();
  EXPECT_EQ(fake->cancelled(), 1);
}

}  // namespace
}  // namespace session
}  // namespace mozc

// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/worker.h"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace mozc::mitsume {
namespace {

class AsyncWorker final : public Worker {
 public:
  explicit AsyncWorker(std::unique_ptr<Backend> backend)
      : backend_(std::move(backend)) {}

  ~AsyncWorker() override {
    {
      std::lock_guard lock(mu_);
      stopping_ = true;
      Clear();
    }
    wake_.notify_one();
    if (thread_.joinable()) thread_.join();
  }

  Ticket Submit(Query query) override {
    if (!ValidReading(query.reading) || !ValidSurfaces(query.surfaces))
      return 0;
    std::lock_guard lock(mu_);
    Clear();
    if (!thread_.joinable()) thread_ = std::thread(&AsyncWorker::Run, this);
    if (++sequence_ == 0) ++sequence_;
    current_ = sequence_;
    pending_ = std::move(query);
    wake_.notify_one();
    return current_;
  }

  std::shared_ptr<const Evidence> Take(Ticket ticket) override {
    std::lock_guard lock(mu_);
    if (!ticket || ticket != current_) return nullptr;
    auto result = std::move(ready_);
    Clear();
    return result;
  }

  void Discard(Ticket ticket) override {
    std::lock_guard lock(mu_);
    if (ticket == current_) Clear();
  }

  void Reset() override {
    std::lock_guard lock(mu_);
    Clear();
    reset_ = true;
    wake_.notify_one();
  }

 private:
  void Clear() {
    current_ = 0;
    pending_.reset();
    ready_.reset();
  }

  void Run() {
    using Clock = std::chrono::steady_clock;
    Clock::time_point retry{};
    std::unique_lock lock(mu_);
    for (;;) {
      wake_.wait(lock, [&] { return stopping_ || reset_ || pending_; });
      if (stopping_) break;
      if (reset_) {
        reset_ = false;
        lock.unlock();
        backend_->Stop();
        retry = {};
        lock.lock();
        continue;
      }
      if (Clock::now() < retry) {
        Clear();
        continue;
      }
      const Ticket ticket = current_;
      Query query = std::move(*pending_);
      pending_.reset();
      lock.unlock();
      const bool started = backend_->Start();
      lock.lock();
      if (started && ticket != current_) continue;  // canceled during startup
      lock.unlock();
      auto result = started ? backend_->Convert(query) : nullptr;
      if (!result || !result->Matches(query.reading, query.surfaces)) {
        result.reset();
        backend_->Stop();
        retry = Clock::now() + std::chrono::seconds(2);
      }
      lock.lock();
      if (ticket == current_) ready_ = std::move(result);
    }
    lock.unlock();
    backend_->Stop();
  }

  const std::unique_ptr<Backend> backend_;
  std::mutex mu_;
  std::condition_variable wake_;
  bool stopping_ = false;
  bool reset_ = false;
  Ticket sequence_ = 0;
  Ticket current_ = 0;
  std::optional<Query> pending_;
  std::shared_ptr<const Evidence> ready_;
  std::thread thread_;
};

}  // namespace

std::shared_ptr<Worker> MakeWorker(std::unique_ptr<Backend> backend) {
  return std::make_shared<AsyncWorker>(std::move(backend));
}
}  // namespace mozc::mitsume

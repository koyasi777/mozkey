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
    due_ = Clock::now() + std::chrono::milliseconds(70);
    return current_;
  }

  std::shared_ptr<const Evidence> Take(Ticket ticket, Deadline limit) override {
    std::unique_lock lock(mu_);
    if (!ticket || ticket != current_) return nullptr;
    if (limit != Deadline{} && !done_) {
      due_ = {};
      wake_.notify_all();
      wake_.wait_until(lock, limit,
                       [&] { return done_ || ticket != current_; });
      if (ticket != current_) return nullptr;
    }
    // Timestamp publication, not wakeup. A late final must never displace
    // an on-time forward pass even if the caller was descheduled.
    auto result = final_.At(limit);
    if (!result) result = forward_.At(limit);
    Clear();
    return result;
  }

  void Expedite(Ticket ticket, Deadline at) override {
    std::lock_guard lock(mu_);
    if (ticket == current_ && at < due_) {
      due_ = at;
      wake_.notify_all();
    }
  }

  bool Settled(Ticket ticket) override {
    std::lock_guard lock(mu_);
    return ticket != current_ || done_;
  }
  void Discard(Ticket ticket) override {
    std::lock_guard lock(mu_);
    if (ticket == current_) Clear();
  }

  void Reset() override {
    std::lock_guard lock(mu_);
    Clear();
    reset_ = true;
  }

 private:
  struct Result {
    std::shared_ptr<const Evidence> evidence;
    Deadline published;
    std::shared_ptr<const Evidence> At(Deadline limit) const {
      return limit == Deadline{} || published <= limit ? evidence : nullptr;
    }
  };

  void Clear() {
    current_ = 0;
    pending_.reset();
    forward_ = {};
    final_ = {};
    done_ = false;
    // The caller holds mu_ through any replacement submission or reset.
    wake_.notify_all();
  }

  void Run() {
    std::optional<Model> active;
    Deadline retry[2]{};
    std::unique_lock lock(mu_);
    for (;;) {
      wake_.wait(lock, [&] { return stopping_ || reset_ || pending_; });
      if (stopping_) break;
      if (reset_) {
        reset_ = false;
        lock.unlock();
        backend_->Stop();
        active.reset();
        retry[0] = retry[1] = {};
        lock.lock();
        continue;
      }
      const Model model = pending_->model;
      auto& retry_at = retry[model == Model::kMedium ? 1 : 0];
      if (Clock::now() < retry_at) {
        Clear();
        continue;
      }
      const Ticket ticket = current_;
      Query query = std::move(*pending_);
      pending_.reset();
      lock.unlock();
      // Start loading on the first eligible key. Only inference is debounced.
      if (active && *active != model) backend_->Stop();
      active = model;
      const bool started = backend_->Start(model);
      lock.lock();
      if (started) {
        while (ticket == current_ && Clock::now() < due_) {
          const auto due = due_;
          wake_.wait_until(lock, due);
        }
        if (ticket != current_) continue;
      }
      lock.unlock();
      auto publish = [&](std::shared_ptr<const Evidence> value) {
        if (model != Model::kMedium || !value ||
            !value->Matches(query.reading, query.surfaces))
          return false;
        std::lock_guard guard(mu_);
        if (ticket != current_) return false;
        forward_ = {std::move(value), Clock::now()};
        return true;
      };
      auto result = started ? backend_->Convert(query, publish) : nullptr;
      if (!result || !result->Matches(query.reading, query.surfaces)) {
        result.reset();
        backend_->Stop();
        active.reset();
        retry_at = Clock::now() + std::chrono::seconds(2);
      }
      lock.lock();
      if (ticket == current_) {
        final_ = {std::move(result), Clock::now()};
        done_ = true;
        wake_.notify_all();
      }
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
  Deadline due_{};
  Result forward_{};
  Result final_{};
  bool done_ = false;
  std::thread thread_;
};

}  // namespace

std::shared_ptr<Worker> MakeWorker(std::unique_ptr<Backend> backend) {
  return std::make_shared<AsyncWorker>(std::move(backend));
}
}  // namespace mozc::mitsume

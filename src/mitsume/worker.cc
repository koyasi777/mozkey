// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/worker.h"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace mozc::mitsume {
namespace {

class AsyncWorker final : public Worker {
 public:
  AsyncWorker(std::unique_ptr<Backend> backend,
              std::chrono::milliseconds idle_timeout)
      : backend_(std::move(backend)), idle_timeout_(idle_timeout) {}

  ~AsyncWorker() override {
    {
      std::lock_guard lock(mu_);
      stopping_ = true;
      Clear();
    }
    if (thread_.joinable()) thread_.join();
  }

  bool IsModelAvailable(Model model) const override {
    return backend_->IsModelAvailable(model);
  }

  Ticket Submit(Query query) override {
    // Invalid input must neither displace a valid ticket nor turn a local
    // serialization error into a backend failure and retry delay.
    if (!ValidReading(query.reading) || !ValidLeftContext(query.left) ||
        !ValidSurfaces(query.surfaces))
      return 0;
    std::lock_guard lock(mu_);
    Clear();
    EnsureThread();
    if (++sequence_ == 0) ++sequence_;
    current_ = sequence_;
    pending_ = std::move(query);
    due_ = Clock::now() + std::chrono::milliseconds(70);
    return current_;
  }

  std::shared_ptr<const Evidence> Take(Ticket ticket, Deadline limit) override {
    std::unique_lock lock(mu_);
    if (!ticket || ticket != current_) return nullptr;
    // A delayed preview passes its original cutoff to select evidence that
    // was already published. Do not wake the worker for an expired take:
    // even a timed-out wait can release mu_ and start obsolete inference.
    if (limit != Deadline{} && !done_ && Clock::now() < limit) {
      cutoff_ = limit;
      due_ = {};
      wake_.notify_all();
      wake_.wait_until(lock, limit,
                       [&] { return done_ || ticket != current_; });
      if (ticket != current_) return nullptr;
    }
    // Timestamp publication, not wakeup. A late final must never displace
    // an on-time forward pass even if the caller was descheduled.
    // A nonblocking take can race the preview cutoff while acquiring mu_.
    if (limit == Deadline{}) limit = cutoff_;
    auto result = final_.At(limit);
    if (!result) result = forward_.At(limit);
    Clear();
    return result;
  }

  void Expedite(Ticket ticket, Deadline at, Deadline preview_limit) override {
    std::lock_guard lock(mu_);
    if (!ticket || ticket != current_) return;
    // Even when the normal debounce wins, a late callback must not allow
    // a new inference stage to start after the preview window.
    cutoff_ = preview_limit;
    if (at < due_) {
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
    if (ticket && ticket == current_) Clear();
  }

  void PrepareFirstClient(Model model) override {
    std::lock_guard lock(mu_);
    if (thread_.joinable() || first_client_revoked_) return;
    pristine_model_ = model;
    prepare_ = model;
    EnsureThread();
  }

  void PrepareForInput(Model model) override {
    std::lock_guard lock(mu_);
    // A ticket owns its result even after idle release. Never switch a
    // loaded model or wake the dispatcher for repeated edits while warm.
    if (current_ || active_ || prepare_ || reset_ || stopping_ ||
        Clock::now() < RetryAt(model))
      return;
    prepare_ = model;
    EnsureThread();
    wake_.notify_all();
  }

  void Reset() override { ResetBackend(std::nullopt); }
  void ResetAndPrepare(Model model) override { ResetBackend(model); }

 private:
  void EnsureThread() {
    if (!thread_.joinable()) thread_ = std::thread(&AsyncWorker::Run, this);
  }

  void ResetBackend(std::optional<Model> prepare) {
    std::lock_guard lock(mu_);
    // Public capability updates may arrive in multiple batches. Only an
    // untouched startup has no text, result, ticket or prefix cache to clear.
    // Reuse does not wake the dispatcher or extend an idle lease.
    if (prepare && prepare == pristine_model_) return;
    Clear();
    // Reset revokes speculative first-client startup even before the first
    // dispatch. Only an existing dispatcher has a backend to stop. With no
    // thread, a pending reset could never clear and would suppress later
    // model-only preparation on an independently authorized edit.
    first_client_revoked_ = true;
    reset_ = thread_.joinable();
    pristine_model_ = prepare;
    prepare_ = prepare;
    if (prepare_) EnsureThread();
  }

  struct Result {
    std::shared_ptr<const Evidence> evidence;
    Deadline published;
    std::shared_ptr<const Evidence> At(Deadline limit) const {
      return limit == Deadline{} || published <= limit ? evidence : nullptr;
    }
  };

  void Clear() {
    pristine_model_.reset();
    current_ = 0;
    cutoff_ = {};
    pending_.reset();
    prepare_.reset();
    forward_ = {};
    final_ = {};
    done_ = false;
    // The caller holds mu_ through any replacement submission or reset.
    wake_.notify_all();
  }

  bool Expired(Deadline now) const {
    return cutoff_ != Deadline{} && now >= cutoff_;
  }

  Deadline& RetryAt(Model model) {
    return retry_[model == Model::kMedium ? 1 : 0];
  }

  // Only the dispatcher owns the backend. Leave any new request queued
  // while reaping the old child, then recheck the queue and its deadline.
  void StopActive(std::unique_lock<std::mutex>& lock) {
    lock.unlock();
    backend_->Stop();
    lock.lock();
    active_.reset();
  }

  std::shared_ptr<const Evidence> Convert(
      Ticket ticket, const Query& query, const std::function<bool()>& cancelled) {
    auto publish = [&](std::shared_ptr<const Evidence> value) {
      if (query.model != Model::kMedium || !value ||
          !value->Matches(query.reading, query.surfaces))
        return false;
      std::lock_guard guard(mu_);
      if (ticket != current_) return false;
      forward_ = {std::move(value), Clock::now()};
      // Do not request a second pass after the consumption deadline.
      return !Expired(forward_.published);
    };
    auto result = backend_->ConvertWithCancel(query, publish, cancelled);
    if (!result || !result->Matches(query.reading, query.surfaces))
      return nullptr;
    return result;
  }

  void Run() {
    std::unique_lock lock(mu_);
    for (;;) {
      const auto work = [&] {
        return stopping_ || reset_ || pending_ || prepare_;
      };
      if (active_ && idle_timeout_ > std::chrono::milliseconds::zero()) {
        if (!wake_.wait_for(lock, idle_timeout_, work)) {
          pristine_model_.reset();
          // Accept new preparation once idle shutdown is irrevocable.
          active_.reset();
          // Only the dispatch thread owns the backend. A session can submit
          // while Stop() is reaping the child. Leave the queue, deadlines,
          // retry policy and any unconsumed result alone.
          lock.unlock();
          backend_->Stop();
          lock.lock();
          continue;
        }
      } else {
        wake_.wait(lock, work);
      }
      if (stopping_) break;
      if (reset_) {
        lock.unlock();
        backend_->Stop();
        lock.lock();
        reset_ = false;
        active_.reset();
        retry_[0] = retry_[1] = {};
        continue;
      }
      // A real submission replaces any unstarted preparation. A load
      // already in flight can serve its first ticket for the same model.
      const Model model = pending_ ? pending_->model : *prepare_;
      prepare_.reset();
      auto& retry_at = RetryAt(model);
      const auto now = Clock::now();
      if (now < retry_at || Expired(now)) {
        Clear();
        continue;
      }
      if (active_ && *active_ != model) {
        StopActive(lock);
        continue;
      }
      // Loading needs only the model. Keep the payload in pending_ so a
      // reset, replacement or expired Take can release it during startup.
      active_ = model;
      lock.unlock();
      // Once the backend has observed a switch it may have torn down IPC.
      // Do not revive it if another edit switches back before it returns.
      bool retired = false;
      const auto cancelled = [this, model, &retired] {
        std::lock_guard guard(mu_);
        if (pending_ && pending_->model != model) retired = true;
        return stopping_ || reset_ || retired;
      };
      const bool started = backend_->StartWithCancel(model, cancelled);
      lock.lock();
      // A cancelled load belongs to the old backend. Let the reset branch
      // stop it exactly once. Never mark a fresh preparation failed or
      // revoke its ability to absorb duplicate capability notifications.
      if (reset_ || stopping_) continue;
      if (retired) {
        StopActive(lock);
        continue;
      }
      if (started) {
        // A new edit for this model can use the completed load. A reset
        // must still tear down the child before servicing any new request.
        if (!pending_ || pending_->model != model) continue;
        const Ticket ticket = current_;
        while (ticket == current_ && Clock::now() < due_) {
          const auto due = due_;
          wake_.wait_until(lock, due);
        }
        if (ticket != current_) continue;
        if (Expired(Clock::now())) {
          Clear();
          continue;
        }
        Query query = std::move(*pending_);
        pending_.reset();
        lock.unlock();
        auto result = Convert(ticket, query, cancelled);
        lock.lock();
        // A reset owns cleanup, including any fresh model preparation.
        // A cancelled read is not a failure of the replacement backend.
        if (reset_ || stopping_) continue;
        if (retired) {
          StopActive(lock);
          continue;
        }
        const bool success = result != nullptr;
        if (ticket == current_) {
          final_ = {std::move(result), Clock::now()};
          done_ = true;
          wake_.notify_all();
        }
        if (success) continue;
      } else if (pending_ && pending_->model == model) {
        // This model's retry interval also blocks a replacement ticket.
        // Release it now, without waiting for child cleanup.
        Clear();
      }
      pristine_model_.reset();
      // Publish failure (including any usable forward pass) before the
      // potentially blocking reap. Only then start the retry interval.
      StopActive(lock);
      retry_at = Clock::now() + std::chrono::seconds(2);
    }
    lock.unlock();
    backend_->Stop();
  }

  const std::unique_ptr<Backend> backend_;
  const std::chrono::milliseconds idle_timeout_;
  std::mutex mu_;
  std::condition_variable wake_;
  bool stopping_ = false;
  bool reset_ = false;
  bool first_client_revoked_ = false;
  Ticket sequence_ = 0;
  Ticket current_ = 0;
  // Set only on a clean initialization path. Clear() invalidates this
  // before every accepted Submit(), including tickets later discarded.
  std::optional<Model> pristine_model_;
  std::optional<Model> prepare_;
  // Protected by mu_ even while Start() or Stop() runs without the lock.
  std::optional<Model> active_;
  Deadline retry_[2]{};
  std::optional<Query> pending_;
  Deadline due_{};
  Deadline cutoff_{};
  Result forward_{};
  Result final_{};
  bool done_ = false;
  std::thread thread_;
};

}  // namespace

std::shared_ptr<Worker> MakeWorker(std::unique_ptr<Backend> backend,
                                   std::chrono::milliseconds idle_timeout) {
  return std::make_shared<AsyncWorker>(std::move(backend), idle_timeout);
}
}  // namespace mozc::mitsume

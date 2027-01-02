#ifndef MOZC_SESSION_ZENZ_LIVE_CORRECTOR_H_
#define MOZC_SESSION_ZENZ_LIVE_CORRECTOR_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "absl/time/time.h"

namespace mozc {
namespace session {

struct ZenzLiveRequest {
  uint32_t generation = 0;

  // Original Mozc reading, usually hiragana.
  std::string key;

  // zenz prompt:
  //   U+EE02 + left_context + U+EE00 + reading_katakana + U+EE01
  std::string prompt;

  std::string reading_katakana;
  std::string left_context;

  // Current visible Mozc live conversion result.
  std::string mozc_value;

  // Runtime options.
  std::string pipe_name;
  uint32_t timeout_msec = 180;
  uint32_t max_output_chars = 128;

  absl::Time issued_at;
  // Set only for eligible requests containing selected, EOS-delimited history.
  uint64_t history_scope = 0;
  bool prepare_history = false;
  // Absolute local limit from submission through cold start and conversion.
  // It is never serialized. Standalone clients may use their own budgets.
  std::chrono::steady_clock::time_point adoption_deadline =
      std::chrono::steady_clock::time_point::max();
};

struct ZenzLiveResponse {
  uint32_t generation = 0;
  std::string key;
  std::string value;
  std::string debug;

  bool ok = false;
  bool timeout = false;

  absl::Duration latency = absl::ZeroDuration();
};

class ZenzClient {
 public:
  virtual ~ZenzClient() = default;

  virtual bool IsAvailable() const = 0;

  // Worker-only, best effort. Never send a request or accept user text.
  // Ordinary submission and shutdown may interrupt this call.
  virtual void PrepareRuntime() {}

  virtual ZenzLiveResponse Convert(const ZenzLiveRequest& request) = 0;

  // Sticky until Stop() has joined the worker.  A transport registers only a
  // wakeup callback; ownership of pipe/socket handles remains on the worker.
  void RequestStop() {
    std::lock_guard<std::mutex> lock(stop_mutex_);
    stop_requested_.store(true);
    if (interrupt_) {
      interrupt_();
    }
  }

  void ResetStop() { stop_requested_.store(false); }
  bool IsStopRequested() const { return stop_requested_.load(); }

  // Per-conversion interrupt, separate from the sticky lifecycle stop.
  // RequestCancel() may race with transport registration: the cancellation
  // remains latched until the *worker* reserves the next request. In-flight
  // transports must register a ScopedInterrupt to receive the wakeup.
  void RequestCancel() {
    std::lock_guard<std::mutex> lock(stop_mutex_);
    cancel_requested_.store(true);
    if (interrupt_) {
      interrupt_();
    }
  }

  // Called under ZenzLiveCorrector::mu_ immediately before starting a new
  // Convert(). Never reset on the calling/IME thread: that could erase a
  // cancellation belonging to an earlier in-flight request.
  void ResetCancel() { cancel_requested_.store(false); }
  bool IsCancelRequested() const { return cancel_requested_.load(); }

  class ScopedInterrupt {
   public:
    ScopedInterrupt(ZenzClient& client, std::function<void()> interrupt)
        : client_(client) {
      std::lock_guard<std::mutex> lock(client_.stop_mutex_);
      client_.interrupt_ = std::move(interrupt);
      if (client_.IsStopRequested() || client_.IsCancelRequested()) {
        client_.interrupt_();
      }
    }

    ~ScopedInterrupt() {
      std::lock_guard<std::mutex> lock(client_.stop_mutex_);
      client_.interrupt_ = nullptr;
    }

    ScopedInterrupt(const ScopedInterrupt&) = delete;
    ScopedInterrupt& operator=(const ScopedInterrupt&) = delete;

   private:
    ZenzClient& client_;
  };

 private:
  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> cancel_requested_{false};
  std::mutex stop_mutex_;
  std::function<void()> interrupt_;
};

class ZenzLiveCorrector {
 public:
  explicit ZenzLiveCorrector(std::unique_ptr<ZenzClient> client);
  ~ZenzLiveCorrector();

  ZenzLiveCorrector(const ZenzLiveCorrector&) = delete;
  ZenzLiveCorrector& operator=(const ZenzLiveCorrector&) = delete;

  // Only the first start may overlap model startup with a live delay.
  // A later call never interrupts a conversion or history preparation.
  void Start(bool prepare_runtime = false);
  void Stop();

  // Latest-only submission. A queued old request is overwritten and the
  // currently running conversion is asked to abandon its transport wait.
  void Submit(ZenzLiveRequest request);

  // Clears queued request/result. Requests interruption of in-flight
  // transport I/O without setting sticky RequestStop(). Result publication
  // is additionally guarded by the submission epoch. Cancellation of the
  // llama-server's own compute is not guaranteed.
  void CancelPending();
  // Revoke optional history work for this submission, even before
  // Convert returns. Keep its primary response and future submissions.
  void CancelPreparation();

  // Returns the latest result only if its generation matches.
  std::optional<ZenzLiveResponse> TakeResult(uint32_t generation);

 private:
  void WorkerLoop(bool prepare_runtime);

  std::unique_ptr<ZenzClient> client_;

  std::mutex mu_;
  std::condition_variable cv_;

  bool started_ = false;
  bool stop_ = false;
  bool preparing_ = false;
  bool preparation_revoked_ = false;  // Protected by mu_, reset on Submit.

  std::optional<ZenzLiveRequest> latest_request_;
  std::optional<ZenzLiveResponse> latest_result_;
  // Incremented on every Submit()/CancelPending(). Protects against stale
  // in-flight completion even when generation values happen to be reused.
  uint64_t request_epoch_ = 0;

  std::thread worker_;
};

}  // namespace session
}  // namespace mozc

#endif  // MOZC_SESSION_ZENZ_LIVE_CORRECTOR_H_

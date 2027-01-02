#include "session/zenz_live_corrector.h"

#include <chrono>
#include <utility>

#include "absl/log/log.h"
#include "zenz/zenz_wire_protocol.h"

namespace mozc {
namespace session {

ZenzLiveCorrector::ZenzLiveCorrector(std::unique_ptr<ZenzClient> client)
    : client_(std::move(client)) {}

ZenzLiveCorrector::~ZenzLiveCorrector() {
  Stop();
}

void ZenzLiveCorrector::Start(bool prepare_runtime) {
  std::lock_guard<std::mutex> lock(mu_);
  if (started_) {
    return;
  }
  stop_ = false;
  if (client_) {
    client_->ResetStop();
    // This is a new worker lifetime. CancelPending before the first eligible
    // live key, or during the preceding lifetime, cannot cancel a new hint.
    // Do this under mu_, never in WorkerLoop after a racing Submit or reset.
    if (prepare_runtime) client_->ResetCancel();
  }
  started_ = true;
  worker_ = std::thread(&ZenzLiveCorrector::WorkerLoop, this, prepare_runtime);
}

void ZenzLiveCorrector::Stop() {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!started_) {
      return;
    }
    stop_ = true;
    if (client_) {
      client_->RequestStop();
    }
    latest_request_.reset();
    latest_result_.reset();
  }
  cv_.notify_all();

  if (worker_.joinable()) {
    worker_.join();
  }

  std::lock_guard<std::mutex> lock(mu_);
  started_ = false;
}

void ZenzLiveCorrector::Submit(ZenzLiveRequest request) {
  Start();

  {
    std::lock_guard<std::mutex> lock(mu_);
    ++request_epoch_;
    // Wake a superseded in-flight Convert(). There is only one worker;
    // ResetCancel() is performed when that worker dequeues the next request.
    if (client_) {
      client_->RequestCancel();
    }
    preparation_revoked_ = false;
    latest_request_ = std::move(request);
    latest_result_.reset();
  }
  cv_.notify_one();
}

void ZenzLiveCorrector::CancelPreparation() {
  std::lock_guard<std::mutex> lock(mu_);
  preparation_revoked_ = true;
  if (preparing_) client_->RequestCancel();
}

void ZenzLiveCorrector::CancelPending() {
  std::lock_guard<std::mutex> lock(mu_);
  ++request_epoch_;
  // A consumed result may be dismissed as identical to Mozc. Its independent
  // history preparation can finish until Submit, Stop or CancelPreparation.
  if (client_ && (!preparing_ || latest_result_.has_value())) {
    client_->RequestCancel();
  }
  latest_request_.reset();
  latest_result_.reset();
}

std::optional<ZenzLiveResponse> ZenzLiveCorrector::TakeResult(
    uint32_t generation) {
  std::lock_guard<std::mutex> lock(mu_);
  // A delayed poll cannot consume a newer submission's reply. Submit,
  // CancelPending and Stop own invalidation, even on generation reuse.
  if (!latest_result_ || latest_result_->generation != generation) {
    return std::nullopt;
  }

  std::optional<ZenzLiveResponse> result = std::move(latest_result_);
  latest_result_.reset();
  return result;
}

void ZenzLiveCorrector::WorkerLoop(bool prepare_runtime) {
  // No request epoch or result belongs to a startup hint. In particular,
  // never clear a racing Submit/CancelPending/Stop here.
  if (prepare_runtime && client_ && client_->IsAvailable() &&
      !client_->IsCancelRequested() && !client_->IsStopRequested()) {
    client_->PrepareRuntime();
  }
  while (true) {
    std::optional<ZenzLiveRequest> request;
    uint64_t request_epoch = 0;

    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [this] {
        return stop_ || latest_request_.has_value();
      });

      if (stop_) {
        return;
      }

      request_epoch = request_epoch_;
      // Serialize ResetCancel() with Submit()/CancelPending() under mu_;
      // otherwise a new request could clear an in-flight cancellation.
      if (client_) {
        client_->ResetCancel();
      }
      request = std::move(latest_request_);
      latest_request_.reset();
    }

    if (!request.has_value()) {
      continue;
    }

    ZenzLiveResponse response;
    response.generation = request->generation;
    response.key = request->key;

    const auto expired = [&] {
      return std::chrono::steady_clock::now() >= request->adoption_deadline;
    };
    const auto may_start = [&] {
      return !client_->IsCancelRequested() && !client_->IsStopRequested() &&
             !expired();
    };
    if (client_ && client_->IsAvailable() && may_start()) {
      response = client_->Convert(*request);
    } else {
      response.ok = false;
      response.debug = "zenz_client_unavailable";
    }
    // A backend may ignore cancellation and return a usable-looking reply
    // too late. Do not publish its value or start a history warm-up.
    if (expired()) {
      response = {};
      response.generation = request->generation;
      response.key = request->key;
      response.timeout = true;
      response.debug = "zenz_async_timeout";
    }

    const size_t end = request->prompt.rfind(nagamochi::kBoundary);
    const bool offered = request->history_scope != 0 && response.ok &&
                         response.debug == zenz::kPrepareAfterResult &&
                         end < nagamochi::kMaxHistoryBytes &&
                         end + 1 < request->prompt.size();
    bool prepare;
    {
      std::lock_guard<std::mutex> lock(mu_);

      // A cancellation or superseding submission must invalidate the result
      // even when an in-flight Convert() eventually returns. Generation alone
      // is insufficient here because a client may reuse it in a later submit.
      if (stop_ || request_epoch != request_epoch_) continue;
      latest_result_ = std::move(response);
      // Serialize the handoff with CancelPreparation. Before this point
      // the latch vetoes preparation. Afterwards the transport is woken.
      prepare = offered && !preparation_revoked_;
      preparing_ = prepare;
    }

    // Publish the actual correction FIRST. No second worker, new timer or
    // extra wait on the IME thread. A superseding request interrupts this
    // optional transport via the existing latch. Do not reset it here.
    if (prepare && may_start()) {
      ZenzLiveRequest warm;
      warm.generation = request->generation;
      warm.pipe_name = request->pipe_name;
      warm.timeout_msec = request->timeout_msec;
      warm.adoption_deadline = request->adoption_deadline;
      warm.history_scope = request->history_scope;
      warm.prepare_history = true;
      warm.prompt = request->prompt.substr(0, end + 1);
      // Never publish the sampled token or a warm-up error as a correction.
      (void)client_->Convert(warm);
    }
    if (prepare) {
      std::lock_guard<std::mutex> lock(mu_);
      preparing_ = false;
    }
  }
}

}  // namespace session
}  // namespace mozc

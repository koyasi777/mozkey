// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_MITSUME_WORKER_H_
#define MOZC_MITSUME_WORKER_H_

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "mitsume/evidence.h"

namespace mozc::mitsume {

enum class Model { kNano, kMedium };

struct Query {
  std::string reading;
  std::string left;
  std::vector<std::string> surfaces;
  Model model = Model::kNano;
  // Server-only attribution. Never serialize it or the reading.
  Literals literals = {};
  bool Valid() const {
    return ValidReading(reading, literals) && ValidLeftContext(left) &&
           ValidSurfaces(surfaces, literals);
  }
  bool operator==(const Query&) const = default;
};

// Shared by sessions. One running request plus the latest pending request.
// Take consumes even an unfinished ticket. Only explicit Space may wait.
class Worker {
 public:
  using Clock = std::chrono::steady_clock;
  using Deadline = Clock::time_point;
  using Ticket = uint64_t;
  virtual ~Worker() = default;
  // Query the selected model at configuration boundaries, before submitting.
  virtual bool IsModelAvailable(Model /*model*/) const { return true; }
  virtual Ticket Submit(Query query) = 0;
  virtual std::shared_ptr<const Evidence> Take(Ticket ticket,
                                               Deadline deadline = {}) = 0;
  virtual void Discard(Ticket ticket) = 0;
  virtual void Reset() = 0;
  // Schedule a preview without postponing an earlier start. A delayed timer
  // cannot extend the scoring window. Explicit Space sets its own limit in
  // Take(). Polling neither consumes nor waits for a result.
  virtual void Expedite(Ticket ticket, Deadline start_by,
                        Deadline preview_limit = {}) = 0;
  virtual bool Settled(Ticket ticket) = 0;
  // Only the first client may overlap model-only startup with initialization.
  // Never refresh a running worker, submit text, or replace existing work.
  virtual void PrepareFirstClient(Model /*model*/) {}
  // An allowed edit may pre-load a cold model, including after idle release.
  // No text, ticket, deadline change or renewal of a running model's lease.
  virtual void PrepareForInput(Model /*model*/) {}
  // Reset all tickets and caches. Optionally prepare only the new model on
  // the dispatcher. Repeating an untouched model-only preparation need
  // not reload weights. This is not a scoring request and conveys no text.
  virtual void ResetAndPrepare(Model /*model*/) { Reset(); }
};

// Return false to decline reverse scoring for a superseded generation.
using PublishForward = std::function<bool(std::shared_ptr<const Evidence>)>;

// Only the dispatch thread may perform transport I/O. A backend owns its
// process and bounds startup and IPC independently of presentation time.
class Backend {
 public:
  virtual ~Backend() = default;
  // Called from the session thread. Never touch mutable dispatch state or IPC.
  virtual bool IsModelAvailable(Model /*model*/) const { return true; }
  virtual bool Start(Model model) = 0;  // Also true if already running.
  // Called on the dispatcher. The predicate is valid only during this call.
  // Reset, shutdown or a queued request for a different model can revoke
  // the backend. Same-model edits and ticket expiry leave it reusable.
  virtual bool StartWithCancel(Model model,
                               const std::function<bool()>& /*cancelled*/) {
    return Start(model);
  }
  virtual std::shared_ptr<const Evidence> Convert(
      const Query& query, const PublishForward& publish) = 0;
  // Like startup, a transport may interrupt a blocked conversion on a
  // backend revocation. Discarding a ticket is not a reset.
  virtual std::shared_ptr<const Evidence> ConvertWithCancel(
      const Query& query, const PublishForward& publish,
      const std::function<bool()>& /*cancelled*/) {
    return Convert(query, publish);
  }
  virtual void Stop() = 0;
};

// A positive idle timeout releases the model and child-side caches after
// dispatch becomes idle. Already published evidence belongs to its ticket.
std::shared_ptr<Worker> MakeWorker(
    std::unique_ptr<Backend> backend,
    std::chrono::milliseconds idle_timeout = std::chrono::milliseconds::zero());

}  // namespace mozc::mitsume
#endif  // MOZC_MITSUME_WORKER_H_

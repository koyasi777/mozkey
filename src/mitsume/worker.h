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
    return ValidReading(reading, literals) && ValidSurfaces(surfaces, literals);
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
  virtual Ticket Submit(Query query) = 0;
  virtual std::shared_ptr<const Evidence> Take(Ticket ticket,
                                               Deadline deadline = {}) = 0;
  virtual void Discard(Ticket ticket) = 0;
  virtual void Reset() = 0;
  // Move a queued start earlier. Polling neither consumes nor waits for a
  // result. Expired and superseded requests need no further callbacks.
  virtual void Expedite(Ticket ticket, Deadline start_by) = 0;
  virtual bool Settled(Ticket ticket) = 0;
};

// Return false to decline reverse scoring for a superseded generation.
using PublishForward = std::function<bool(std::shared_ptr<const Evidence>)>;

// Only the dispatch thread may perform transport I/O. A backend owns its
// process and bounds startup and IPC independently of presentation time.
class Backend {
 public:
  virtual ~Backend() = default;
  virtual bool Start(Model model) = 0;  // Also true if already running.
  virtual std::shared_ptr<const Evidence> Convert(
      const Query& query, const PublishForward& publish) = 0;
  virtual void Stop() = 0;
};

std::shared_ptr<Worker> MakeWorker(std::unique_ptr<Backend> backend);

}  // namespace mozc::mitsume
#endif  // MOZC_MITSUME_WORKER_H_

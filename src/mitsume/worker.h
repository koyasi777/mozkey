// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_MITSUME_WORKER_H_
#define MOZC_MITSUME_WORKER_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "mitsume/evidence.h"

namespace mozc::mitsume {

struct Query {
  std::string reading;
  std::string left;
  std::vector<std::string> surfaces;
  bool operator==(const Query&) const = default;
};

// Shared by sessions. One running request plus the latest pending request.
// Take consumes even an unfinished ticket. There is no wait or retry on Space.
class Worker {
 public:
  using Ticket = uint64_t;
  virtual ~Worker() = default;
  virtual Ticket Submit(Query query) = 0;
  virtual std::shared_ptr<const Evidence> Take(Ticket ticket) = 0;
  virtual void Discard(Ticket ticket) = 0;
  virtual void Reset() = 0;
};

// Only the dispatch thread may perform transport I/O. A backend owns its
// process and bounds startup and IPC independently of presentation time.
class Backend {
 public:
  virtual ~Backend() = default;
  virtual bool Start() = 0;  // Also true if already running.
  virtual std::shared_ptr<const Evidence> Convert(const Query& query) = 0;
  virtual void Stop() = 0;
};

std::shared_ptr<Worker> MakeWorker(std::unique_ptr<Backend> backend);

}  // namespace mozc::mitsume
#endif  // MOZC_MITSUME_WORKER_H_

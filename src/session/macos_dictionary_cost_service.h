// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_SESSION_MACOS_DICTIONARY_COST_SERVICE_H_
#define MOZC_SESSION_MACOS_DICTIONARY_COST_SERVICE_H_

#include <atomic>
#include <mutex>
#include <string_view>
#include <thread>

#include "ipc/macos_dictionary_cost_socket.h"

namespace mozc {

// The owner starts/stops this service on the server lifecycle thread, and
// calls RunOrdinary on the single ordinary IPC thread. The handler and its
// captured objects must outlive Stop(). No socket I/O holds dispatch_mutex_.
class MacDictionaryCostService {
 public:
  MacDictionaryCostService() = default;
  ~MacDictionaryCostService();
  MacDictionaryCostService(const MacDictionaryCostService&) = delete;
  MacDictionaryCostService& operator=(const MacDictionaryCostService&) = delete;

  // One-shot. A missing or unusable endpoint is nonfatal to ordinary IPC.
  bool Start(std::string_view path, ipc::dictionary_cost::Peer peer,
             ipc::dictionary_cost::Listener::Handler handler);
  // Requests termination and joins the worker. Never call from a callback
  // or while holding dispatch_mutex_. The owner serializes Start/Stop.
  void Stop();

  // Keep the existing synchronous command dispatcher as the authority for
  // shutdown. An ordinary command never waits for socket I/O, only for a
  // lookup already executing against the same handler.
  template <typename Command>
  bool RunOrdinary(Command&& command) {
    ordinary_pending_.store(true);
    const std::lock_guard<std::mutex> lock(dispatch_mutex_);
    ordinary_pending_.store(false);
    const bool available = command();
    if (!available) {
      stopping_.store(true);
    }
    return available;
  }

 private:
  std::mutex dispatch_mutex_;
  std::atomic<bool> ordinary_pending_{false};
  std::atomic<bool> stopping_{false};
  std::thread worker_;
};

}  // namespace mozc
#endif  // MOZC_SESSION_MACOS_DICTIONARY_COST_SERVICE_H_

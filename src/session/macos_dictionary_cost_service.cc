// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "session/macos_dictionary_cost_service.h"

#include <chrono>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

#include "ipc/macos_dictionary_cost_socket.h"

namespace mozc {
namespace cost = ipc::dictionary_cost;
namespace {
constexpr auto kIdleTimeout = std::chrono::seconds(1);
constexpr auto kIoTimeout = std::chrono::seconds(2);
constexpr auto kErrorBackoff = std::chrono::milliseconds(50);
}  // namespace

MacDictionaryCostService::~MacDictionaryCostService() { Stop(); }

bool MacDictionaryCostService::Start(std::string_view path, cost::Peer peer,
                                     cost::Listener::Handler handler) {
  if (worker_.joinable() || stopping_.load() || !handler ||
      peer.executable.empty()) {
    return false;
  }
  auto listener = std::make_unique<cost::Listener>();
  if (!listener->Open(path)) {
    return false;
  }
  try {
    worker_ = std::thread([this, listener = std::move(listener),
                           peer = std::move(peer),
                           handler = std::move(handler)] {
      while (!stopping_.load()) {
        const cost::Status status = listener->ServeOne(
            peer, kIdleTimeout, kIoTimeout,
            [this, &handler](std::string_view request, std::string* reply) {
              // Neither incomplete input nor a slow response consumer may
              // block the ordinary dispatcher. Prefer pending ordinary work.
              if (stopping_.load() || ordinary_pending_.load()) {
                return false;
              }
              const std::unique_lock<std::mutex> lock(dispatch_mutex_,
                                                      std::try_to_lock);
              if (!lock.owns_lock() || stopping_.load() ||
                  ordinary_pending_.load()) {
                return false;
              }
              return handler(request, reply);
            });
        if (status == cost::Status::kIoError && !stopping_.load()) {
          // A persistent listener error must not cause a hot loop.
          std::this_thread::sleep_for(kErrorBackoff);
        }
      }
      // The captured listener is destroyed on this thread when it exits.
    });
  } catch (const std::system_error&) {
    // If thread creation failed, the captured listener is destroyed and the
    // ordinary server can continue without dictionary inspection.
    return false;
  }
  return true;
}

void MacDictionaryCostService::Stop() {
  stopping_.store(true);
  if (worker_.joinable()) {
    worker_.join();
  }
}

}  // namespace mozc

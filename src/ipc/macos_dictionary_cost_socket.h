// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_IPC_MACOS_DICTIONARY_COST_SOCKET_H_
#define MOZC_IPC_MACOS_DICTIONARY_COST_SOCKET_H_

#include <sys/types.h>

#include <chrono>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace mozc::ipc::dictionary_cost {

// Private, single-request transport. Only the caller's dictionary-cost
// handler will interpret the payload. No launchd or ordinary IPC calls.
inline constexpr size_t kMaxRequestBytes = 4096;
inline constexpr size_t kMaxReplyBytes = 256 * 1024 + 4096;

struct Peer {
  // Canonical absolute executable path; never supplied by the remote peer.
  std::string executable;
  pid_t pid = 0;  // Optional additional restriction.
};

enum class Status { kOk, kUnavailable, kPeerMismatch, kIoError,
                    kInvalidFrame, kTimeout, kIdle, kHandlerRejected };

// Uses the OS-provided per-user temporary directory, not $TMPDIR.
// Only the listener may create the private subdirectory.
std::string EndpointPath(bool create_directory);

Status Exchange(std::string_view path, const Peer& peer,
                std::string_view request, std::chrono::milliseconds timeout,
                std::string* reply);

// verified_peer_pid is cleared on failure and set only after peer revalidation
// and completion of the exchange. It is never derived from the reply payload.
Status Exchange(std::string_view path, const Peer& peer,
                std::string_view request, std::chrono::milliseconds timeout,
                std::string* reply, pid_t* verified_peer_pid);

// Thread-confined listener. Destroy only after the serving thread stops.
// The callback is invoked after the complete request and peer verification;
// it must independently enforce the dictionary-cost-only protocol.
class Listener {
 public:
  using Handler = std::function<bool(std::string_view, std::string*)>;
  Listener() = default;
  ~Listener();
  Listener(const Listener&) = delete;
  Listener& operator=(const Listener&) = delete;

  bool Open(std::string_view path);
  Status ServeOne(const Peer& peer, std::chrono::milliseconds idle_timeout,
                  std::chrono::milliseconds io_timeout, const Handler& handler);

 private:
  int fd_ = -1;
  int lock_ = -1;
  std::string path_;
  dev_t device_ = 0;
  ino_t inode_ = 0;
};

}  // namespace mozc::ipc::dictionary_cost
#endif  // MOZC_IPC_MACOS_DICTIONARY_COST_SOCKET_H_

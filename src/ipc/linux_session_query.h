// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_IPC_LINUX_SESSION_QUERY_H_
#define MOZC_IPC_LINUX_SESSION_QUERY_H_

#include <cstddef>
#include <cstdint>
#include <string>

#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "ipc/ipc.h"

namespace mozc {

// One non-activating RPC on the existing Linux session endpoint. The caller
// supplies a fixed request, never application input or a server-launch policy.
// No reconnect, session creation, cleanup of remote resources or retry.
struct LinuxSessionReply {
  IPCErrorType error = IPC_NO_CONNECTION;
  uint32_t peer_pid = 0;
  std::string bytes;
};

LinuxSessionReply QueryRunningLinuxServer(
    absl::string_view channel, absl::string_view image, uint32_t expected_pid,
    absl::string_view request, size_t reply_limit, absl::Duration timeout);

}  // namespace mozc

#endif  // MOZC_IPC_LINUX_SESSION_QUERY_H_

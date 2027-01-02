// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "gui/dictionary_cost_inspector/query_client.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>

#include "gui/dictionary_cost_inspector/cost_model.h"

#include "base/system_util.h"
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#ifdef _WIN32
#include "ipc/ipc.h"
#elif defined(__linux__) && !defined(__ANDROID__) && \
    !defined(OS_CHROMEOS) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
#define MOZKEY_LINUX_COST_QUERY
#include "ipc/linux_session_query.h"
#elif defined(__APPLE__) && TARGET_OS_OSX
#include <sys/un.h>

#include <chrono>
#include <climits>
#include <cstdlib>
#include <limits>

#include "base/const.h"
#include "ipc/macos_dictionary_cost_socket.h"
#endif
#include "protocol/commands.pb.h"
#include "protocol/dictionary_cost_limits.h"

namespace mozc::gui::cost_inspector {
namespace {

bool IsValidTarget(const QueryTarget& target) {
#if defined(__APPLE__) && TARGET_OS_OSX
  return !target.channel.empty() && target.channel.front() == '/' &&
         target.channel.size() < sizeof(sockaddr_un{}.sun_path) &&
         target.channel.find('\0') == std::string::npos &&
         !target.server_path.empty() && target.server_path.front() == '/' &&
         target.server_path.find('\0') == std::string::npos &&
         target.expected_pid <=
             static_cast<uint32_t>(std::numeric_limits<pid_t>::max());
#else
  if (target.channel.empty() || target.channel.size() > 120 ||
      target.server_path.empty() ||
      target.server_path.find('\0') != std::string::npos ||
      !std::filesystem::path(target.server_path).is_absolute()) {
    return false;
  }
  for (const char c : target.channel) {
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_')) {
      return false;
    }
  }
  return true;
#endif
}

bool IsValidRequest(absl::string_view reading, uint32_t max_entries,
                    absl::Duration timeout) {
  return ValidReading(reading, max_entries) &&
         timeout > absl::ZeroDuration() && timeout <= absl::Seconds(10);
}

}  // namespace

QueryTarget QueryTarget::Production() {
  // Resolve configuration only; do not connect to or launch the server.
#if defined(__APPLE__) && TARGET_OS_OSX
  const std::string bundle = SystemUtil::GetServerPath();
  if (bundle.empty()) return {};
  const std::string executable =
      bundle + "/Contents/MacOS/" kProductPrefix "Converter";
  char canonical[PATH_MAX] = {};
  if (realpath(executable.c_str(), canonical) == nullptr) return {};
  return {ipc::dictionary_cost::EndpointPath(/*create_directory=*/false),
          canonical, 0};
#else
  return {"session", SystemUtil::GetServerPath(), 0};
#endif
}

QueryOutcome QueryDictionaryCosts(const QueryTarget& target,
                                  absl::string_view reading,
                                  uint32_t max_entries_per_source,
                                  absl::Duration timeout) {
  QueryOutcome outcome;
  if (!IsValidRequest(reading, max_entries_per_source, timeout)) {
    outcome.status = QueryStatus::kInvalidInput;
    return outcome;
  }
  if (!IsValidTarget(target)) {
    outcome.status = QueryStatus::kInvalidTarget;
    return outcome;
  }

#ifdef _WIN32
  // Unlike client::Client, IPCClient does not auto-start or restart servers.
  // The nonempty absolute executable path pins the expected peer image.
  IPCClient client(target.channel, target.server_path);
  if (!client.Connected()) {
    outcome.status = client.GetLastIPCError() == IPC_INVALID_SERVER
                         ? QueryStatus::kPeerMismatch
                         : QueryStatus::kServerUnavailable;
    return outcome;
  }
  // Phase 3-B's Windows-only API uses the OS named-pipe handle, NOT the
  // potentially zero/stale PID in the IPC metadata file.
  const uint32_t peer_pid = client.GetConnectedServerProcessId();
  if (peer_pid == 0 ||
      (target.expected_pid != 0 && target.expected_pid != peer_pid)) {
    outcome.status = QueryStatus::kPeerMismatch;
    return outcome;  // Do not transmit the query to the wrong process.
  }
  outcome.connected_server_pid = peer_pid;
#endif

#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_OSX) || \
    defined(MOZKEY_LINUX_COST_QUERY)
  commands::Input input;
  input.set_type(commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES);
  auto* req = input.mutable_dictionary_cost_lookup_request();
  req->set_reading(std::string(reading.data(), reading.size()));
  req->set_max_entries_per_source(max_entries_per_source);
  std::string request;
  if (!input.SerializeToString(&request)) {
    outcome.status = QueryStatus::kMalformedResponse;
    return outcome;
  }
  std::string response;
#ifdef _WIN32
  if (!client.Call(request, &response, timeout)) {
    outcome.status = QueryStatus::kTransportError;
    return outcome;
  }
#elif defined(MOZKEY_LINUX_COST_QUERY)
  auto reply = QueryRunningLinuxServer(
      target.channel, target.server_path, target.expected_pid, request,
      commands::kDictionaryCostMaxResponseBytes + 4096, timeout);
  switch (reply.error) {
    case IPC_NO_ERROR:
      outcome.connected_server_pid = reply.peer_pid;
      response = std::move(reply.bytes);
      break;
    case IPC_NO_CONNECTION:
      outcome.status = QueryStatus::kServerUnavailable;
      return outcome;
    case IPC_INVALID_SERVER:
      outcome.status = QueryStatus::kPeerMismatch;
      return outcome;
    case IPC_MORE_DATA:
      outcome.status = QueryStatus::kMalformedResponse;
      return outcome;
    default:
      outcome.status = QueryStatus::kTransportError;
      return outcome;
  }
#else
  namespace cost = ipc::dictionary_cost;
  // Round positive sub-millisecond durations up to the transport resolution.
  int64_t milliseconds = absl::ToInt64Milliseconds(timeout);
  if (absl::Milliseconds(milliseconds) < timeout) ++milliseconds;
  pid_t verified_pid = 0;
  const cost::Status status = cost::Exchange(
      target.channel, {target.server_path, static_cast<pid_t>(target.expected_pid)},
      request, std::chrono::milliseconds(milliseconds), &response, &verified_pid);
  switch (status) {
    case cost::Status::kOk:
      break;
    case cost::Status::kUnavailable:
      outcome.status = QueryStatus::kServerUnavailable;
      return outcome;
    case cost::Status::kPeerMismatch:
      outcome.status = QueryStatus::kPeerMismatch;
      return outcome;
    case cost::Status::kInvalidFrame:
      outcome.status = QueryStatus::kMalformedResponse;
      return outcome;
    case cost::Status::kHandlerRejected:
      outcome.status = QueryStatus::kServerRejected;
      return outcome;
    case cost::Status::kIoError:
    case cost::Status::kTimeout:
    case cost::Status::kIdle:
      outcome.status = QueryStatus::kTransportError;
      return outcome;
  }
  if (verified_pid <= 0) {
    outcome.status = QueryStatus::kPeerMismatch;
    return outcome;
  }
  outcome.connected_server_pid = static_cast<uint32_t>(verified_pid);
#endif
  if (response.size() > commands::kDictionaryCostMaxResponseBytes + 4096) {
    outcome.status = QueryStatus::kMalformedResponse;
    return outcome;
  }
  commands::Output parsed;
  if (!parsed.ParseFromString(response)) {
    outcome.status = QueryStatus::kMalformedResponse;
    return outcome;
  }
  if (parsed.error_code() != commands::Output::SESSION_SUCCESS ||
      !parsed.has_dictionary_cost_lookup_result()) {
    // An old server may not recognize the command. Never restart it here.
    outcome.status = QueryStatus::kServerRejected;
    return outcome;
  }
  if (!ValidResult(parsed.dictionary_cost_lookup_result(), reading,
                   max_entries_per_source)) {
    outcome.status = QueryStatus::kMalformedResponse;
    return outcome;
  }
  outcome.result = parsed.dictionary_cost_lookup_result();
  outcome.status = QueryStatus::kOk;
#else
  outcome.status = QueryStatus::kUnsupportedPlatform;
#endif
  return outcome;
}

QueryOutcome QueryRunningMozkey(absl::string_view reading,
                               uint32_t max_entries_per_source,
                               absl::Duration timeout) {
#if defined(__APPLE__) && TARGET_OS_OSX
  QueryOutcome outcome;
  if (!IsValidRequest(reading, max_entries_per_source, timeout)) {
    outcome.status = QueryStatus::kInvalidInput;
    return outcome;
  }
  const QueryTarget target = QueryTarget::Production();
  if (!target.server_path.empty() && target.channel.empty()) {
    // An absent private socket directory is normal when no server has run.
    // Never create it or try the ordinary (activating) Mach IPC path.
    outcome.status = QueryStatus::kServerUnavailable;
    return outcome;
  }
  return QueryDictionaryCosts(target, reading, max_entries_per_source, timeout);
#else
  return QueryDictionaryCosts(QueryTarget::Production(), reading,
                              max_entries_per_source, timeout);
#endif
}

}  // namespace mozc::gui::cost_inspector

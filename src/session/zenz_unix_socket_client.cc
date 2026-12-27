#include "session/zenz_unix_socket_client.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <utility>

#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "zenz/zenz_unix_socket_path.h"
#include "zenz/zenz_wire_protocol.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif  // !_WIN32

#if defined(__APPLE__)
#include <bsm/libbsm.h>
#include <libproc.h>
#include <sys/stat.h>

#include <climits>
#endif  // __APPLE__

namespace mozc {
namespace session {
namespace {

using ::mozc::zenz::kZenzWireKindResponse;
using ::mozc::zenz::kZenzWireMagic;
using ::mozc::zenz::kZenzWireStatusOk;
using ::mozc::zenz::kZenzWireStatusTimeout;
using ::mozc::zenz::kZenzWireVersion;
using ::mozc::zenz::ZenzWireRequestHeader;
using ::mozc::zenz::ZenzWireResponseHeader;

#if !defined(_WIN32)

constexpr uint32_t kMaxResponseValueBytes = 1024 * 1024;
constexpr uint32_t kMaxResponseDebugBytes = 64 * 1024;

class ScopedFd {
 public:
  explicit ScopedFd(int fd) : fd_(fd) {}
  ~ScopedFd() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }

  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;

  int get() const { return fd_; }

 private:
  int fd_;
};

bool IsCancelled(int fd) {
  pollfd descriptor = {};
  descriptor.fd = fd;
  descriptor.events = POLLIN;
  return ::poll(&descriptor, 1, 0) > 0;
}

int RemainingTimeoutMsec(absl::Time deadline) {
  const absl::Duration remaining = deadline - absl::Now();
  if (remaining <= absl::ZeroDuration()) {
    return 0;
  }
  const int64_t remaining_msec =
      std::max<int64_t>(1, absl::ToInt64Milliseconds(remaining));
  return static_cast<int>(std::min<int64_t>(
      remaining_msec, std::numeric_limits<int>::max()));
}

bool WaitForFd(int fd, short events, absl::Time deadline, bool* timed_out,
               int cancellation_fd) {
  while (!IsCancelled(cancellation_fd)) {
    const int timeout_msec = RemainingTimeoutMsec(deadline);
    if (timeout_msec == 0) {
      *timed_out = true;
      return false;
    }

    pollfd descriptors[2] = {};
    descriptors[0].fd = fd;
    descriptors[0].events = events;
    descriptors[1].fd = cancellation_fd;
    descriptors[1].events = POLLIN;
    const int result = ::poll(descriptors, 2, timeout_msec);
    if (result > 0) {
      if (descriptors[1].revents != 0) {
        errno = ECANCELED;
        return false;
      }
      return true;
    }
    if (result == 0) {
      continue;
    }
    if (errno != EINTR) {
      return false;
    }
  }
  errno = ECANCELED;
  return false;
}

bool SetNonBlockingAndCloseOnExec(int fd) {
  const int descriptor_flags = ::fcntl(fd, F_GETFD, 0);
  if (descriptor_flags < 0 ||
      ::fcntl(fd, F_SETFD, descriptor_flags | FD_CLOEXEC) < 0) {
    return false;
  }

  const int status_flags = ::fcntl(fd, F_GETFL, 0);
  return status_flags >= 0 &&
         ::fcntl(fd, F_SETFL, status_flags | O_NONBLOCK) == 0;
}

bool DisableSigPipe(int fd) {
#if defined(SO_NOSIGPIPE)
  const int enabled = 1;
  return ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled,
                      sizeof(enabled)) == 0;
#else
  return true;
#endif
}

bool ConnectWithDeadline(int fd, const std::string& socket_path,
                         absl::Time deadline, bool* timed_out,
                         int* connect_error, int cancellation_fd) {
  *connect_error = 0;

  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  std::memcpy(address.sun_path, socket_path.c_str(), socket_path.size() + 1);
  const socklen_t address_length = static_cast<socklen_t>(
      offsetof(sockaddr_un, sun_path) + socket_path.size() + 1);
#if defined(__APPLE__)
  address.sun_len = static_cast<uint8_t>(address_length);
#endif

  if (::connect(fd, reinterpret_cast<const sockaddr*>(&address),
                address_length) == 0) {
    return true;
  }

  const int initial_error = errno;
  if (initial_error != EINPROGRESS && initial_error != EAGAIN &&
      initial_error != EWOULDBLOCK) {
    *connect_error = initial_error;
    return false;
  }
  if (!WaitForFd(fd, POLLOUT, deadline, timed_out, cancellation_fd)) {
    *connect_error = *timed_out ? ETIMEDOUT : errno;
    return false;
  }

  int socket_error = 0;
  socklen_t socket_error_size = sizeof(socket_error);
  if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error,
                   &socket_error_size) != 0) {
    *connect_error = errno;
    return false;
  }

  *connect_error = socket_error;
  return socket_error == 0;
}

bool IsColdStartConnectError(int error) {
  return error == ENOENT || error == ECONNREFUSED;
}

struct SocketConnectResult {
  int fd = -1;
  int error = 0;
  bool timed_out = false;
  const char* debug = nullptr;
};

SocketConnectResult OpenConnectedSocket(const std::string& socket_path,
                                        absl::Time deadline,
                                        int cancellation_fd) {
  SocketConnectResult result;
  if (IsCancelled(cancellation_fd)) {
    result.error = ECANCELED;
    result.debug = "socket_cancelled";
    return result;
  }

  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) {
    result.error = errno;
    result.debug = "socket_create_failed";
    return result;
  }

  if (!SetNonBlockingAndCloseOnExec(fd) || !DisableSigPipe(fd)) {
    result.error = errno;
    result.debug = "socket_configure_failed";
    ::close(fd);
    return result;
  }

  if (!ConnectWithDeadline(fd, socket_path, deadline, &result.timed_out,
                           &result.error, cancellation_fd)) {
    result.debug = result.timed_out ? "socket_connect_timeout"
                                    : "socket_connect_failed";
    ::close(fd);
    return result;
  }

  result.fd = fd;
  return result;
}

int SendFlags() {
#if defined(MSG_NOSIGNAL)
  return MSG_NOSIGNAL;
#else
  return 0;
#endif
}

bool WriteAll(int fd, const void* data, uint32_t size, absl::Time deadline,
              bool* timed_out, int cancellation_fd) {
  const uint8_t* current = static_cast<const uint8_t*>(data);
  uint32_t remaining = size;
  while (remaining > 0) {
    if (IsCancelled(cancellation_fd)) {
      return false;
    }
    const ssize_t written =
        ::send(fd, current, remaining, SendFlags());
    if (written > 0) {
      current += written;
      remaining -= static_cast<uint32_t>(written);
      continue;
    }
    if (written == 0) {
      return false;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      if (!WaitForFd(fd, POLLOUT, deadline, timed_out, cancellation_fd)) {
        return false;
      }
      continue;
    }
    return false;
  }
  return true;
}

bool ReadAll(int fd, void* data, uint32_t size, absl::Time deadline,
             bool* timed_out, int cancellation_fd) {
  uint8_t* current = static_cast<uint8_t*>(data);
  uint32_t remaining = size;
  while (remaining > 0) {
    if (IsCancelled(cancellation_fd)) {
      return false;
    }
    const ssize_t read_size = ::recv(fd, current, remaining, 0);
    if (read_size > 0) {
      current += read_size;
      remaining -= static_cast<uint32_t>(read_size);
      continue;
    }
    if (read_size == 0) {
      return false;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      if (!WaitForFd(fd, POLLIN, deadline, timed_out, cancellation_fd)) {
        return false;
      }
      continue;
    }
    return false;
  }
  return true;
}

#if defined(__APPLE__)
bool IsPrivateSocketDirectory(const std::string& socket_path) {
  const size_t slash = socket_path.rfind('/');
  if (slash == std::string::npos || slash == 0) {
    return false;
  }
  const std::string directory = socket_path.substr(0, slash);
  struct stat status = {};
  return ::lstat(directory.c_str(), &status) == 0 &&
         S_ISDIR(status.st_mode) && status.st_uid == ::geteuid() &&
         (status.st_mode & 07777) == 0700;
}

bool IsTrustedScorerPeer(int fd, const std::string& expected_executable) {
  uid_t uid = 0;
  gid_t gid = 0;
  if (::getpeereid(fd, &uid, &gid) != 0 || uid != ::geteuid()) {
    return false;
  }
  if (expected_executable.empty()) {
    return true;
  }

  // Not LOCAL_PEERPID + proc_pidpath(): the audit token carries the PID
  // version, so a recycled PID cannot impersonate the original scorer.
  audit_token_t token = {};
  socklen_t length = sizeof(token);
  if (::getsockopt(fd, SOL_LOCAL, LOCAL_PEERTOKEN, &token, &length) != 0 ||
      length != sizeof(token) || ::audit_token_to_euid(token) != ::geteuid()) {
    return false;
  }
  char image[PROC_PIDPATHINFO_MAXSIZE] = {};
  if (::proc_pidpath_audittoken(&token, image, sizeof(image)) <= 0 ||
      std::memchr(image, '\0', sizeof(image)) == nullptr) {
    return false;
  }
  char expected[PATH_MAX] = {};
  if (::realpath(expected_executable.c_str(), expected) == nullptr) {
    return false;
  }
  return std::strcmp(image, expected) == 0;
}
#endif  // __APPLE__

#endif  // !_WIN32

}  // namespace

ZenzUnixSocketClient::ZenzUnixSocketClient(std::string socket_path)
    : ZenzUnixSocketClient(std::move(socket_path), ScorerLauncher()) {}

ZenzUnixSocketClient::ZenzUnixSocketClient(
    std::string socket_path, ScorerLauncher scorer_launcher)
    : ZenzUnixSocketClient(std::move(socket_path),
                           std::move(scorer_launcher),
                           absl::Milliseconds(1500)) {}

ZenzUnixSocketClient::ZenzUnixSocketClient(
    std::string socket_path, ScorerLauncher scorer_launcher,
    absl::Duration startup_timeout)
    : ZenzUnixSocketClient(std::move(socket_path), std::move(scorer_launcher),
                           startup_timeout, std::string()) {}

ZenzUnixSocketClient::ZenzUnixSocketClient(
    std::string socket_path, ScorerLauncher scorer_launcher,
    absl::Duration startup_timeout, std::string expected_peer_executable)
    : socket_path_(std::move(socket_path)),
      scorer_launcher_(std::move(scorer_launcher)),
      startup_timeout_(startup_timeout > absl::ZeroDuration()
                           ? startup_timeout
                           : absl::Milliseconds(1)),
      expected_peer_executable_(std::move(expected_peer_executable)) {}

ZenzUnixSocketClient::ZenzUnixSocketClient(
    std::string socket_path, CancellableScorerLauncher scorer_launcher,
    absl::Duration startup_timeout)
    : socket_path_(std::move(socket_path)),
      cancellable_scorer_launcher_(std::move(scorer_launcher)),
      startup_timeout_(startup_timeout > absl::ZeroDuration()
                           ? startup_timeout
                           : absl::Milliseconds(1)) {}

bool ZenzUnixSocketClient::IsAvailable() const {
#if defined(_WIN32)
  return false;
#else
  return ::mozc::zenz::IsValidZenzUnixSocketPath(socket_path_);
#endif
}

ZenzLiveResponse ZenzUnixSocketClient::Convert(
    const ZenzLiveRequest& request) {
  ZenzLiveResponse response;
  response.generation = request.generation;
  response.key = request.key;

#if defined(_WIN32)
  response.debug = "unix_socket_not_supported_on_windows";
  return response;
#else
  if (!::mozc::zenz::IsValidZenzUnixSocketPath(socket_path_)) {
    response.debug = "invalid_socket_path";
    return response;
  }
  if (request.prompt.size() > std::numeric_limits<uint32_t>::max()) {
    response.debug = "prompt_too_large";
    return response;
  }

  int cancellation_pipe[2];
  if (::pipe(cancellation_pipe) != 0) {
    response.debug = "socket_cancellation_pipe_failed";
    return response;
  }
  ScopedFd cancellation_read(cancellation_pipe[0]);
  ScopedFd cancellation_write(cancellation_pipe[1]);
  if (!SetNonBlockingAndCloseOnExec(cancellation_read.get()) ||
      !SetNonBlockingAndCloseOnExec(cancellation_write.get())) {
    response.debug = "socket_cancellation_pipe_failed";
    return response;
  }
  ScopedInterrupt interrupt(*this, [&] {
    const char byte = 0;
    // Nonblocking: one byte is enough to wake every wait in this conversion.
    while (::write(cancellation_write.get(), &byte, 1) < 0 && errno == EINTR) {
    }
  });

  const absl::Time start = absl::Now();
  const absl::Duration request_timeout =
      absl::Milliseconds(std::max<uint32_t>(1, request.timeout_msec));
  absl::Time request_deadline = start + request_timeout;

  SocketConnectResult connection = OpenConnectedSocket(
      socket_path_, request_deadline, cancellation_read.get());

  if (!request.prepare_history && connection.fd < 0 && !connection.timed_out &&
      (scorer_launcher_ || cancellable_scorer_launcher_) &&
      IsColdStartConnectError(connection.error)) {
    // Process startup and model readiness are not part of the configured
    // inference timeout. The session already polls its asynchronous worker for
    // a longer cold-start window, so wait for the scorer socket separately and
    // give the connected request a fresh inference deadline.
    const CancelCheck is_cancelled = [&] {
      return IsStopRequested() || IsCancelRequested() ||
             IsCancelled(cancellation_read.get());
    };
    const bool launched = cancellable_scorer_launcher_
                              ? cancellable_scorer_launcher_(is_cancelled)
                              : scorer_launcher_();
    if (!launched || is_cancelled()) {
      response.debug = is_cancelled() ? "socket_cancelled"
                                      : "scorer_launch_failed";
      return response;
    }

    const absl::Time startup_deadline = absl::Now() + startup_timeout_;
    while (true) {
      connection = OpenConnectedSocket(socket_path_, startup_deadline,
                                       cancellation_read.get());
      if (connection.fd >= 0 || connection.timed_out ||
          !IsColdStartConnectError(connection.error)) {
        break;
      }

      const absl::Duration remaining = startup_deadline - absl::Now();
      if (remaining <= absl::ZeroDuration()) {
        connection.timed_out = true;
        break;
      }
      pollfd descriptor = {};
      descriptor.fd = cancellation_read.get();
      descriptor.events = POLLIN;
      ::poll(&descriptor, 1,
             std::min(20, RemainingTimeoutMsec(startup_deadline)));
    }

    if (connection.fd < 0 &&
        (connection.timed_out || absl::Now() >= startup_deadline)) {
      response.timeout = true;
      response.debug = "socket_startup_timeout";
      return response;
    }

    if (connection.fd >= 0) {
      request_deadline = absl::Now() + request_timeout;
    }
  }

  if (connection.fd < 0) {
    response.timeout = connection.timed_out;
    response.debug = connection.debug != nullptr
                         ? connection.debug
                         : "socket_connect_failed";
    return response;
  }

  ScopedFd socket_fd(connection.fd);
#if defined(__APPLE__)
  // Never send the user's text before the endpoint is proven to be ours, even
  // when the path looks private: a later path swap must not redirect input.
  if (!IsPrivateSocketDirectory(socket_path_) ||
      !IsTrustedScorerPeer(socket_fd.get(), expected_peer_executable_)) {
    response.debug = "socket_peer_untrusted";
    return response;
  }
#endif  // __APPLE__
  bool timed_out = false;

  ZenzWireRequestHeader request_header = {};
  request_header.magic = kZenzWireMagic;
  request_header.version = kZenzWireVersion;
  request_header.kind =
      zenz::RequestKind(request.history_scope, request.prepare_history);
  request_header.generation = request.generation;
  request_header.timeout_msec = request.timeout_msec;
  request_header.max_output_chars = request.max_output_chars;
  request_header.prompt_size = static_cast<uint32_t>(request.prompt.size());

  bool ok = WriteAll(socket_fd.get(), &request_header, sizeof(request_header),
                     request_deadline, &timed_out, cancellation_read.get());
  if (ok && zenz::HasHistoryScope(request_header.kind)) {
    ok = WriteAll(socket_fd.get(), &request.history_scope,
                  sizeof(request.history_scope), request_deadline, &timed_out,
                  cancellation_read.get());
  }
  if (ok && !request.prompt.empty()) {
    ok = WriteAll(socket_fd.get(), request.prompt.data(),
                  static_cast<uint32_t>(request.prompt.size()),
                  request_deadline, &timed_out, cancellation_read.get());
  }
  if (!ok) {
    response.timeout = timed_out;
    response.debug =
        timed_out ? "socket_write_timeout" : "socket_write_failed";
    return response;
  }

  ZenzWireResponseHeader response_header = {};
  ok = ReadAll(socket_fd.get(), &response_header, sizeof(response_header),
               request_deadline, &timed_out, cancellation_read.get());
  if (!ok) {
    response.timeout = timed_out;
    response.debug = timed_out ? "socket_read_header_timeout"
                               : "socket_read_header_failed";
    return response;
  }
  if (response_header.magic != kZenzWireMagic ||
      response_header.version != kZenzWireVersion ||
      response_header.kind != kZenzWireKindResponse ||
      response_header.generation != request.generation) {
    response.debug = "socket_response_header_invalid";
    return response;
  }
  if (response_header.value_size > kMaxResponseValueBytes ||
      response_header.debug_size > kMaxResponseDebugBytes) {
    response.debug = "socket_response_payload_too_large";
    return response;
  }

  std::string value(response_header.value_size, '\0');
  if (response_header.value_size > 0) {
    ok = ReadAll(socket_fd.get(), value.data(), response_header.value_size,
                 request_deadline, &timed_out, cancellation_read.get());
  }
  std::string debug(response_header.debug_size, '\0');
  if (ok && response_header.debug_size > 0) {
    ok = ReadAll(socket_fd.get(), debug.data(), response_header.debug_size,
                 request_deadline, &timed_out, cancellation_read.get());
  }
  if (!ok) {
    response.timeout = timed_out;
    response.debug =
        timed_out ? "socket_read_payload_timeout" : "socket_read_payload_failed";
    return response;
  }

  response.ok = response_header.status == kZenzWireStatusOk;
  response.timeout = response_header.status == kZenzWireStatusTimeout;
  response.value = std::move(value);
  response.debug = std::move(debug);
  response.latency = absl::Now() - start;
  return response;
#endif  // _WIN32
}

}  // namespace session
}  // namespace mozc

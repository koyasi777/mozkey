// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "ipc/macos_dictionary_cost_socket.h"

#include <arpa/inet.h>
#include <bsm/libbsm.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/message.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

namespace mozc::ipc::dictionary_cost {
namespace {
using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;
using Milliseconds = std::chrono::milliseconds;
constexpr char kReplyAck = 'A';

class Fd {
 public:
  explicit Fd(int fd) : fd_(fd) {}
  ~Fd() { if (fd_ >= 0) close(fd_); }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  int get() const { return fd_; }
  int Release() { int fd = fd_; fd_ = -1; return fd; }
 private:
  int fd_;
};

bool PrivateDirectory(const std::string& path) {
  struct stat st {};
  return lstat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode) &&
         st.st_uid == geteuid() && (st.st_mode & 07777) == 0700;
}

bool Address(std::string_view path, sockaddr_un* addr) {
  if (path.empty() || path.front() != '/' ||
      path.find('\0') != std::string_view::npos ||
      path.size() >= sizeof(addr->sun_path)) return false;
  const size_t slash = path.rfind('/');
  if (slash == 0 || slash == path.size() - 1 ||
      path.substr(slash + 1) != "session.sock" ||
      !PrivateDirectory(std::string(path.substr(0, slash)))) return false;
  *addr = {};
  addr->sun_family = AF_UNIX;
  std::memcpy(addr->sun_path, path.data(), path.size());
  addr->sun_len = SUN_LEN(addr);
  return true;
}

// Never let a cost socket occupy stdin/stdout/stderr: the scorer spawn
// policy explicitly preserves those slots. The owner must not concurrently
// close or replace its standard streams. Fail closed if any is absent.
bool StandardStreamsPresent() {
  for (int fd = STDIN_FILENO; fd <= STDERR_FILENO; ++fd) {
    if (fcntl(fd, F_GETFD) < 0) return false;
  }
  return true;
}

bool Configure(int fd) {
  if (fd <= STDERR_FILENO) return false;
  const int flags = fcntl(fd, F_GETFL);
  const int one = 1;
  return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 &&
         fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 &&
         setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) == 0;
}

bool ValidTimeout(Milliseconds timeout) {
  return timeout.count() > 0 && timeout <= std::chrono::seconds(10);
}

Status Wait(int fd, short events, Deadline deadline) {
  for (;;) {
    const auto remaining = deadline - Clock::now();
    if (remaining <= Clock::duration::zero()) return Status::kTimeout;
    const auto ms = std::chrono::ceil<Milliseconds>(remaining).count();
    pollfd pfd{fd, events, 0};
    const int n = poll(&pfd, 1, static_cast<int>(ms));
    if (n == 0 || Clock::now() >= deadline) return Status::kTimeout;
    if (n < 0) { if (errno == EINTR) continue; return Status::kIoError; }
    if ((pfd.revents & POLLNVAL) != 0) return Status::kIoError;
    if ((pfd.revents & (events | POLLERR | POLLHUP)) != 0) return Status::kOk;
  }
}

bool Authenticate(int fd, const Peer& expected, audit_token_t* token) {
  if (expected.executable.empty() || expected.executable.front() != '/' ||
      expected.executable.find('\0') != std::string::npos) return false;
  uid_t uid;
  gid_t gid;
  if (getpeereid(fd, &uid, &gid) != 0 || uid != geteuid()) return false;
  pid_t pid = 0;
  socklen_t length = sizeof(pid);
  if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &length) != 0 ||
      length != sizeof(pid) || pid <= 0 ||
      (expected.pid != 0 && expected.pid != pid)) return false;
  length = sizeof(*token);
  if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERTOKEN, token, &length) != 0 ||
      length != sizeof(*token) || audit_token_to_pid(*token) != pid ||
      audit_token_to_euid(*token) != geteuid()) return false;
  char image[PROC_PIDPATHINFO_MAXSIZE] = {};
  if (proc_pidpath_audittoken(token, image, sizeof(image)) <= 0 ||
      std::memchr(image, '\0', sizeof(image)) == nullptr ||
      expected.executable != image) return false;
  audit_token_t again{};
  length = sizeof(again);
  return getsockopt(fd, SOL_LOCAL, LOCAL_PEERTOKEN, &again, &length) == 0 &&
         length == sizeof(again) && std::memcmp(token, &again, sizeof(again)) == 0;
}

bool StillAuthenticated(int fd, const Peer& peer, const audit_token_t& original) {
  audit_token_t current{};
  return Authenticate(fd, peer, &current) &&
         std::memcmp(&current, &original, sizeof(current)) == 0;
}

Status ReadAll(int fd, char* data, size_t size, Deadline deadline) {
  while (size > 0) {
    const Status ready = Wait(fd, POLLIN, deadline);
    if (ready != Status::kOk) return ready;
    const ssize_t n = recv(fd, data, size, 0);
    if (n == 0) return Status::kIoError;
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
      return Status::kIoError;
    }
    data += n;
    size -= n;
  }
  return Status::kOk;
}

Status WriteAll(int fd, const char* data, size_t size, Deadline deadline) {
  while (size > 0) {
    const Status ready = Wait(fd, POLLOUT, deadline);
    if (ready != Status::kOk) return ready;
    const ssize_t n = send(fd, data, size, 0);
    if (n == 0) return Status::kIoError;
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
      return Status::kIoError;
    }
    data += n;
    size -= n;
  }
  return Status::kOk;
}

Status ReadFrame(int fd, size_t max, Deadline deadline, std::string* payload) {
  uint32_t length = 0;
  Status status = ReadAll(fd, reinterpret_cast<char*>(&length), sizeof(length), deadline);
  if (status != Status::kOk) return status;
  const size_t size = ntohl(length);
  if (size == 0 || size > max) return Status::kInvalidFrame;
  payload->resize(size);
  status = ReadAll(fd, payload->data(), size, deadline);
  if (status != Status::kOk) payload->clear();
  return status;
}

Status WriteFrame(int fd, std::string_view payload, size_t max, Deadline deadline) {
  if (payload.empty() || payload.size() > max) return Status::kInvalidFrame;
  const uint32_t length = htonl(static_cast<uint32_t>(payload.size()));
  const Status status = WriteAll(fd, reinterpret_cast<const char*>(&length), sizeof(length), deadline);
  if (status != Status::kOk) return status;
  return WriteAll(fd, payload.data(), payload.size(), deadline);
}
}  // namespace

std::string EndpointPath(bool create_directory) {
  char tmp[PATH_MAX], canonical[PATH_MAX];
  const size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, tmp, sizeof(tmp));
  if (n == 0 || n > sizeof(tmp) || realpath(tmp, canonical) == nullptr ||
      !PrivateDirectory(canonical)) return {};
  const std::string directory = std::string(canonical) + "/mozkey-cost-v1";
  const std::string path = directory + "/session.sock";
  sockaddr_un addr{};
  if (path.size() >= sizeof(addr.sun_path)) return {};
  if (create_directory && mkdir(directory.c_str(), 0700) != 0 && errno != EEXIST) return {};
  return PrivateDirectory(directory) ? path : std::string();
}

Status Exchange(std::string_view path, const Peer& peer, std::string_view request,
                Milliseconds timeout, std::string* reply) {
  return Exchange(path, peer, request, timeout, reply, nullptr);
}

Status Exchange(std::string_view path, const Peer& peer, std::string_view request,
                Milliseconds timeout, std::string* reply,
                pid_t* verified_peer_pid) {
  if (verified_peer_pid != nullptr) *verified_peer_pid = 0;
  if (reply == nullptr) return Status::kIoError;
  reply->clear();
  if (!ValidTimeout(timeout) || request.empty() || request.size() > kMaxRequestBytes)
    return Status::kInvalidFrame;
  sockaddr_un addr{};
  if (!Address(path, &addr)) return Status::kUnavailable;
  struct stat st{};
  if (lstat(addr.sun_path, &st) != 0 || !S_ISSOCK(st.st_mode) ||
      st.st_uid != geteuid() || (st.st_mode & 07777) != 0600) return Status::kUnavailable;
  if (!StandardStreamsPresent()) return Status::kIoError;
  const Deadline deadline = Clock::now() + timeout;
  Fd fd(socket(AF_UNIX, SOCK_STREAM, 0));
  if (fd.get() < 0 || !Configure(fd.get())) return Status::kIoError;
  if (connect(fd.get(), reinterpret_cast<const sockaddr*>(&addr), addr.sun_len) != 0) {
    if (errno != EINPROGRESS && errno != EINTR) return Status::kUnavailable;
    const Status ready = Wait(fd.get(), POLLOUT, deadline);
    if (ready != Status::kOk) return ready;
    int error = 0;
    socklen_t size = sizeof(error);
    if (getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error != 0)
      return Status::kUnavailable;
  }
  audit_token_t token{};
  if (!Authenticate(fd.get(), peer, &token)) return Status::kPeerMismatch;
  Status status = WriteFrame(fd.get(), request, kMaxRequestBytes, deadline);
  if (status != Status::kOk) return status;
  std::string response;
  status = ReadFrame(fd.get(), kMaxReplyBytes, deadline, &response);
  if (status != Status::kOk) return status;
  if (!StillAuthenticated(fd.get(), peer, token)) return Status::kPeerMismatch;
  // Keep the peer connected until verification is complete. Darwin peer PID
  // and token queries may fail after the other endpoint closes.
  status = WriteAll(fd.get(), &kReplyAck, 1, deadline);
  if (status != Status::kOk) return status;
  *reply = std::move(response);
  if (verified_peer_pid != nullptr) {
    *verified_peer_pid = audit_token_to_pid(token);
  }
  return Status::kOk;
}

bool Listener::Open(std::string_view path) {
  if (fd_ >= 0 || !StandardStreamsPresent()) return false;
  sockaddr_un addr{};
  if (!Address(path, &addr)) return false;
  const std::string name(path);
  const std::string lock_path = name + ".lock";
  Fd lock(open(lock_path.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600));
  struct stat st{};
  if (lock.get() <= STDERR_FILENO || fstat(lock.get(), &st) != 0 || !S_ISREG(st.st_mode) ||
      st.st_uid != geteuid() || st.st_nlink != 1 || (st.st_mode & 07777) != 0600 ||
      flock(lock.get(), LOCK_EX | LOCK_NB) != 0) return false;
  // Only cooperating listeners may remove a stale socket. Never unlink a
  // regular file or symlink; retain the lock inode across listener lifetimes.
  if (lstat(name.c_str(), &st) == 0) {
    if (!S_ISSOCK(st.st_mode) || st.st_uid != geteuid() || unlink(name.c_str()) != 0)
      return false;
  } else if (errno != ENOENT) return false;
  Fd fd(socket(AF_UNIX, SOCK_STREAM, 0));
  if (fd.get() < 0 || !Configure(fd.get()) ||
      bind(fd.get(), reinterpret_cast<const sockaddr*>(&addr), addr.sun_len) != 0) return false;
  if (lstat(name.c_str(), &st) != 0 || !S_ISSOCK(st.st_mode) || st.st_uid != geteuid())
    return false;
  path_ = name;
  device_ = st.st_dev;
  inode_ = st.st_ino;
  lock_ = lock.Release();
  fd_ = fd.Release();
  if (chmod(name.c_str(), 0600) != 0 || listen(fd_, 4) != 0) {
    close(fd_); fd_ = -1;
    struct stat current{};
    if (lstat(path_.c_str(), &current) == 0 && current.st_dev == device_ &&
        current.st_ino == inode_) unlink(path_.c_str());
    close(lock_); lock_ = -1;
    path_.clear();
    return false;
  }
  return true;
}

Listener::~Listener() {
  if (fd_ >= 0) close(fd_);
  struct stat st{};
  if (lock_ >= 0) {
    if (lstat(path_.c_str(), &st) == 0 && S_ISSOCK(st.st_mode) &&
        st.st_dev == device_ && st.st_ino == inode_) unlink(path_.c_str());
    close(lock_);
  }
}

Status Listener::ServeOne(const Peer& peer, Milliseconds idle_timeout,
                          Milliseconds io_timeout, const Handler& handler) {
  if (fd_ < 0 || !ValidTimeout(idle_timeout) || !ValidTimeout(io_timeout) || !handler)
    return Status::kIoError;
  Status status = Wait(fd_, POLLIN, Clock::now() + idle_timeout);
  if (status == Status::kTimeout) return Status::kIdle;
  if (status != Status::kOk) return status;
  const Deadline deadline = Clock::now() + io_timeout;
  if (!StandardStreamsPresent()) return Status::kIoError;
  Fd fd(accept(fd_, nullptr, nullptr));
  if (fd.get() < 0 || !Configure(fd.get())) return Status::kIoError;
  audit_token_t token{};
  if (!Authenticate(fd.get(), peer, &token)) return Status::kPeerMismatch;
  std::string request;
  status = ReadFrame(fd.get(), kMaxRequestBytes, deadline, &request);
  if (status != Status::kOk) return status;
  if (!StillAuthenticated(fd.get(), peer, token)) return Status::kPeerMismatch;
  if (Clock::now() >= deadline) return Status::kTimeout;
  std::string reply;
  if (!handler(request, &reply)) return Status::kHandlerRejected;
  if (!StillAuthenticated(fd.get(), peer, token)) return Status::kPeerMismatch;
  status = WriteFrame(fd.get(), reply, kMaxReplyBytes, deadline);
  if (status != Status::kOk) return status;
  char ack = 0;
  status = ReadAll(fd.get(), &ack, 1, deadline);
  if (status != Status::kOk) return status;
  return ack == kReplyAck ? Status::kOk : Status::kInvalidFrame;
}

}  // namespace mozc::ipc::dictionary_cost

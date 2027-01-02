// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/nano_process.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "mitsume/protocol.h"

namespace mozc::mitsume::internal {
namespace {

using Clock = std::chrono::steady_clock;

struct Operation {
  Clock::time_point deadline;
  const std::function<bool()>& cancelled;

  bool Revoked() const { return cancelled && cancelled(); }
};

bool Wait(int fd, short events, const Operation& op) {
  for (;;) {
    const auto now = Clock::now();
    if (now >= op.deadline || op.Revoked()) return false;
    auto ms = std::chrono::ceil<std::chrono::milliseconds>(op.deadline - now);
    // The dispatcher alone owns the socket. Check for a revoked backend
    // while blocked without closing descriptors from the session thread.
    if (op.cancelled) ms = std::min(ms, std::chrono::milliseconds(20));
    pollfd p{fd, events, 0};
    const int n = ::poll(&p, 1, static_cast<int>(ms.count()));
    if ((n < 0 && errno == EINTR) || (n == 0 && op.cancelled)) continue;
    return n == 1 && (p.revents & events) != 0 && !op.Revoked() &&
           Clock::now() < op.deadline;
  }
}

bool WriteFrame(int fd, std::string_view frame, const Operation& op) {
  while (!frame.empty()) {
    if (!Wait(fd, POLLOUT, op)) return false;
#ifdef __linux__
    constexpr int flags = MSG_NOSIGNAL;
#else
    constexpr int flags = 0;  // SO_NOSIGPIPE on macOS.
#endif
    const ssize_t n = ::send(fd, frame.data(), frame.size(), flags);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    if (n <= 0) return false;
    frame.remove_prefix(n);
  }
  return true;
}

bool ReadFrame(int fd, const Operation& op, std::string* frame) {
  frame->clear();
  std::array<char, 4096> bytes;
  while (frame->size() < kMaxResponseBytes) {
    if (!Wait(fd, POLLIN, op)) return false;
    const ssize_t n = ::recv(fd, bytes.data(), bytes.size(), 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    if (n <= 0 || static_cast<size_t>(n) > kMaxResponseBytes - frame->size())
      return false;
    const std::string_view chunk(bytes.data(), n);
    const size_t end = chunk.find('\n');
    frame->append(chunk.substr(0, end));
    if (end != std::string_view::npos)
      return end + 1 == chunk.size() && Clock::now() < op.deadline;
  }
  return false;
}

bool CloseUnrelatedFiles(posix_spawn_file_actions_t* actions, int child) {
#ifdef __linux__
  // The process may own other sockets, pipes and user data. Do not enumerate
  // FDs in a multithreaded parent or rely on their individual CLOEXEC bits.
#if defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 34)
  return ::posix_spawn_file_actions_addchdir_np(actions, "/") == 0 &&
         ::posix_spawn_file_actions_addclosefrom_np(actions, STDERR_FILENO + 1) == 0;
#endif
#endif
  return false;
#else
  return ::posix_spawn_file_actions_addclose(actions, child) == 0;
#endif
}

// No listener, socket pathname, shell, inherited environment or extra FDs.
// The child uses the same blocking endpoint for stdin and stdout. Only the
// parent endpoint is nonblocking and suppresses SIGPIPE on disconnect.
bool Spawn(std::string executable, std::string model, int child, pid_t* pid) {
  posix_spawnattr_t attr;
  if (::posix_spawnattr_init(&attr) != 0) return false;
  posix_spawn_file_actions_t actions;
  if (::posix_spawn_file_actions_init(&actions) != 0) {
    ::posix_spawnattr_destroy(&attr);
    return false;
  }
  char* argv[] = {executable.data(), model.data(), nullptr};
  char* env[] = {nullptr};
  const bool ok =
#ifndef __linux__
      ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT) == 0 &&
#endif
      ::posix_spawn_file_actions_adddup2(&actions, child, STDIN_FILENO) == 0 &&
      ::posix_spawn_file_actions_adddup2(&actions, child, STDOUT_FILENO) == 0 &&
      ::posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null",
                                         O_WRONLY, 0) == 0 &&
      CloseUnrelatedFiles(&actions, child) &&
      ::posix_spawn(pid, executable.c_str(), &actions, &attr, argv, env) == 0;
  ::posix_spawn_file_actions_destroy(&actions);
  ::posix_spawnattr_destroy(&attr);
  return ok;
}

pid_t WaitChild(pid_t pid, int options) {
  pid_t result;
  do {
    result = ::waitpid(pid, nullptr, options);
  } while (result < 0 && errno == EINTR);
  return result;
}

}  // namespace

bool NanoProcess::Running() {
  if (pid_ <= 0) return false;
  if (WaitChild(pid_, WNOHANG) == 0) return true;
  pid_ = -1;
  ::close(std::exchange(fd_, -1));
  return false;
}

void NanoProcess::Stop() {
  if (fd_ >= 0) ::close(std::exchange(fd_, -1));
  const pid_t child = std::exchange(pid_, -1);
  // Never signal a reaped child or an unrelated process group.
  if (child > 0 && WaitChild(child, WNOHANG) == 0) {
    ::kill(child, SIGKILL);
    WaitChild(child, 0);
  }
}

bool NanoProcess::Start(const std::string& executable,
                        const std::string& model_directory, Model model,
                        const std::function<bool()>& cancelled) {
  Stop();
  const Operation op{Clock::now() + std::chrono::seconds(5), cancelled};
  if (op.Revoked()) return false;
  int pair[2];
#ifdef __linux__
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0)
    return false;
  // A daemon may have closed one or more standard streams.
  for (int& fd : pair) {
    if (fd > STDERR_FILENO) continue;
    const int copy = ::fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    if (copy < 0) {
      ::close(pair[0]);
      ::close(pair[1]);
      return false;
    }
    ::close(std::exchange(fd, copy));
  }
#else
  if (::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) return false;
  const int yes = 1;
#endif
  fd_ = pair[0];
  const int child = pair[1];
  pid_t pid = -1;
  const bool spawned =
#ifndef __linux__
      fd_ > STDERR_FILENO && child > STDERR_FILENO &&
      ::fcntl(fd_, F_SETFD, FD_CLOEXEC) == 0 &&
      ::fcntl(child, F_SETFD, FD_CLOEXEC) == 0 &&
      ::setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes)) == 0 &&
#endif
      ::fcntl(fd_, F_SETFL, O_NONBLOCK) == 0 &&
      Spawn(executable, model_directory, child, &pid);
  ::close(child);
  if (spawned) pid_ = pid;
  std::string frame;
  if (!spawned || !ReadFrame(fd_, op, &frame) ||
      !ParseReady(frame, model) || op.Revoked() || Clock::now() >= op.deadline) {
    Stop();
    return false;
  }
  return true;
}

std::shared_ptr<const Evidence> NanoProcess::Convert(
    const Query& query, const PublishForward& publish,
    const std::function<bool()>& cancelled) {
  if (pid_ <= 0) return nullptr;
  if (++sequence_ == 0) ++sequence_;
  const Operation op{Clock::now() + std::chrono::seconds(1), cancelled};
  return ScoreQuery(sequence_, query, publish,
                    [&](std::string& frame, std::string* reply) {
                      return WriteFrame(fd_, frame, op) &&
                             (!reply || ReadFrame(fd_, op, reply));
                    });
}

}  // namespace mozc::mitsume::internal

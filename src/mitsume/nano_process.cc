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

#include <array>
#include <cerrno>
#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "mitsume/protocol.h"

namespace mozc::mitsume::internal {
namespace {

using Clock = std::chrono::steady_clock;

bool Wait(int fd, short events, Clock::time_point deadline) {
  for (;;) {
    const auto now = Clock::now();
    if (now >= deadline) return false;
    const auto ms =
        std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
    pollfd p{fd, events, 0};
    const int n = ::poll(&p, 1, static_cast<int>(ms.count()));
    if (n < 0 && errno == EINTR) continue;
    return n == 1 && (p.revents & events) != 0 && Clock::now() < deadline;
  }
}

bool WriteFrame(int fd, std::string_view frame, Clock::time_point deadline) {
  while (!frame.empty()) {
    if (!Wait(fd, POLLOUT, deadline)) return false;
    const ssize_t n = ::send(fd, frame.data(), frame.size(), 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    if (n <= 0) return false;
    frame.remove_prefix(n);
  }
  return true;
}

bool ReadFrame(int fd, Clock::time_point deadline, std::string* frame) {
  frame->clear();
  std::array<char, 4096> bytes;
  while (frame->size() < kMaxResponseBytes) {
    if (!Wait(fd, POLLIN, deadline)) return false;
    const ssize_t n = ::recv(fd, bytes.data(), bytes.size(), 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    if (n <= 0 || static_cast<size_t>(n) > kMaxResponseBytes - frame->size())
      return false;
    const std::string_view chunk(bytes.data(), n);
    const size_t end = chunk.find('\n');
    frame->append(chunk.substr(0, end));
    if (end != std::string_view::npos)
      return end + 1 == chunk.size() && Clock::now() < deadline;
  }
  return false;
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
      ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT) == 0 &&
      ::posix_spawn_file_actions_adddup2(&actions, child, STDIN_FILENO) == 0 &&
      ::posix_spawn_file_actions_adddup2(&actions, child, STDOUT_FILENO) == 0 &&
      ::posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null",
                                         O_WRONLY, 0) == 0 &&
      ::posix_spawn_file_actions_addclose(&actions, child) == 0 &&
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
                        const std::string& model_directory, Model model) {
  Stop();
  const auto deadline = Clock::now() + std::chrono::seconds(5);
  int pair[2];
  if (::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) return false;
  fd_ = pair[0];
  const int child = pair[1];
  const int yes = 1;
  pid_t pid = -1;
  const bool spawned =
      fd_ > STDERR_FILENO && child > STDERR_FILENO &&
      ::fcntl(fd_, F_SETFD, FD_CLOEXEC) == 0 &&
      ::fcntl(child, F_SETFD, FD_CLOEXEC) == 0 &&
      ::fcntl(fd_, F_SETFL, O_NONBLOCK) == 0 &&
      ::setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes)) == 0 &&
      Spawn(executable, model_directory, child, &pid);
  ::close(child);
  if (spawned) pid_ = pid;
  std::string frame;
  if (!spawned || !ReadFrame(fd_, deadline, &frame) ||
      !ParseReady(frame, model) || Clock::now() >= deadline) {
    Stop();
    return false;
  }
  return true;
}

std::shared_ptr<const Evidence> NanoProcess::Convert(
    const Query& query, const PublishForward& publish) {
  if (pid_ <= 0) return nullptr;
  if (++sequence_ == 0) ++sequence_;
  const auto deadline = Clock::now() + std::chrono::seconds(1);
  return ScoreQuery(sequence_, query, publish,
                    [&](std::string& frame, std::string* reply) {
                      return WriteFrame(fd_, frame, deadline) &&
                             (!reply || ReadFrame(fd_, deadline, reply));
                    });
}

}  // namespace mozc::mitsume::internal

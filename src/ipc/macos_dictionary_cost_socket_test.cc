// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "ipc/macos_dictionary_cost_socket.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <libproc.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace {
using namespace std::chrono_literals;
namespace cost = mozc::ipc::dictionary_cost;
using cost::Status;

void Check(bool ok, const char* label) {
  std::printf("%s=%s\n", label, ok ? "PASS" : "FAIL");
  std::fflush(stdout);
  if (!ok) std::exit(1);
}

struct Fixture {
  Fixture() {
    char pattern[] = "/private/tmp/mozkey-socket-test.XXXXXX";
    char* result = mkdtemp(pattern);
    Check(result != nullptr, "PrivateTestDirectory");
    dir = result;
    path = dir + "/session.sock";
  }
  ~Fixture() {
    unlink(path.c_str());
    unlink((path + ".lock").c_str());
    rmdir(dir.c_str());
  }
  std::string dir;
  std::string path;
};

sockaddr_un Address(const std::string& path) {
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  Check(path.size() < sizeof(addr.sun_path), "TestPathFits");
  std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
  addr.sun_len = SUN_LEN(&addr);
  return addr;
}

int RawConnect(const std::string& path) {
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  Check(fd >= 0, "RawSocketCreated");
  const auto addr = Address(path);
  Check(connect(fd, reinterpret_cast<const sockaddr*>(&addr), addr.sun_len) == 0,
        "RawSocketConnected");
  return fd;
}
}  // namespace

int main() {
  // A watchdog only for this isolated executable; never a production process.
  alarm(30);
  char image[PROC_PIDPATHINFO_MAXSIZE] = {};
  Check(proc_pidpath(getpid(), image, sizeof(image)) > 0, "SelfImageKnown");
  const cost::Peer peer{image, getpid()};
  Fixture fixture;
  std::string response;
  Check(cost::Exchange(fixture.path, peer, "q", 1s, &response) == Status::kUnavailable,
        "NoListenerNoConnection");
  pid_t verified_pid = getpid();
  Check(cost::Exchange(fixture.path, peer, "q", 1s, &response, &verified_pid) ==
            Status::kUnavailable && verified_pid == 0 && response.empty(),
        "MissingPeerClearsVerifiedPid");
  {
    // An absent standard stream must not become a transport descriptor.
    const int saved = dup(STDIN_FILENO);
    Check(saved > STDERR_FILENO, "SaveStandardInput");
    Check(close(STDIN_FILENO) == 0, "ClosePrivateStandardInput");
    cost::Listener listener;
    const bool rejected = !listener.Open(fixture.path);
    const bool unused = fcntl(STDIN_FILENO, F_GETFD) == -1 && errno == EBADF;
    Check(dup2(saved, STDIN_FILENO) == STDIN_FILENO, "RestoreStandardInput");
    close(saved);
    Check(rejected && unused && access(fixture.path.c_str(), F_OK) != 0 &&
              access((fixture.path + ".lock").c_str(), F_OK) != 0,
          "MissingStandardStreamRejectsListener");
  }
  {
    // An unrelated file at the endpoint must not be removed.
    int fd = open(fixture.path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    Check(fd >= 0, "RegularFileCreated");
    close(fd);
    cost::Listener listener;
    Check(!listener.Open(fixture.path) && access(fixture.path.c_str(), F_OK) == 0,
          "RegularFilePreserved");
    Check(unlink(fixture.path.c_str()) == 0, "RemovePrivateTestFile");
  }
  {
    Check(symlink("missing-target", fixture.path.c_str()) == 0, "SymlinkCreated");
    cost::Listener listener;
    struct stat st{};
    Check(!listener.Open(fixture.path) && lstat(fixture.path.c_str(), &st) == 0 &&
              S_ISLNK(st.st_mode), "SymlinkPreserved");
    Check(unlink(fixture.path.c_str()) == 0, "RemovePrivateTestSymlink");
  }
  {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    const auto addr = Address(fixture.path);
    Check(fd >= 0 && bind(fd, reinterpret_cast<const sockaddr*>(&addr), addr.sun_len) == 0,
          "StaleSocketCreated");
    close(fd);
    Check(chmod(fixture.path.c_str(), 0600) == 0, "StaleSocketMode");
    Check(cost::Exchange(fixture.path, peer, "q", 1s, &response) == Status::kUnavailable,
          "StaleSocketNoConnection");
  }
  {
    cost::Listener listener;
    Check(listener.Open(fixture.path), "RecoverStaleSocket");
    cost::Listener second;
    Check(!second.Open(fixture.path), "SecondListenerRejected");
    {
      const int saved = dup(STDIN_FILENO);
      Check(saved > STDERR_FILENO, "SaveStandardInputForExchange");
      Check(close(STDIN_FILENO) == 0, "CloseStandardInputForExchange");
      const auto result = cost::Exchange(fixture.path, peer, "q", 1s, &response);
      const bool unused = fcntl(STDIN_FILENO, F_GETFD) == -1 && errno == EBADF;
      Check(dup2(saved, STDIN_FILENO) == STDIN_FILENO, "RestoreExchangeStandardInput");
      close(saved);
      Check(result == Status::kIoError && unused && response.empty(),
            "MissingStandardStreamRejectsExchange");
    }
    int calls = 0;
    auto handler = [&](std::string_view request, std::string* reply) {
      ++calls;
      *reply = std::string(request);
      return true;
    };
    Check(listener.ServeOne(peer, 20ms, 1s, handler) == Status::kIdle,
          "IdleTimeout");
    {
      const int pending = RawConnect(fixture.path);
      const int saved = dup(STDIN_FILENO);
      Check(saved > STDERR_FILENO, "SaveStandardInputForAccept");
      Check(close(STDIN_FILENO) == 0, "CloseStandardInputForAccept");
      const auto result = listener.ServeOne(peer, 1s, 1s, handler);
      const bool unused = fcntl(STDIN_FILENO, F_GETFD) == -1 && errno == EBADF;
      Check(dup2(saved, STDIN_FILENO) == STDIN_FILENO, "RestoreAcceptStandardInput");
      close(saved);
      Check(result == Status::kIoError && unused && calls == 0,
            "MissingStandardStreamRejectsAccept");
      close(pending);
      // Drain the private connection that was intentionally not accepted.
      Check(listener.ServeOne(peer, 1s, 1s, handler) != Status::kOk && calls == 0,
            "RejectedAcceptDoesNotInvokeHandler");
    }
    auto roundtrip = [&](const cost::Peer& expected_server,
                         const cost::Peer& expected_client,
                         std::string_view request, Status* server_status) {
      std::thread worker([&] {
        *server_status = listener.ServeOne(expected_client, 2s, 2s, handler);
      });
      const auto result = cost::Exchange(fixture.path, expected_server, request, 2s, &response);
      worker.join();
      return result;
    };
    Status server;
    Check(roundtrip(peer, peer, "synthetic", &server) == Status::kOk &&
              server == Status::kOk && response == "synthetic" && calls == 1,
          "VerifiedRoundTrip");
    const cost::Peer wrong_path{"/nonexistent/mozkey-test", getpid()};
    Check(roundtrip(wrong_path, peer, "secret", &server) == Status::kPeerMismatch &&
              calls == 1 && response.empty(), "WrongServerPathNoPayload");
    const cost::Peer wrong_pid{image, getpid() == 1 ? 2 : 1};
    Check(roundtrip(wrong_pid, peer, "secret", &server) == Status::kPeerMismatch &&
              calls == 1 && response.empty(), "WrongServerPIDNoPayload");
    Check(roundtrip(peer, wrong_path, "q", &server) != Status::kOk &&
              server == Status::kPeerMismatch && calls == 1 && response.empty(),
          "WrongClientPathNoHandler");
    Check(cost::Exchange(fixture.path, peer, std::string(cost::kMaxRequestBytes + 1, 'x'),
                         1s, &response) == Status::kInvalidFrame, "OversizeLocalRequestRejected");
    {
      int fd = RawConnect(fixture.path);
      uint32_t size = htonl(static_cast<uint32_t>(cost::kMaxRequestBytes + 1));
      Check(write(fd, &size, sizeof(size)) == static_cast<ssize_t>(sizeof(size)), "OversizeHeaderSent");
      Check(listener.ServeOne(peer, 1s, 1s, handler) == Status::kInvalidFrame && calls == 1,
            "OversizeRemoteRequestRejected");
      close(fd);
    }
    {
      int fd = RawConnect(fixture.path);
      const char partial = 0;
      Check(write(fd, &partial, 1) == 1, "PartialHeaderSent");
      Check(listener.ServeOne(peer, 1s, 100ms, handler) == Status::kTimeout && calls == 1,
            "PartialHeaderTimeoutNoHandler");
      close(fd);
    }
    {
      int fd = RawConnect(fixture.path);
      uint32_t size = htonl(10);
      Check(write(fd, &size, sizeof(size)) == static_cast<ssize_t>(sizeof(size)), "PartialBodyHeaderSent");
      Check(write(fd, "x", 1) == 1, "PartialBodySent");
      Check(listener.ServeOne(peer, 1s, 100ms, handler) == Status::kTimeout && calls == 1,
            "PartialBodyTimeoutNoHandler");
      close(fd);
    }
    {
      std::thread worker([&] {
        server = listener.ServeOne(peer, 2s, 2s, [](std::string_view, std::string* reply) {
          *reply = std::string(cost::kMaxReplyBytes, 'r');
          return true;
        });
      });
      auto result = cost::Exchange(fixture.path, peer, "q", 2s, &response);
      worker.join();
      Check(result == Status::kOk && server == Status::kOk &&
                response == std::string(cost::kMaxReplyBytes, 'r'), "MaximumReplyRoundTrip");
    }
    {
      std::thread worker([&] {
        server = listener.ServeOne(peer, 2s, 2s, [](std::string_view, std::string* reply) {
          *reply = std::string(cost::kMaxReplyBytes + 1, 'r');
          return true;
        });
      });
      auto result = cost::Exchange(fixture.path, peer, "q", 2s, &response);
      worker.join();
      Check(result != Status::kOk && server == Status::kInvalidFrame && response.empty(),
            "OversizeReplyRejected");
    }
    Check(roundtrip(peer, peer, "again", &server) == Status::kOk &&
              server == Status::kOk && response == "again" && calls == 2,
          "ListenerRecoversAfterFailures");
  }
  Check(access(fixture.path.c_str(), F_OK) != 0, "OwnedEndpointRemoved");
  Check(cost::Exchange(fixture.path, peer, "q", 1s, &response) == Status::kUnavailable,
        "StoppedListenerNoConnection");
  // Simulate a peer returning an oversized frame, bypassing WriteFrame.
  {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    const auto addr = Address(fixture.path);
    Check(fd >= 0 && bind(fd, reinterpret_cast<const sockaddr*>(&addr), addr.sun_len) == 0 &&
              chmod(fixture.path.c_str(), 0600) == 0 && listen(fd, 1) == 0,
          "MalformedReplyTestListener");
    std::thread worker([&] {
      const int connection = accept(fd, nullptr, nullptr);
      Check(connection >= 0, "MalformedReplyTestAccepted");
      char request[5];  // Four-byte length and the one-byte request below.
      size_t offset = 0;
      while (offset < sizeof(request)) {
        const ssize_t n = read(connection, request + offset, sizeof(request) - offset);
        Check(n > 0, "MalformedReplyTestRequestRead");
        offset += static_cast<size_t>(n);
      }
      const uint32_t length = htonl(static_cast<uint32_t>(cost::kMaxReplyBytes + 1));
      Check(write(connection, &length, sizeof(length)) == static_cast<ssize_t>(sizeof(length)),
            "MalformedReplyHeaderSent");
      close(connection);
    });
    const auto result = cost::Exchange(fixture.path, peer, "q", 2s, &response);
    worker.join();
    close(fd);
    Check(unlink(fixture.path.c_str()) == 0, "MalformedReplyTestEndpointRemoved");
    Check(result == Status::kInvalidFrame && response.empty(), "OversizeRemoteReplyRejected");
  }
  // Also exercise distinct processes, not just two threads in one process.
  int ready[2];
  Check(pipe(ready) == 0, "ProcessReadyPipe");
  const pid_t parent = getpid();
  const pid_t child = fork();
  Check(child >= 0, "ForkPrivateServer");
  if (child == 0) {
    alarm(15);
    close(ready[0]);
    bool ok = false;
    {
      cost::Listener listener;
      Check(listener.Open(fixture.path), "PrivateProcessListener");
      Check(write(ready[1], "R", 1) == 1, "PrivateProcessReady");
      close(ready[1]);
      ok = listener.ServeOne({image, parent}, 3s, 3s,
          [](std::string_view request, std::string* reply) {
            *reply = std::string(request);
            return true;
          }) == Status::kOk;
    }
    _exit(ok ? 0 : 1);
  }
  close(ready[1]);
  char ready_byte = 0;
  Check(read(ready[0], &ready_byte, 1) == 1 && ready_byte == 'R',
        "PrivateProcessReadyReceived");
  close(ready[0]);
  verified_pid = 0;
  Check(cost::Exchange(fixture.path, {image, child}, "process", 3s, &response,
                       &verified_pid) == Status::kOk && response == "process",
        "DistinctProcessRoundTrip");
  Check(verified_pid == child, "DistinctProcessVerifiedPeerPid");
  int child_status = 0;
  Check(waitpid(child, &child_status, 0) == child && WIFEXITED(child_status) &&
            WEXITSTATUS(child_status) == 0, "PrivateServerExitedNormally");
  Check(access(fixture.path.c_str(), F_OK) != 0, "ProcessEndpointRemoved");
  std::puts("MACOS_DICTIONARY_COST_SOCKET_TEST=PASS");
  return 0;
}

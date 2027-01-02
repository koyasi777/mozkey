#include "zenz_scorer/posix_server.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "testing/gunit.h"
#include "zenz/zenz_wire_protocol.h"

namespace mozc {
namespace zenz_scorer {
namespace {

using ::mozc::zenz::kZenzWireKindRequest;
using ::mozc::zenz::kZenzWireKindResponse;
using ::mozc::zenz::kZenzWireMagic;
using ::mozc::zenz::kZenzWireStatusOk;
using ::mozc::zenz::kZenzWireVersion;
using ::mozc::zenz::ZenzWireRequestHeader;
using ::mozc::zenz::ZenzWireResponseHeader;

std::atomic<uint32_t> g_test_sequence{0};

std::string MakeTestDirectory() {
  return "/tmp/mozc_zenz_scorer_test_" + std::to_string(::geteuid()) + "_" +
         std::to_string(::getpid()) + "_" +
         std::to_string(g_test_sequence.fetch_add(1));
}

void Cleanup(const std::string& directory) {
  ::unlink((directory + "/scorer.sock").c_str());
  ::unlink((directory + "/scorer.lock").c_str());
  ::rmdir(directory.c_str());
}

bool WriteChunks(int fd, const void* data, size_t size) {
  const uint8_t* current = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < size; ++i) {
    ssize_t result = -1;
    do {
      result = ::send(fd, current + i, 1, 0);
    } while (result < 0 && errno == EINTR);
    if (result != 1) {
      return false;
    }
  }
  return true;
}

bool ReadAll(int fd, void* data, size_t size) {
  uint8_t* current = static_cast<uint8_t*>(data);
  size_t remaining = size;
  while (remaining > 0) {
    const ssize_t result = ::recv(fd, current, remaining, 0);
    if (result > 0) {
      current += result;
      remaining -= static_cast<size_t>(result);
      continue;
    }
    if (result < 0 && errno == EINTR) {
      continue;
    }
    return false;
  }
  return true;
}

int Connect(const std::string& socket_path) {
  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) {
    return -1;
  }
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  std::memcpy(address.sun_path, socket_path.c_str(), socket_path.size() + 1);
  const socklen_t length = static_cast<socklen_t>(
      offsetof(sockaddr_un, sun_path) + socket_path.size() + 1);
#if defined(__APPLE__)
  address.sun_len = static_cast<uint8_t>(length);
#endif
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), length) != 0) {
    ::close(fd);
    return -1;
  }
  return fd;
}

TEST(PosixZenzScorerServerTest, CreatesPrivateSocketAndLock) {
  const std::string directory = MakeTestDirectory();
  Cleanup(directory);
  const std::string socket_path = directory + "/scorer.sock";

  {
    PosixZenzScorerServer server(socket_path, {});
    std::string error;
    ASSERT_TRUE(server.Start(&error)) << error;

    struct stat directory_status = {};
    ASSERT_EQ(::lstat(directory.c_str(), &directory_status), 0);
    EXPECT_TRUE(S_ISDIR(directory_status.st_mode));
    EXPECT_EQ(directory_status.st_uid, ::geteuid());
    EXPECT_EQ(directory_status.st_mode & 0777, 0700);

    struct stat socket_status = {};
    ASSERT_EQ(::lstat(socket_path.c_str(), &socket_status), 0);
    EXPECT_TRUE(S_ISSOCK(socket_status.st_mode));
    EXPECT_EQ(socket_status.st_uid, ::geteuid());
    EXPECT_EQ(socket_status.st_mode & 0777, 0600);

    struct stat lock_status = {};
    ASSERT_EQ(::lstat((directory + "/scorer.lock").c_str(), &lock_status), 0);
    EXPECT_TRUE(S_ISREG(lock_status.st_mode));
    EXPECT_EQ(lock_status.st_mode & 0777, 0600);
  }

  struct stat removed_socket_status = {};
  EXPECT_NE(::lstat(socket_path.c_str(), &removed_socket_status), 0);
  Cleanup(directory);
}

TEST(PosixZenzScorerServerTest, KeepsLegacyAndScopedRequestsSeparate) {
  const std::string directory = MakeTestDirectory();
  Cleanup(directory);
  const std::string socket_path = directory + "/scorer.sock";
  {
    int calls = 0;
    PosixZenzRequest received;
    PosixZenzScorerServer server(
        socket_path, [&](const PosixZenzRequest& request) {
          ++calls;
          received = request;
          PosixZenzResponse result;
          result.status = kZenzWireStatusOk;
          return result;
        });
    std::string error;
    ASSERT_TRUE(server.Start(&error)) << error;

    // Write just the fields needed for each case. A rejected header must
    // never wait for the body or reach the backend.
    auto exchange = [&](uint16_t version, uint16_t kind, uint64_t scope,
                        const std::string& prompt, const std::string& reason) {
      const int fd = Connect(socket_path);
      ASSERT_GE(fd, 0);
      const int before = calls;
      ZenzWireRequestHeader request = {};
      request.magic = kZenzWireMagic;
      request.version = version;
      request.kind = kind;
      request.generation = 87;
      request.prompt_size = prompt.empty() ? 1 : prompt.size();
      request.timeout_msec = 500;
      EXPECT_TRUE(WriteChunks(fd, &request, sizeof(request)));
      if (version == kZenzWireVersion && zenz::HasHistoryScope(kind)) {
        EXPECT_TRUE(WriteChunks(fd, &scope, sizeof(scope)));
      }
      EXPECT_TRUE(WriteChunks(fd, prompt.data(), prompt.size()));
      EXPECT_TRUE(server.ServeOne(1000, &error)) << error;
      ZenzWireResponseHeader reply = {};
      EXPECT_TRUE(ReadAll(fd, &reply, sizeof(reply)));
      EXPECT_EQ(reply.generation, request.generation);
      EXPECT_EQ(reply.version, kZenzWireVersion);
      EXPECT_EQ(reply.value_size, 0);
      EXPECT_EQ(reply.debug_size, reason.size());
      std::string debug(reason.size(), '\0');
      EXPECT_TRUE(ReadAll(fd, debug.data(), debug.size()));
      ::close(fd);
      EXPECT_EQ(debug, reason);
      if (reason.empty()) {
        EXPECT_EQ(reply.status, kZenzWireStatusOk);
        ASSERT_EQ(calls, before + 1);
        EXPECT_EQ(received.history_scope, scope);
        EXPECT_EQ(received.prepare_history, kind == zenz::kZenzWireKindPrepare);
        EXPECT_EQ(received.prompt, prompt);
      } else {
        EXPECT_EQ(reply.status, zenz::kZenzWireStatusError);
        EXPECT_EQ(calls, before);
      }
    };
    exchange(kZenzWireVersion == 1 ? 2 : 1, kZenzWireKindRequest, 0, "",
             "bad_request_header");
    for (uint16_t kind :
         {zenz::kZenzWireKindScoped, zenz::kZenzWireKindPrepare}) {
      if (kZenzWireVersion == 1) {
        exchange(kZenzWireVersion, kind, 0, "", "bad_request_header");
      } else {
        exchange(kZenzWireVersion, kind, 0, "", "invalid_scope");
        std::string prompt = "履歴";
        prompt.push_back('\0');
        if (kind == zenz::kZenzWireKindScoped) prompt += "入力";
        exchange(kZenzWireVersion, kind, 0x1234567887654321ULL, prompt, "");
      }
    }
    exchange(kZenzWireVersion, kZenzWireKindRequest, 0, "入力", "");
  }
  Cleanup(directory);
}

TEST(PosixZenzScorerServerTest, ServesWireRequestWithPartialWrites) {
  const std::string directory = MakeTestDirectory();
  Cleanup(directory);
  const std::string socket_path = directory + "/scorer.sock";

  {
    PosixZenzScorerServer server(
        socket_path, [](const PosixZenzRequest& request) {
          EXPECT_EQ(request.generation, 73);
          EXPECT_EQ(request.timeout_msec, 1200);
          EXPECT_EQ(request.max_output_chars, 48);
          EXPECT_EQ(request.prompt, "prompt-data");
          PosixZenzResponse response;
          response.status = kZenzWireStatusOk;
          response.value = "converted";
          response.debug = "test_backend";
          return response;
        });
    std::string error;
    ASSERT_TRUE(server.Start(&error)) << error;

    bool client_ok = false;
    std::thread client([&]() {
      const int fd = Connect(socket_path);
      if (fd < 0) {
        return;
      }

      const std::string prompt = "prompt-data";
      ZenzWireRequestHeader request = {};
      request.magic = kZenzWireMagic;
      request.version = kZenzWireVersion;
      request.kind = kZenzWireKindRequest;
      request.generation = 73;
      request.timeout_msec = 1200;
      request.max_output_chars = 48;
      request.prompt_size = static_cast<uint32_t>(prompt.size());

      if (!WriteChunks(fd, &request, sizeof(request)) ||
          !WriteChunks(fd, prompt.data(), prompt.size())) {
        ::close(fd);
        return;
      }

      ZenzWireResponseHeader response = {};
      if (!ReadAll(fd, &response, sizeof(response))) {
        ::close(fd);
        return;
      }
      std::string value(response.value_size, '\0');
      std::string debug(response.debug_size, '\0');
      if ((!value.empty() && !ReadAll(fd, value.data(), value.size())) ||
          (!debug.empty() && !ReadAll(fd, debug.data(), debug.size()))) {
        ::close(fd);
        return;
      }

      client_ok = response.magic == kZenzWireMagic &&
                  response.version == kZenzWireVersion &&
                  response.kind == kZenzWireKindResponse &&
                  response.generation == 73 &&
                  response.status == kZenzWireStatusOk &&
                  value == "converted" && debug == "test_backend";
      ::close(fd);
    });

    EXPECT_TRUE(server.ServeOne(2000, &error)) << error;
    client.join();
    EXPECT_TRUE(client_ok);
  }
  Cleanup(directory);
}

TEST(PosixZenzScorerServerTest, PositiveWireBudgetIsNeverRoundedUp) {
  const std::string directory = MakeTestDirectory();
  Cleanup(directory);
  {
    const std::string path = directory + "/scorer.sock";
    uint32_t observed = 0;
    PosixZenzScorerServer server(path, [&](const PosixZenzRequest& request) {
      observed = request.timeout_msec;
      EXPECT_LE(request.deadline, std::chrono::steady_clock::now() +
                                      std::chrono::milliseconds(30));
      PosixZenzResponse result;
      result.status = kZenzWireStatusOk;
      result.value = "ok";
      return result;
    });
    std::string error;
    ASSERT_TRUE(server.Start(&error)) << error;
    const int fd = Connect(path);
    ASSERT_GE(fd, 0);
    ZenzWireRequestHeader header = {};
    header.magic = kZenzWireMagic;
    header.version = kZenzWireVersion;
    header.kind = kZenzWireKindRequest;
    header.generation = 64;
    header.timeout_msec = 30;
    header.prompt_size = 1;
    ASSERT_TRUE(WriteChunks(fd, &header, sizeof(header)));
    ASSERT_TRUE(WriteChunks(fd, "a", 1));
    ASSERT_TRUE(server.ServeOne(1000, &error)) << error;
    ::close(fd);
    EXPECT_EQ(observed, 30);
  }
  Cleanup(directory);
}

TEST(PosixZenzScorerServerTest, DoesNotPublishExpiredBackendResult) {
  const std::string directory = MakeTestDirectory();
  Cleanup(directory);
  const std::string socket_path = directory + "/scorer.sock";
  {
    bool invoked = false;
    PosixZenzScorerServer server(
        socket_path, [&](const PosixZenzRequest& request) {
          invoked = true;
          const auto latest = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(request.timeout_msec);
          EXPECT_LE(request.deadline, latest);
          std::this_thread::sleep_until(std::min(request.deadline, latest));
          PosixZenzResponse result;
          result.status = kZenzWireStatusOk;
          result.value = "late";
          return result;
        });
    std::string error;
    ASSERT_TRUE(server.Start(&error)) << error;
    const int fd = Connect(socket_path);
    ASSERT_GE(fd, 0);
    ZenzWireRequestHeader header = {};
    header.magic = kZenzWireMagic;
    header.version = kZenzWireVersion;
    header.kind = kZenzWireKindRequest;
    header.generation = 65;
    header.timeout_msec = 100;
    header.prompt_size = 1;
    ASSERT_TRUE(WriteChunks(fd, &header, sizeof(header)));
    ASSERT_TRUE(WriteChunks(fd, "a", 1));
    ASSERT_TRUE(server.ServeOne(1000, &error)) << error;
    EXPECT_TRUE(invoked);
    ZenzWireResponseHeader response = {};
    ASSERT_TRUE(ReadAll(fd, &response, sizeof(response)));
    ::close(fd);
    EXPECT_EQ(response.generation, header.generation);
    EXPECT_EQ(response.status, ::mozc::zenz::kZenzWireStatusTimeout);
    EXPECT_EQ(response.value_size, 0);
  }
  Cleanup(directory);
}

TEST(PosixZenzScorerServerTest, RejectsSecondServerForSameUserEndpoint) {
  const std::string directory = MakeTestDirectory();
  Cleanup(directory);
  const std::string socket_path = directory + "/scorer.sock";

  {
    PosixZenzScorerServer first(socket_path, {});
    std::string error;
    ASSERT_TRUE(first.Start(&error)) << error;

    PosixZenzScorerServer second(socket_path, {});
    EXPECT_FALSE(second.Start(&error));
    EXPECT_EQ(error, "lock_busy");
  }
  Cleanup(directory);
}

#if defined(__linux__)

TEST(PosixZenzScorerServerTest, RejectsSymlinkDirectory) {
  const std::string directory = MakeTestDirectory();
  const std::string target_directory = directory + "_target";
  const std::string socket_path = directory + "/scorer.sock";
  Cleanup(directory);
  ASSERT_EQ(::mkdir(target_directory.c_str(), 0700), 0);
  ASSERT_EQ(::symlink(target_directory.c_str(), directory.c_str()), 0);

  {
    PosixZenzScorerServer server(socket_path, {});
    std::string error;
    EXPECT_FALSE(server.Start(&error));
    EXPECT_EQ(error, "directory_not_directory");
  }
  struct stat status = {};
  EXPECT_NE(::lstat((target_directory + "/scorer.lock").c_str(), &status),
            0);
  EXPECT_NE(::lstat((target_directory + "/scorer.sock").c_str(), &status),
            0);
  EXPECT_EQ(::unlink(directory.c_str()), 0);
  EXPECT_EQ(::rmdir(target_directory.c_str()), 0);
}

TEST(PosixZenzScorerServerTest, DoesNotReplaceRegularFileAtSocketPath) {
  const std::string directory = MakeTestDirectory();
  Cleanup(directory);
  ASSERT_EQ(::mkdir(directory.c_str(), 0700), 0);
  const std::string socket_path = directory + "/scorer.sock";
  const int fd = ::open(socket_path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
  ASSERT_GE(fd, 0);
  ASSERT_EQ(::close(fd), 0);

  {
    PosixZenzScorerServer server(socket_path, {});
    std::string error;
    EXPECT_FALSE(server.Start(&error));
    EXPECT_EQ(error, "socket_path_not_socket");
  }
  struct stat status = {};
  ASSERT_EQ(::lstat(socket_path.c_str(), &status), 0);
  EXPECT_TRUE(S_ISREG(status.st_mode));
  Cleanup(directory);
}

TEST(PosixZenzScorerServerTest, DoesNotFollowSymlinkLockFile) {
  const std::string directory = MakeTestDirectory();
  Cleanup(directory);
  ASSERT_EQ(::mkdir(directory.c_str(), 0700), 0);
  const std::string sentinel_path = directory + "/sentinel";
  const std::string lock_path = directory + "/scorer.lock";
  const int fd = ::open(sentinel_path.c_str(), O_CREAT | O_EXCL | O_WRONLY,
                        0600);
  ASSERT_GE(fd, 0);
  ASSERT_EQ(::close(fd), 0);
  ASSERT_EQ(::symlink(sentinel_path.c_str(), lock_path.c_str()), 0);

  {
    PosixZenzScorerServer server(directory + "/scorer.sock", {});
    std::string error;
    EXPECT_FALSE(server.Start(&error));
    EXPECT_FALSE(error.empty());
  }
  struct stat status = {};
  ASSERT_EQ(::lstat(lock_path.c_str(), &status), 0);
  EXPECT_TRUE(S_ISLNK(status.st_mode));
  ASSERT_EQ(::lstat(sentinel_path.c_str(), &status), 0);
  EXPECT_TRUE(S_ISREG(status.st_mode));
  EXPECT_EQ(::unlink(sentinel_path.c_str()), 0);
  Cleanup(directory);
}

#if defined(__linux__) && !defined(__ANDROID__)
TEST(PosixZenzScorerServerTest, RetiresClosedQueueEntryBeforeDispatch) {
  const std::string directory = MakeTestDirectory();
  Cleanup(directory);
  const std::string path = directory + "/scorer.sock";
  int calls = 0;
  {
    PosixZenzScorerServer server(path, [&](const PosixZenzRequest& request) {
      ++calls;
      EXPECT_EQ(request.generation, 32u);
      PosixZenzResponse result;
      result.status = kZenzWireStatusOk;
      result.value = "current";
      return result;
    });
    std::string error;
    ASSERT_TRUE(server.Start(&error)) << error;
    // A complete frame can wait in the accept queue after the input has
    // already been superseded. Queue both connections before ServeOne().
    const auto enqueue = [&](uint32_t generation) {
      int fd = Connect(path);
      if (fd < 0) return -1;
      ZenzWireRequestHeader h = {};
      h.magic = kZenzWireMagic;
      h.version = kZenzWireVersion;
      h.kind = kZenzWireKindRequest;
      h.generation = generation;
      h.prompt_size = 1;
      h.timeout_msec = 1000;
      if (!WriteChunks(fd, &h, sizeof(h)) || !WriteChunks(fd, "x", 1)) {
        ::close(fd);
        return -1;
      }
      return fd;
    };
    const int old = enqueue(31);
    ASSERT_GE(old, 0);
    ::close(old);
    const int current = enqueue(32);
    ASSERT_GE(current, 0);
    EXPECT_TRUE(server.ServeOne(2000, &error));
    EXPECT_EQ(calls, 0);
    EXPECT_TRUE(server.ServeOne(2000, &error));
    EXPECT_EQ(calls, 1);
    ZenzWireResponseHeader header = {};
    EXPECT_TRUE(ReadAll(current, &header, sizeof(header)));
    EXPECT_EQ(header.generation, 32u);
    EXPECT_EQ(header.status, kZenzWireStatusOk);
    ::close(current);
  }
  Cleanup(directory);
}
#endif

TEST(PosixZenzScorerServerTest, ClientDisconnectDoesNotSendSigpipe) {
  const std::string directory = MakeTestDirectory();
  Cleanup(directory);
  const std::string socket_path = directory + "/scorer.sock";
  std::atomic<bool> client_closed{false};
  std::atomic<bool> backend_called{false};

  {
    PosixZenzScorerServer server(
        socket_path, [&](const PosixZenzRequest& request) {
          backend_called.store(true);
          EXPECT_EQ(request.prompt, "synthetic");
          while (!client_closed.load()) {
            std::this_thread::yield();
          }
          PosixZenzResponse response;
          response.status = kZenzWireStatusOk;
          response.value = "reply";
          return response;
        });
    std::string error;
    ASSERT_TRUE(server.Start(&error)) << error;

    bool client_ok = false;
    std::thread client([&]() {
      const int fd = Connect(socket_path);
      if (fd >= 0) {
        constexpr char kPrompt[] = "synthetic";
        ZenzWireRequestHeader header = {};
        header.magic = kZenzWireMagic;
        header.version = kZenzWireVersion;
        header.kind = kZenzWireKindRequest;
        header.generation = 21;
        header.timeout_msec = 1000;
        header.max_output_chars = 16;
        header.prompt_size = sizeof(kPrompt) - 1;
        client_ok = WriteChunks(fd, &header, sizeof(header)) &&
                    WriteChunks(fd, kPrompt, sizeof(kPrompt) - 1);
        const auto until =
            std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (client_ok && !backend_called.load() &&
               std::chrono::steady_clock::now() < until) {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ::close(fd);
      }
      client_closed.store(true);
    });

    EXPECT_TRUE(server.ServeOne(2000, &error));
    client.join();
    EXPECT_TRUE(client_ok);
    EXPECT_TRUE(backend_called.load());
    EXPECT_EQ(error, "response_write_failed");
  }
  Cleanup(directory);
}

TEST(PosixZenzScorerServerTest, UnreadClientCannotBlockWritePastDeadline) {
  const std::string directory = MakeTestDirectory();
  Cleanup(directory);
  const std::string socket_path = directory + "/scorer.sock";

  {
    PosixZenzScorerServer server(
        socket_path, [](const PosixZenzRequest&) {
          PosixZenzResponse response;
          response.status = kZenzWireStatusOk;
          // Within the protocol maximum, but much larger than the socket
          // send buffer. A peer that does not read must not hang the scorer.
          response.value.assign(1024 * 1024, 'x');
          return response;
        });
    std::string error;
    ASSERT_TRUE(server.Start(&error)) << error;

    std::mutex mu;
    std::condition_variable cv;
    bool served = false;
    bool client_ok = false;
    std::thread client([&] {
      const int fd = Connect(socket_path);
      if (fd < 0) {
        return;
      }
      const int small_buffer = 4096;
      ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &small_buffer,
                   sizeof(small_buffer));
      constexpr char kPrompt[] = "p";
      ZenzWireRequestHeader header = {};
      header.magic = kZenzWireMagic;
      header.version = kZenzWireVersion;
      header.kind = kZenzWireKindRequest;
      header.generation = 19;
      header.timeout_msec = 1500;
      header.max_output_chars = 256;
      header.prompt_size = sizeof(kPrompt) - 1;
      client_ok = WriteChunks(fd, &header, sizeof(header)) &&
                  WriteChunks(fd, kPrompt, sizeof(kPrompt) - 1);
      // The old blocking send() only returns when this client finally closes.
      // A short bounded watchdog avoids an indefinitely hung regression test.
      {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait_for(lock, std::chrono::seconds(4), [&] { return served; });
      }
      ::close(fd);
    });

    const auto start = std::chrono::steady_clock::now();
    const bool serve_ok = server.ServeOne(2000, &error);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    {
      std::lock_guard<std::mutex> lock(mu);
      served = true;
    }
    cv.notify_all();
    client.join();

    EXPECT_TRUE(client_ok);
    EXPECT_TRUE(serve_ok) << error;
    EXPECT_EQ(error, "response_write_failed");
    EXPECT_LT(elapsed, std::chrono::milliseconds(2500));
  }
  Cleanup(directory);
}

TEST(PosixZenzScorerServerTest, DoesNotUnlinkReplacementSocketOnShutdown) {
  const std::string directory = MakeTestDirectory();
  Cleanup(directory);
  const std::string socket_path = directory + "/scorer.sock";
  const std::string renamed_socket_path = directory + "/original.sock";
  int replacement_fd = -1;
  struct stat replacement_identity = {};

  {
    PosixZenzScorerServer server(socket_path, {});
    std::string error;
    ASSERT_TRUE(server.Start(&error)) << error;

    // Keep the original filesystem inode alive so the replacement cannot
    // reuse it.  Only this test's own temporary Unix socket is moved.
    ASSERT_EQ(::rename(socket_path.c_str(), renamed_socket_path.c_str()), 0);
    replacement_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    ASSERT_GE(replacement_fd, 0);
    sockaddr_un address = {};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, socket_path.c_str(),
                socket_path.size() + 1);
    const socklen_t length = static_cast<socklen_t>(
        offsetof(sockaddr_un, sun_path) + socket_path.size() + 1);
    ASSERT_EQ(::bind(replacement_fd,
                     reinterpret_cast<const sockaddr*>(&address), length), 0);
    ASSERT_EQ(::lstat(socket_path.c_str(), &replacement_identity), 0);
    EXPECT_TRUE(S_ISSOCK(replacement_identity.st_mode));
  }

  struct stat after_shutdown = {};
  ASSERT_EQ(::lstat(socket_path.c_str(), &after_shutdown), 0)
      << "Shutdown must not unlink a different socket";
  EXPECT_EQ(after_shutdown.st_dev, replacement_identity.st_dev);
  EXPECT_EQ(after_shutdown.st_ino, replacement_identity.st_ino);
  if (replacement_fd >= 0) {
    ::close(replacement_fd);
  }
  ::unlink(renamed_socket_path.c_str());
  Cleanup(directory);
}

#endif  // __linux__

}  // namespace
}  // namespace zenz_scorer
}  // namespace mozc

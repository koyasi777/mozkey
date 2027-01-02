#include "session/zenz_client_factory.h"
#include "session/zenz_unix_socket_client.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <poll.h>
#include <sys/socket.h>
#include <string>
#include <thread>
#include <utility>

#include <unistd.h>

#include "absl/time/clock.h"
#include "testing/gunit.h"
#include "zenz/zenz_unix_socket_path.h"
#include "zenz/zenz_wire_protocol.h"
#include "zenz_scorer/posix_server.h"
#if defined(__linux__) && !defined(__ANDROID__)
#include "session/zenz_connected_socket_test_peer.h"
#endif

namespace mozc {
namespace session {
namespace {

// Uses a private synthetic endpoint, not the installed Mozkey scorer socket.
class ScopedTestEndpoint final {
 public:
  ScopedTestEndpoint() {
    char path[] = "/tmp/mozkey_zenz_bridge_test_XXXXXX";
    char* directory = ::mkdtemp(path);
    if (directory != nullptr) {
      directory_ = directory;
      socket_path_ = directory_ + "/scorer.sock";
    }
  }

  ~ScopedTestEndpoint() {
    if (!socket_path_.empty()) {
      ::unlink(socket_path_.c_str());
    }
    if (!directory_.empty()) {
      ::unlink((directory_ + "/scorer.lock").c_str());
      ::rmdir(directory_.c_str());
    }
  }

  const std::string& directory() const { return directory_; }
  const std::string& socket_path() const { return socket_path_; }

 private:
  std::string directory_;
  std::string socket_path_;
};

// The process environment is changed only within this test binary.  No real
// login session or installed IME is modified.  Tests using this fixture run
// serially, as regular GoogleTest cases do by default.
#if defined(__linux__)
#if defined(MOZKEY_LINUX_NAGAMOCHI)
constexpr char kExpectedEndpoint[] = "/scorer-v2.sock";
#else
constexpr char kExpectedEndpoint[] = "/scorer.sock";
#endif

class ScopedXdgRuntimeDir final {
 public:
  explicit ScopedXdgRuntimeDir(const char* value) {
    const char* previous = ::getenv("XDG_RUNTIME_DIR");
    if (previous != nullptr) {
      had_original_ = true;
      original_ = previous;
    }
    ok_ = value == nullptr ? ::unsetenv("XDG_RUNTIME_DIR") == 0
                           : ::setenv("XDG_RUNTIME_DIR", value, 1) == 0;
  }

  ~ScopedXdgRuntimeDir() {
    if (had_original_) {
      ::setenv("XDG_RUNTIME_DIR", original_.c_str(), 1);
    } else {
      ::unsetenv("XDG_RUNTIME_DIR");
    }
  }

  ScopedXdgRuntimeDir(const ScopedXdgRuntimeDir&) = delete;
  ScopedXdgRuntimeDir& operator=(const ScopedXdgRuntimeDir&) = delete;
  bool ok() const { return ok_; }

 private:
  bool had_original_ = false;
  bool ok_ = false;
  std::string original_;
};

class ScopedSyntheticRuntimeRoot final {
 public:
  ScopedSyntheticRuntimeRoot() {
    char pattern[] = "/tmp/mozkey-z1a-xdg-integration-XXXXXX";
    char* created = ::mkdtemp(pattern);
    if (created != nullptr) {
      path_ = created;
    }
  }

  ~ScopedSyntheticRuntimeRoot() {
    if (path_.empty()) {
      return;
    }
    const std::string child = path_ + "/mozkey-zenz";
    ::unlink((child + kExpectedEndpoint).c_str());
    ::unlink((child + "/scorer.lock").c_str());
    ::rmdir(child.c_str());
    ::rmdir(path_.c_str());
  }

  ScopedSyntheticRuntimeRoot(const ScopedSyntheticRuntimeRoot&) = delete;
  ScopedSyntheticRuntimeRoot& operator=(
      const ScopedSyntheticRuntimeRoot&) = delete;
  const std::string& path() const { return path_; }

 private:
  std::string path_;
};
#endif  // __linux__

ZenzLiveRequest SyntheticRequest(uint32_t generation,
                                 const std::string& prompt) {
  ZenzLiveRequest request;
  request.generation = generation;
  request.key = "synthetic-reading";
  request.prompt = prompt;
  request.timeout_msec = 1000;
  request.max_output_chars = 64;
  request.issued_at = absl::Now();
  return request;
}

#if defined(__linux__) && !defined(__ANDROID__)
TEST(ZenzPosixServerClientIntegrationTest, RejectsUnsendableFrameBeforeLaunch) {
  ScopedTestEndpoint endpoint;
  int launches = 0;
  ZenzUnixSocketClient client(endpoint.socket_path(), [&] {
    ++launches;
    return false;
  });
  auto request = SyntheticRequest(7, "");
  EXPECT_EQ(client.Convert(request).debug, "empty_prompt");
  request.prompt.assign(zenz::kPosixMaxPromptBytes + 1, 'a');
  EXPECT_EQ(client.Convert(request).debug, "prompt_too_large");
  request.prompt = "prefix";
  request.prepare_history = true;
  EXPECT_EQ(client.Convert(request).debug, "invalid_prepare_scope");
  EXPECT_EQ(launches, 0);
}

TEST(ZenzPosixServerClientIntegrationTest, ConnectedFramesPreserveScopeAndBudget) {
  ScopedTestEndpoint endpoint;
  ZenzUnixSocketClient client(endpoint.socket_path());
  int calls = 0;
  zenz_scorer::PosixZenzScorerServer server(
      endpoint.socket_path(), [&](const zenz_scorer::PosixZenzRequest& req) {
        ++calls;
        EXPECT_EQ(req.prompt.size(), zenz::kPosixMaxPromptBytes);
        EXPECT_EQ(req.generation, 9);
        EXPECT_GT(req.timeout_msec, 0);
        EXPECT_LE(req.timeout_msec, 180);
        EXPECT_EQ(req.history_scope, nagamochi::kDesktop ? 42 : 0);
        EXPECT_EQ(req.prepare_history, nagamochi::kDesktop);
        return zenz_scorer::PosixZenzResponse{zenz::kZenzWireStatusOk, 0,
                                              "完了", ""};
      });
  auto request = SyntheticRequest(9, std::string(zenz::kPosixMaxPromptBytes, 'x'));
  request.timeout_msec = 180;
  request.history_scope = 42;
  request.prepare_history = nagamochi::kDesktop;
  auto result = ConnectedSocketTestPeer::Run(client, server, request);
  EXPECT_TRUE(result.ok) << result.debug;
  EXPECT_EQ(result.value, "完了");
  EXPECT_EQ(result.generation, 9);
  request.adoption_deadline = std::chrono::steady_clock::now();
  result = ConnectedSocketTestPeer::Run(client, server, request);
  EXPECT_TRUE(result.timeout);
  EXPECT_EQ(calls, 1);
}

TEST(ZenzPosixServerClientIntegrationTest, TimedOutQueueEntrySkipsInference) {
  ScopedTestEndpoint endpoint;
  ASSERT_FALSE(endpoint.directory().empty());
  int calls = 0;
  zenz_scorer::PosixZenzScorerServer server(
      endpoint.socket_path(),
      [&](const zenz_scorer::PosixZenzRequest& request) {
        ++calls;
        zenz_scorer::PosixZenzResponse response;
        response.status = zenz::kZenzWireStatusOk;
        response.value = "mock:" + request.prompt;
        return response;
      });
  std::string error;
  ASSERT_TRUE(server.Start(&error)) << error;
  ZenzUnixSocketClient client(endpoint.socket_path());
  // Do not accept until the real client has timed out and closed its fd.
  // No sleep or synchronization with a mock backend is needed.
  auto stale = SyntheticRequest(51, "expired");
  stale.timeout_msec = 180;
  const auto expired = client.Convert(stale);
  EXPECT_FALSE(expired.ok);
  ASSERT_TRUE(expired.timeout) << expired.debug;
  ASSERT_TRUE(server.ServeOne(2000, &error)) << error;
  EXPECT_EQ(calls, 0);
  bool served = false;
  std::thread worker([&] { served = server.ServeOne(2000, &error); });
  auto fresh = SyntheticRequest(52, "current");
  fresh.timeout_msec = 180;
  const auto next = client.Convert(fresh);
  worker.join();
  EXPECT_TRUE(served) << error;
  EXPECT_TRUE(next.ok) << next.debug;
  EXPECT_EQ(next.generation, 52);
  EXPECT_EQ(next.value, "mock:current");
  EXPECT_EQ(calls, 1);
}
#endif

TEST(ZenzPosixServerClientIntegrationTest, ExchangesTwoIndependentRequests) {
  ScopedTestEndpoint endpoint;
  ASSERT_FALSE(endpoint.directory().empty());

  std::atomic<int> backend_calls{0};
  zenz_scorer::PosixZenzScorerServer server(
      endpoint.socket_path(),
      [&](const zenz_scorer::PosixZenzRequest& request) {
        ++backend_calls;
        zenz_scorer::PosixZenzResponse response;
        response.status = zenz::kZenzWireStatusOk;
        response.value = "mock:" + request.prompt;
        response.debug = "synthetic_backend";
        return response;
      });
  std::string error;
  ASSERT_TRUE(server.Start(&error)) << error;

  bool serve_ok = true;
  std::string serve_error;
  std::thread server_thread([&] {
    for (int i = 0; i < 2; ++i) {
      if (!server.ServeOne(2000, &serve_error)) {
        serve_ok = false;
        break;
      }
    }
  });

  ZenzUnixSocketClient client(endpoint.socket_path());
  const ZenzLiveResponse first =
      client.Convert(SyntheticRequest(41, "first synthetic prompt"));
  const ZenzLiveResponse second =
      client.Convert(SyntheticRequest(42, "second synthetic prompt"));
  server_thread.join();

  EXPECT_TRUE(serve_ok) << serve_error;
  EXPECT_EQ(backend_calls.load(), 2);
  EXPECT_TRUE(first.ok) << first.debug;
  EXPECT_FALSE(first.timeout);
  EXPECT_EQ(first.generation, 41);
  EXPECT_EQ(first.key, "synthetic-reading");
  EXPECT_EQ(first.value, "mock:first synthetic prompt");
  EXPECT_EQ(first.debug, "synthetic_backend");
  EXPECT_TRUE(second.ok) << second.debug;
  EXPECT_FALSE(second.timeout);
  EXPECT_EQ(second.generation, 42);
  EXPECT_EQ(second.key, "synthetic-reading");
  EXPECT_EQ(second.value, "mock:second synthetic prompt");
  EXPECT_EQ(second.debug, "synthetic_backend");
}

// Cancelling the active IME request must close its Unix connection, allowing
// the serial POSIX scorer to handle the latest input. Uses a synthetic backend
// that waits for peer closure, NOT the llama model or an installed service.
TEST(ZenzPosixServerClientIntegrationTest,
     SupersedingRequestUnblocksSerialScorerWithoutRealModel) {
  ScopedTestEndpoint endpoint;
  ASSERT_FALSE(endpoint.directory().empty());

  std::mutex mu;
  std::condition_variable cv;
  bool first_entered = false;
  bool first_peer_closed = false;
  std::atomic<int> backend_calls{0};
  zenz_scorer::PosixZenzScorerServer server(
      endpoint.socket_path(), [&](const zenz_scorer::PosixZenzRequest& request) {
        ++backend_calls;
        zenz_scorer::PosixZenzResponse response;
        if (request.generation == 401) {
          {
            std::lock_guard<std::mutex> lock(mu);
            first_entered = true;
          }
          cv.notify_all();
          pollfd descriptor = {};
          descriptor.fd = request.peer_fd;
          descriptor.events = POLLIN | POLLHUP;
          const int poll_result = ::poll(&descriptor, 1, 20000);
          bool closed = poll_result > 0 &&
                        (descriptor.revents & (POLLERR | POLLHUP)) != 0;
          if (!closed && poll_result > 0 &&
              (descriptor.revents & POLLIN) != 0) {
            char byte = 0;
            closed = ::recv(request.peer_fd, &byte, 1,
                            MSG_PEEK) == 0;
          }
          {
            std::lock_guard<std::mutex> lock(mu);
            first_peer_closed = closed;
          }
          response.status = zenz::kZenzWireStatusError;
          response.debug = "test_cancelled_or_timed_out";
          return response;
        }
        response.status = zenz::kZenzWireStatusOk;
        response.value = "newer-request";
        return response;
      });
  std::string error;
  ASSERT_TRUE(server.Start(&error)) << error;

  bool serve_ok = true;
  std::thread server_thread([&] {
    for (int i = 0; i < 2; ++i) {
      std::string local_error;
      if (!server.ServeOne(5000, &local_error)) {
        serve_ok = false;
        break;
      }
    }
  });

  auto client = std::make_unique<ZenzUnixSocketClient>(endpoint.socket_path());
  ZenzLiveCorrector corrector(std::move(client));
  ZenzLiveRequest first_request =
      SyntheticRequest(401, "first synthetic prompt");
  first_request.timeout_msec = 20000;
  corrector.Submit(std::move(first_request));
  bool backend_started = false;
  {
    std::unique_lock<std::mutex> lock(mu);
    backend_started = cv.wait_for(lock, std::chrono::seconds(5), [&] {
      return first_entered;
    });
  }
  if (backend_started) {
    corrector.Submit(SyntheticRequest(402, "second synthetic prompt"));
  }
  std::optional<ZenzLiveResponse> second;
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::seconds(5);
  while (backend_started && std::chrono::steady_clock::now() < deadline) {
    second = corrector.TakeResult(402);
    if (second.has_value()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  corrector.Stop();
  server_thread.join();

  EXPECT_TRUE(backend_started);
  EXPECT_TRUE(serve_ok);
  EXPECT_EQ(backend_calls.load(), 2);
  {
    std::lock_guard<std::mutex> lock(mu);
    EXPECT_TRUE(first_peer_closed);
  }
  ASSERT_TRUE(second.has_value());
  EXPECT_TRUE(second->ok) << second->debug;
  EXPECT_EQ(second->generation, 402);
  EXPECT_EQ(second->value, "newer-request");
}

TEST(ZenzPosixServerClientIntegrationTest, NoBackendReturnsProtocolError) {
  ScopedTestEndpoint endpoint;
  ASSERT_FALSE(endpoint.directory().empty());
  zenz_scorer::PosixZenzScorerServer server(endpoint.socket_path(), {});
  std::string error;
  ASSERT_TRUE(server.Start(&error)) << error;

  bool serve_ok = false;
  std::string serve_error;
  std::thread server_thread([&] {
    serve_ok = server.ServeOne(2000, &serve_error);
  });
  ZenzUnixSocketClient client(endpoint.socket_path());
  const ZenzLiveResponse response =
      client.Convert(SyntheticRequest(91, "backend absent"));
  server_thread.join();

  EXPECT_TRUE(serve_ok) << serve_error;
  EXPECT_FALSE(response.ok);
  EXPECT_FALSE(response.timeout);
  EXPECT_EQ(response.generation, 91);
  EXPECT_EQ(response.key, "synthetic-reading");
  EXPECT_EQ(response.debug, "backend_unavailable");
}

#if defined(__linux__) && !defined(__ANDROID__)
// Only v1 includes an empty left-context marker in a stand-alone query.
constexpr const char* kRealModelPrompt =
    zenz::kZenzWireVersion == 1 ? "\uEE02\uEE00キョウハイイテンキデス\uEE01"
                                : "\uEE00キョウハイイテンキデス\uEE01";

// Even a legitimate protocol implementation in this process is not the
// installed scorer. No user prompt may be transmitted to the wrong image.
TEST(ZenzPosixServerClientIntegrationTest, LinuxFactoryRequiresInstalledScorer) {
  ScopedSyntheticRuntimeRoot root;
  ASSERT_FALSE(root.path().empty());
  ScopedXdgRuntimeDir environment(root.path().c_str());
  ASSERT_TRUE(environment.ok());
  const std::string socket_path = zenz::GetZenzUnixSocketPath();
  ASSERT_FALSE(socket_path.empty());

  bool handler_called = false;
  zenz_scorer::PosixZenzScorerServer server(
      socket_path, [&](const zenz_scorer::PosixZenzRequest& request) {
        handler_called = true;
        zenz_scorer::PosixZenzResponse response;
        response.status = zenz::kZenzWireStatusOk;
        response.value = "factory:" + request.prompt;
        return response;
      });
  std::string error;
  ASSERT_TRUE(server.Start(&error)) << error;

  std::unique_ptr<ZenzClient> client = CreateZenzClient();
  ASSERT_NE(client, nullptr);
  ASSERT_TRUE(client->IsAvailable());
  bool served = false;
  std::string serve_error;
  std::thread worker([&] { served = server.ServeOne(2000, &serve_error); });
  const ZenzLiveResponse response =
      client->Convert(SyntheticRequest(131, "production factory test"));
  worker.join();

  // A rejected connection is recoverable. ServeOne keeps the server alive.
  EXPECT_TRUE(served);
  EXPECT_FALSE(handler_called);
  EXPECT_EQ(serve_error, "request_header_read_failed");
  EXPECT_FALSE(response.ok);
  EXPECT_EQ(response.debug, "socket_peer_untrusted");
  EXPECT_EQ(response.generation, 131);
  EXPECT_TRUE(response.value.empty());
}

TEST(ZenzPosixServerClientIntegrationTest, LinuxFactoryMissingXdgFailsClosed) {
  ScopedXdgRuntimeDir environment(nullptr);
  ASSERT_TRUE(environment.ok());
  std::unique_ptr<ZenzClient> client = CreateZenzClient();
  ASSERT_NE(client, nullptr);
  EXPECT_FALSE(client->IsAvailable());
  const ZenzLiveResponse response =
      client->Convert(SyntheticRequest(132, "missing xdg"));
  EXPECT_FALSE(response.ok);
  EXPECT_FALSE(response.timeout);
  EXPECT_EQ(response.debug, "invalid_socket_path");
}

TEST(ZenzPosixServerClientIntegrationTest,
     LinuxFactoryMissingIsolatedLauncherFailsClosed) {
  ScopedSyntheticRuntimeRoot root;
  ASSERT_FALSE(root.path().empty());
  ScopedXdgRuntimeDir environment(root.path().c_str());
  ASSERT_TRUE(environment.ok());
  // NEVER call the production factory with an absent socket: on a future
  // installed system it may legitimately launch the real scorer. Use an
  // explicit missing launcher under this test-owned private runtime instead.
  const std::string socket_path = zenz::GetZenzUnixSocketPath();
  ASSERT_FALSE(socket_path.empty());
  std::unique_ptr<ZenzClient> client =
      internal::CreateLinuxZenzClientForTest(
          socket_path, root.path() + "/ZenzRuntime/mozc_zenz_launcher");
  ASSERT_NE(client, nullptr);
  EXPECT_TRUE(client->IsAvailable());
  const ZenzLiveResponse response =
      client->Convert(SyntheticRequest(133, "scorer absent"));
  EXPECT_FALSE(response.ok);
  EXPECT_FALSE(response.timeout);
  EXPECT_EQ(response.debug, "scorer_launch_failed");
  // No socket directory, lock, scorer, model, or installed service touched.
  EXPECT_EQ(::access((root.path() + "/mozkey-zenz").c_str(), F_OK), -1);
}
// Opt-in real-runtime bridge.  Ordinary Bazel tests never start a GGUF model.
// The external harness starts a pinned scorer in a private XDG runtime root,
// waits until it is ready, and reaps the entire process family afterwards.
TEST(ZenzPosixServerClientIntegrationTest, LinuxFactoryRealGgufOptIn) {
  const char* enabled = ::getenv("MOZKEY_Z3_REAL_SCORER_TEST");
  if (enabled == nullptr || std::string(enabled) != "1") {
    GTEST_SKIP() << "Real model probe must be explicitly enabled";
  }

  const std::string socket_path = zenz::GetZenzUnixSocketPath();
  ASSERT_FALSE(socket_path.empty());
  ASSERT_EQ(::access(socket_path.c_str(), F_OK), 0);
  std::unique_ptr<ZenzClient> client = CreateZenzClient();
  ASSERT_NE(client, nullptr);
  ASSERT_TRUE(client->IsAvailable());

  ZenzLiveRequest request = SyntheticRequest(151, kRealModelPrompt);
  request.key = "きょうはいいてんきです";
  request.timeout_msec = 30000;
  request.max_output_chars = 96;
  const ZenzLiveResponse response = client->Convert(request);
  ASSERT_TRUE(response.ok) << response.debug;
  EXPECT_FALSE(response.timeout);
  EXPECT_EQ(response.generation, 151);
  EXPECT_EQ(response.key, request.key);
  EXPECT_EQ(response.value, "今日はいい天気です");
  std::cout << "FACTORY_REAL_MODEL_OUTPUT=" << response.value << '\n';
}

// Exercise two independent generations in one private test profile. A
// timed-out request must not be retried or credited to later input. The
// observation between generations is outside both conversion deadlines.
TEST(ZenzPosixServerClientIntegrationTest, LinuxFactoryNextInputOptIn) {
  const char* enabled = ::getenv("MOZKEY_NEXT_INPUT_REAL_TEST");
  if (enabled == nullptr || std::string(enabled) != "1") {
    GTEST_SKIP() << "Requires an isolated packaged runtime";
  }
  const auto socket_path = zenz::GetZenzUnixSocketPath();
  ASSERT_FALSE(socket_path.empty());
  ASSERT_NE(::access(socket_path.c_str(), F_OK), 0);
  auto client = CreateZenzClient();
  ASSERT_NE(client, nullptr);
  using Clock = std::chrono::steady_clock;
  auto first = SyntheticRequest(301, "\uEE00アメ\uEE01");
  first.key = "あめ";
  first.timeout_msec = 180;
  const auto start = Clock::now();
  first.adoption_deadline = start + std::chrono::seconds(3);
  const auto cold = client->Convert(first);
  ASSERT_EQ(cold.generation, 301);
  EXPECT_EQ(cold.key, first.key);
  if (!cold.ok) {
    EXPECT_TRUE(cold.timeout) << cold.debug;
    EXPECT_TRUE(cold.value.empty());
  }
  std::cout << "COLD_OK=" << cold.ok << " TIMEOUT=" << cold.timeout
            << " ELAPSED_MS=" << std::chrono::duration_cast<std::chrono::milliseconds>(
                   Clock::now() - start).count() << std::endl;
  while (::access(socket_path.c_str(), F_OK) != 0 &&
         Clock::now() - start < std::chrono::seconds(90)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  ASSERT_EQ(::access(socket_path.c_str(), F_OK), 0);
  std::cout << "SOCKET_READY_MS="
            << std::chrono::duration_cast<std::chrono::milliseconds>(
                   Clock::now() - start).count() << std::endl;
  auto next = SyntheticRequest(302, "\uEE00エキ\uEE01");
  next.key = "えき";
  next.timeout_msec = 30000;  // Diagnostics only, like LinuxFactoryRealGgufOptIn.
  const auto result = client->Convert(next);
  ASSERT_TRUE(result.ok) << result.debug;
  EXPECT_FALSE(result.timeout);
  EXPECT_EQ(result.generation, 302);
  EXPECT_EQ(result.key, next.key);
  EXPECT_EQ(result.value, "駅");
  std::cout << "NEXT_INPUT=" << result.value << std::endl;
}

// Opt-in-only Stage4f proof: the client is constructed with the same Linux
// factory callback as production, but its executable path is injected under a
// test-owned ZenzRuntime.  Ordinary Bazel runs must SKIP this case.
// No scorer is started by the external controller; the Unix socket must be
// absent at entry, so successful conversion proves the launcher was invoked.
TEST(ZenzPosixServerClientIntegrationTest,
     LinuxFactoryAutolaunchRealGgufOptIn) {
  const char* enabled = ::getenv("MOZKEY_Z3_AUTOLAUNCH_REAL_TEST");
  if (enabled == nullptr || std::string(enabled) != "1") {
    GTEST_SKIP() << "Stage4f real model autolaunch requires explicit opt-in";
  }
  const char* launcher = ::getenv("MOZKEY_Z3_AUTOLAUNCH_TEST_LAUNCHER");
  ASSERT_NE(launcher, nullptr);
  const std::string socket_path = zenz::GetZenzUnixSocketPath();
  ASSERT_FALSE(socket_path.empty());
  ASSERT_EQ(::access(socket_path.c_str(), F_OK), -1)
      << "Cold start requires no pre-existing scorer socket";
  std::unique_ptr<ZenzClient> client =
      internal::CreateLinuxZenzClientForTest(socket_path, launcher);
  ASSERT_NE(client, nullptr);
  ASSERT_TRUE(client->IsAvailable());

  ZenzLiveRequest request = SyntheticRequest(201, kRealModelPrompt);
  request.key = "きょうはいいてんきです";
  request.timeout_msec = 30000;
  request.max_output_chars = 96;
  const ZenzLiveResponse response = client->Convert(request);
  ASSERT_TRUE(response.ok) << response.debug;
  EXPECT_FALSE(response.timeout);
  EXPECT_EQ(response.generation, 201);
  EXPECT_EQ(response.key, request.key);
  EXPECT_EQ(response.value, "今日はいい天気です");
  std::cout << "AUTOLAUNCH_REAL_MODEL_OUTPUT=" << response.value << std::endl;

  // The external test controller inspects the still-live scorer/guard/worker
  // chain before releasing this parent. On SIGKILL, kernel PDEATHSIG must
  // stop the scorer instead. Time-bounded stdin control prevents a hung test.
  pollfd control = {};
  control.fd = STDIN_FILENO;
  control.events = POLLIN;
  ASSERT_EQ(::poll(&control, 1, 30000), 1);
  ASSERT_NE(control.revents & POLLIN, 0);
  char release = '\0';
  ASSERT_EQ(::read(STDIN_FILENO, &release, 1), 1);
  EXPECT_EQ(release, 'R');
  // Client destruction joins the launch-manager thread and reaps its scorer.
}
#endif  // __linux__ && !__ANDROID__

#if defined(__linux__)
// Proves the *production path resolver* selects the same socket for both
// sides, without launching a scorer executable or loading a GGUF model.
TEST(ZenzPosixServerClientIntegrationTest, LinuxXdgEndpointRoundTrip) {
  ScopedSyntheticRuntimeRoot root;
  ASSERT_FALSE(root.path().empty());
  ScopedXdgRuntimeDir environment(root.path().c_str());
  ASSERT_TRUE(environment.ok());

  const std::string socket_path = zenz::GetZenzUnixSocketPath();
  ASSERT_EQ(socket_path, root.path() + "/mozkey-zenz" + kExpectedEndpoint);
  ASSERT_EQ(zenz::GetZenzUnixSocketDirectory(), root.path() + "/mozkey-zenz");

  std::atomic<int> backend_calls{0};
  zenz_scorer::PosixZenzScorerServer server(
      socket_path, [&](const zenz_scorer::PosixZenzRequest& request) {
        ++backend_calls;
        zenz_scorer::PosixZenzResponse response;
        response.status = zenz::kZenzWireStatusOk;
        response.value = "mock:" + request.prompt;
        return response;
      });
  std::string error;
  ASSERT_TRUE(server.Start(&error)) << error;

  bool serve_ok = false;
  std::string serve_error;
  std::thread server_thread([&] {
    serve_ok = server.ServeOne(2000, &serve_error);
  });
  ZenzUnixSocketClient client(zenz::GetZenzUnixSocketPath());
  const ZenzLiveResponse response =
      client.Convert(SyntheticRequest(121, "linux xdg synthetic prompt"));
  server_thread.join();

  EXPECT_TRUE(serve_ok) << serve_error;
  EXPECT_TRUE(client.IsAvailable());
  EXPECT_EQ(backend_calls.load(), 1);
  EXPECT_TRUE(response.ok) << response.debug;
  EXPECT_FALSE(response.timeout);
  EXPECT_EQ(response.generation, 121);
  EXPECT_EQ(response.value, "mock:linux xdg synthetic prompt");
}

TEST(ZenzPosixServerClientIntegrationTest, LinuxDifferentXdgRootsStayIsolated) {
  ScopedSyntheticRuntimeRoot server_root;
  ScopedSyntheticRuntimeRoot client_root;
  ASSERT_FALSE(server_root.path().empty());
  ASSERT_FALSE(client_root.path().empty());
  ASSERT_NE(server_root.path(), client_root.path());

  ScopedXdgRuntimeDir server_environment(server_root.path().c_str());
  ASSERT_TRUE(server_environment.ok());
  const std::string server_path = zenz::GetZenzUnixSocketPath();
  ASSERT_FALSE(server_path.empty());
  std::atomic<int> backend_calls{0};
  zenz_scorer::PosixZenzScorerServer server(
      server_path, [&](const zenz_scorer::PosixZenzRequest&) {
        ++backend_calls;
        return zenz_scorer::PosixZenzResponse{};
      });
  std::string error;
  ASSERT_TRUE(server.Start(&error)) << error;

  {
    ScopedXdgRuntimeDir client_environment(client_root.path().c_str());
    ASSERT_TRUE(client_environment.ok());
    const std::string client_path = zenz::GetZenzUnixSocketPath();
    ASSERT_NE(client_path, server_path);
    ZenzUnixSocketClient client(client_path);
    ZenzLiveRequest request = SyntheticRequest(122, "isolated");
    request.timeout_msec = 250;
    const ZenzLiveResponse response = client.Convert(request);
    EXPECT_FALSE(response.ok);
    EXPECT_FALSE(response.timeout);
    EXPECT_EQ(response.debug, "socket_connect_failed");
    EXPECT_EQ(backend_calls.load(), 0);
  }
  EXPECT_EQ(zenz::GetZenzUnixSocketPath(), server_path);
}

TEST(ZenzPosixServerClientIntegrationTest, LinuxMissingXdgRootFailsClosed) {
  ScopedXdgRuntimeDir environment(nullptr);
  ASSERT_TRUE(environment.ok());
  EXPECT_TRUE(zenz::GetZenzUnixSocketDirectory().empty());
  EXPECT_TRUE(zenz::GetZenzUnixSocketPath().empty());

  ZenzUnixSocketClient client(zenz::GetZenzUnixSocketPath());
  EXPECT_FALSE(client.IsAvailable());
  const ZenzLiveResponse response =
      client.Convert(SyntheticRequest(123, "missing xdg"));
  EXPECT_FALSE(response.ok);
  EXPECT_FALSE(response.timeout);
  EXPECT_EQ(response.debug, "invalid_socket_path");
}
#endif  // __linux__

}  // namespace
}  // namespace session
}  // namespace mozc

// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "session/macos_dictionary_cost_service.h"

#include <libproc.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <string>
#include <string_view>
#include <thread>

#include "ipc/macos_dictionary_cost_socket.h"

namespace {
using namespace std::chrono_literals;
namespace cost = mozc::ipc::dictionary_cost;
using mozc::MacDictionaryCostService;

void Check(bool ok, const char* label) {
  std::printf("%s=%s\n", label, ok ? "PASS" : "FAIL");
  std::fflush(stdout);
  if (!ok) std::exit(1);
}

struct Fixture {
  Fixture() {
    char pattern[] = "/private/tmp/mozkey-cost-service.XXXXXX";
    const char* dir = mkdtemp(pattern);
    Check(dir != nullptr, "PrivateServiceDirectory");
    directory = dir;
    path = directory + "/session.sock";
  }
  ~Fixture() {
    unlink(path.c_str());
    unlink((path + ".lock").c_str());
    rmdir(directory.c_str());
  }
  std::string directory;
  std::string path;
};

int ConnectIncomplete(const std::string& path) {
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  Check(path.size() < sizeof(addr.sun_path), "PrivatePathFits");
  std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
  addr.sun_len = SUN_LEN(&addr);
  const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  Check(fd >= 0 && connect(fd, reinterpret_cast<const sockaddr*>(&addr),
                           addr.sun_len) == 0,
        "IncompleteClientConnected");
  const char byte = 0;
  Check(write(fd, &byte, 1) == 1, "IncompleteHeaderSent");
  return fd;
}
}  // namespace

int main() {
  // A watchdog for this private test executable only.
  alarm(30);
  char image[PROC_PIDPATHINFO_MAXSIZE] = {};
  Check(proc_pidpath(getpid(), image, sizeof(image)) > 0, "SelfImageKnown");
  const cost::Peer peer{image, getpid()};
  Fixture fixture;
  {
    // A disabled auxiliary endpoint must not alter ordinary command handling.
    MacDictionaryCostService disabled;
    Check(!disabled.Start(fixture.path + "/invalid", peer,
                          [](std::string_view, std::string*) { return true; }),
          "InvalidEndpointNonfatal");
    Check(disabled.RunOrdinary([] { return true; }),
          "OrdinaryAvailableWithoutListener");
  }
  {
    MacDictionaryCostService service;
    std::atomic<int> lookups{0};
    std::atomic<bool> ordinary_active{false};
    std::promise<void> lookup_entered;
    std::promise<void> release_lookup;
    auto lookup_release = release_lookup.get_future();
    auto entered = lookup_entered.get_future();
    Check(service.Start(fixture.path, peer,
        [&](std::string_view request, std::string* reply) {
          if (ordinary_active.load()) return false;
          ++lookups;
          if (request == "hold") {
            lookup_entered.set_value();
            lookup_release.wait();
          }
          *reply = std::string(request);
          return true;
        }), "ServiceStarted");
    Check(!service.Start(fixture.path, peer,
                         [](std::string_view, std::string*) { return true; }),
          "DuplicateStartRejected");
    std::string reply;
    Check(cost::Exchange(fixture.path, peer, "first", 3s, &reply) ==
              cost::Status::kOk && reply == "first" && lookups == 1,
          "PrivateServiceRoundTrip");

    // A partial header must not hold the shared engine-dispatch mutex.
    const int incomplete = ConnectIncomplete(fixture.path);
    auto ordinary = std::async(std::launch::async, [&] {
      return service.RunOrdinary([] { return true; });
    });
    Check(ordinary.wait_for(1s) == std::future_status::ready && ordinary.get(),
          "IncompleteRequestDoesNotBlockOrdinary");
    close(incomplete);

    // While an ordinary command owns the dispatcher, reject a cost lookup
    // immediately instead of queueing it behind arbitrary conversion work.
    std::promise<void> ordinary_entered;
    auto ordinary_ready = ordinary_entered.get_future();
    std::promise<void> ordinary_release;
    auto release = ordinary_release.get_future();
    std::thread normal([&] {
      service.RunOrdinary([&] {
        ordinary_active.store(true);
        ordinary_entered.set_value();
        release.wait();
        ordinary_active.store(false);
        return true;
      });
    });
    Check(ordinary_ready.wait_for(2s) == std::future_status::ready,
          "OrdinaryOwnsDispatcher");
    const auto busy = cost::Exchange(fixture.path, peer, "busy", 3s, &reply);
    Check(busy != cost::Status::kOk && reply.empty() && lookups == 1,
          "BusyOrdinaryRejectsLookupWithoutHandler");
    ordinary_release.set_value();
    normal.join();
    Check(cost::Exchange(fixture.path, peer, "after-busy", 3s, &reply) ==
              cost::Status::kOk && reply == "after-busy" && lookups == 2,
          "RecoverAfterBusy");

    // Conversely, an already-running lookup and an ordinary command must
    // not access the shared handler concurrently.
    auto client = std::async(std::launch::async, [&] {
      std::string response;
      return cost::Exchange(fixture.path, peer, "hold", 3s, &response) ==
                 cost::Status::kOk && response == "hold";
    });
    Check(entered.wait_for(2s) == std::future_status::ready,
          "LookupOwnsDispatcher");
    std::promise<void> ordinary_attempted;
    auto attempted = ordinary_attempted.get_future();
    auto waiting = std::async(std::launch::async, [&] {
      ordinary_attempted.set_value();
      return service.RunOrdinary([] { return true; });
    });
    Check(attempted.wait_for(2s) == std::future_status::ready &&
              waiting.wait_for(100ms) == std::future_status::timeout,
          "OrdinarySerializedWithActiveLookup");
    release_lookup.set_value();
    Check(client.get() && waiting.get() && lookups == 3,
          "BothDispatchersResume");

    // The ordinary dispatcher remains authoritative for shutdown.
    Check(!service.RunOrdinary([] { return false; }), "OrdinaryShutdown");
    Check(cost::Exchange(fixture.path, peer, "after-shutdown", 3s, &reply) !=
              cost::Status::kOk && reply.empty() && lookups == 3,
          "NoLookupAfterOrdinaryShutdown");
    service.Stop();
    service.Stop();
    Check(access(fixture.path.c_str(), F_OK) != 0 &&
              cost::Exchange(fixture.path, peer, "stopped", 1s, &reply) ==
                  cost::Status::kUnavailable,
          "StopJoinsAndRemovesEndpoint");
    Check(!service.Start(fixture.path, peer,
                         [](std::string_view, std::string*) { return true; }),
          "StoppedServiceCannotRestart");
  }
  {
    // The destructor must join even if a peer leaves a request incomplete.
    int incomplete = -1;
    std::atomic<int> calls{0};
    const auto begin = std::chrono::steady_clock::now();
    {
      MacDictionaryCostService service;
      Check(service.Start(fixture.path, peer,
          [&](std::string_view, std::string*) { ++calls; return false; }),
          "SecondLifetimeStarted");
      incomplete = ConnectIncomplete(fixture.path);
      std::this_thread::sleep_for(100ms);
    }
    close(incomplete);
    Check(calls == 0 && access(fixture.path.c_str(), F_OK) != 0 &&
              std::chrono::steady_clock::now() - begin < 5s,
          "DestructorJoinsIncompleteClient");
  }
  std::puts("MACOS_DICTIONARY_COST_SERVICE_TEST=PASS");
  return 0;
}

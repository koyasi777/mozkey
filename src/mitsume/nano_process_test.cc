// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/nano_process.h"

#include <fcntl.h>
#include <limits.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

#ifdef __linux__
#include "mitsume/linux_runtime.h"
#else
#include "mitsume/mac_runtime.h"
#endif

namespace {
using mozc::mitsume::Model;
using mozc::mitsume::Query;
using mozc::mitsume::internal::NanoProcess;
using Clock = std::chrono::steady_clock;

const Query kPhoto{"しゃしんをとる", "", {"写真を撮る", "写真を取る"}};
const Query kMeal{"はし", "食事の", {"橋", "箸"}};

bool ScoreTwice(NanoProcess& process, Model model = Model::kNano) {
  for (auto query : {kPhoto, kMeal}) {
    query.model = model;
    auto evidence = process.Convert(query);
    if (!evidence || !evidence->Matches(query.reading, query.surfaces))
      return false;
  }
  return true;
}

// Re-exec this test binary as a synthetic child. Do not depend on an
// installed IME, a model or a writable directory in the Bazel test.
int Child(std::string_view mode) {
  if (mode == "loading") {
    ::sleep(10);
    return 1;
  }
  if (mode == "bad") {
    std::cout << "{}" << std::endl;
    return 0;
  }
  if (::fcntl(100, F_GETFD) >= 0 || std::getenv("MOZKEY_TEST_SECRET")) return 1;
#ifdef __linux__
  char cwd[PATH_MAX];
  if (!::getcwd(cwd, sizeof(cwd)) || std::string_view(cwd) != "/") return 1;
#endif
  std::cout << R"({"version":2,"event":"ready",)" << std::flush;
  std::cout << R"("model":"mitsume-v1-nano","backend":"test"})" << std::endl;
  if (mode == "exit") return 0;
  std::string request;
  if (!std::getline(std::cin, request)) return 1;
  if (mode == "stall") {
    ::sleep(10);
    return 1;
  }
  if (mode == "huge") {
    std::cout << std::string(8193, 'x') << std::endl;
    return 1;
  }
  // The parent keeps its sequence across restarts. A cancelled
  // conversion consumed one ID, a cancelled startup consumed none.
  const int id = mode == "stale" ? 7 : mode == "restart" ? 2 : 1;
  std::cout << R"({"version":2,"id":)" << id
            << R"(,"surfaces":["写真を撮る","写真を取る"],"scores":[1,0]})"
            << std::endl;
  if (!std::getline(std::cin, request)) return 1;
  std::cout << R"({"version":2,"id":)" << (id + 1)
            << R"(,"surfaces":["橋","箸"],"scores":[0,1]})"
            << std::endl;
  return 0;
}
}  // namespace

int main(int argc, char** argv) {
#ifdef __linux__
  if (argc == 2 && std::string_view(argv[1]) == "--discover-installed") {
    return mozc::mitsume::InstalledLinuxRuntime().worker.empty() ? 1 : 0;
  }
  // Validate trust policy and files independently of worker launch latency,
  // e.g. in a package audit VM with CPU emulation.
  if (argc == 2 && std::string_view(argv[1]) == "--verify-installed") {
    const auto runtime = mozc::mitsume::InstalledLinuxRuntime();
    if (runtime.worker.empty() ||
        !mozc::mitsume::VerifyLinuxModel(runtime.model_directory, false))
      return 1;
    std::cout << "INSTALLED_MITSUME_VERIFY=PASS" << std::endl;
    return 0;
  }
#endif
  if (argc >= 2 && std::string_view(argv[1]) == "--installed") {
    if (argc != 2 && (argc != 3 || std::string_view(argv[2]) != "--medium"))
      return 1;
    const Model model = argc == 3 ? Model::kMedium : Model::kNano;
#ifdef __linux__
    const auto runtime =
        mozc::mitsume::InstalledLinuxRuntime(model == Model::kMedium);
    if (runtime.worker.empty() ||
        !mozc::mitsume::VerifyLinuxModel(runtime.model_directory, model == Model::kMedium))
      return 1;
#else
    const auto runtime =
        mozc::mitsume::InstalledMacRuntime(model == Model::kMedium);
#endif
    NanoProcess process;
    if (runtime.worker.empty() ||
        !process.Start(runtime.worker, runtime.model_directory, model) ||
        !ScoreTwice(process, model))
      return 1;
    std::cout << "INSTALLED_MITSUME_IPC=PASS" << std::endl;
    return 0;
  }
  if (argc == 2) return Child(argv[1]);
  if (argc == 3 || (argc == 4 && std::string_view(argv[3]) == "--medium")) {
    const Model model = argc == 4 ? Model::kMedium : Model::kNano;
    // Local package audit only. Never linked into the production converter.
    NanoProcess process;
#ifdef __linux__
    if (!mozc::mitsume::VerifyLinuxModel(argv[2], model == Model::kMedium))
      return 1;
#else
    if (!mozc::mitsume::MacNanoEnabled()) return 1;
#endif
    if (!process.Start(argv[1], argv[2], model) || !ScoreTwice(process, model))
      return 1;
    std::cout << "PACKAGED_MITSUME_IPC=PASS" << std::endl;
    return 0;
  }
  char path[PATH_MAX];
  if (argc != 1 || !::realpath(argv[0], path) ||
      ::setenv("MOZKEY_TEST_SECRET", "dummy", 1) ||
      ::dup2(STDOUT_FILENO, 100) != 100)
    return 1;
  for (std::string_view mode :
       {"bad", "stale", "huge", "exit", "stall", "ok"}) {
    std::cout << "Testing " << mode << std::endl;
    NanoProcess process;
    if (!process.Start(path, std::string(mode))) {
      if (mode == "bad") continue;
      return 1;
    }
    if (mode == "bad") return 1;
    if (mode == "ok") {
      if (!ScoreTwice(process)) return 1;
    } else {
      const auto start = Clock::now();
      if (mode == "exit") ::usleep(50000);
      if (process.Convert(kPhoto) ||
          Clock::now() - start >= std::chrono::seconds(4))
        return 1;
    }
    process.Stop();
    if (process.Running()) return 1;
  }
  for (const bool startup : {true, false}) {
    std::cout << "Testing " << (startup ? "cancel_start" : "cancel_convert")
              << std::endl;
    NanoProcess child;
    if (!startup && !child.Start(path, "stall")) return 1;
    const auto begin = Clock::now();
    bool observed = false;
    const auto revoke = [&] {
      observed = Clock::now() - begin >= std::chrono::milliseconds(40);
      return observed;
    };
    if (startup ? child.Start(path, "loading", Model::kNano, revoke)
                : child.Convert(kPhoto, {}, revoke) != nullptr)
      return 1;
    if (!observed || Clock::now() - begin >= std::chrono::milliseconds(900))
      return 1;
    child.Stop();
    if (child.Running() || !child.Start(path, startup ? "ok" : "restart") ||
        !ScoreTwice(child))
      return 1;
  }
  ::close(100);
#ifdef __linux__
  ::close(STDIN_FILENO);
  NanoProcess process;
  if (!process.Start(path, "ok") || !ScoreTwice(process)) return 1;
#endif
  return 0;
}

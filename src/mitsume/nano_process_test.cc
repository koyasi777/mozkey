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

#include "mitsume/mac_runtime.h"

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
  if (mode == "bad") {
    std::cout << "{}" << std::endl;
    return 0;
  }
  if (::fcntl(100, F_GETFD) >= 0 || std::getenv("MOZKEY_TEST_SECRET")) return 1;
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
  const int id = mode == "stale" ? 7 : 1;
  std::cout << R"({"version":2,"id":)" << id
            << R"(,"surfaces":["写真を撮る","写真を取る"],"scores":[1,0]})"
            << std::endl;
  if (!std::getline(std::cin, request)) return 1;
  std::cout << R"({"version":2,"id":2,"surfaces":["橋","箸"],"scores":[0,1]})"
            << std::endl;
  return 0;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::string_view(argv[1]) == "--installed") {
    if (argc != 2 && (argc != 3 || std::string_view(argv[2]) != "--medium"))
      return 1;
    const Model model = argc == 3 ? Model::kMedium : Model::kNano;
    const auto runtime =
        mozc::mitsume::InstalledMacRuntime(model == Model::kMedium);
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
    if (!mozc::mitsume::MacNanoEnabled() ||
        !process.Start(argv[1], argv[2], model) || !ScoreTwice(process, model))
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
  ::close(100);
  return 0;
}

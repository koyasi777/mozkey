// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/nano_mac.h"

#include <libproc.h>
#include <unistd.h>

#include <memory>
#include <string>

#include "base/system_util.h"
#include "mitsume/mac_runtime.h"
#include "mitsume/nano_process.h"

namespace mozc::mitsume {
namespace {

class NanoBackend final : public Backend {
 public:
  bool Start() override {
    if (process_.Running()) return true;
    // GetServerPath() on macOS is the nested .app, not its executable.
    char image[PROC_PIDPATHINFO_MAXSIZE];
    if (::geteuid() == 0 || ::getuid() != ::geteuid() ||
        ::getgid() != ::getegid() ||
        ::proc_pidpath(::getpid(), image, sizeof(image)) <= 0 ||
        SystemUtil::GetServerPath() + "/Contents/MacOS/MozcConverter" != image) {
      return false;
    }
    const MacRuntime runtime = InstalledMacRuntime();
    return !runtime.worker.empty() &&
           process_.Start(runtime.worker, runtime.model_directory);
  }

  std::shared_ptr<const Evidence> Convert(const Query& query) override {
    return process_.Convert(query);
  }

  void Stop() override { process_.Stop(); }

 private:
  internal::NanoProcess process_;
};

}  // namespace

std::shared_ptr<Worker> MakeNanoWorker() {
  if (!MacNanoEnabled()) return nullptr;
  return MakeWorker(std::make_unique<NanoBackend>());
}

}  // namespace mozc::mitsume

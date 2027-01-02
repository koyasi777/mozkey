// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/nano_linux.h"

#include <limits.h>
#include <unistd.h>

#include <chrono>
#include <functional>
#include <memory>
#include <string_view>

#include "base/system_util.h"
#include "mitsume/linux_runtime.h"
#include "mitsume/nano_process.h"

namespace mozc::mitsume {
namespace {

// SessionHandler is also linked into tools and tests. Only the installed
// server may create the local worker, even if those binaries share a config.
bool IsServer() {
  char image[PATH_MAX];
  const ssize_t n = ::readlink("/proc/self/exe", image, sizeof(image));
  return n > 0 && n < static_cast<ssize_t>(sizeof(image)) &&
         std::string_view(image, n) == SystemUtil::GetServerPath();
}

class LinuxBackend final : public Backend {
 public:
  bool IsModelAvailable(Model model) const override {
    return !InstalledLinuxRuntime(model == Model::kMedium).worker.empty();
  }

  bool Start(Model model) override { return StartWithCancel(model, {}); }

  bool StartWithCancel(Model model,
                       const std::function<bool()>& cancelled) override {
    if (process_.Running()) return true;
    const bool medium = model == Model::kMedium;
    const auto runtime = InstalledLinuxRuntime(medium);
    return !runtime.worker.empty() && IsServer() &&
           VerifyLinuxModel(runtime.model_directory, medium, cancelled) &&
           !(cancelled && cancelled()) &&
           process_.Start(runtime.worker, runtime.model_directory, model,
                          cancelled);
  }

  std::shared_ptr<const Evidence> Convert(
      const Query& query, const PublishForward& publish) override {
    return ConvertWithCancel(query, publish, {});
  }

  std::shared_ptr<const Evidence> ConvertWithCancel(
      const Query& query, const PublishForward& publish,
      const std::function<bool()>& cancelled) override {
    return process_.Convert(query, publish, cancelled);
  }

  void Stop() override { process_.Stop(); }

 private:
  internal::NanoProcess process_;
};

}  // namespace

std::shared_ptr<Worker> MakeMitsumeWorker() {
  // Keep the dispatcher dormant even if neither optional model is currently
  // installed. A later config publication can then discover either model.
  if (!LinuxRuntimeSupported() || !IsServer()) return nullptr;
  // Keep bursts of typing warm. Release the weights and prefix cache when
  // none of the sessions sharing this process is requesting inference.
  return MakeWorker(std::make_unique<LinuxBackend>(), std::chrono::minutes(2));
}

}  // namespace mozc::mitsume

#include "zenz_scorer/posix_runtime.h"

#if defined(_WIN32)
#error "posix_runtime.cc must not be built on Windows"
#endif

#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "zenz/zenz_wire_protocol.h"
#include "zenz_scorer/llama_backend.h"
#include "zenz_scorer/nagamochi_runtime.h"
#include "zenz_scorer/posix_server.h"

#if defined(__linux__) && !defined(__ANDROID__)
#include "zenz_scorer/linux_inference_binary.h"
#include "zenz_scorer/linux_inference_threads.h"
#endif

namespace mozc {
namespace zenz_scorer {
namespace {

constexpr int kMinimumNPredict = 4;
constexpr int kMaximumNPredict = 256;

std::string JoinPath(std::string_view directory, std::string_view name) {
  if (directory.empty()) {
    return std::string(name);
  }
  if (directory.back() == '/') {
    return std::string(directory) + std::string(name);
  }
  return std::string(directory) + "/" + std::string(name);
}

PosixZenzResponse ChildUnavailableResponse() {
  PosixZenzResponse response;
  response.status = ::mozc::zenz::kZenzWireStatusError;
  response.debug = "llama_server_not_running";
  return response;
}

}  // namespace

PosixScorerRuntimeOptions BundledPosixRuntimeOptions(
    std::string_view executable_directory, std::string_view socket_path) {
  PosixScorerRuntimeOptions options;
  options.socket_path = std::string(socket_path);
  auto& server = options.llama_server;
  server.executable_path = JoinPath(executable_directory, "llama-server");
  server.guard_executable_path =
      JoinPath(executable_directory, "mozc_zenz_guard");

  const std::string models = JoinPath(executable_directory, "models");
  static_assert(zenz::kZenzWireVersion == 1 || zenz::kZenzWireVersion == 2);
  if constexpr (zenz::kZenzWireVersion == 2) {
    server.model_path = JoinPath(models, kNagamochiModel);
    server.context_size = kNagamochiContextSize;
    server.additional_args = {"--parallel", "1", "--ctx-checkpoints", "2"};
#if defined(__linux__) && !defined(__ANDROID__)
    server.executable_path = SelectLinuxInferenceBinary(
        server.executable_path, SupportsLinuxAvx2Worker());
    // The pinned Linux server would run a dummy decode, clear its state,
    // then decode again for WaitUntilReady(). Keep the authenticated
    // completion as the single warm-up before exposing the scorer socket.
    server.additional_args.push_back("--no-warmup");
#endif
  } else {
    server.model_path = JoinPath(models, "zenz-v3.2-small-Q5_K_M.gguf");
    server.context_size = 256;
  }
#if defined(__linux__) && !defined(__ANDROID__)
  server.threads = GetLinuxInferenceThreads(server.threads);
#endif
  // Disable the global RAM cache independently from per-request settings.
  server.disable_global_prompt_cache = true;
  return options;
}

PosixScorerRuntime::PosixScorerRuntime(PosixScorerRuntimeOptions options)
    : options_(std::move(options)), llama_process_(options_.llama_server) {}

PosixScorerRuntime::~PosixScorerRuntime() { Stop(); }

bool PosixScorerRuntime::Start(std::string* error) {
  if (error == nullptr) {
    return false;
  }
  error->clear();

  if (server_ != nullptr || llama_process_.running()) {
    *error = "already_started";
    return false;
  }
  if (options_.n_predict < kMinimumNPredict ||
      options_.n_predict > kMaximumNPredict) {
    *error = "invalid_n_predict";
    return false;
  }

  if (!llama_process_.Start(error)) {
    return false;
  }

  LlamaBackendOptions backend_options;
  backend_options.port = llama_process_.port();
  backend_options.api_key = llama_process_.api_key();
  backend_options.n_predict = options_.n_predict;
  PosixZenzBackend http_backend =
      CreateLlamaHttpBackend(std::move(backend_options));

  server_ = std::make_unique<PosixZenzScorerServer>(
      options_.socket_path,
      [this, http_backend = std::move(http_backend)](
          const PosixZenzRequest& request) mutable -> PosixZenzResponse {
        if (!llama_process_.running()) {
          return ChildUnavailableResponse();
        }
        return http_backend(request);
      });

  if (!server_->Start(error)) {
    server_.reset();
    llama_process_.Stop();
    return false;
  }
  return true;
}

bool PosixScorerRuntime::ServeOne(int timeout_msec, std::string* error) {
  if (error == nullptr) {
    return false;
  }
  error->clear();

  if (server_ == nullptr) {
    *error = "not_started";
    return false;
  }
  if (!llama_process_.running()) {
    *error = "llama_server_exited";
    return false;
  }
  return server_->ServeOne(timeout_msec, error);
}

void PosixScorerRuntime::Stop() {
  // Remove the public-facing socket before stopping the child so no new
  // requests can enter while the localhost backend is shutting down.
  server_.reset();
  llama_process_.Stop();
}

bool PosixScorerRuntime::running() {
  return server_ != nullptr && llama_process_.running();
}

}  // namespace zenz_scorer
}  // namespace mozc

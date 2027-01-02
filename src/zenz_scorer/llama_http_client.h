#ifndef MOZC_ZENZ_SCORER_LLAMA_HTTP_CLIENT_H_
#define MOZC_ZENZ_SCORER_LLAMA_HTTP_CLIENT_H_

#include <chrono>
#include <cstdint>
#include <string>

namespace mozc {
namespace zenz_scorer {

enum class LlamaHttpCompletionStatus {
  kOk,
  kError,
  kTimeout,
};

struct NagamochiSlot;

struct LlamaHttpCompletionRequest {
  int port = 0;
  std::string api_key;
  int n_predict = 64;
  uint32_t timeout_msec = 0;
  uint32_t max_output_chars = 0;
  std::string prompt;
  // Optional peer socket watched for closure; owned by the scorer caller.
  // The file descriptor is not closed by the HTTP client.
  int cancellation_fd = -1;
  NagamochiSlot* slot = nullptr;
  uint64_t history_scope = 0;
  bool prepare_history = false;
  // Local only. The incoming request and inference share this monotonic
  // deadline. Standalone callers still have their usual relative timeout.
  std::chrono::steady_clock::time_point deadline =
      std::chrono::steady_clock::time_point::max();
};

struct LlamaHttpCompletionResponse {
  LlamaHttpCompletionStatus status = LlamaHttpCompletionStatus::kError;
  std::string value;
  std::string debug;
};

// Sends one non-streaming completion request to a llama-server listening on
// 127.0.0.1.  The timeout is an absolute budget shared by connect, write, and
// read operations.
LlamaHttpCompletionResponse PostLlamaHttpCompletion(
    const LlamaHttpCompletionRequest& request);

}  // namespace zenz_scorer
}  // namespace mozc

#endif  // MOZC_ZENZ_SCORER_LLAMA_HTTP_CLIENT_H_

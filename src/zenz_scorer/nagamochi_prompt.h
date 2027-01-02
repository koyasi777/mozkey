// Copyright 2026. Licensed under the same terms as Mozc.
#ifndef MOZC_ZENZ_SCORER_NAGAMOCHI_PROMPT_H_
#define MOZC_ZENZ_SCORER_NAGAMOCHI_PROMPT_H_

#include <cstddef>
#include <string>
#include <string_view>

#include "zenz/nagamochi.h"
#include "zenz/zenz_wire_protocol.h"
#include "zenz_scorer/completion_response.h"

namespace mozc::zenz_scorer {

// A flat array of strings interleaved with integer EOS tokens is ONE
// llama.cpp completion. A string-only array would be interpreted as a batch.
template <typename Escape>
std::string NagamochiPromptJson(std::string_view payload, Escape escape,
                                bool prepare = false) {
  if (payload.empty() || payload.size() > nagamochi::kMaxInputBytes) return {};
  if (prepare != (payload.back() == nagamochi::kBoundary)) return {};
  size_t count = 0;
  size_t bytes = 0;
  std::string json;
  while (true) {
    const size_t split = payload.find(nagamochi::kBoundary);
    const auto text = payload.substr(0, split);
    if (text.empty()) return {};
    if (split != std::string_view::npos) {
      if (split >= nagamochi::kMaxRecordBytes ||
          ++count > nagamochi::kMaxRecords ||
          (bytes += split + 1) > nagamochi::kMaxHistoryBytes) return {};
      if (count == 1) json += '[';
    }
    json += '"';
    json += escape(text);
    json += '"';
    if (split == std::string_view::npos) {
      if (count != 0) json += ']';
      return json;
    }
    json += ',' + std::to_string(nagamochi::kEos);
    if (prepare && split + 1 == payload.size()) return json + ']';
    json += ',';
    payload.remove_prefix(split + 1);
  }
}

// Owned by the serial scorer serving one child. Never retain text, tokens
// or inference state here. llama.cpp verifies the actual common token prefix.
struct NagamochiSlot {
  uint64_t scope = 0;
  size_t bytes = 0;
  int tokens = 0;
  int port = 0;
};

class NagamochiRequest {
 public:
  NagamochiRequest(NagamochiSlot* slot, int port, uint64_t scope,
                   std::string_view prompt, bool prepare)
      : slot_(slot), prepare_(prepare) {
    const size_t end = prompt.rfind(nagamochi::kBoundary);
    if (!slot_) return;
    const NagamochiSlot old = *slot_;
    *slot_ = {};  // Errors, cancellation and unscoped requests fail cold.
    if (!scope || end == prompt.npos || end >= nagamochi::kMaxHistoryBytes)
      return;
    current_ = {scope, end + 1, 0, port};
    if (old.scope == scope && old.port == port && old.bytes <= end + 1) {
      previous_ = old;
    }
  }

  bool reuse() const { return previous_.tokens > 0; }
  bool prepare() const { return prepare_; }

  // A preparation may contain an unwanted sampled token with stop_type=limit.
  // The caller must discard its content and never publish a user result.
  const char* Prepared(std::string_view json) const {
    if (!current_.scope || !prepare_) return nullptr;
    const auto response = ParseCompletion(json, /*prepare=*/true);
    if (!response) return nullptr;
    const int n = response->tokens_evaluated;
    const int evaluated = response->prompt_n;
    const int cached = response->cache_n;
    if (n <= 0 || n > static_cast<int>(current_.bytes) || cached < 0 ||
        cached > n || evaluated != n - cached)
      return nullptr;
    *slot_ = current_;
    slot_->tokens = n;
    return reuse() && cached >= previous_.tokens &&
                   current_.bytes > previous_.bytes
               ? "prepared_delta"
               : "prepared";
  }

  const char* Completed(const CompletionResponse& response) const {
    if (!current_.scope || prepare_) return "ok";
    // A shorter hit or a miss is safe: the complete prompt was supplied.
    // Re-establish a checkpoint only after publishing the normal response.
    if (reuse() && response.cache_n >= previous_.tokens) {
      *slot_ = previous_;
      if (previous_.bytes == current_.bytes) return "ok_reuse";
    }
    return zenz::kPrepareAfterResult;
  }

 private:
  NagamochiSlot* slot_;
  bool prepare_;
  NagamochiSlot previous_;
  NagamochiSlot current_;
};

}  // namespace mozc::zenz_scorer
#endif  // MOZC_ZENZ_SCORER_NAGAMOCHI_PROMPT_H_

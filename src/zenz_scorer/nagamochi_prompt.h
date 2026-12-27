// Copyright 2026. Licensed under the same terms as Mozc.
#ifndef MOZC_ZENZ_SCORER_NAGAMOCHI_PROMPT_H_
#define MOZC_ZENZ_SCORER_NAGAMOCHI_PROMPT_H_

#include <charconv>
#include <cstddef>
#include <string>
#include <string_view>

#include "zenz/nagamochi.h"
#include "zenz/zenz_wire_protocol.h"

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

// llama.cpp can stop at n_predict with nonempty content and truncated=false.
// Inspect only top-level completion metadata, skipping quoted text and nested
// generation settings. Older responses may omit these fields.
inline bool NagamochiCompletionIsComplete(std::string_view json,
                                          bool prepare = false) {
  bool saw_truncated = false;
  constexpr std::string_view space = " \r\n\t";
  const size_t first = json.find_first_not_of(space);
  if (first == json.npos || json[first] != '{') return false;
  size_t depth = 1;
  for (size_t i = first + 1; i < json.size(); ++i) {
    if (json[i] == '{' || json[i] == '[') {
      ++depth;
    } else if (json[i] == '}' || json[i] == ']') {
      if (--depth == 0) {
        return (!prepare || saw_truncated) && json[i] == '}' &&
               json.find_first_not_of(space, i + 1) == json.npos;
      }
    } else if (json[i] == '"') {
      const size_t start = ++i;
      for (; i < json.size() && json[i] != '"'; ++i) {
        if (json[i] == '\\') ++i;
      }
      if (i >= json.size()) return false;
      if (depth != 1) continue;
      const auto key = json.substr(start, i - start);
      const size_t colon = json.find_first_not_of(space, i + 1);
      if (colon == json.npos || json[colon] != ':') continue;
      // The pinned server uses plain ASCII metadata names.
      if (key.find('\\') != key.npos) return false;
      if (key != "truncated" && key != "stopped_limit" && key != "stop_type") {
        continue;
      }
      const size_t pos = json.find_first_not_of(space, colon + 1);
      if (pos == json.npos) return false;
      const size_t end = json.find_first_of(",} \r\n\t", pos);
      const auto value = json.substr(pos, end - pos);
      if (key == "truncated") saw_truncated = true;
      if (prepare && key != "truncated") continue;
      if (key == "stop_type") {
        if (value != "\"eos\"" && value != "\"word\"") return false;
      } else if (value != "false") {
        return false;
      }
    }
  }
  return false;
}

// Metadata from the pinned non-streaming server. A missing counter disables
// this optimization; it must not invalidate a normal completion.
inline int NagamochiCounter(std::string_view body, std::string_view field) {
  constexpr std::string_view space = " \r\n\t";
  const size_t key = body.rfind(field);
  if (key == body.npos) return -1;
  const size_t colon = body.find_first_not_of(space, key + field.size());
  if (colon == body.npos || body[colon] != ':') return -1;
  const size_t i = body.find_first_not_of(space, colon + 1);
  if (i == body.npos) return -1;
  int value = 0;
  const auto result =
      std::from_chars(body.data() + i, body.data() + body.size(), value);
  if (result.ec != std::errc{} || result.ptr == body.data() + body.size() ||
      std::string_view(",} \r\n\t").find(*result.ptr) == body.npos)
    return -1;
  return value;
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
    if (!current_.scope || !prepare_ ||
        !NagamochiCompletionIsComplete(json, /*prepare=*/true))
      return nullptr;
    const int n = NagamochiCounter(json, "\"tokens_evaluated\"");
    const int evaluated = NagamochiCounter(json, "\"prompt_n\"");
    const int cached = NagamochiCounter(json, "\"cache_n\"");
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

  const char* Completed(std::string_view json) const {
    if (!current_.scope || prepare_) return "ok";
    // A shorter hit or a miss is safe: the complete prompt was supplied.
    // Re-establish a checkpoint only after publishing the normal response.
    if (reuse() && NagamochiCounter(json, "\"cache_n\"") >= previous_.tokens) {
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

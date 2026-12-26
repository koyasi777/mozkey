// Copyright 2026. Licensed under the same terms as Mozc.
#ifndef MOZC_ZENZ_SCORER_NAGAMOCHI_PROMPT_H_
#define MOZC_ZENZ_SCORER_NAGAMOCHI_PROMPT_H_

#include <cstddef>
#include <string>
#include <string_view>

#include "zenz/nagamochi.h"

namespace mozc::zenz_scorer {

// A flat array of strings interleaved with integer EOS tokens is ONE
// llama.cpp completion. A string-only array would be interpreted as a batch.
template <typename Escape>
std::string NagamochiPromptJson(std::string_view payload, Escape escape) {
  if (payload.empty() || payload.size() > nagamochi::kMaxInputBytes) return {};
  size_t count = 0;
  size_t bytes = 0;
  std::string json;
  while (true) {
    const size_t split = payload.find(nagamochi::kBoundary);
    const auto text = payload.substr(0, split);
    if (text.empty()) return {};
    if (split != std::string_view::npos) {
      if (++count > nagamochi::kMaxRecords ||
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
    json += ',' + std::to_string(nagamochi::kEos) + ',';
    payload.remove_prefix(split + 1);
  }
}

// llama.cpp can stop at n_predict with nonempty content and truncated=false.
// Inspect only top-level completion metadata, skipping quoted text and nested
// generation settings. Older responses may omit these fields.
inline bool NagamochiCompletionIsComplete(std::string_view json) {
  constexpr std::string_view space = " \r\n\t";
  const size_t first = json.find_first_not_of(space);
  if (first == json.npos || json[first] != '{') return false;
  size_t depth = 1;
  for (size_t i = first + 1; i < json.size(); ++i) {
    if (json[i] == '{' || json[i] == '[') {
      ++depth;
    } else if (json[i] == '}' || json[i] == ']') {
      if (--depth == 0) {
        return json[i] == '}' &&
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
      if (key == "stop_type") {
        if (value != "\"eos\"" && value != "\"word\"") return false;
      } else if (value != "false") {
        return false;
      }
    }
  }
  return false;
}

}  // namespace mozc::zenz_scorer
#endif  // MOZC_ZENZ_SCORER_NAGAMOCHI_PROMPT_H_

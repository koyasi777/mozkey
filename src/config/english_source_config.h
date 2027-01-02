// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_CONFIG_ENGLISH_SOURCE_CONFIG_H_
#define MOZC_CONFIG_ENGLISH_SOURCE_CONFIG_H_

#include <algorithm>
#include <set>
#include <string_view>

#include "protocol/config.pb.h"

namespace mozc::config {

inline constexpr int kMaxEnglishSources = 8;
inline constexpr int kMaxEnglishSuppressions = 4096;

// Only structural checks here. A missing or inaccessible link must remain
// editable. Platform path and handle checks run on every actual file read.
inline bool ValidEnglishSources(const Config& cfg) {
  if (cfg.english_dictionary_sources_size() > kMaxEnglishSources ||
      cfg.suppressed_english_inputs_size() > kMaxEnglishSuppressions) {
    return false;
  }
  std::set<std::string_view> seen;
  for (const auto& source : cfg.english_dictionary_sources()) {
    const auto& path = source.path();
    if (path.empty() || path.size() > 4096 ||
        std::any_of(path.begin(), path.end(),
                    [](unsigned char c) { return c < 0x20 || c == 0x7f; }) ||
        !seen.insert(path).second) {
      return false;
    }
  }
  seen.clear();
  for (const auto& key : cfg.suppressed_english_inputs()) {
    if (key.size() < 2 || key.size() > 64 ||
        key.find_first_not_of("abcdefghijklmnopqrstuvwxyz") != key.npos ||
        !seen.insert(key).second) {
      return false;
    }
  }
  return true;
}
}  // namespace mozc::config
#endif  // MOZC_CONFIG_ENGLISH_SOURCE_CONFIG_H_

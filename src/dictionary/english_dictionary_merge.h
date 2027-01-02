// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_DICTIONARY_ENGLISH_DICTIONARY_MERGE_H_
#define MOZC_DICTIONARY_ENGLISH_DICTIONARY_MERGE_H_

#include <span>
#include <vector>

#include "config/english_source_config.h"
#include "protocol/config.pb.h"

namespace mozc::dictionary {
using config::kMaxEnglishSources;
using config::kMaxEnglishSuppressions;

using EnglishRows = std::span<const config::Config::EnglishInputException>;

struct EnglishMergeResult {
  enum class Decision {
    kAdded,
    kReplacedPreset,
    kInternal,
    kSuppressed,
    kEarlierFile,
    kDuplicate,
    kCapacity
  };
  std::vector<std::vector<Decision>> decisions;
  std::vector<config::Config::EnglishInputException> entries;
  bool overflow = false;
};

// The caller supplies validated unique rows, in source order. Empty spans
// stand for unavailable or disabled files. Preview works even with master off.
// Admission is all-or-nothing per source. Never reorder untouched base rows:
// the composer's suffix matching is deliberately sensitive to their order.
EnglishMergeResult MergeEnglishDictionaries(
    const config::Config& base, const std::vector<EnglishRows>& files);
}  // namespace mozc::dictionary
#endif  // MOZC_DICTIONARY_ENGLISH_DICTIONARY_MERGE_H_

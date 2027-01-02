// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "dictionary/english_dictionary_merge.h"

#include <cstddef>
#include <map>
#include <set>
#include <string_view>

#include "dictionary/english_dictionary_file.h"

namespace mozc::dictionary {
namespace {
using Entry = config::Config::EnglishInputException;
using Decision = EnglishMergeResult::Decision;

bool Same(const Entry& lhs, const Entry& rhs) {
  return lhs.preferred() == rhs.preferred() && lhs.enabled() == rhs.enabled() &&
         lhs.behavior() == rhs.behavior();
}
}  // namespace

EnglishMergeResult MergeEnglishDictionaries(
    const config::Config& base, const std::vector<EnglishRows>& files) {
  EnglishMergeResult out;
  out.decisions.resize(files.size());
  if (static_cast<size_t>(base.english_input_exceptions_size()) >
          kMaxEnglishFileEntries ||
      files.size() > kMaxEnglishSources ||
      base.suppressed_english_inputs_size() > kMaxEnglishSuppressions) {
    out.overflow = true;
    for (size_t i = 0; i < files.size(); ++i) {
      out.decisions[i].assign(files[i].size(), Decision::kCapacity);
    }
    return out;
  }
  std::set<std::string_view> blocked(base.suppressed_english_inputs().begin(),
                                     base.suppressed_english_inputs().end());
  // Legacy catalog IDs are the original lowercase triggers.
  blocked.insert(base.suppressed_english_preset_ids().begin(),
                 base.suppressed_english_preset_ids().end());
  enum class Owner { kUser, kPreset, kFile };
  struct Slot {
    size_t index;
    Owner owner;
  };
  // All keys borrow from the immutable inputs, never from out.entries.
  std::map<std::string_view, Slot> slots;
  for (const Entry& entry : base.english_input_exceptions()) {
    const bool preset = !entry.system_preset_id().empty() && entry.enabled();
    if (preset && blocked.contains(entry.input())) continue;
    auto [it, inserted] = slots.emplace(
        entry.input(),
        Slot{out.entries.size(), preset ? Owner::kPreset : Owner::kUser});
    // Preserve ambiguous internal duplicates exactly as-is (fail closed).
    if (!inserted) it->second.owner = Owner::kUser;
    out.entries.push_back(entry);
  }
  for (size_t i = 0; i < files.size(); ++i) {
    const auto file = files[i];
    auto& trace = out.decisions[i];
    size_t additional = 0;
    for (const Entry& row : file) {
      if (!blocked.contains(row.input()) && !slots.contains(row.input())) {
        ++additional;
      }
    }
    if (file.size() > kMaxEnglishFileEntries ||
        additional > kMaxEnglishFileEntries - out.entries.size()) {
      trace.assign(file.size(), Decision::kCapacity);
      out.overflow = true;
      continue;
    }
    trace.reserve(file.size());
    for (const Entry& row : file) {
      const auto it = slots.find(row.input());
      if (it != slots.end() && it->second.owner == Owner::kUser) {
        trace.push_back(Same(out.entries[it->second.index], row)
                            ? Decision::kDuplicate
                            : Decision::kInternal);
      } else if (blocked.contains(row.input())) {
        trace.push_back(Decision::kSuppressed);
      } else if (it == slots.end()) {
        slots.emplace(row.input(), Slot{out.entries.size(), Owner::kFile});
        out.entries.push_back(row);
        trace.push_back(Decision::kAdded);
      } else {
        Entry& old = out.entries[it->second.index];
        if (it->second.owner == Owner::kPreset) {
          // Exact duplicates must not silently remove the short-preset
          // guard used with a custom Roman table. Only an actual override
          // becomes an ordinary untagged rule, just like an internal edit.
          if (Same(old, row)) {
            trace.push_back(Decision::kDuplicate);
          } else {
            trace.push_back(Decision::kReplacedPreset);
            old = row;
          }
          it->second.owner = Owner::kFile;
        } else {
          trace.push_back(Same(old, row) ? Decision::kDuplicate
                                         : Decision::kEarlierFile);
        }
      }
    }
  }
  return out;
}
}  // namespace mozc::dictionary

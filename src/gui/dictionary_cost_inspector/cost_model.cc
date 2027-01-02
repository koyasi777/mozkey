// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "gui/dictionary_cost_inspector/cost_model.h"

#include <cstdint>
#include <vector>

#include "base/util.h"
#include "protocol/dictionary_cost_limits.h"

namespace mozc::gui::cost_inspector {

bool ValidReading(absl::string_view reading, uint32_t per_source_limit) {
  return !reading.empty() &&
         reading.size() <= commands::kDictionaryCostMaxReadingBytes &&
         reading.find('\0') == absl::string_view::npos &&
         Util::IsValidUtf8(reading) &&
         per_source_limit >= 1 &&
         per_source_limit <= commands::kDictionaryCostMaxEntriesPerSource;
}

bool ValidResult(const commands::DictionaryCostLookupResult& result,
                 absl::string_view reading, uint32_t per_source_limit) {
  if (!ValidReading(reading, per_source_limit) ||
      result.ByteSizeLong() > commands::kDictionaryCostMaxResponseBytes) {
    return false;
  }
  uint32_t system_count = 0, user_count = 0;
  for (const auto& row : result.entries()) {
    if (!row.has_source() || row.reading() != reading || row.value().empty() ||
        row.value().find('\0') != std::string::npos ||
        !Util::IsValidUtf8(row.value()) || !row.has_cost() || !row.has_lid() ||
        !row.has_rid() || !row.has_attributes()) {
      return false;
    }
    switch (row.source()) {
      case commands::DictionaryCostEntry::SYSTEM:
        if (++system_count > per_source_limit) return false;
        break;
      case commands::DictionaryCostEntry::USER:
        if (++user_count > per_source_limit) return false;
        break;
      default:
        return false;
    }
  }
  return true;
}

std::vector<CostRow> CopyRows(const commands::DictionaryCostLookupResult& result) {
  std::vector<CostRow> rows;
  rows.reserve(result.entries_size());
  for (const commands::DictionaryCostEntry& entry : result.entries()) {
    rows.push_back({entry.source(), entry.reading(), entry.value(),
                    entry.cost(), entry.lid(), entry.rid(), entry.attributes()});
  }
  return rows;
}

}  // namespace mozc::gui::cost_inspector

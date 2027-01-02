// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_COMMON_USAGE_PAGES_H_
#define MOZC_UNIX_COMMON_USAGE_PAGES_H_

#include <string>
#include <string_view>
#include <vector>

namespace mozc::unix_frontend {

// Owned by the active candidate only. Heading offsets index pages, never
// candidates or commands. Empty for unnumbered or ambiguous entries.
struct UsagePages {
  std::vector<std::string> text;
  std::vector<int> headings;
};

// Shared by the single-line panel and the Qt dictionary list. Embedded
// newlines carry sense boundaries. Directional controls are not headings.
bool IsUsageText(std::string_view title, std::string_view description);

// Call only after validating the candidate-to-entry association and privacy.
// The returned preview and the optional full pages share one display string.
// Invalid or oversized input clears both, without changing the dictionary.
std::string FormatUsage(std::string_view title, std::string_view surface,
                        std::string_view description, UsagePages* pages);

}  // namespace mozc::unix_frontend

#endif  // MOZC_UNIX_COMMON_USAGE_PAGES_H_

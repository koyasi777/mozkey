// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_BASE_STRINGS_GRAPHEME_BOUNDARY_H_
#define MOZC_BASE_STRINGS_GRAPHEME_BOUNDARY_H_

#include <cstddef>
#include <string_view>

namespace mozc::strings {

// Unicode 15.1 default extended grapheme clusters (UAX #29), validated
// UTF-8 input only. Text outside the supplied window is unknown. Offsets
// beyond the window or in the middle of a UTF-8 sequence are never edges.
bool IsGraphemeBoundary(std::string_view text, size_t byte_offset);

// Check the join of two validated UTF-8 views without concatenating them.
// For a deletion these are the unchanged parts on each side of the gap.
bool IsGraphemeBoundaryBetween(std::string_view prefix, std::string_view suffix);

// Return a view into the original bytes. A unit crossing the budget is
// excluded in full, never expanded or normalized. No document-sized copy.
std::string_view CompletePrefix(std::string_view text, size_t max_bytes);
std::string_view CompleteSuffix(std::string_view text, size_t max_bytes);

}  // namespace mozc::strings
#endif  // MOZC_BASE_STRINGS_GRAPHEME_BOUNDARY_H_

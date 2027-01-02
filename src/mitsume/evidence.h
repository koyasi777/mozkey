// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_MITSUME_EVIDENCE_H_
#define MOZC_MITSUME_EVIDENCE_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "composer/query.h"

namespace mozc::mitsume {

inline constexpr size_t kMaxPaths = 16;
inline constexpr size_t kMaxReading = 64;
inline constexpr size_t kMaxLeftContext = 24;

// Only the server knows which ranges came from temporary Shift input.
using Literals = std::vector<composer::ShiftAsciiSpan>;
bool ValidReading(std::string_view text, const Literals& literals = {});

// Exact spelling, including width, case and punctuation.
std::u32string AsciiSpelling(std::string_view text);

// The local worker accepts an empty context or a bounded UTF-8 prefix.
bool ValidLeftContext(std::string_view text);

// Only complete Mozc surfaces can be scored. Order is part of the request.
bool ValidSurfaces(const std::vector<std::string>& surfaces,
                   const Literals& literals = {});

struct Evidence {
  std::string reading;
  std::vector<std::string> surfaces;
  std::vector<double> scores;

  bool Matches(std::string_view key,
               const std::vector<std::string>& expected) const;
};

}  // namespace mozc::mitsume
#endif  // MOZC_MITSUME_EVIDENCE_H_

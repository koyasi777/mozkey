// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_COMPOSER_KEY_DISPLAY_H_
#define MOZC_COMPOSER_KEY_DISPLAY_H_

#include <string>
#include <string_view>

#include "base/port.h"

namespace mozc::key_display {

// One-way presentation of space-separated keymap tokens. Never parse this
// output as a binding: on a Mac, "delete" represents Backspace.
enum class Style { kMac, kMacFooter, kCompact };
std::string Format(std::string_view binding, Style style);

inline std::string EditorLabel(std::string_view binding) {
  if constexpr (port::IsMacos()) {
    return Format(binding, Style::kMac);
  }
  return std::string(binding);
}

// The session supplies the actual binding. Engine fallback and illustrative
// previews have no active keymap.
std::string CandidateActionLabel(std::string_view binding, bool deletable);
std::string DefaultCandidateActionLabel(bool deletable);

}  // namespace mozc::key_display

#endif  // MOZC_COMPOSER_KEY_DISPLAY_H_

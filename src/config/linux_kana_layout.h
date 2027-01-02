// Copyright 2027 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_CONFIG_LINUX_KANA_LAYOUT_H_
#define MOZC_CONFIG_LINUX_KANA_LAYOUT_H_

#include <string_view>

#include "protocol/config.pb.h"

namespace mozc::config {

// XKB names, not locale names. The empty/default IBus layout does not tell
// us the physical keyboard. Keep the historical Japanese default there.
// A named non-Japanese layout selects the existing US symbol table.
constexpr bool IsJapaneseKanaLayout(std::string_view layout) {
  return layout.empty() || layout == "default" || layout == "jp" ||
         layout.starts_with("jp-") || layout.starts_with("jp(");
}

constexpr bool UseJapaneseKanaLayout(Config::LinuxKanaLayout preference,
                                     bool platform_japanese) {
  switch (preference) {
    case Config::LINUX_KANA_POSITION_JP:
    case Config::LINUX_KANA_JP:
      return true;
    case Config::LINUX_KANA_POSITION_US:
    case Config::LINUX_KANA_US:
      return false;
    default:
      return platform_japanese;
  }
}

constexpr bool UseKanaPositions(Config::LinuxKanaLayout preference) {
  return preference == Config::LINUX_KANA_POSITION_JP ||
         preference == Config::LINUX_KANA_POSITION_US;
}

}  // namespace mozc::config
#endif  // MOZC_CONFIG_LINUX_KANA_LAYOUT_H_

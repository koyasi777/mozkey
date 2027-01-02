// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_CONFIG_LINUX_PREEDIT_H_
#define MOZC_CONFIG_LINUX_PREEDIT_H_

#include "protocol/config.pb.h"

namespace mozc::config {

// Reading a legacy profile, or saving an unrelated preference, must not
// silently enable a broader placement than the user originally requested.
inline Config::LinuxPreeditPlacement LinuxPreeditMode(const Config& prefs) {
  if (prefs.has_linux_preedit_placement()) return prefs.linux_preedit_placement();
  return prefs.linux_panel_over_selection() ? Config::LINUX_PREEDIT_SELECTION
                                            : Config::LINUX_PREEDIT_INLINE;
}

inline void SetLinuxPreeditMode(Config& prefs, int value) {
  if (!Config::LinuxPreeditPlacement_IsValid(value) ||
      value == LinuxPreeditMode(prefs)) {
    return;
  }
  prefs.set_linux_preedit_placement(
      static_cast<Config::LinuxPreeditPlacement>(value));
  prefs.clear_linux_panel_over_selection();
}

// This preference only removes the fallback. In particular, enabling it
// must never grant access to surrounding text or authorize a replacement.
inline bool LinuxReconversionOnly(const Config& prefs) {
  return prefs.linux_panel_reconversion() && prefs.linux_reconversion_only();
}

// An explicit "not disabled" in an old profile does not authorize
// deleting the source or inserting a space over an unreported selection.
// Only the retained, selection-only workflow is supported.
inline bool LinuxReconversionKeysDisabled(const Config& prefs) {
  return prefs.linux_disable_reconversion_keys() || !LinuxReconversionOnly(prefs);
}

// Preserve stored values until the user changes the effective setting.
inline void SetLinuxReconversionEnabled(Config& prefs, bool enabled) {
  if (enabled == !LinuxReconversionKeysDisabled(prefs)) return;
  prefs.set_linux_disable_reconversion_keys(!enabled);
  if (enabled) {
    prefs.set_linux_panel_reconversion(true);
    prefs.set_linux_reconversion_only(true);
  }
}

// Apply only after the platform has checked privacy, field type, and the
// origin of the edit. Unknown selection state never grants an edit.
inline bool PreferPanel(Config::LinuxPreeditPlacement mode, bool selected) {
  return mode == Config::LINUX_PREEDIT_PANEL ||
         (mode == Config::LINUX_PREEDIT_SELECTION && selected);
}

}  // namespace mozc::config
#endif  // MOZC_CONFIG_LINUX_PREEDIT_H_

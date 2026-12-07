// Copyright 2026 The Mozkey Authors.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#ifndef MOZC_MAC_TYPING_SOUND_SELECTION_H_
#define MOZC_MAC_TYPING_SOUND_SELECTION_H_
#include <cstdint>

namespace mozc::mac::typing_sound {
inline constexpr int kBuiltinCount = 30;
inline constexpr int kCustomCount = 8;
inline constexpr int kFirstCustom = kBuiltinCount + 1;
inline constexpr int kDefaultPreset = 7;  // Silent (a quiet, audible sound).
inline constexpr int kDefaultVolume = 25;
inline constexpr int kLegacyVolume = 30;
static_assert(kDefaultPreset >= 1 && kDefaultPreset <= kBuiltinCount);
struct Settings {
  bool enabled = true;
  int preset = kDefaultPreset;  // Last selected sound, even while disabled.
  int volume = kDefaultVolume;
  uint32_t custom_mask = 0;
};
// The legacy stored preset is zero when disabled. Keep the selection separately
// so older builds still honor OFF and new builds can restore the last sound.
constexpr bool ValidPreset(int preset, uint32_t custom_mask) {
  return preset >= 1 &&
         (preset <= kBuiltinCount ||
          (preset < kFirstCustom + kCustomCount &&
           (custom_mask & (uint32_t{1} << (preset - kFirstCustom)))));
}
constexpr Settings ResolveSelection(int effective, int remembered, int volume,
                                    uint32_t custom_mask) {
  Settings result;
  result.enabled = ValidPreset(effective, custom_mask);
  result.preset = result.enabled ? effective :
                  (ValidPreset(remembered, custom_mask) ? remembered : kDefaultPreset);
  result.volume = volume >= 0 && volume <= 100 ? volume : kDefaultVolume;
  result.custom_mask = custom_mask;
  return result;
}
// Missing preferences are different from an explicitly disabled legacy preset.
constexpr Settings ResolveInitialSelection(bool has_legacy, int legacy_preset) {
  if (!has_legacy) return Settings{};
  return ResolveSelection(legacy_preset >= 0 && legacy_preset <= kBuiltinCount
                              ? legacy_preset : 0,
                          kDefaultPreset, kLegacyVolume, 0);
}
// A GUI event changes only its own field in a freshly loaded snapshot.
enum class SettingChange { kEnabled, kPreset, kVolume, kReset };
constexpr bool ApplySettingChange(Settings& settings, SettingChange change,
                                  int value) {
  switch (change) {
    case SettingChange::kEnabled:
      if (value != 0 && value != 1) return false;
      if (value && !ValidPreset(settings.preset, settings.custom_mask)) return false;
      settings.enabled = value != 0;
      return true;
    case SettingChange::kPreset:
      if (!settings.enabled || !ValidPreset(value, settings.custom_mask)) return false;
      settings.preset = value;
      return true;
    case SettingChange::kVolume:
      if (!settings.enabled || value < 0 || value > 100) return false;
      settings.volume = value;
      return true;
    case SettingChange::kReset:
      settings.enabled = true;
      settings.preset = kDefaultPreset;
      settings.volume = kDefaultVolume;
      return true;  // Preserve the registered sounds.
  }
  return false;
}
}  // namespace mozc::mac::typing_sound
#endif  // MOZC_MAC_TYPING_SOUND_SELECTION_H_

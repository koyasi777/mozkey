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

#ifndef MOZC_TYPING_SOUND_H_
#define MOZC_TYPING_SOUND_H_

#include <array>
#include <string>
#include <utility>
#include <vector>

#include "typing_sound/typing_sound_selection.h"
#include "typing_sound/typing_sound_wave.h"

namespace mozc::typing_sound {
const char* PresetName(int preset);
// Settings UI only. Native preferences are shared explicitly between the
// config tool and input method, independently of conversion configuration.
enum class SaveResult { kFailed, kSaved, kSavedNotificationFailed };
// The dialog owns both the last applied snapshot and an editable copy. Neither
// is consulted by the input method. Custom audio is bounded canonical PCM.
struct EditState {
  bool valid = true;
  Settings settings;
  std::array<std::vector<uint8_t>, kCustomCount> sounds;

  bool operator==(const EditState& other) const {
    return valid == other.valid && settings.enabled == other.settings.enabled &&
           settings.preset == other.settings.preset && settings.volume == other.settings.volume &&
           settings.custom_mask == other.settings.custom_mask && sounds == other.sounds;
  }
};
inline bool ValidEditState(const EditState& s) {
  if (!s.valid || s.settings.volume < 0 || s.settings.volume > 100 ||
      !ValidPreset(s.settings.preset, s.settings.custom_mask)) return false;
  uint32_t mask = 0;
  for (int i = 0; i < kCustomCount; ++i) {
    const auto& data = s.sounds[i];
    if (data.empty()) continue;
    if (!wave::IsCanonical(data.data(), data.size())) return false;
    mask |= uint32_t{1} << i;
  }
  return mask == s.settings.custom_mask;
}
inline bool EditSetting(EditState& s, SettingChange change, int value = 0) {
  if (!s.valid && change == SettingChange::kReset) s = EditState{};
  return s.valid && ApplySettingChange(s.settings, change, value);
}
inline bool EditImport(EditState& s, int slot, std::vector<uint8_t> data) {
  if (!s.valid || !s.settings.enabled || slot < 0 || slot >= kCustomCount ||
      !s.sounds[slot].empty() || !wave::IsCanonical(data.data(), data.size())) return false;
  s.sounds[slot] = std::move(data);
  s.settings.custom_mask |= uint32_t{1} << slot;
  s.settings.preset = kFirstCustom + slot;
  return true;
}
inline bool EditRemove(EditState& s, int slot) {
  if (!s.valid || !s.settings.enabled || slot < 0 || slot >= kCustomCount ||
      s.sounds[slot].empty()) return false;
  s.sounds[slot].clear();
  s.settings.custom_mask &= ~(uint32_t{1} << slot);
  if (s.settings.preset == kFirstCustom + slot) s.settings.preset = kDefaultPreset;
  return true;
}
EditState ReadEditState();
SaveResult SaveEditState(const EditState& expected, const EditState& edited);
bool ImportDraftSound(EditState& edited, int slot, const std::string& path, std::string* error);
// Preview consumes only the draft, not the stored preferences. Never saves.
bool PreviewDraft(const EditState& edited, int preset);
void StopPreview();
}  // namespace mozc::typing_sound
#endif  // MOZC_TYPING_SOUND_H_

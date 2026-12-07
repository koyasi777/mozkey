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

#ifndef MOZC_WIN32_TYPING_SOUND_TYPING_SOUND_SNAPSHOT_H_
#define MOZC_WIN32_TYPING_SOUND_TYPING_SOUND_SNAPSHOT_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "typing_sound/typing_sound_selection.h"
#include "typing_sound/typing_sound_wave.h"

namespace mozc::win32::typing_sound {
namespace core = ::mozc::typing_sound;
inline constexpr size_t kMaxWaveBytes = 44 + 48000 * core::wave::kMaxDurationMs / 500;
inline constexpr size_t kMaxSnapshotBytes = 20 + core::kCustomCount * (4 + kMaxWaveBytes);

struct Snapshot {
  bool valid = true;
  core::Settings settings;
  std::array<std::vector<uint8_t>, core::kCustomCount> sounds;
};

inline Snapshot InvalidSnapshot() {
  Snapshot s;
  s.valid = false;
  s.settings.enabled = false;
  return s;
}

// One bounded versioned snapshot. No paths, native structs or untrusted codecs.
inline Snapshot DecodeSnapshot(std::span<const uint8_t> bytes) {
  if (bytes.size() < 20 || bytes.size() > kMaxSnapshotBytes ||
      !core::wave::Is(bytes.data(), "MZTS") ||
      core::wave::Read(bytes.data() + 4, 4) != 1) return InvalidSnapshot();
  const uint32_t enabled = core::wave::Read(bytes.data() + 8, 4);
  const uint32_t preset = core::wave::Read(bytes.data() + 12, 4);
  const uint32_t volume = core::wave::Read(bytes.data() + 16, 4);
  if (enabled > 1 || volume > 100 || preset < 1 ||
      preset >= core::kFirstCustom + core::kCustomCount) return InvalidSnapshot();
  Snapshot s;
  s.settings.enabled = enabled != 0;
  s.settings.preset = static_cast<int>(preset);
  s.settings.volume = static_cast<int>(volume);
  size_t pos = 20;
  for (int slot = 0; slot < core::kCustomCount; ++slot) {
    if (bytes.size() - pos < 4) return InvalidSnapshot();
    const uint32_t size = core::wave::Read(bytes.data() + pos, 4);
    pos += 4;
    if (size > kMaxWaveBytes || size > bytes.size() - pos) return InvalidSnapshot();
    if (size != 0) {
      if (!core::wave::IsCanonical(bytes.data() + pos, size)) return InvalidSnapshot();
      s.sounds[slot].assign(bytes.begin() + pos, bytes.begin() + pos + size);
      s.settings.custom_mask |= uint32_t{1} << slot;
    }
    pos += size;
  }
  if (pos != bytes.size() || !core::ValidPreset(s.settings.preset, s.settings.custom_mask)) {
    return InvalidSnapshot();
  }
  return s;
}

inline std::vector<uint8_t> EncodeSnapshot(const Snapshot& s) {
  if (!s.valid || s.settings.volume < 0 || s.settings.volume > 100 ||
      !core::ValidPreset(s.settings.preset, s.settings.custom_mask)) return {};
  uint32_t mask = 0;
  for (int slot = 0; slot < core::kCustomCount; ++slot) {
    const auto& sound = s.sounds[slot];
    if (!sound.empty()) {
      if (!core::wave::IsCanonical(sound.data(), sound.size())) return {};
      mask |= uint32_t{1} << slot;
    }
  }
  if (mask != s.settings.custom_mask) return {};
  std::vector<uint8_t> bytes;
  core::wave::Tag(bytes, "MZTS");
  core::wave::Put(bytes, 1, 4);
  core::wave::Put(bytes, s.settings.enabled ? 1 : 0, 4);
  core::wave::Put(bytes, s.settings.preset, 4);
  core::wave::Put(bytes, s.settings.volume, 4);
  for (const auto& sound : s.sounds) {
    core::wave::Put(bytes, static_cast<uint32_t>(sound.size()), 4);
    bytes.insert(bytes.end(), sound.begin(), sound.end());
  }
  return bytes;
}

inline bool Audible(const Snapshot& s) {
  return s.valid && s.settings.enabled && s.settings.volume > 0;
}

inline bool SameSound(const Snapshot& a, const Snapshot& b) {
  if (!a.valid || !b.valid || a.settings.preset != b.settings.preset) return false;
  const int preset = a.settings.preset;
  if (preset < core::kFirstCustom) return true;
  if (preset >= core::kFirstCustom + core::kCustomCount) return false;
  const int slot = preset - core::kFirstCustom;
  return a.sounds[slot] == b.sounds[slot];
}
}  // namespace mozc::win32::typing_sound
#endif  // MOZC_WIN32_TYPING_SOUND_TYPING_SOUND_SNAPSHOT_H_

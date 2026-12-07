// Copyright 2026, Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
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
//     * Neither the name of the copyright holder nor the names of its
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

#ifndef MOZC_CONFIG_SIMPLE_LOGICAL_LAYOUT_PRESETS_H_
#define MOZC_CONFIG_SIMPLE_LOGICAL_LAYOUT_PRESETS_H_

#include <cstdint>
#include <string_view>

namespace mozc::config {

// Stable editor order; the first 30 characters are the main QWERTY rows.
inline constexpr std::string_view kSimpleLogicalLayoutCharacters =
    "qwertyuiopasdfghjkl;zxcvbnm,./'-=[]\\`@:^";

inline constexpr bool IsSimpleLogicalLayoutCode(uint32_t code) {
  return code < 128 && kSimpleLogicalLayoutCharacters.find(
                           static_cast<char>(code)) != std::string_view::npos;
}

// Stable IDs are persisted in Config. Source/target strings contain paired
// unshifted ASCII characters, not physical key codes. Unlisted keys pass
// through. Display names and translations belong to the settings UI.
struct SimpleLogicalLayoutPreset {
  std::string_view id;
  std::string_view source;
  std::string_view target;
};

// References identify the layouts and their character assignments. These
// presets do not implement the original layouts' full behavior.
inline constexpr SimpleLogicalLayoutPreset kSimpleLogicalLayoutPresets[] = {
    // Onishi layout (Takuma Onishi): official layout and key assignments.
    // https://o24.works/layout/ and its official karabiner.json.
    {"onishi", "qwertyuiopasdfghjkl;zxcvbnm,./-",
     "qlu,.fwrypeiao-ktnshzxcv;gdmjb/"},
    // Yamato layout (Nobuhiro Honjoh): unshifted character rows.
    // https://honjoh.dev/yamato/
    // Apostrophe (US) / colon (JIS) is the extra home-row key.
    {"yamato", "qwertyuiopasdfghjkl;zxcvbnm,./':",
     "myrwpxlqc'kstnhfaoiezdbgjvu-,.//"},
    // Natsume (Ditto): the 30-key base shown in the supplied layout diagram.
    // The following URL is a secondary comparison reference.
    // https://shingetsu-layout.com/blog/japanese-input-benchmark/
    {"natsume", "qwertyuiopasdfghjkl;zxcvbnm,./",
     "qwu.lpbyhjeiao,rtnksxcv-/fdmgz"},
    // Colemak (Shai Coleman): base characters only; no Caps remapping.
    // https://colemak.com/Design
    {"colemak", "qwertyuiopasdfghjkl;zxcvbnm,./",
     "qwfpgjluy;arstdhneiozxcvbkm,./"},
    // US Dvorak (August Dvorak and William Dealey): base characters only,
    // not its shifted symbols or physical key semantics.
    // https://www.kbdlayout.info/KBDDV
    {"dvorak", "qwertyuiop[]asdfghjkl;'zxcvbnm,./-=",
     "',.pyfgcrl/=aoeuidhtns-;qjkxbmwvz[]"},
    // Compatibility only: do not offer the incomplete Seoto bases as new
    // presets. Existing IDs must continue to resolve without data loss.
    // https://github.com/koyasi777/keyflow-analyzer/blob/main/index.html
    // Seoto character base only. T/Y positions are normally arrows; leave
    // them unchanged here. Cursor actions are not part of this preset.
    // The existing hyphen key remains available for the long vowel mark.
    {"seoto", "qweruiopasdfghjkl;zxcvbnm,./",
     "pzhfqowxdsntglaiuebrmcky,j.v"},
    // https://note.com/firstyear_dev/n/ne4aedaad09b2 (Lite layout diagram).
    // Same arrow-key omissions as Seoto; standard romaji.
    {"seoto_lite", "qweruiopasdfghjkl;zxcvbnm,./",
     "pzhfyowvdsntglaiuebrmkjx,c.q"},
};

inline constexpr bool IsLegacySimpleLogicalLayoutPreset(std::string_view id) {
  return id == "seoto" || id == "seoto_lite";
}

inline const SimpleLogicalLayoutPreset* FindSimpleLogicalLayoutPreset(
    std::string_view id) {
  for (const auto& preset : kSimpleLogicalLayoutPresets) {
    if (preset.id == id) {
      return &preset;
    }
  }
  return nullptr;
}

}  // namespace mozc::config

#endif  // MOZC_CONFIG_SIMPLE_LOGICAL_LAYOUT_PRESETS_H_

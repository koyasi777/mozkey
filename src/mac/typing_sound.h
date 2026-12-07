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

#ifndef MOZC_MAC_TYPING_SOUND_H_
#define MOZC_MAC_TYPING_SOUND_H_

#include <string>

#include "mac/typing_sound_selection.h"

namespace mozc::mac::typing_sound {
const char* PresetName(int preset);
// Settings UI only. Native preferences are shared explicitly between the
// config tool and input method, independently of conversion configuration.
Settings ReadSettings();
enum class SaveResult { kFailed, kSaved, kSavedNotificationFailed };
SaveResult ChangeSetting(SettingChange change, int value = 0);
SaveResult ImportSound(int slot, const std::string& path, std::string* error);
SaveResult RemoveSound(int slot);
// Settings UI only: zero previews the saved selection; otherwise audition
// the specified existing preset without saving it. False means request dropped.
bool Preview(int preset = 0);
// Input method only: no settings I/O or audio synthesis on the key path.
void WarmUp();
void TryPlay();
}  // namespace mozc::mac::typing_sound
#endif  // MOZC_MAC_TYPING_SOUND_H_

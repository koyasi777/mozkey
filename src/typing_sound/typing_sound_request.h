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

#ifndef MOZC_TYPING_SOUND_TYPING_SOUND_REQUEST_H_
#define MOZC_TYPING_SOUND_TYPING_SOUND_REQUEST_H_

#include <cstdint>

#include "protocol/commands.pb.h"

namespace mozc::typing_sound {
// A request is an ephemeral effect, never part of session replay/state.
inline void ClearRequest(commands::Input& input) {
  if (input.has_context() && input.context().has_request_typing_sound()) {
    input.mutable_context()->clear_request_typing_sound();
  }
}

inline bool IsTypingKey(const commands::KeyEvent& key) {
  using Key = commands::KeyEvent;
  if (!key.has_activated() || !key.activated() || !key.has_mode() ||
      key.mode() == commands::DIRECT) {
    return false;
  }
  constexpr uint32_t kForbidden = Key::CTRL | Key::ALT | Key::KEY_UP |
                                  Key::LEFT_CTRL | Key::RIGHT_CTRL |
                                  Key::LEFT_ALT | Key::RIGHT_ALT;
  if (key.modifiers() & kForbidden) return false;
  for (const auto modifier : key.modifier_keys()) {
    if (static_cast<uint32_t>(modifier) & kForbidden) return false;
  }
  switch (key.special_key()) {
    case Key::SPACE:
    case Key::ENTER:
    case Key::BACKSPACE:
    case Key::TAB:
      return true;
    case Key::NO_SPECIALKEY:
      return (key.has_key_code() && key.key_code() >= 0x20 &&
              key.key_code() != 0x7f && key.key_code() <= 0x10ffff) ||
             (key.has_key_string() && !key.key_string().empty());
    default:
      return false;
  }
}

// Strip the marker for *all* commands before evaluating them. Only actual
// SEND_KEY with an eligible key and no explicit sensitive scope can request
// audio. The consumer receives a boolean, never the command or its text.
inline bool TakeRequest(commands::Input& input) {
  if (!input.has_context() || !input.context().has_request_typing_sound()) {
    return false;
  }
  const auto& context = input.context();
  const bool play = context.request_typing_sound() &&
                    input.type() == commands::Input::SEND_KEY &&
                    input.has_key() && IsTypingKey(input.key()) &&
                    context.input_field_type() != commands::Context::PASSWORD &&
                    !context.is_private_input();
  ClearRequest(input);
  return play;
}
}  // namespace mozc::typing_sound
#endif  // MOZC_TYPING_SOUND_TYPING_SOUND_REQUEST_H_

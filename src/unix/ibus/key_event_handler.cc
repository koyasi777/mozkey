// Copyright 2010-2021, Google Inc.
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

#include "unix/ibus/key_event_handler.h"

#include <cstddef>

#include "absl/log/check.h"

namespace mozc {
namespace ibus {

namespace {
bool IsModifierToBeSentOnKeyUp(const commands::KeyEvent& key_event) {
  if (key_event.modifier_keys_size() == 0) {
    return false;
  }

  if (key_event.modifier_keys_size() == 1 &&
      key_event.modifier_keys(0) == commands::KeyEvent::CAPS) {
    return false;
  }

  return true;
}
}  // namespace

KeyEventHandler::KeyEventHandler(KeyTranslator::UnicodeLookup lookup)
    : key_translator_(new KeyTranslator(lookup)) {
  Clear();
}

void KeyEventHandler::ConfigureInputMethod(const config::Config& config) {
  method_ = config.preedit_method();
  allow_switch_ = config.use_keyboard_to_change_preedit_method();
  romaji_down_ = false;
  romaji_code_ = 0;
}

bool KeyEventHandler::HandleRomajiKey(uint keyval, uint modifiers, bool idle,
                                        uint code) {
  // Require the semantic XKB symbol. Do not guess a physical keycode or
  // intercept Hiragana/Katakana shortcuts. Some layouts retain Alt.
  if (!allow_switch_) return false;
  if (modifiers & IBUS_RELEASE_MASK) {
    // Releasing Alt first can change the reported keysym on key-up.
    // A matching code may end a press, but can never initiate a switch.
    if (keyval == IBUS_Romaji || (code && code == romaji_code_)) {
      romaji_down_ = false;
      romaji_code_ = 0;
    }
    return false;
  }
  if (keyval != IBUS_Romaji) return false;
  const bool held = romaji_down_;
  romaji_down_ = true;
  romaji_code_ = code;
  Clear();
  if (!idle ||
      (modifiers & ~(IBUS_MOD1_MASK | IBUS_LOCK_MASK | IBUS_MOD2_MASK))) {
    return false;
  }
  if (!held) {
    method_ = method_ == config::Config::ROMAN ? config::Config::KANA
                                               : config::Config::ROMAN;
  }
  return true;
}

bool KeyEventHandler::GetKeyEvent(uint keyval, uint keycode, uint modifiers,
                                  config::Config::PreeditMethod preedit_method,
                                  bool layout_is_jp, commands::KeyEvent* key,
                                  bool by_position,
                                  config::Config::YenSignCharacter yen) {
  DCHECK(key);
  key->Clear();

  // Only normalize the literal XKB yen symbol, never the JIS physical
  // key. Kana still needs the original symbol and position for ー and ろ.
  // Go through normal translation so the keymap and selection guards apply.
  if (preedit_method == config::Config::ROMAN &&
      yen == config::Config::BACKSLASH && keyval == IBUS_yen &&
      !(modifiers & ~(IBUS_RELEASE_MASK | IBUS_LOCK_MASK | IBUS_MOD2_MASK))) {
    keyval = IBUS_backslash;
  }

  // Ignore key events with modifiers, except for the below;
  // - Alt (Mod1) - Mozc uses Alt for shortcuts
  // - NumLock (Mod2) - NumLock shouldn't impact shortcuts
  // - Level 5 Shift (Mod3) / Level 3 Shift (Mod5, AltGr) - used for typing
  //   characters/symbols (e.g. Bone/Neo2 layouts, European layouts).
  // This is needed for handling shortcuts such as Super (Mod4) + Space,
  // IBus's default for switching input methods.
  // https://github.com/google/mozc/issues/853
  // https://github.com/google/mozc/issues/1590
  constexpr uint kExtraModMask =
      IBUS_MOD4_MASK | IBUS_SUPER_MASK | IBUS_HYPER_MASK | IBUS_META_MASK;
  if ((modifiers & kExtraModMask) ||
      !key_translator_->Translate(keyval, keycode, modifiers, preedit_method,
                                  layout_is_jp, key, by_position)) {
    // A shortcut delegated to the application still cancels a pending
    // modifier tap. Otherwise e.g. Ctrl + kana can also fire Ctrl on release.
    Clear();
    return false;
  }

  const bool is_key_up = ((modifiers & IBUS_RELEASE_MASK) != 0);
  // Shift may already be part of the character. Cancel the pending tap
  // but preserve its observed side for e.g. Shift+A followed by Shift+F6
  // without a second Shift press. Do not retain unrelated modifiers.
  if (key->has_key_code() && (modifiers & IBUS_SHIFT_MASK) &&
      !IsModifierToBeSentOnKeyUp(*key)) {
    std::erase_if(currently_pressed_modifiers_, [](uint sym) {
      return sym != IBUS_Shift_L && sym != IBUS_Shift_R;
    });
    modifiers_to_be_sent_.clear();
    is_non_modifier_key_pressed_ = !currently_pressed_modifiers_.empty();
    return !is_key_up;
  }
  // XKB masks describe families. Only an observed keysym identifies a
  // side. Keep the family for KeyEventUtil's generic binding fallback and
  // never reintroduce Shift after translation consumed it in a character.
  using K = commands::KeyEvent;
  if (!is_key_up) {
    const int count = key->modifier_keys_size();
    const auto held = [this, keyval](uint sym) {
      return keyval == sym || currently_pressed_modifiers_.contains(sym);
    };
    for (int i = 0; i < count; ++i) {
      if (key->modifier_keys(i) == K::CTRL) {
        if (held(IBUS_Control_L)) key->add_modifier_keys(K::LEFT_CTRL);
        if (held(IBUS_Control_R)) key->add_modifier_keys(K::RIGHT_CTRL);
      } else if (key->modifier_keys(i) == K::ALT) {
        // Level3/AltGr is a layout selector, not an observed Alt key.
        if (held(IBUS_Alt_L)) key->add_modifier_keys(K::LEFT_ALT);
        if (held(IBUS_Alt_R)) key->add_modifier_keys(K::RIGHT_ALT);
      } else if (key->modifier_keys(i) == K::SHIFT) {
        if (held(IBUS_Shift_L)) key->add_modifier_keys(K::LEFT_SHIFT);
        if (held(IBUS_Shift_R)) key->add_modifier_keys(K::RIGHT_SHIFT);
      }
    }
  }
  return ProcessModifiers(is_key_up, keyval, key);
}

void KeyEventHandler::Clear() {
  is_non_modifier_key_pressed_ = false;
  currently_pressed_modifiers_.clear();
  modifiers_to_be_sent_.clear();
}

bool KeyEventHandler::ProcessModifiers(bool is_key_up, uint keyval,
                                       commands::KeyEvent* key_event) {
  // Manage modifier key event.
  // Modifier key event is sent on key up if non-modifier key has not been
  // pressed since key down of modifier keys and no modifier keys are pressed
  // anymore.
  // Following examples are expected behaviors.
  //
  // E.g.) Shift key is special. If Shift + printable key is pressed, key event
  //       does NOT have shift modifiers. It is handled by KeyTranslator class.
  //    <Event from ibus> <Event to server>
  //     Shift down      | None
  //     "a" down        | A
  //     "a" up          | None
  //     Shift up        | None
  //
  // E.g.) Usual key is sent on key down.  Modifier keys are not sent if usual
  //       key is sent.
  //    <Event from ibus> <Event to server>
  //     Ctrl down       | None
  //     "a" down        | Ctrl+a
  //     "a" up          | None
  //     Ctrl up         | None
  //
  // E.g.) Modifier key is sent on key up.
  //    <Event from ibus> <Event to server>
  //     Shift down      | None
  //     Shift up        | Shift
  //
  // E.g.) Multiple modifier keys are sent on the last key up.
  //    <Event from ibus> <Event to server>
  //     Shift down      | None
  //     Control down    | None
  //     Shift up        | None
  //     Control up      | Control+Shift
  //
  // Essentialy we cannot handle modifier key evnet perfectly because
  // - We cannot get current keyboard status with ibus. If some modifiers
  //   are pressed or released without focusing the target window, we
  //   cannot handle it.
  // E.g.)
  //    <Event from ibus> <Event to server>
  //     Ctrl down       | None
  //     (focuses out, Ctrl up, focuses in)
  //     Shift down      | None
  //     Shift up        | None (But we should send Shift key)
  // To avoid a inconsistent state as much as possible, we clear states
  // when key event without modifier keys is sent.

  const bool is_modifier_only =
      !(key_event->has_key_code() || key_event->has_special_key());

  // We may get only up/down key event when a user moves a focus.
  // This code handles such situation as much as possible.
  if (key_event->modifier_keys_size() == 0) {
    Clear();
  }

  if (!currently_pressed_modifiers_.empty() && !is_modifier_only) {
    is_non_modifier_key_pressed_ = true;
  }
  if (is_non_modifier_key_pressed_) {
    modifiers_to_be_sent_.clear();
  }

  if (is_key_up) {
    currently_pressed_modifiers_.erase(keyval);
    if (!is_modifier_only) {
      return false;
    }
    if (!currently_pressed_modifiers_.empty() ||
        modifiers_to_be_sent_.empty()) {
      is_non_modifier_key_pressed_ = false;
      return false;
    }
    if (is_non_modifier_key_pressed_) {
      return false;
    }
    DCHECK(!is_non_modifier_key_pressed_);

    // Modifier key event fires
    key_event->mutable_modifier_keys()->Clear();
    for (std::set<commands::KeyEvent::ModifierKey>::const_iterator it =
             modifiers_to_be_sent_.begin();
         it != modifiers_to_be_sent_.end(); ++it) {
      key_event->add_modifier_keys(*it);
    }
    modifiers_to_be_sent_.clear();
  } else if (is_modifier_only) {
    // TODO(hsumita): Supports a key sequence below.
    // - Ctrl down
    // - a down
    // - Alt down
    // We should add Alt key to |currently_pressed_modifiers|, but current
    // implementation does NOT do it.
    if (currently_pressed_modifiers_.empty() ||
        !modifiers_to_be_sent_.empty()) {
      for (size_t i = 0; i < key_event->modifier_keys_size(); ++i) {
        modifiers_to_be_sent_.insert(key_event->modifier_keys(i));
      }
    }
    currently_pressed_modifiers_.insert(keyval);
    return false;
  }

  // Clear modifier data just in case if |key| has no modifier keys.
  if (!IsModifierToBeSentOnKeyUp(*key_event)) {
    Clear();
  }

  return true;
}

}  // namespace ibus
}  // namespace mozc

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

#import "mac/KeyCodeMap.h"

#include <algorithm>
#include <map>

#import <Carbon/Carbon.h>
#import <IOKit/hidsystem/ev_keymap.h>

#include "composer/key_event_util.h"
#include "protocol/commands.pb.h"

using mozc::commands::KeyEvent;

#include "absl/base/call_once.h"
#include "absl/log/log.h"
#include "mac/init_kanamap.h"
#include "mac/init_specialcharmap.h"
#include "mac/init_specialkeymap.h"

static const unichar kYenMark = 0xA5;

namespace {
constexpr NSUInteger kShiftSides = NX_DEVICELSHIFTKEYMASK | NX_DEVICERSHIFTKEYMASK;
constexpr NSUInteger kGestureFlags =
    NSEventModifierFlagShift | NSEventModifierFlagControl | NSEventModifierFlagOption;

NSUInteger ShiftSideForKey(unsigned short code) {
  if (code == kVK_Shift) return NX_DEVICELSHIFTKEYMASK;
  if (code == kVK_RightShift) return NX_DEVICERSHIFTKEYMASK;
  return 0;
}

constexpr NSUInteger kCommandSides = NX_DEVICELCMDKEYMASK | NX_DEVICERCMDKEYMASK;
constexpr NSUInteger kChordKeys = NSEventModifierFlagCommand | NSEventModifierFlagShift;
constexpr NSUInteger kAllowedChord = kChordKeys | NSEventModifierFlagCapsLock;

// IMK can retain the virtual key code in flagsChanged while stripping both
// device-specific masks. Only accept an uninterrupted sequence of presses.
NSUInteger ChordPress(NSUInteger previous, unsigned short code, NSUInteger flags) {
  const NSUInteger shift = ShiftSideForKey(code);
  const NSUInteger command = code == kVK_Command ? NX_DEVICELCMDKEYMASK
                             : code == kVK_RightCommand ? NX_DEVICERCMDKEYMASK : 0;
  if ((!shift && !command) ||
      (flags & NSEventModifierFlagDeviceIndependentFlagsMask & ~kAllowedChord)) {
    return 0;
  }
  // Some clients deliver the same flagsChanged twice before a single key-down.
  // Merging a repeated side is idempotent. Opposite sides are still ambiguous,
  // and every notification must agree with the current modifier flags.
  const NSUInteger sides = previous | command | shift;
  if ((sides & kCommandSides) == kCommandSides || (sides & kShiftSides) == kShiftSides) {
    return 0;
  }
  if (!!(flags & NSEventModifierFlagCommand) != !!(sides & kCommandSides) ||
      !!(flags & NSEventModifierFlagShift) != !!(sides & kShiftSides)) return 0;
  for (NSUInteger mask : {kCommandSides, kShiftSides}) {
    if ((flags & mask) && (flags & mask) != (sides & mask)) return 0;
  }
  return sides;
}

NSUInteger ChordFlags(NSUInteger flags, NSUInteger pending) {
  if (!(pending & kCommandSides) || !(flags & NSEventModifierFlagCommand) ||
      !!(flags & NSEventModifierFlagShift) != !!(pending & kShiftSides)) return flags;
  for (NSUInteger mask : {kCommandSides, kShiftSides}) {
    if ((flags & mask) && (flags & mask) != (pending & mask)) return flags;
  }
  return flags | pending;
}
}  // namespace

@interface KeyCodeMap ()
// Extract Mac modifier flag bits from |flags| and set them into
// |keyEvent|.
- (void)addModifierFlags:(NSUInteger)flags toMozcKeyEvent:(KeyEvent *)keyEvent;

// Extract key event information from |event| of NSEventTypeFlagsChanged.
// Returns YES only if the flag change should create an Mozc key
// events.
- (BOOL)handleModifierFlagsChange:(NSEvent *)event toMozcKeyEvent:(KeyEvent *)keyEvent;
@end

@implementation KeyCodeMap
@synthesize inputMode = inputMode_;

- (id)init {
  absl::call_once(kOnceForKanaMap, &InitKanaMap);
  absl::call_once(kOnceForSpecialKeyMap, &InitSpecialKeyMap);
  absl::call_once(kOnceForSpecialCharMap, &InitSpecialCharMap);
  if (kSpecialKeyMap == nullptr) {
    self = nil;
    return self;
  }
  self = [super init];
  if (!self) {
    inputMode_ = ASCII;
  }
  return self;
}

- (void)addModifierFlags:(NSUInteger)flags toMozcKeyEvent:(KeyEvent *)keyEvent {
  if ((flags & NSEventModifierFlagShift)) {
    keyEvent->add_modifier_keys(KeyEvent::SHIFT);
    if (flags & NX_DEVICELSHIFTKEYMASK) keyEvent->add_modifier_keys(KeyEvent::LEFT_SHIFT);
    if (flags & NX_DEVICERSHIFTKEYMASK) keyEvent->add_modifier_keys(KeyEvent::RIGHT_SHIFT);
  }
  if (flags & NSEventModifierFlagControl) {
    keyEvent->add_modifier_keys(KeyEvent::CTRL);
  }
  if (flags & NSEventModifierFlagOption) {
    keyEvent->add_modifier_keys(KeyEvent::ALT);
  }
}

- (void)resetModifierState {
  pendingChordSides_ = 0;
  chordAmbiguous_ = NO;
  modifierFlags_ = 0;
  heldShiftSides_ = 0;
  shiftUsedByKey_ = NO;
  suppressGesture_ = NO;
  lastWasCommandOnly_ = NO;
}

- (BOOL)handleModifierFlagsChange:(NSEvent *)event toMozcKeyEvent:(KeyEvent *)keyEvent {
  const NSUInteger flags = [event modifierFlags];
  const NSUInteger newFlags = flags & kGestureFlags;
  const unsigned short code = [event keyCode];
  // A client may deliver Command+letter but omit Command up. Only an
  // unambiguous new Shift press can leave suppression without seeing all-up.
  // A remaining Shift from Command+Shift is not a new press.
  const NSUInteger side = ShiftSideForKey(code);
  if (lastWasCommandOnly_ && side && newFlags == NSEventModifierFlagShift &&
      !(flags & NSEventModifierFlagCommand) &&
      (!(flags & kShiftSides) || (flags & kShiftSides) == side)) {
    [self resetModifierState];
  }
  // A menu may consume the non-modifier key before IMK sees it. Neither
  // Command nor the remaining modifiers constitute a standalone gesture.
  if (suppressGesture_ || (flags & NSEventModifierFlagCommand) ||
      code == kVK_Command || code == kVK_RightCommand) {
    [self resetModifierState];
    lastWasCommandOnly_ = (flags & NSEventModifierFlagCommand) && !newFlags;
    suppressGesture_ = (newFlags | (flags & NSEventModifierFlagCommand)) != 0;
    return NO;
  }

  // Prefer sides reported by this event. With independent flags only, use
  // the initial Shift press. Overlapping presses without side bits are
  // ambiguous: never turn them into a single-side tap.
  if (!(newFlags & NSEventModifierFlagShift)) {
    heldShiftSides_ = 0;
  } else if (flags & kShiftSides) {
    heldShiftSides_ = flags & kShiftSides;
  } else if (side) {
    if (heldShiftSides_ && heldShiftSides_ != side) {
      [self resetModifierState];
      suppressGesture_ = YES;
      return NO;
    }
    heldShiftSides_ = side;
  }
  if (heldShiftSides_ == kShiftSides && (modifierFlags_ & NSEventModifierFlagShift)) {
    modifierFlags_ |= kShiftSides;
  }
  // A key-down clears the pending tap. A subsequent flags snapshot with
  // Shift still held is not a second press. Do not re-arm a Shift tap
  // until we observe Shift up. Keep existing multi-modifier gestures.
  if (!(newFlags & NSEventModifierFlagShift)) {
    shiftUsedByKey_ = NO;
  } else if (shiftUsedByKey_ && newFlags == NSEventModifierFlagShift) {
    return NO;
  }
  if (~modifierFlags_ & newFlags) {
    // New modifier key is pressed: overwrite |modifierFlags_|.
    // Consider the case as follows:
    // 1. shift and control is pressed
    // 2. only control is released
    // 3. alt is newly pressed
    // At that time, modifierFlags_ should be shift+alt.
    modifierFlags_ = newFlags | heldShiftSides_;
  }
  // If new modifier key is not pressed (i.e. some keys are released),
  // we do not update |modifierFlags_| at that time.  |modifierFlags_|
  // will become 0 when all modifier keys are released.

  if (newFlags != 0) {
    // The user is still pressing some modifier keys.
    return NO;
  }
  if (newFlags == 0 && modifierFlags_ == 0) {
    // The user released modifier keys but modifierFlags_ are already cleared.
    // Ex: Shift -> a (send Shift-a) -> release a -> release Shift (here)
    return NO;
  }

  [self addModifierFlags:modifierFlags_ toMozcKeyEvent:keyEvent];
  modifierFlags_ = 0;
  return YES;
}

- (void)updateCommandBindings:(const mozc::commands::Output *)output {
  pendingChordSides_ = 0;
  chordAmbiguous_ = NO;
  commandBindings_.clear();
  if (output && output->consumed() && output->preedit().segment_size() > 0) {
    const auto &bindings = output->mac_command_binding();
    commandBindings_.assign(bindings.begin(), bindings.end());
  }
}

- (BOOL)matchCommandChord:(NSEvent *)event toMozcKeyEvent:(KeyEvent *)keyEvent {
  const NSUInteger flags = ChordFlags(event.modifierFlags, [event isARepeat] ? 0 : pendingChordSides_);
  if (commandBindings_.empty() || event.type != NSEventTypeKeyDown ||
      (flags & NSEventModifierFlagDeviceIndependentFlagsMask & ~kAllowedChord)) {
    return NO;
  }
  NSString *chars = event.charactersIgnoringModifiers;
  if (chars.length != 1) return NO;
  unichar letter = [chars characterAtIndex:0];
  if (letter >= 'A' && letter <= 'Z') letter += 'a' - 'A';
  if (letter < 'a' || letter > 'z') return NO;

  // A side-specific shortcut still requires an exact advertised match.
  KeyEvent chord;
  chord.set_key_code(letter);
  chord.add_modifier_keys(KeyEvent::MAC_COMMAND);
  const NSUInteger sides = flags & kCommandSides;
  if (sides == NX_DEVICELCMDKEYMASK) chord.add_modifier_keys(KeyEvent::LEFT_MAC_COMMAND);
  if (sides == NX_DEVICERCMDKEYMASK) chord.add_modifier_keys(KeyEvent::RIGHT_MAC_COMMAND);
  [self addModifierFlags:flags toMozcKeyEvent:&chord];
  if (!mozc::KeyEventUtil::IsMacCommandChord(chord)) return NO;
  for (const auto info : mozc::KeyEventUtil::GetKeyInformationLookupCandidates(chord)) {
    if (std::find(commandBindings_.begin(), commandBindings_.end(), info) !=
        commandBindings_.end()) {
      *keyEvent = chord;
      return YES;
    }
  }
  return NO;
}

- (BOOL)isModeSwitchingKey:(NSEvent *)event {
  NSUInteger keyCode = [event keyCode];
  return keyCode == kVK_JIS_Eisu || keyCode == kVK_JIS_Kana;
}

- (BOOL)getMozcKeyCodeFromKeyEvent:(NSEvent *)event toMozcKeyEvent:(KeyEvent *)keyEvent {
  // This method uses |charactersIgnoringModifiers| basically but uses
  // |characters| if its modifier is only Shift.
  // For example:
  // \C-a   => CTRL + a  where characters = "\x01"
  // \S-a   => A         where characters = "\x41"
  // \C-S-a => CTRL + SHIFT + a where characters = "\x61"
  // \C-[   => Ctrl + [  where characters = "\x1b"
  // \S-[   => {         where characters = "\x7b"
  // \C-S-[ => CTRL + SHIFT + [ where characters = "\x5b"
  //
  // The main reason to do this is to avoid the confusion between \C-[
  // and ESC.
  //
  // There should be discussion like \C-S-a => CTRL + A instead of
  // CTRL + SHIFT + a, but we're not doing this currently because
  // Mozc must have keyboard layout information like "\S-[ => {" for
  // the case of input is symbol.

  if ([event type] == NSEventTypeFlagsChanged) {
    // The tap recognizer resets itself during Command gestures. Capture the
    // chord transition separately and restore only that state afterwards.
    const NSUInteger flags = event.modifierFlags;
    const bool tracking = !commandBindings_.empty() && (flags & kChordKeys);
    const NSUInteger sides = tracking && !chordAmbiguous_
                                 ? ChordPress(pendingChordSides_, event.keyCode, flags)
                                 : 0;
    const BOOL handled = [self handleModifierFlagsChange:event toMozcKeyEvent:keyEvent];
    pendingChordSides_ = sides;
    chordAmbiguous_ = tracking && !sides;
    return handled;
  } else {
    modifierFlags_ = 0;
    const NSUInteger flags = [event modifierFlags];
    lastWasCommandOnly_ = (flags & NSEventModifierFlagCommand) && !(flags & kGestureFlags);
    shiftUsedByKey_ = (flags & NSEventModifierFlagShift) != 0;
    if (!shiftUsedByKey_ || (flags & kShiftSides)) {
      heldShiftSides_ = shiftUsedByKey_ ? flags & kShiftSides : 0;
    }
    if (flags & NSEventModifierFlagCommand) {
      suppressGesture_ = YES;
      const BOOL matched = [self matchCommandChord:event toMozcKeyEvent:keyEvent];
      pendingChordSides_ = 0;
      chordAmbiguous_ = YES;
      return matched;
    }
    pendingChordSides_ = 0;
    chordAmbiguous_ = NO;
    if (!(flags & kGestureFlags)) suppressGesture_ = NO;
  }

  NSString *inputString = [event characters];
  NSString *inputStringRaw = [event charactersIgnoringModifiers];
  if ([inputString length] == 0) {
    return NO;
  }

  NSUInteger nsModifiers = [event modifierFlags];
  // strip caps lock effects.
  nsModifiers &= (~NSEventModifierFlagCapsLock & NSEventModifierFlagDeviceIndependentFlagsMask);
  unsigned short keyCode = [event keyCode];
  unichar inputChar = [((nsModifiers == NSEventModifierFlagShift) ? inputString : inputStringRaw)
      characterAtIndex:0];
  std::map<unsigned short, KeyEvent::SpecialKey>::const_iterator sp_iter =
      kSpecialKeyMap->find(keyCode);
  if (sp_iter != kSpecialKeyMap->end()) {
    keyEvent->set_special_key(sp_iter->second);
  } else {
    std::map<unichar, KeyEvent::SpecialKey>::const_iterator spc_iter =
        kSpecialCharMap->find(inputChar);
    if (spc_iter != kSpecialCharMap->end()) {
      keyEvent->set_special_key(spc_iter->second);
    } else if (isgraph(inputChar)) {
      keyEvent->set_key_code(inputChar);
    } else if (inputChar == kYenMark) {
      keyEvent->set_key_code('\\');
    }

    // fill kana "key_string" if mode is kana.
    if (inputMode_ == KANA && !keyEvent->has_special_key()) {
      std::map<unsigned short, const char *>::const_iterator kana_iter;
      if (nsModifiers == NSEventModifierFlagShift && kKanaMapShift &&
          (kana_iter = kKanaMapShift->find(keyCode)) != kKanaMapShift->end()) {
        keyEvent->set_key_string(kana_iter->second);
      } else if (kKanaMap && (kana_iter = kKanaMap->find(keyCode)) != kKanaMap->end()) {
        keyEvent->set_key_string(kana_iter->second);
      }
    }
  }

#ifdef DEBUG
  // We enclose this logging with DEBUG explicitly because we found
  // that stringWithFormat is sometimes not trustworthy and DLOG(INFO)
  // will compute the string-to-be-logged even in production.
  LOG(INFO) << [[NSString stringWithFormat:@"%@", event] UTF8String] << " -> "
            << keyEvent->DebugString();
#endif  // DEBUG

  if (nsModifiers == NSEventModifierFlagShift && !keyEvent->has_special_key()) {
    // If only the modifier is Shift and |keyEvent| is not normal key,
    // don't put any modifiers.
    return YES;
  }
  [self addModifierFlags:(nsModifiers | heldShiftSides_) toMozcKeyEvent:keyEvent];
  return YES;
}

@end

// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_FCITX5_SURROUNDING_ACCESS_H_
#define MOZC_UNIX_FCITX5_SURROUNDING_ACCESS_H_

#include <fcitx-utils/capabilityflags.h>
#include <fcitx/inputcontext.h>

namespace mozc::fcitx5 {

// One input context, no text copy. Owns a notification only until a live
// Bridge consumes it. A replacement Bridge must wait for another update.
class SurroundingAccess final {
  using Flag = fcitx::CapabilityFlag;
  using Flags = fcitx::CapabilityFlags;
  static constexpr Flags kRestricted{
      Flag::Password, Flag::Disable, Flag::Sensitive, Flag::Terminal,
      Flag::Email, Flag::Url, Flag::Digit, Flag::Number, Flag::Dialable};

 public:
  static bool MayRead(Flags flags) {
    return flags.test(Flag::SurroundingText) && !(flags & kRestricted);
  }

  // A structured field can still support ordinary surrounding-text edits.
  // It cannot open a free-form correction feedback session.
  static bool FreeForm(Flags flags) {
    constexpr Flags typed{Flag::Alpha, Flag::Name, Flag::Date, Flag::Time};
    return !(flags & (kRestricted | typed));
  }

  void Update(const fcitx::InputContext& ic, bool active) {
    const auto flags = ic.capabilityFlags();
    // After explicit withdrawal, even a field without a Sensitive hint
    // can replace the buffer while we have no permission to read it.
    // Treat that notification exactly like one from a restricted field.
    // A later grant plus setCursor cannot authorize that text.
    if ((flags & kRestricted) ||
        (state_ == State::kRevoked && !MayRead(flags))) {
      state_ = State::kRestricted;
      return;
    }
    if (state_ == State::kRestricted) {
      // Fcitx reports setCursor and setText identically. Even across reset,
      // a position-only update can reuse the previous field's buffer. Wait
      // for evidence that it was discarded, without invalidating shared data.
      if (!active || !ic.hasFocus() || !MayRead(flags) || !Cleared(ic)) return;
    }
    // A Wayland frontend can supply authorized context before focus-in.
    // GTK can send its first update before granting SurroundingText. Keep
    // only that fact, and only for the active, focused input method.
    if (MayRead(flags)) {
      state_ = State::kReady;
    } else {
      state_ = active && ic.hasFocus() ? State::kPending : State::kNone;
    }
  }

  // A toolkit can deliver PRIVATE, spelling and keyboard hints in one
  // capability update. These advisory flags cannot change the document,
  // the transport of preedit, or our authority to read surrounding text.
  // Keep all purpose flags, presentation channels and unknown bits.
  static Flags ContextChanges(Flags before, Flags after) {
    constexpr Flags advisory{
        Flag::SpellCheck, Flag::NoSpellCheck, Flag::WordCompletion,
        Flag::Lowercase, Flag::Uppercase, Flag::UppercaseWords,
        Flag::UppwercaseSentences, Flag::NoAutoUpperCase,
        Flag::NoOnScreenKeyboard};
    return (before ^ after) & ~advisory;
  }

  // Only privacy changed in this free-form field. The client may also
  // withdraw surrounding text or update its advisory hints at this boundary.
  static bool PrivacyTransition(Flags before, Flags after) {
    const auto changed = ContextChanges(before, after);
    return (changed == Flags(Flag::Sensitive) ||
            changed == (Flags(Flag::Sensitive) | Flag::SurroundingText)) &&
           FreeForm(before & ~Flags(Flag::Sensitive));
  }

  enum class Change { kContinue, kGrant, kReset };

  Change Capabilities(Flags before, const fcitx::InputContext& ic, bool active) {
    const auto after = ic.capabilityFlags();
    const bool active_and_focused = active && ic.hasFocus();
    // The frontend may have cleared its cache before restoring permission.
    // Inspect only the now-authorized empty/invalid state. Reopening the
    // field is NOT a surrounding update: a later notification is required.
    if (state_ == State::kRestricted && !MayRead(before) && MayRead(after) &&
        active_and_focused && Cleared(ic)) {
      state_ = State::kNone;
    }
    const auto changed = ContextChanges(before, after);
    if (changed == Flags(Flag::SurroundingText) && MayRead(after)) {
      if (state_ == State::kPending) {
        state_ = active_and_focused ? State::kReady : State::kNone;
      }
      return Change::kGrant;
    }
    if (before.test(Flag::SurroundingText) &&
        !after.test(Flag::SurroundingText) && state_ != State::kRestricted) {
      state_ = State::kRevoked;
    }
    if (changed == Flags(Flag::SurroundingText) && !MayRead(before)) {
      // Toggling the bit in an already restricted field changes no access.
      Discard();
      return Change::kContinue;
    }
    // Never carry a free-form session revision into a structured field.
    if ((changed & (kRestricted | Flag::SurroundingText)) ||
        FreeForm(before) != FreeForm(after)) {
      Discard();
      return Change::kReset;
    }
    CancelPending();
    return Change::kContinue;
  }

  void CancelPending() {
    if (state_ == State::kPending) state_ = State::kNone;
  }
  void Discard() {
    if (state_ == State::kPending || state_ == State::kReady) {
      state_ = State::kNone;
    }
  }
  // A missed report may have a current caret. A quarantined buffer can
  // still hold private data and cannot certify a selection collapse.
  bool quarantined() const { return state_ == State::kRestricted; }

  // A focus label may inspect the public caret without consuming the
  // one-shot report reserved for the first conversion request.
  bool ready() const { return state_ == State::kReady; }

  bool Take() {
    if (state_ != State::kReady) return false;
    state_ = State::kNone;
    return true;
  }

 private:
  static bool Cleared(const fcitx::InputContext& ic) {
    const auto& text = ic.surroundingText();
    return !text.isValid() || text.text().empty();
  }

  enum class State { kNone, kPending, kReady, kRevoked, kRestricted };
  State state_ = State::kNone;
};

}  // namespace mozc::fcitx5
#endif  // MOZC_UNIX_FCITX5_SURROUNDING_ACCESS_H_

// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_COMMON_SURROUNDING_TEXT_H_
#define MOZC_UNIX_COMMON_SURROUNDING_TEXT_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "protocol/commands.pb.h"

namespace mozc::unix_frontend {

// Presentation is not edit authority. A reverse conversion can retain the
// selection until commit. Undo may request a validated deletion.
enum class EditOrigin { kOrdinary, kReconversion, kUndo };

// An owned snapshot. Positions are Unicode code points, never bytes or UTF-16
// units. Only the reconversion command may carry selection_text to the server.
struct SurroundingText {
  std::string preceding_text;
  std::string selection_text;
  std::string following_text;
  int32_t deletion_offset = 0;
  uint32_t deletion_length = 0;
  // Protocol offsets can bisect a displayed character. Keep the exact
  // positions for structural checks. Never round an edit.
  bool splits_grapheme = false;
  // A truncated window is not evidence of a document boundary. In particular
  // Undo may consume exactly the entire known prefix or suffix.
  bool preceding_clipped = false;
  bool following_clipped = false;
  // Absolute within this notification, before the 128-scalar context cut.
  uint32_t start = 0;
  uint32_t reported_length = 0;
  // Local change detector for text outside the two bounded windows. Never
  // persist or transmit it. A mismatch vetoes a stale panel. Equality alone
  // is not edit authority (collisions and unreported edits are possible).
  size_t clipped_context_tag = 0;
  bool operator==(const SurroundingText&) const = default;
};

// Call only with an actual snapshot for this focus, after the platform privacy
// and capability checks. Missing text must not be treated as a blank document.
std::optional<SurroundingText> SplitSurroundingText(std::string_view text,
                                                    uint32_t cursor,
                                                    uint32_t anchor);

// Reject cursor/selection endpoints inside a unit for all IM operations.
// Frontends separately retain the fact of a selection to suppress a fallback
// space even when the document itself cannot be used.
std::optional<SurroundingText> EditableSurroundingText(std::string_view text,
                                                       uint32_t cursor,
                                                       uint32_t anchor);

// Fill a fresh context for an ordinary key, never a timer. The caller supplies
// focus revision and platform field policy. No selection is forwarded.
void FillKeyContext(const SurroundingText& text, commands::Context* context);

// A lost first reply cannot tell us which command the server resolved. Only
// suppress the physical key that could replace an observed selection in
// Japanese input. Never use this to override an explicit server response.
bool ProtectSelectionOnKeyFailure(const commands::KeyEvent& key,
                                  bool has_selection);

// Both an explicit reconversion and selection-aware Space depend on the
// selection at the time the triggering key was sent.
bool IsReconversionRequest(const commands::Output& output);

// A declined panel conversion has no editable content. The notice stores
// neither text nor a token that could authorize a later replacement.
class ReconversionNotice {
 public:
  enum class Action { kContinue, kKeep, kDismiss, kDismissAndContinue };
  const char* Show(bool japanese, bool panel_enabled = true);
  // Selection updates are independent of the user's acknowledgement.
  // Only a confirmed caret ends selection protection. A duplicate, an
  // invalid report or even a different selection cannot authorize Enter
  // to overwrite text. Reset/focus changes still clear the entire panel.
  bool ObserveCaret(bool valid, bool selected) {
    return valid && !selected && Clear();
  }
  bool Clear();
  bool visible() const { return visible_; }
  // A live panel and its refusal must agree about confirmation keys.
  static Action ClassifyKey(const commands::KeyEvent& key);
  Action Key(const commands::KeyEvent& key) const {
    return visible_ ? ClassifyKey(key) : Action::kContinue;
  }

 private:
  bool visible_ = false;
};

// Validate both sides of an Undo deletion in code points. Deletion across
// the cursor also requires the frontend to have honored the commit cursor.
bool CanDelete(const SurroundingText& text,
               const commands::DeletionRange& range);

// One undoable commit in the current editable field. Keep only the bounded
// committed span, never a copy of the surrounding document. A pending commit
// that could not be verified must not be mistaken for a preedit-only undo.
class CommitUndo {
 public:
  // An unverified commit is different from a preedit-only operation.
  // Refuse both request and application without retaining the commit text.
  void MarkUnverified() {
    *this = {};
    pending_ = true;
  }
  // If the surrounding notification changed while processing a key, a
  // matching commit suffix may now refer to a different occurrence. Leave
  // ordinary keys and preedit-only Undo requests alone.
  void RejectStaleRequest(const commands::Output& output);

  // A commit request is not proof of acceptance. Predict the shape
  // before dispatch. Keep no copy of the original document or selection.
  void Record(const commands::Result& result, bool supports_cursor,
              const std::optional<SurroundingText>& before);
  bool awaiting_undo() const { return length_ > 0; }
  void Observe(const std::optional<SurroundingText>& after);
  bool CanRequest(const SurroundingText& text, bool has_preedit) const;
  bool CanApply(const SurroundingText& text,
                const commands::DeletionRange& range) const;

 private:
  bool Matches(const SurroundingText& text) const;
  size_t ContextTag(std::string_view before, std::string_view after) const;
  size_t context_tag_ = 0;
  bool pending_ = false;
  bool observed_caret_ = false;
  uint32_t expected_caret_ = 0;
  uint32_t expected_length_ = 0;
  int32_t length_ = 0;
  int32_t offset_ = 0;
  std::string left_;
  std::string right_;
};

// Only kReplace authorizes deletion. A consumed no-op leaves the session
// usable. A conflicting reply must retire it before the next key.
enum class ReconversionReply { kRefused, kReplace, kInvalid };
ReconversionReply ClassifyReconversionReply(const commands::Output& output);

}  // namespace mozc::unix_frontend

#endif  // MOZC_UNIX_COMMON_SURROUNDING_TEXT_H_

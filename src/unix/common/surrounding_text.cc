// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/common/surrounding_text.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

#include "absl/hash/hash.h"
#include "base/strings/grapheme_boundary.h"
#include "base/strings/unicode.h"
#include "protocol/commands.pb.h"

namespace mozc::unix_frontend {
namespace {

// Largest supported Zenz context per direction. Linux uses the generic context
// fallback, so never retain or pass an entire document for a single keystroke.
constexpr uint32_t kContextLimit = 128;
// Match the reverse converter's exclusive byte limit. Never truncate a
// selection: that would let the application delete more than was converted.
constexpr size_t kReverseByteLimit = 600;

bool CanDeleteRange(const SurroundingText& text, int32_t offset,
                    int32_t length) {
  if (text.splits_grapheme || text.deletion_length || length <= 0) {
    return false;
  }
  const int64_t left = -static_cast<int64_t>(offset);
  const int64_t right = length - left;
  const size_t available = strings::CharsLen(text.preceding_text);
  if (left < 0 || right < 0 || static_cast<size_t>(left) > available ||
      static_cast<size_t>(right) > strings::CharsLen(text.following_text)) {
    return false;
  }
  const auto before =
      strings::Utf8Substring(text.preceding_text, 0, available - left);
  const auto after = strings::Utf8Substring(text.following_text, 0, right);
  if (!strings::IsGraphemeBoundary(text.preceding_text, before.size()) ||
      !strings::IsGraphemeBoundary(text.following_text, after.size())) {
    return false;
  }
  const auto rest = std::string_view(text.following_text).substr(after.size());
  if ((before.empty() && !text.preceding_clipped) ||
      (rest.empty() && !text.following_clipped)) {
    return true;
  }
  // The deletion leaves a caret at the join. A known edge on either
  // side before deletion is insufficient if the neighbors now combine.
  return !before.empty() && !rest.empty() &&
         strings::IsGraphemeBoundaryBetween(before, rest);
}

}  // namespace

std::optional<SurroundingText> SplitSurroundingText(std::string_view text,
                                                    uint32_t cursor,
                                                    uint32_t anchor) {
  const uint32_t start = std::min(cursor, anchor);
  const uint32_t end = std::max(cursor, anchor);
  if (end > text.size() || end - start >= kReverseByteLimit ||
      text.find('\0') != std::string_view::npos ||
      !strings::IsValidUtf8(text)) {
    return std::nullopt;
  }
  const size_t reported = strings::CharsLen(text);
  if (end > reported || reported > std::numeric_limits<uint32_t>::max()) {
    return std::nullopt;
  }
  const uint32_t left = std::min(start, kContextLimit);
  const auto window = strings::Utf8Substring(text, start - left);
  const auto prefix = strings::Utf8Substring(window, 0, left);
  const size_t first = text.size() - window.size() + prefix.size();
  const auto selection =
      strings::Utf8Substring(text.substr(first), 0, end - start);
  // A replacement character denotes an embedded object. A text-only IME
  // cannot restore it when conversion is cancelled.
  if (selection.size() >= kReverseByteLimit ||
      selection.find("\uFFFC") != std::string_view::npos) {
    return std::nullopt;
  }
  const size_t last = first + selection.size();
  const auto following = text.substr(last);
  const size_t right_bytes =
      strings::Utf8Substring(following, 0, kContextLimit).size();
  // The transport cap is in code points. Move only the outer edges of the
  // context inward; an exact edit must never consume extra document text.
  const auto preceding = text.substr(0, first);
  const auto before = strings::CompleteSuffix(preceding, prefix.size());
  const auto after = strings::CompletePrefix(following, right_bytes);
  const auto head = preceding.substr(0, preceding.size() - before.size());
  const auto tail = following.substr(after.size());
  return SurroundingText{
      .preceding_text = std::string(before),
      .selection_text = std::string(selection),
      .following_text = std::string(after),
      .deletion_offset = -static_cast<int32_t>(cursor - start),
      .deletion_length = end - start,
      .splits_grapheme = !strings::IsGraphemeBoundary(text, first) ||
                         (first != last &&
                          (!strings::IsGraphemeBoundary(text, last) ||
                           !strings::IsGraphemeBoundaryBetween(preceding,
                                                               following))),
      .preceding_clipped = before.size() != preceding.size(),
      .following_clipped = after.size() != following.size(),
      .start = start,
      .reported_length = static_cast<uint32_t>(reported),
      .clipped_context_tag =
          head.empty() && tail.empty() ? 0 : absl::HashOf(head, tail),
  };
}

std::optional<SurroundingText> EditableSurroundingText(std::string_view text,
                                                       uint32_t cursor,
                                                       uint32_t anchor) {
  auto window = SplitSurroundingText(text, cursor, anchor);
  if (window && window->splits_grapheme) return std::nullopt;
  return window;
}

void FillKeyContext(const SurroundingText& text, commands::Context* context) {
  if (text.splits_grapheme || context->is_private_input() ||
      context->input_field_type() != commands::Context::NORMAL) {
    return;
  }
  context->set_preceding_text(text.preceding_text);
  context->set_following_text(text.following_text);
  context->set_mitsume_context_policy(text.deletion_length == 0
                                          ? commands::Context::MITSUME_ALLOWED
                                          : commands::Context::MITSUME_BLOCKED);
}

bool ProtectSelectionOnKeyFailure(const commands::KeyEvent& key,
                                  bool has_selection) {
  return has_selection && key.activated() &&
         (key.mode() == commands::HIRAGANA ||
          key.mode() == commands::FULL_KATAKANA ||
          key.mode() == commands::HALF_KATAKANA) &&
         !key.has_key_code() &&
         key.special_key() == commands::KeyEvent::SPACE &&
         key.modifier_keys_size() == 0 && key.modifiers() == 0;
}

const char* ReconversionNotice::Show(bool japanese, bool panel_enabled) {
  visible_ = true;
  if (!panel_enabled) {
    return japanese ? "再変換には選択文字を本文に残す設定が必要です。Enter または Esc で閉じます"
                    : "Enable retained selection for reconversion. Press Enter or Esc to dismiss.";
  }
  return japanese ? "選択範囲を確認できません。Enter または Esc で閉じます"
                  : "Selection unavailable. Press Enter or Esc to dismiss.";
}

bool ReconversionNotice::Clear() { return std::exchange(visible_, false); }

ReconversionNotice::Action ReconversionNotice::ClassifyKey(
    const commands::KeyEvent& key) {
  if (!key.has_key_code() && !key.modifier_keys_size() && !key.modifiers()) {
    using K = commands::KeyEvent;
    const auto sym = key.special_key();
    if (sym == K::ENTER || sym == K::ESCAPE) return Action::kDismiss;
    // A conversion or character-form choice belongs to this panel. It
    // cannot turn a failed request into a commit in the application.
    if (sym == K::SPACE || sym == K::HENKAN ||
        (sym >= K::F6 && sym <= K::F10)) {
      return Action::kKeep;
    }
  }
  // Editing, navigation and shortcuts proceed normally on the first key.
  return Action::kDismissAndContinue;
}

bool IsReconversionRequest(const commands::Output& output) {
  const auto& command = output.callback().session_command();
  return command.has_type() &&
         (command.type() == commands::SessionCommand::CONVERT_REVERSE ||
          command.type() ==
              commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
}

bool CanDelete(const SurroundingText& text,
               const commands::DeletionRange& range) {
  return range.has_offset() &&
         CanDeleteRange(text, range.offset(), range.length());
}

void CommitUndo::RejectStaleRequest(const commands::Output& output) {
  const auto& action = output.callback().session_command();
  if (pending_ && action.type() == commands::SessionCommand::UNDO) {
    MarkUnverified();
  }
}

void CommitUndo::Record(const commands::Result& result, bool supports_cursor,
                        const std::optional<SurroundingText>& before) {
  MarkUnverified();
  const std::string_view value = result.value();
  const int64_t right = -static_cast<int64_t>(result.cursor_offset());
  // With identical old and new text, refusal and acceptance produce the
  // same observable state. Do not turn Undo into deletion of the old word.
  if (!before || before->splits_grapheme || before->selection_text == value ||
      result.type() != commands::Result::STRING || value.empty() ||
      value.size() > 8 * kContextLimit || right < 0 || right > kContextLimit ||
      (right && !supports_cursor) || value.find('\0') != value.npos ||
      value.find("\uFFFC") != value.npos || !strings::IsValidUtf8(value)) {
    return;
  }
  const int32_t length = static_cast<int32_t>(strings::CharsLen(value));
  const int64_t left = length - right;
  if (left < 0 || left > kContextLimit) return;
  const int64_t expected = static_cast<int64_t>(before->reported_length) -
                           before->deletion_length + length;
  const int64_t caret = before->start + left;
  if (expected > std::numeric_limits<uint32_t>::max() ||
      caret + right > expected) return;
  expected_length_ = static_cast<uint32_t>(expected);
  expected_caret_ = static_cast<uint32_t>(caret);
  length_ = length;
  offset_ = -static_cast<int32_t>(left);
  left_ = strings::Utf8Substring(value, 0, left);
  right_ = value.substr(left_.size());
  context_tag_ = ContextTag(before->preceding_text, before->following_text);
}

// Compare only the portion that can still fit around the committed span.
// A different window (e.g. the next line) can have the same cursor, size
// and word. A process-local mismatch vetoes Undo. Never persist the tag,
// send it to the server, or treat it as proof that a commit was accepted.
size_t CommitUndo::ContextTag(std::string_view before,
                              std::string_view after) const {
  const size_t preceding = strings::CharsLen(before);
  const size_t left_budget = kContextLimit - strings::CharsLen(left_);
  const size_t right_budget = kContextLimit - strings::CharsLen(right_);
  if (preceding > left_budget) {
    const size_t skip =
        strings::Utf8Substring(before, 0, preceding - left_budget).size();
    before = strings::CompleteSuffix(before, before.size() - skip);
  }
  after = strings::CompletePrefix(
      after, strings::Utf8Substring(after, 0, right_budget).size());
  return absl::HashOf(before, after);
}

void CommitUndo::Observe(const std::optional<SurroundingText>& after) {
  if (!awaiting_undo()) return;
  // Some applications select the newly committed span before collapsing
  // at its caret. A later selection, move or rejected edit retires it.
  if (after && after->deletion_length && !observed_caret_ &&
      !after->splits_grapheme && after->reported_length == expected_length_ &&
      after->start == expected_caret_ - static_cast<uint32_t>(-offset_) &&
      after->deletion_length == static_cast<uint32_t>(length_) &&
      after->selection_text.size() == left_.size() + right_.size() &&
      after->selection_text.starts_with(left_) &&
      after->selection_text.ends_with(right_) &&
      ContextTag(after->preceding_text, after->following_text) == context_tag_) {
    return;
  }
  if (!after || !Matches(*after)) {
    MarkUnverified();
    return;
  }
  observed_caret_ = true;
}

bool CommitUndo::Matches(const SurroundingText& text) const {
  if (!awaiting_undo() || text.start != expected_caret_ ||
      text.reported_length != expected_length_ ||
      !text.preceding_text.ends_with(left_) ||
      !text.following_text.starts_with(right_)) {
    return false;
  }
  std::string_view before = text.preceding_text;
  std::string_view after = text.following_text;
  before.remove_suffix(left_.size());
  after.remove_prefix(right_.size());
  if (ContextTag(before, after) != context_tag_) return false;
  // A suffix match may now be a combining mark attached to another base.
  // Check the same range before asking the server to roll back learning.
  return CanDeleteRange(text, offset_, length_);
}

bool CommitUndo::CanRequest(const SurroundingText& text,
                            bool has_preedit) const {
  // Session::Undo mutates learning before returning its DeletionRange.
  // Check the application text before issuing the command, even when the
  // application has changed to a different string of exactly the same size.
  return pending_ ? Matches(text)
                  : has_preedit && !text.deletion_length && !text.splits_grapheme;
}

bool CommitUndo::CanApply(const SurroundingText& text,
                          const commands::DeletionRange& range) const {
  return range.has_offset() && Matches(text) && range.offset() == offset_ &&
         range.length() == length_;
}

ReconversionReply ClassifyReconversionReply(const commands::Output& output) {
  using Reply = ReconversionReply;
  if (!output.consumed() || output.error_code() != commands::Output::SESSION_SUCCESS ||
      output.has_result() || output.has_deletion_range() || output.has_callback()) {
    return Reply::kInvalid;
  }
  if (!output.has_preedit()) {
    return output.has_command_sequence_resume_generation() ||
                   output.has_candidate_window() || output.has_all_candidate_words()
               ? Reply::kInvalid
               : Reply::kRefused;
  }
  // A partial display is not enough to justify deleting the selection.
  // In particular a C-string frontend would stop at the first NUL.
  const auto& preedit = output.preedit();
  if (!preedit.IsInitialized()) return Reply::kInvalid;
  uint64_t length = 0;
  for (const auto& segment : preedit.segment()) {
    const std::string_view value = segment.value();
    if (!strings::IsValidUtf8(value) ||
        value.find_first_of("\0\r\n", 0, 3) != std::string_view::npos ||
        value.find("\uFFFC") != std::string_view::npos) {
      return Reply::kInvalid;
    }
    // IBus builds attribute ranges from value_length, while Fcitx derives
    // byte offsets from the text itself. Require a single valid snapshot.
    if (segment.value_length() != strings::CharsLen(value)) return Reply::kInvalid;
    length += segment.value_length();
  }
  if (length == 0 || preedit.cursor() > length ||
      preedit.highlighted_position() > length) {
    return Reply::kInvalid;
  }
  return Reply::kReplace;
}

}  // namespace mozc::unix_frontend

// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/common/surrounding_text.h"

#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "protocol/commands.pb.h"
#include "testing/gunit.h"

namespace mozc::unix_frontend {
namespace {

TEST(SurroundingTextTest, ClippedEditsVetoMatchingLengthAndSelection) {
  const std::string padding(128, 'a');
  const std::string center = padding + "東京" + padding;
  for (uint32_t cursor : {129u, 131u}) {
    const auto view = [&](const std::string& prefix, const std::string& suffix) {
      return EditableSurroundingText(prefix + center + suffix, cursor,
                                     260u - cursor);
    };
    const auto initial = view("前", "後");
    ASSERT_TRUE(initial);
    ASSERT_TRUE(initial->preceding_clipped && initial->following_clipped);
    EXPECT_EQ(initial->selection_text, "東京");
    EXPECT_TRUE(initial == view("前", "後"));
    for (const auto& changed : {view("先", "後"), view("前", "末")}) {
      ASSERT_TRUE(changed);
      EXPECT_EQ(changed->reported_length, initial->reported_length);
      EXPECT_EQ(changed->preceding_text, initial->preceding_text);
      EXPECT_EQ(changed->following_text, initial->following_text);
      EXPECT_EQ(changed->selection_text, initial->selection_text);
      EXPECT_FALSE(changed == initial);
      commands::Context context;
      FillKeyContext(*changed, &context);
      EXPECT_EQ(context.preceding_text(), padding);
      EXPECT_EQ(context.following_text(), padding);
    }
  }
}

TEST(SurroundingTextTest, UnavailablePanelOnlyOwnsUnmodifiedChoices) {
  using K = commands::KeyEvent;
  using Action = ReconversionNotice::Action;
  ReconversionNotice notice;
  K key;
  key.set_special_key(K::ENTER);
  EXPECT_EQ(notice.Key(key), Action::kContinue);
  EXPECT_NE(std::string(notice.Show(true)), std::string(notice.Show(false)));
  for (auto sym : {K::ENTER, K::ESCAPE}) {
    key.set_special_key(sym);
    EXPECT_EQ(notice.Key(key), Action::kDismiss);
  }
  for (auto sym : {K::F6, K::F7, K::F8, K::F9, K::F10, K::SPACE, K::HENKAN}) {
    key.set_special_key(sym);
    EXPECT_EQ(notice.Key(key), Action::kKeep);
  }
  key.set_special_key(K::LEFT);
  EXPECT_EQ(notice.Key(key), Action::kDismissAndContinue);
  key.set_special_key(K::ENTER);
  key.add_modifier_keys(K::CTRL);
  EXPECT_EQ(notice.Key(key), Action::kDismissAndContinue);
  key.Clear();
  key.set_key_code('a');
  EXPECT_EQ(notice.Key(key), Action::kDismissAndContinue);
  EXPECT_TRUE(notice.Clear());
  EXPECT_FALSE(notice.Clear());
  key.set_special_key(K::ENTER);
  EXPECT_EQ(notice.Key(key), Action::kContinue);
}

TEST(SurroundingTextTest, OnlyPlainSpaceInJapaneseInputCanSuppressPassThrough) {
  commands::KeyEvent key;
  key.set_activated(true);
  key.set_special_key(commands::KeyEvent::SPACE);
  for (auto mode :
       {commands::HIRAGANA, commands::FULL_KATAKANA, commands::HALF_KATAKANA}) {
    key.set_mode(mode);
    EXPECT_TRUE(ProtectSelectionOnKeyFailure(key, true));
    EXPECT_FALSE(ProtectSelectionOnKeyFailure(key, false));
  }
  for (auto mode :
       {commands::DIRECT, commands::HALF_ASCII, commands::FULL_ASCII}) {
    key.set_mode(mode);
    EXPECT_FALSE(ProtectSelectionOnKeyFailure(key, true));
  }
  key.set_mode(commands::HIRAGANA);
  key.set_activated(false);
  EXPECT_FALSE(ProtectSelectionOnKeyFailure(key, true));
  key.set_activated(true);
  for (auto mod : {commands::KeyEvent::CTRL, commands::KeyEvent::SHIFT,
                   commands::KeyEvent::ALT}) {
    key.add_modifier_keys(mod);
    EXPECT_FALSE(ProtectSelectionOnKeyFailure(key, true));
    key.clear_modifier_keys();
  }
  key.set_special_key(commands::KeyEvent::HENKAN);
  EXPECT_FALSE(ProtectSelectionOnKeyFailure(key, true));
}

TEST(SurroundingTextTest, AllCursorAnchorPairsUseCodePoints) {
  // Supplementary-plane characters, a combining mark and a ZWJ sequence
  // distinguish code points from UTF-8 bytes, UTF-16 units and graphemes.
  const std::vector<std::string> characters = {"a",  "𠮷",     "か", "\u3099",
                                               "👩", "\u200d", "💻", "。"};
  std::string text;
  std::vector<size_t> offsets = {0};
  for (const auto& c : characters) {
    text += c;
    offsets.push_back(text.size());
  }
  for (uint32_t cursor = 0; cursor < offsets.size(); ++cursor) {
    for (uint32_t anchor = 0; anchor < offsets.size(); ++anchor) {
      auto parts = SplitSurroundingText(text, cursor, anchor);
      ASSERT_TRUE(parts.has_value());
      const auto first = cursor < anchor ? cursor : anchor;
      const auto last = cursor < anchor ? anchor : cursor;
      EXPECT_EQ(parts->preceding_text, text.substr(0, offsets[first]));
      EXPECT_EQ(parts->selection_text,
                text.substr(offsets[first], offsets[last] - offsets[first]));
      EXPECT_EQ(parts->following_text, text.substr(offsets[last]));
      EXPECT_EQ(static_cast<int64_t>(cursor) + parts->deletion_offset, first);
      EXPECT_EQ(parts->deletion_length, last - first);
    }
  }
}

TEST(SurroundingTextTest, ExactCoordinatesNeverAuthorizePartialUnits) {
  const auto check = [](const std::string& unit, uint32_t count) {
    const std::string text = "前" + unit + "後";
    for (uint32_t inside = 2; inside < 1 + count; ++inside) {
      for (uint32_t edge : {1u, inside, 1u + count}) {
        EXPECT_FALSE(EditableSurroundingText(text, inside, edge));
        EXPECT_FALSE(EditableSurroundingText(text, edge, inside));
        const auto raw = SplitSurroundingText(text, inside, edge);
        ASSERT_TRUE(raw);
        commands::Context ctx;
        FillKeyContext(*raw, &ctx);
        EXPECT_FALSE(ctx.has_preceding_text());
        EXPECT_FALSE(ctx.has_following_text());
      }
    }
    const auto complete = EditableSurroundingText(text, 1 + count, 1);
    ASSERT_TRUE(complete);
    EXPECT_EQ(complete->deletion_offset, -static_cast<int32_t>(count));
    EXPECT_EQ(complete->deletion_length, count);
    EXPECT_EQ(complete->selection_text, unit);
  };
  check("か\u3099", 2);
  check("ﾊﾟ", 2);
  check("葛\U000E0100", 2);
  check("👩🏽‍💻", 4);
  check("🇯🇵", 2);
  check("क\u094Dष", 3);
  check("א\u05B7", 2);
  check("ع\u064E", 2);
  check("ก\u0E49", 2);
}

TEST(SurroundingTextTest, DeletionMustLeaveACaretBoundary) {
  // Both ends of "日" are boundaries. Deleting it would instead form a
  // flag, CRLF, Hangul syllable, emoji sequence or Indic conjunct.
  for (const auto& [text, start] :
       std::vector<std::pair<std::string, uint32_t>>{
           {"🇯日🇵", 1}, {"\r日\n", 1}, {"\u1100日\u1161", 1},
           {"👩\u200D日💻", 2}, {"क\u094D日ष", 2}}) {
    EXPECT_FALSE(EditableSurroundingText(text, start, start + 1));
    EXPECT_FALSE(EditableSurroundingText(text, start + 1, start));
    const auto snapshot = EditableSurroundingText(text, start + 1, start + 1);
    ASSERT_TRUE(snapshot);
    commands::DeletionRange range;
    range.set_offset(-1);
    range.set_length(1);
    EXPECT_FALSE(CanDelete(*snapshot, range));
    CommitUndo undo;
    commands::Result result;
    result.set_type(commands::Result::STRING);
    result.set_value("日");
    undo.Record(result, false, SplitSurroundingText(text, start, start + 1));
    EXPECT_FALSE(undo.CanRequest(*snapshot, false));
    EXPECT_FALSE(undo.CanApply(*snapshot, range));
  }
  EXPECT_TRUE(EditableSurroundingText("🇯🇵日🇰🇷", 2, 3));
  EXPECT_TRUE(EditableSurroundingText("前日後", 2, 1));
}

TEST(CommitUndoTest, ClippedNeighborsCannotProveACaretBoundary) {
  const std::string block(128, 'x');
  commands::DeletionRange range;
  range.set_offset(-128);
  range.set_length(128);
  const auto left = EditableSurroundingText("🇯" + block + "🇵", 129, 129);
  ASSERT_TRUE(left);
  EXPECT_TRUE(left->preceding_clipped);
  EXPECT_FALSE(CanDelete(*left, range));
  EXPECT_TRUE(CanDelete(*EditableSurroundingText(block + "🇵", 128, 128), range));
  range.set_offset(0);
  const auto right = EditableSurroundingText("🇯" + block + "🇵", 1, 1);
  ASSERT_TRUE(right);
  EXPECT_TRUE(right->following_clipped);
  EXPECT_FALSE(CanDelete(*right, range));
  EXPECT_TRUE(CanDelete(*EditableSurroundingText("🇯" + block, 1, 1), range));
}

TEST(SurroundingTextTest, TrimsOnlyOuterEdgesOfContext) {
  const std::string run(127, 'x');
  const std::string text = "か\u3099" + run + "選択" + run + "葛\U000E0100";
  for (uint32_t cursor : {129u, 131u}) {
    const auto parts = EditableSurroundingText(text, cursor, 260 - cursor);
    ASSERT_TRUE(parts);
    EXPECT_EQ(parts->preceding_text, run);
    EXPECT_EQ(parts->following_text, run);
    EXPECT_EQ(parts->selection_text, "選択");
    EXPECT_EQ(parts->deletion_length, 2);
    EXPECT_EQ(parts->deletion_offset, cursor == 129 ? 0 : -2);
    commands::Context context;
    FillKeyContext(*parts, &context);
    EXPECT_EQ(context.preceding_text(), run);
    EXPECT_EQ(context.following_text(), run);
    EXPECT_FALSE(context.verified_empty_surroundings());
  }
}

TEST(CommitUndoTest, RefusesPartialUndoBeforeChangingLearning) {
  CommitUndo undo;
  commands::Result result;
  result.set_type(commands::Result::STRING);
  result.set_value("\u3099");
  undo.Record(result, false, SplitSurroundingText("前か後", 2, 2));
  const auto text = EditableSurroundingText("前か\u3099後", 3, 3);
  ASSERT_TRUE(text);
  commands::DeletionRange range;
  range.set_offset(-1);
  range.set_length(1);
  EXPECT_FALSE(CanDelete(*text, range));
  EXPECT_FALSE(undo.CanRequest(*text, true));
  EXPECT_FALSE(undo.CanApply(*text, range));
  result.set_value("か\u3099");
  undo.Record(result, false, SplitSurroundingText("前後", 1, 1));
  range.set_offset(-2);
  range.set_length(2);
  EXPECT_TRUE(undo.CanRequest(*text, false));
  EXPECT_TRUE(undo.CanApply(*text, range));

  const auto right = EditableSurroundingText("前葛\U000E0100後", 1, 1);
  ASSERT_TRUE(right);
  result.set_value("葛");
  result.set_cursor_offset(-1);
  undo.Record(result, true, SplitSurroundingText("前後", 1, 1));
  range.set_offset(0);
  range.set_length(1);
  EXPECT_FALSE(CanDelete(*right, range));
  EXPECT_FALSE(undo.CanRequest(*right, false));
  EXPECT_FALSE(undo.CanApply(*right, range));
  result.set_value("葛\U000E0100");
  result.set_cursor_offset(-2);
  undo.Record(result, true, SplitSurroundingText("前後", 1, 1));
  range.set_length(2);
  EXPECT_TRUE(undo.CanApply(*right, range));
  range.clear_offset();
  EXPECT_FALSE(undo.CanApply(*right, range));
}

TEST(SurroundingTextTest, InvalidSnapshotIsNotAnEmptyDocument) {
  EXPECT_FALSE(SplitSurroundingText("あ", 2, 0));
  EXPECT_FALSE(SplitSurroundingText("あ", 0, 2));
  EXPECT_FALSE(
      SplitSurroundingText("あ", std::numeric_limits<uint32_t>::max(), 0));
  EXPECT_FALSE(SplitSurroundingText("\x80", 0, 0));
  EXPECT_FALSE(SplitSurroundingText("正常\xf0\x9f", 0, 0));
  EXPECT_FALSE(SplitSurroundingText(std::string("x\0y", 3), 0, 0));
  const auto blank = SplitSurroundingText("", 0, 0);
  ASSERT_TRUE(blank.has_value());
  commands::Context context;
  context.set_revision(42);
  FillKeyContext(*blank, &context);
  EXPECT_EQ(context.revision(), 42);
  EXPECT_TRUE(context.has_preceding_text());
  EXPECT_EQ(context.mitsume_context_policy(),
            commands::Context::MITSUME_ALLOWED);
  EXPECT_FALSE(context.verified_empty_surroundings());
}

TEST(SurroundingTextTest, BoundsBothSidesAndNeverForwardsSelection) {
  std::string side;
  for (int i = 0; i < 128; ++i) side += "𠮷";
  const auto parts =
      SplitSurroundingText("前" + side + "秘密" + side + "後", 129, 131);
  ASSERT_TRUE(parts.has_value());
  EXPECT_EQ(parts->selection_text, "秘密");
  commands::Context context;
  FillKeyContext(*parts, &context);
  EXPECT_EQ(context.preceding_text(), side);
  EXPECT_EQ(context.following_text(), side);
  EXPECT_FALSE(context.has_zenz_preceding_text());
  EXPECT_FALSE(context.has_zenz_following_text());
  EXPECT_EQ(context.mitsume_context_policy(),
            commands::Context::MITSUME_BLOCKED);
  EXPECT_FALSE(context.local_lexicon_normal_input());
}

TEST(SurroundingTextTest, NeverTruncateSelectionForReconversion) {
  std::string selected;
  for (int i = 0; i < 199; ++i) selected += "漢";
  EXPECT_TRUE(SplitSurroundingText(selected + "ab", 0, 201));
  EXPECT_FALSE(SplitSurroundingText(selected + "字", 0, 200));
  EXPECT_FALSE(SplitSurroundingText(std::string(600, 'x'), 600, 0));
  EXPECT_FALSE(SplitSurroundingText("前\uFFFC後", 1, 2));
  EXPECT_FALSE(SplitSurroundingText("前\uFFFC後", 2, 1));
  EXPECT_TRUE(SplitSurroundingText("前\uFFFC後", 2, 3));
}

TEST(SurroundingTextTest, NoGrantForPrivateOrRestrictedFields) {
  const auto parts = SplitSurroundingText("前後", 1, 1);
  ASSERT_TRUE(parts.has_value());
  for (const auto type :
       {commands::Context::NORMAL, commands::Context::PASSWORD,
        commands::Context::TEL, commands::Context::NUMBER}) {
    commands::Context context;
    context.set_input_field_type(type);
    context.set_is_private_input(type == commands::Context::NORMAL);
    FillKeyContext(*parts, &context);
    EXPECT_FALSE(context.has_preceding_text());
    EXPECT_FALSE(context.has_following_text());
    EXPECT_FALSE(context.has_mitsume_context_policy());
  }
}

TEST(SurroundingTextTest, UndoRangeIsBoundedOnBothSides) {
  commands::DeletionRange range;
  const auto text = SplitSurroundingText("𠮷「」", 2, 2);
  ASSERT_TRUE(text.has_value());
  EXPECT_FALSE(CanDelete(*text, range));
  range.set_length(2);
  EXPECT_FALSE(CanDelete(*text, range));
  range.set_offset(-2);
  EXPECT_TRUE(CanDelete(*text, range));
  range.set_offset(-1);
  EXPECT_TRUE(CanDelete(*text, range));
  const auto selected = SplitSurroundingText("𠮷「」", 1, 2);
  ASSERT_TRUE(selected.has_value());
  EXPECT_FALSE(CanDelete(*selected, range));
  range.set_offset(0);
  EXPECT_FALSE(CanDelete(*text, range));
  range.set_offset(1);
  EXPECT_FALSE(CanDelete(*text, range));
  range.set_offset(-3);
  EXPECT_FALSE(CanDelete(*text, range));
  range.set_offset(std::numeric_limits<int32_t>::min());
  range.set_length(std::numeric_limits<int32_t>::max());
  EXPECT_FALSE(CanDelete(*text, range));
  range.set_length(std::numeric_limits<int32_t>::min());
  EXPECT_FALSE(CanDelete(*text, range));
}

TEST(CommitUndoTest, FirstSelectionCannotAuthorizeAnotherOccurrence) {
  const auto text = *SplitSurroundingText("𠮷田と𠮷田", 2, 2);
  commands::Result result;
  result.set_type(commands::Result::STRING);
  result.set_value("𠮷田");
  for (const bool backward : {true, false}) {
    CommitUndo undo;
    undo.Record(result, false, SplitSurroundingText("𠮷田と", 3, 3));
    undo.Observe(SplitSurroundingText("𠮷田と𠮷田", backward ? 3 : 5,
                                     backward ? 5 : 3));
    undo.Observe(text);
    EXPECT_FALSE(undo.CanRequest(text, false));
    EXPECT_FALSE(undo.CanRequest(text, true));
    // A later genuine commit can start a new Undo.
    undo.Record(result, false, SplitSurroundingText("と𠮷田", 0, 0));
    undo.Observe(text);
    EXPECT_TRUE(undo.CanRequest(text, false));
  }
}

TEST(CommitUndoTest, RequestNeedsEvidenceOfTheActualReplacement) {
  commands::Result result;
  result.set_type(commands::Result::STRING);
  result.set_value("東京");
  const auto initial = EditableSurroundingText("前東京京都後", 5, 3);
  const auto accepted = EditableSurroundingText("前東京東京後", 5, 5);
  const auto refused = EditableSurroundingText("前東京京都後", 3, 3);
  ASSERT_TRUE(initial && accepted && refused);
  commands::DeletionRange range;
  range.set_offset(-2);
  range.set_length(2);
  CommitUndo undo;
  undo.Record(result, false, initial);
  EXPECT_FALSE(undo.CanRequest(*refused, true));
  EXPECT_FALSE(undo.CanApply(*refused, range));
  undo.Observe(refused);
  EXPECT_FALSE(undo.CanRequest(*accepted, false));  // Cannot rearm on movement.
  undo.Record(result, false, initial);
  undo.Observe(EditableSurroundingText("前東京京都後", 5, 5));
  EXPECT_FALSE(undo.CanRequest(*accepted, true));  // Same position, wrong text.
  undo.Record(result, false, initial);
  undo.Observe(EditableSurroundingText("前東京東京後", 3, 5));
  undo.Observe(accepted);
  EXPECT_TRUE(undo.CanRequest(*accepted, false));
  EXPECT_TRUE(undo.CanApply(*accepted, range));
  undo.Record(result, false, EditableSurroundingText("前東京東京後", 3, 5));
  EXPECT_FALSE(undo.CanRequest(*accepted, true));  // Indistinguishable refusal.
  undo.Record(result, false, std::nullopt);
  EXPECT_FALSE(undo.CanRequest(*accepted, false));
}

TEST(CommitUndoTest, MidCommitCursorNeedsThePredictedLengthAndPosition) {
  commands::Result result;
  result.set_type(commands::Result::STRING);
  result.set_value("「」");
  result.set_cursor_offset(-1);
  CommitUndo undo;
  undo.Record(result, true, EditableSurroundingText("前「」後", 1, 1));
  EXPECT_FALSE(undo.CanRequest(*EditableSurroundingText("前「」後", 2, 2),
                               false));  // Right position, unchanged length.
  const auto accepted = EditableSurroundingText("前「」「」後", 2, 2);
  ASSERT_TRUE(accepted);
  undo.Observe(accepted);
  EXPECT_TRUE(undo.CanRequest(*accepted, false));
  EXPECT_FALSE(undo.CanRequest(*EditableSurroundingText("前「」「」後", 4, 4),
                               false));
  undo.Observe(std::nullopt);
  EXPECT_FALSE(undo.CanRequest(*accepted, false));
}

TEST(CommitUndoTest, SameCoordinatesOnDifferentLineCannotAuthorizeUndo) {
  commands::Result result;
  result.set_type(commands::Result::STRING);
  result.set_value("東京");
  CommitUndo undo;
  undo.Record(result, false, EditableSurroundingText("前後", 1, 1));
  for (const auto* changed : {"別東京後", "前東京別"}) {
    const auto text = EditableSurroundingText(changed, 3, 3);
    ASSERT_TRUE(text);
    EXPECT_FALSE(undo.CanRequest(*text, false));
  }
  const auto exact = EditableSurroundingText("前東京後", 3, 3);
  ASSERT_TRUE(exact);
  EXPECT_TRUE(undo.CanRequest(*exact, false));
  undo.Observe(EditableSurroundingText("別東京後", 1, 3));
  EXPECT_FALSE(undo.CanRequest(*exact, false));
}

TEST(CommitUndoTest, CompareOnlyTheSharedWindowForLongText) {
  commands::Result result;
  result.set_type(commands::Result::STRING);
  result.set_value("東京");
  const std::string prefix = std::string(140, 'L') + "か\u3099";
  const std::string suffix = "後" + std::string(150, 'R');
  CommitUndo undo;
  undo.Record(result, false, EditableSurroundingText(prefix + suffix, 142, 142));
  const auto exact = EditableSurroundingText(prefix + "東京" + suffix, 144, 144);
  ASSERT_TRUE(exact);
  undo.Observe(exact);
  EXPECT_TRUE(undo.CanRequest(*exact, false));
}

TEST(CommitUndoTest, UnverifiedCommitIsNotPreeditOnly) {
  CommitUndo undo;
  const auto text = SplitSurroundingText("あ", 1, 1);
  ASSERT_TRUE(text);
  ASSERT_TRUE(undo.CanRequest(*text, true));
  commands::Result result;
  result.set_type(commands::Result::STRING);
  result.set_value("あ");
  undo.Record(result, false, SplitSurroundingText("", 0, 0));
  ASSERT_TRUE(undo.CanRequest(*text, false));
  undo.MarkUnverified();
  EXPECT_FALSE(undo.CanRequest(*text, false));
  EXPECT_FALSE(undo.CanRequest(*text, true));
}

TEST(CommitUndoTest, StaleRequestOnlyInvalidatesDocumentUndo) {
  CommitUndo undo;
  const auto text = *SplitSurroundingText("あ", 1, 1);
  commands::Output request;
  request.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::UNDO);
  undo.RejectStaleRequest(request);
  EXPECT_TRUE(undo.CanRequest(text, true));
  commands::Result result;
  result.set_type(commands::Result::STRING);
  result.set_value("あ");
  undo.Record(result, false, SplitSurroundingText("", 0, 0));
  undo.RejectStaleRequest(commands::Output());
  EXPECT_TRUE(undo.CanRequest(text, false));
  undo.RejectStaleRequest(request);
  EXPECT_FALSE(undo.CanRequest(text, false));
  EXPECT_FALSE(undo.CanRequest(text, true));
}

TEST(CommitUndoTest, ExactCodePointsAndActualCursorRequired) {
  CommitUndo undo;
  commands::Result result;
  result.set_type(commands::Result::STRING);
  result.set_value("𠮷か\u3099」");
  result.set_cursor_offset(-1);
  const auto exact = *SplitSurroundingText("A𠮷か\u3099」B", 4, 4);
  EXPECT_FALSE(undo.CanRequest(exact, false));
  EXPECT_TRUE(undo.CanRequest(exact, true));  // No committed result yet.
  undo.Record(result, false, SplitSurroundingText("AB", 1, 1));
  EXPECT_FALSE(undo.CanRequest(exact, true));
  undo.Record(result, true, SplitSurroundingText("AB", 1, 1));
  EXPECT_TRUE(undo.CanRequest(exact, false));
  for (const auto& other : {*SplitSurroundingText("A𠮷か\u3099』B", 4, 4),
                            *SplitSurroundingText("A吉か\u3099」B", 4, 4),
                            *SplitSurroundingText("A𠮷が」B", 3, 3),
                            *SplitSurroundingText("A𠮷か\u3099」B", 4, 5),
                            *SplitSurroundingText("A𠮷か\u3099」B", 5, 5)}) {
    EXPECT_FALSE(undo.CanRequest(other, true));
  }
  commands::DeletionRange range;
  range.set_offset(-3);
  range.set_length(4);
  EXPECT_TRUE(undo.CanApply(exact, range));
  range.set_offset(-4);
  EXPECT_FALSE(undo.CanApply(exact, range));
  range.set_offset(-3);
  range.set_length(3);
  EXPECT_FALSE(undo.CanApply(exact, range));
}

TEST(CommitUndoTest, RefusesInvalidOrUnobservableCommits) {
  commands::Result result;
  result.set_type(commands::Result::STRING);
  const auto text = *SplitSurroundingText("A", 1, 1);
  CommitUndo undo;
  result.set_value("A");
  undo.Record(result, false, SplitSurroundingText("", 0, 0));
  EXPECT_TRUE(undo.CanRequest(text, false));
  for (const int32_t offset : {1, -2, std::numeric_limits<int32_t>::min()}) {
    result.set_cursor_offset(offset);
    undo.Record(result, true, SplitSurroundingText("", 0, 0));
    EXPECT_FALSE(undo.CanRequest(text, true));
  }
  result.set_cursor_offset(0);
  for (const auto& value :
       std::vector<std::string>{"", "A\uFFFC", std::string("A\0", 2), "\x80",
                                std::string(129, 'A')}) {
    result.set_value(value);
    undo.Record(result, true, SplitSurroundingText("", 0, 0));
    EXPECT_FALSE(undo.CanRequest(text, true));
  }
}

TEST(SurroundingTextTest, UnsafeReverseSegmentVetoesWholeReplacement) {
  commands::Output output;
  output.set_consumed(true);
  auto* preedit = output.mutable_preedit();
  preedit->set_cursor(2);
  auto* first = preedit->add_segment();
  first->set_value("日本");
  first->set_value_length(2);
  first->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  auto* tail = preedit->add_segment();
  tail->set_annotation(commands::Preedit::Segment::UNDERLINE);
  tail->set_value_length(2);
  for (const auto& invalid : std::vector<std::string>{
           std::string("語\0尾", 7), "\x80", "語\uFFFC", "語\r", "語\n"}) {
    tail->set_value(invalid);
    EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
  }
  for (const auto& [value, count] :
       std::vector<std::pair<std::string, uint32_t>>{
           {"", 0}, {"語", 1}, {"𠮷", 1}, {"か\u3099", 2}, {"👩‍💻", 3}, {"　", 1}}) {
    tail->set_value(value);
    tail->set_value_length(count);
    EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kReplace);
  }
}

TEST(SurroundingTextTest, ReverseRequiresConsistentCodePointGeometry) {
  commands::Output output;
  output.set_consumed(true);
  auto* preedit = output.mutable_preedit();
  auto* segment = preedit->add_segment();
  segment->set_value("𠮷か\u3099");
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  segment->set_value_length(3);
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);  // No cursor.
  preedit->set_cursor(3);
  ASSERT_EQ(ClassifyReconversionReply(output), ReconversionReply::kReplace);
  preedit->set_cursor(4);
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
  preedit->set_cursor(0);
  preedit->set_highlighted_position(4);
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
  preedit->set_highlighted_position(0);
  for (const auto n : {0u, 2u, 10u, std::numeric_limits<uint32_t>::max()}) {
    segment->set_value_length(n);
    EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
  }
  segment->clear_value_length();
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
}

TEST(SurroundingTextTest, OnlyVisibleReverseConversionAllowsDeletion) {
  commands::Output output;
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
  output.set_consumed(true);
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kRefused);
  output.set_command_sequence_resume_generation(1);
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
  output.clear_command_sequence_resume_generation();
  output.mutable_candidate_window();
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
  output.clear_candidate_window();
  auto* segment = output.mutable_preedit()->add_segment();
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
  segment->set_value("再変換");
  segment->set_value_length(3);
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  output.mutable_preedit()->set_cursor(3);
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kReplace);
  output.set_error_code(commands::Output::SESSION_FAILURE);
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
  output.clear_error_code();
  output.mutable_callback();
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
  output.clear_callback();
  output.mutable_deletion_range();
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
  output.clear_deletion_range();
  output.set_command_sequence_resume_generation(2);
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kReplace);
  output.set_consumed(false);
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
  output.set_consumed(true);
  output.mutable_result()->set_value(" ");
  EXPECT_EQ(ClassifyReconversionReply(output), ReconversionReply::kInvalid);
}

}  // namespace
}  // namespace mozc::unix_frontend

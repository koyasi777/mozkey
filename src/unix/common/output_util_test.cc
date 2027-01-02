// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/common/output_util.h"

#include <string>
#include <vector>

#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "testing/gunit.h"

namespace mozc::unix_frontend {
namespace {

TEST(OutputUtilTest, ModeNoticesRespectPresentationAndIncognito) {
  config::Config config;
  config.set_use_mode_indicator(true);
  EXPECT_TRUE(ModeIndicator(config).enabled());
  EXPECT_FALSE(ModeIndicator(config).on_focus());
  config.set_use_mode_indicator_on_focus(true);
  EXPECT_TRUE(ModeIndicator(config).on_focus());
  for (int flags = 1; flags < 4; ++flags) {
    config.set_presentation_mode(flags & 1);
    config.set_incognito_mode(flags & 2);
    EXPECT_FALSE(ModeIndicator(config).enabled());
    EXPECT_FALSE(ModeIndicator(config).on_focus());
  }
}

TEST(OutputUtilTest, ReadingOnlyAllowsAReadingAndPendingRomanSuffix) {
  commands::Output reply;
  EXPECT_FALSE(IsReadingOnly(reply));
  reply.set_consumed(true);
  auto* reading = reply.mutable_preedit();
  reading->set_cursor(2);
  EXPECT_FALSE(IsReadingOnly(reply));
  for (const auto* value : {"か", "ｎ"}) {
    auto* part = reading->add_segment();
    part->set_annotation(commands::Preedit::Segment::UNDERLINE);
    part->set_key(value);
    part->set_value(value);
    part->set_value_length(1);
  }
  reading->mutable_segment(1)->set_is_pending_roman(true);
  ASSERT_TRUE(IsReadingOnly(reply));
  const auto rejects = [&](auto alter) {
    auto changed = reply;
    alter(changed);
    EXPECT_FALSE(IsReadingOnly(changed));
  };
  rejects([](auto& x) { x.set_consumed(false); });
  rejects([](auto& x) { x.mutable_result()->set_value("確定"); });
  rejects([](auto& x) { x.mutable_deletion_range()->set_offset(-1); });
  rejects([](auto& x) { x.mutable_candidate_window()->set_size(1); });
  rejects([](auto& x) { x.mutable_callback()->set_delay_millisec(5); });
  rejects([](auto& x) { x.set_live_conversion(true); });
  rejects([](auto& x) { x.set_zenz_live_correction_applied(true); });
  rejects([](auto& x) { x.set_command_sequence_resume_generation(1); });
  rejects([](auto& x) { x.set_launch_tool_mode(commands::Output::CONFIG_DIALOG); });
  rejects([](auto& x) { x.mutable_preedit()->set_cursor(3); });
  rejects([](auto& x) { x.mutable_preedit()->set_highlighted_position(0); });
  rejects([](auto& x) {
    x.mutable_preedit()->mutable_segment(0)->set_annotation(
        commands::Preedit::Segment::HIGHLIGHT);
  });
  rejects([](auto& x) { x.mutable_preedit()->mutable_segment(0)->set_key("仮"); });
  rejects([](auto& x) {
    x.mutable_preedit()->mutable_segment(0)->set_value_length(3);
  });
}

TEST(OutputUtilTest, DelayRequiresBothTypeAndGuards) {
  using Cmd = commands::SessionCommand;
  Cmd command;
  EXPECT_FALSE(IsDelayedCommand(command));
  for (const auto type :
       {Cmd::APPLY_LIVE_CONVERSION, Cmd::APPLY_ZENZ_LIVE_CORRECTION}) {
    command.Clear();
    command.set_type(type);
    EXPECT_FALSE(IsDelayedCommand(command));
    command.set_live_conversion_generation(7);
    EXPECT_FALSE(IsDelayedCommand(command));
    command.set_live_conversion_key("あ");
    EXPECT_TRUE(IsDelayedCommand(command));
    command.clear_live_conversion_generation();
    EXPECT_FALSE(IsDelayedCommand(command));
  }
  command.set_type(Cmd::RESUME_COMMAND_SEQUENCE);
  EXPECT_FALSE(IsDelayedCommand(command));
  command.set_command_sequence_generation(8);
  EXPECT_TRUE(IsDelayedCommand(command));
  command.set_live_conversion_generation(9);
  for (const auto type : {Cmd::UNDO, Cmd::CONVERT_REVERSE, Cmd::SUBMIT,
                          Cmd::RESET_CONTEXT, Cmd::SELECT_CANDIDATE}) {
    command.set_type(type);
    EXPECT_FALSE(IsDelayedCommand(command));
  }
}

TEST(OutputUtilTest, PassivePageRequiresCurrentUnfocusedSuggestion) {
  commands::CandidateWindow page;
  page.set_category(commands::SUGGESTION);
  page.set_size(2);
  auto* row = page.add_candidate();
  row->set_index(0);
  row->set_id(7);
  row->set_value("仮名");
  EXPECT_EQ(PassiveSuggestionPage(page), 0);
  page.set_candidate_page_generation(42);
  EXPECT_EQ(PassiveSuggestionPage(page), 42);
  page.set_focused_index(0);
  EXPECT_EQ(PassiveSuggestionPage(page), 0);
  page.clear_focused_index();
  page.set_category(commands::PREDICTION);
  EXPECT_EQ(PassiveSuggestionPage(page), 0);
  page.clear_category();
  EXPECT_EQ(PassiveSuggestionPage(page), 0);
  page.set_category(commands::SUGGESTION);
  auto* other = page.add_candidate();
  other->set_index(1);
  other->set_value("かな");
  other->set_id(7);
  EXPECT_EQ(PassiveSuggestionPage(page), 0);
}

TEST(OutputUtilTest, SuggestionCommitDoesNotAcceptAnotherEdit) {
  commands::Output ok;
  ok.set_consumed(true);
  auto* result = ok.mutable_result();
  result->set_type(commands::Result::STRING);
  result->set_value("𠮷田");
  EXPECT_TRUE(IsSuggestionCommit(ok));
  ok.mutable_preedit()->set_cursor(0);
  EXPECT_TRUE(IsSuggestionCommit(ok));
  auto bad = ok;
  bad.set_consumed(false);
  EXPECT_FALSE(IsSuggestionCommit(bad));
  bad = ok;
  bad.mutable_deletion_range()->set_length(1);
  EXPECT_FALSE(IsSuggestionCommit(bad));
  bad = ok;
  bad.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::UNDO);
  EXPECT_FALSE(IsSuggestionCommit(bad));
  bad = ok;
  bad.set_launch_tool_mode(commands::Output::CONFIG_DIALOG);
  EXPECT_FALSE(IsSuggestionCommit(bad));
  result->set_cursor_offset(-3);
  EXPECT_FALSE(IsSuggestionCommit(ok));
  result->set_cursor_offset(-1);
  EXPECT_TRUE(IsSuggestionCommit(ok));
  result->set_value(std::string("a\0b", 3));
  EXPECT_FALSE(IsSuggestionCommit(ok));
  result->set_value("\x80");
  EXPECT_FALSE(IsSuggestionCommit(ok));
  result->clear_value();
  EXPECT_FALSE(IsSuggestionCommit(ok));
}

TEST(OutputUtilTest, SuppressionRequiresAnEligibleRowAndCurrentPage) {
  using Cmd = commands::SessionCommand;
  commands::CandidateWindow page;
  page.set_pin_reading("かな");
  auto* row = page.add_candidate();
  row->set_index(0);
  row->set_id(5);
  row->set_value("仮名");
  row->set_pin_eligible(true);
  row->mutable_annotation()->set_suppressible(true);
  row->mutable_annotation()->set_display_value("表示");
  const auto actions = [&] { return CandidateActions(page, *row); };
  ASSERT_EQ(actions().size(), 1);  // Older server, pin only.
  page.set_candidate_page_generation(42);
  const auto allowed = actions();
  ASSERT_EQ(allowed.size(), 2);
  EXPECT_EQ(allowed[0].type(), Cmd::PIN_CANDIDATE);
  EXPECT_EQ(allowed[1].type(), Cmd::SUPPRESS_CANDIDATE);
  EXPECT_EQ(allowed[1].text(), "仮名");
  EXPECT_EQ(allowed[1].pin_reading(), "かな");
  EXPECT_EQ(allowed[1].id(), 5);
  EXPECT_EQ(allowed[1].candidate_page_generation(), 42);
  row->mutable_annotation()->set_deletable(true);
  const auto history = actions();
  ASSERT_EQ(history.size(), 2);
  EXPECT_EQ(history[1].type(), Cmd::DELETE_CANDIDATE_FROM_HISTORY);
  row->mutable_annotation()->clear_deletable();
  row->set_pinned(true);
  ASSERT_EQ(actions().size(), 1);
  row->set_pinned(false);
  row->clear_pin_eligible();
  EXPECT_TRUE(actions().empty());
  row->set_pin_eligible(true);
  page.set_category(commands::PREDICTION);
  EXPECT_TRUE(actions().empty());
  page.set_category(commands::CONVERSION);
  page.clear_pin_reading();
  EXPECT_TRUE(actions().empty());
}

TEST(OutputUtilTest, PreeditRoleFollowsScopeAndExplicitProvenance) {
  using Preedit = commands::Preedit;
  commands::Output output;
  auto* preedit = output.mutable_preedit();
  auto* part = preedit->add_segment();
  part->set_value("仮名");
  part->set_key("かな");
  part->set_annotation(Preedit::Segment::UNDERLINE);
  const auto role = [&] { return ResolvePreeditRole(output, *part); };
  EXPECT_EQ(role(), PreeditRole::kInput);
  preedit->set_transliteration_scope(Preedit::TRANSLITERATION_SCOPE_WHOLE);
  EXPECT_EQ(role(), PreeditRole::kConverted);
  part->set_annotation(Preedit::Segment::NONE);
  EXPECT_EQ(role(), PreeditRole::kInput);
  preedit->set_transliteration_scope(Preedit::TRANSLITERATION_SCOPE_FOCUSED);
  part->set_annotation(Preedit::Segment::HIGHLIGHT);
  EXPECT_EQ(role(), PreeditRole::kConverted);
  part->set_annotation(Preedit::Segment::UNDERLINE);
  EXPECT_EQ(role(), PreeditRole::kInput);
  preedit->clear_transliteration_scope();
  output.set_live_conversion_pending(true);
  output.set_live_conversion(true);
  EXPECT_EQ(role(), PreeditRole::kInput);
  part->set_is_stable_mozc_clause(true);
  EXPECT_EQ(role(), PreeditRole::kConverted);
  output.set_zenz_live_correction_pending(true);
  EXPECT_EQ(role(), PreeditRole::kConverted);
  output.set_zenz_live_correction_applied(true);
  EXPECT_EQ(role(), PreeditRole::kCorrection);
  part->set_is_pending_roman(true);
  EXPECT_EQ(role(), PreeditRole::kPendingRoman);
}

TEST(OutputUtilTest, ReadingFollowsExplicitOutputAndRetainsUnresolvedSuffix) {
  commands::Output output;
  output.set_live_conversion(true);
  EXPECT_TRUE(LiveReading(output).empty());
  auto* part = output.mutable_preedit()->add_segment();
  part->set_key("ひらがな");
  part->set_value("平仮名");
  output.mutable_preedit()->add_segment()->set_value("k");
  EXPECT_EQ(LiveReading(output), "ひらがなk");
  output.set_live_conversion(false);
  EXPECT_TRUE(LiveReading(output).empty());
  output.set_live_conversion_pending(true);
  EXPECT_EQ(LiveReading(output), "ひらがなk");
  output.set_live_conversion_pending(false);
  output.set_pre_live_conversion_reading(true);
  EXPECT_EQ(LiveReading(output), "ひらがなk");
}

TEST(OutputUtilTest, LiveReadingRejectsAnUnsafePartAsAWhole) {
  commands::Output output;
  output.set_live_conversion(true);
  output.mutable_preedit()->add_segment()->set_key("a");
  auto* part = output.mutable_preedit()->add_segment();
  for (const auto& value : std::vector<std::string>{
           "か\nな", std::string("k\0a", 3), "\xff", "\u2028", "\u202e",
           "\u2066", "\u061c", "\u200f", "\u0085", std::string(4096, 'a')}) {
    part->set_key(value);
    EXPECT_TRUE(LiveReading(output).empty());
    part->clear_key();
    part->set_value(value);
    EXPECT_TRUE(LiveReading(output).empty());
  }
  part->set_key(std::string(4095, 'a'));
  EXPECT_EQ(LiveReading(output).size(), 4096);
  part->set_key("か\u3099👩‍💻");
  EXPECT_EQ(LiveReading(output), "aか\u3099👩‍💻");
}

TEST(OutputUtilTest, ReadingOnActiveCharacterFormsPageIsBoundToItsChild) {
  commands::Output output;
  auto* preedit = output.mutable_preedit();
  preedit->set_highlighted_position(0);
  auto* part = preedit->add_segment();
  part->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  part->set_value("カナ");
  part->set_value_length(2);
  part->set_key("かな");
  auto* page = output.mutable_candidate_window();
  page->set_category(commands::TRANSLITERATION);
  page->set_display_type(commands::MAIN);
  page->set_size(5);
  page->set_focused_index(3);
  auto* row = page->add_candidate();
  row->set_index(3);
  row->set_value("カナ");
  row->set_id(-2);
  EXPECT_EQ(FocusedReading(output), "かな");
  EXPECT_TRUE(CandidateActions(*page, *row).empty());
  row->set_id(2);
  EXPECT_TRUE(FocusedReading(output).empty());
  row->set_id(-2);
  page->set_display_type(commands::CASCADE);
  EXPECT_TRUE(FocusedReading(output).empty());
  page->set_display_type(commands::MAIN);
  page->set_focused_index(2);
  EXPECT_TRUE(FocusedReading(output).empty());
  page->set_focused_index(3);
  row->set_value("ｶﾅ");
  EXPECT_TRUE(FocusedReading(output).empty());
  row->set_value("カナ");
  part->set_key("カナ");
  EXPECT_TRUE(FocusedReading(output).empty());
  part->set_key("かな");
  *page->add_candidate() = *row;
  EXPECT_TRUE(FocusedReading(output).empty());
}

TEST(OutputUtilTest, ReadingUsesTheHighlightedSourceNotTheWordStem) {
  commands::Output output;
  auto* preedit = output.mutable_preedit();
  preedit->set_highlighted_position(2);
  auto* prefix = preedit->add_segment();
  prefix->set_value("𠮷田");
  prefix->set_value_length(2);
  prefix->set_annotation(commands::Preedit::Segment::UNDERLINE);
  auto* word = preedit->add_segment();
  word->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  word->set_key("あがった");
  word->set_value("上がった");
  word->set_value_length(4);
  auto* page = output.mutable_candidate_window();
  page->set_category(commands::CONVERSION);
  page->set_focused_index(3);
  page->set_size(5);
  auto* row = page->add_candidate();
  row->set_index(3);
  row->set_id(15);
  row->set_value("上がった");
  row->mutable_annotation()->set_display_value("別表記");
  output.mutable_all_candidate_words()->add_candidates()->set_key("あが");
  EXPECT_EQ(FocusedReading(output), "あがった");
  preedit->set_highlighted_position(1);
  EXPECT_TRUE(FocusedReading(output).empty());
  preedit->set_highlighted_position(2);
  prefix->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  EXPECT_TRUE(FocusedReading(output).empty());
  prefix->set_annotation(commands::Preedit::Segment::UNDERLINE);
  word->set_value_length(3);
  EXPECT_TRUE(FocusedReading(output).empty());
  word->set_value_length(4);
  page->set_category(commands::PREDICTION);
  EXPECT_TRUE(FocusedReading(output).empty());
  page->set_category(commands::CONVERSION);
  row->set_value("上った");
  EXPECT_TRUE(FocusedReading(output).empty());
  row->set_value("上がった");
  EXPECT_EQ(FocusedReading(output), "あがった");
  const std::string first = std::string(31, 'x') + "か\u3099";
  const std::string second = " 1. " + std::string(27, 'y') + "👩‍💻";
  word->set_key(first + second + "末");
  EXPECT_EQ(FocusedReadingPages(output),
            (std::vector<std::string>{first, second, "末"}));
  const std::string prefix31(31, 'x');
  for (const char* group : {"きゃ", "シャー", "ﾋﾟｭｰ", "こゝ", "か\u3099っ",
                            "「語」", "字。", "え、", "あ）", "「え", "……", "言！"}) {
    word->set_key(prefix31 + group + "末");
    EXPECT_EQ(FocusedReadingPages(output),
              (std::vector<std::string>{prefix31, std::string(group) + "末"}));
  }
  std::string marks;
  for (int i = 0; i < 32; ++i) marks += "ー";
  word->set_key(marks + marks + "ー");
  EXPECT_EQ(FocusedReadingPages(output),
            (std::vector<std::string>{marks, marks, "ー"}));
  word->set_key(std::string(4096, 'x'));
  EXPECT_EQ(FocusedReadingPages(output),
            std::vector<std::string>(128, std::string(32, 'x')));
  for (const auto& input : std::vector<std::string>{
           "", "上がった", "\xff", "あ\nが", std::string("x\0x", 3),
           "a\u2028b", std::string(4097, 'x')}) {
    word->set_key(input);
    EXPECT_TRUE(FocusedReading(output).empty());
    EXPECT_TRUE(FocusedReadingPages(output).empty());
  }
}

TEST(OutputUtilTest, IndicatorPreservesDesktopDisplaySemantics) {
  config::Config settings;
  const ConversionIndicator indicator(settings);
  commands::Output output;
  EXPECT_TRUE(indicator.Label(output, true).empty());
  auto* text = output.mutable_preedit()->add_segment();
  text->set_value("かな");
  EXPECT_EQ(indicator.Label(output, false), "Composing");
  EXPECT_EQ(indicator.Label(output, true), "入力中");
  output.set_live_conversion(true);
  EXPECT_EQ(indicator.Label(output, false), "Mozc");
  output.set_live_conversion_pending(true);
  EXPECT_EQ(indicator.Label(output, true), "入力中");
  text->set_is_stable_mozc_clause(true);
  EXPECT_EQ(indicator.Label(output, true), "Mozc");
  output.set_zenz_live_correction_applied(true);
  EXPECT_EQ(indicator.Label(output, false), "AI");
  output.set_zenz_live_correction_pending(true);
  EXPECT_EQ(indicator.Label(output, true), "AI…");
  auto* window = output.mutable_candidate_window();
  window->set_category(commands::SUGGESTION);
  window->add_candidate()->set_value("仮名");
  EXPECT_EQ(indicator.Label(output, false), "AI…");
  window->set_focused_index(0);
  EXPECT_TRUE(indicator.Label(output, true).empty());
  window->clear_focused_index();
  for (auto category : {commands::CONVERSION, commands::PREDICTION}) {
    window->set_category(category);
    EXPECT_TRUE(indicator.Label(output, false).empty());
  }
}

TEST(OutputUtilTest, IndicatorHonorsDisabledAndSymbolOnlySettings) {
  using Config = config::Config;
  Config settings;
  commands::Output output;
  output.mutable_preedit()->add_segment()->set_value("甲");
  EXPECT_FALSE(ConversionIndicator().enabled());
  EXPECT_TRUE(ConversionIndicator().Label(output, true).empty());
  settings.set_incognito_mode(true);
  EXPECT_TRUE(ConversionIndicator(settings).Label(output, true).empty());
  settings.set_incognito_mode(false);
  settings.set_show_conversion_status_indicator(false);
  EXPECT_TRUE(ConversionIndicator(settings).Label(output, true).empty());
  settings.set_show_conversion_status_indicator(true);
  auto* style = settings.mutable_conversion_status_indicator_style();
  style->set_shape(Config::CONVERSION_STATUS_CIRCLE);
  EXPECT_EQ(ConversionIndicator(settings).Label(output, true), "あ");
  style->set_label(Config::CONVERSION_STATUS_COLOR_ONLY);
  EXPECT_TRUE(ConversionIndicator(settings).enabled());
  EXPECT_TRUE(ConversionIndicator(settings).Label(output, true).empty());
  style->set_shape(Config::CONVERSION_STATUS_PILL);
  style->set_label(Config::CONVERSION_STATUS_SYMBOL);
  const ConversionIndicator symbols(settings);
  output.mutable_preedit()->set_transliteration_scope(
      commands::Preedit::TRANSLITERATION_SCOPE_FOCUSED);
  EXPECT_EQ(symbols.Label(output, false), "M");
  output.set_zenz_live_correction_pending(true);
  EXPECT_EQ(symbols.Label(output, false), "…");
  output.set_zenz_live_correction_pending(false);
  output.set_zenz_live_correction_applied(true);
  EXPECT_EQ(symbols.Label(output, false), "A");
}

TEST(OutputUtilTest, FooterRespectsVisibilityAndPageGuide) {
  commands::CandidateWindow window;
  EXPECT_TRUE(CandidateFooter(window).empty());
  auto* footer = window.mutable_footer();
  footer->set_sub_label("補助");
  footer->set_index_visible(true);
  EXPECT_EQ(CandidateFooter(window), "補助");
  footer->set_label("変換");
  window.set_size(12);
  window.set_focused_index(8);
  EXPECT_EQ(CandidateFooter(window), "変換 9/12");
  footer->set_page_guide("2頁");
  EXPECT_EQ(CandidateFooter(window), "変換 2頁");
  window.set_focused_index(12);
  EXPECT_EQ(CandidateFooter(window), "変換");
  window.set_focused_index(0);
  footer->set_index_visible(false);
  EXPECT_EQ(CandidateFooter(window), "変換");
}

TEST(OutputUtilTest, DisplayDiffersFromCommitAndKeepsPin) {
  commands::CandidateWindow::Candidate row;
  row.set_value(" ");
  auto* a = row.mutable_annotation();
  a->set_display_value("_");
  a->set_prefix("【");
  a->set_suffix("】");
  a->set_shortcut("1");
  EXPECT_EQ(CandidateText(commands::Output(), row, true), "【_】");
  EXPECT_EQ(CandidateText(commands::Output(), row, false), "【_】");
  EXPECT_EQ(CandidateLabel(row, true), "1");
  EXPECT_EQ(CandidateLabel(row, false), "1");
  row.set_pinned(true);
  EXPECT_EQ(CandidateLabel(row, true), "固");
  EXPECT_EQ(CandidateLabel(row, false), "Pin");
  EXPECT_EQ(row.value(), " ");
}

TEST(OutputUtilTest, FooterKeepsBindingsPageNumbersAndUsageInBothLocales) {
  commands::CandidateWindow w;
  w.set_category(commands::SUGGESTION);
  auto* footer = w.mutable_footer();
  footer->set_label("Tabキーで選択");
  EXPECT_EQ(LocalizeFooter(w, "Tabキーで選択", false), "Tab to select");
  EXPECT_EQ(LocalizeFooter(w, "Tabキーで選択", true), "Tabキーで選択");
  w.set_category(commands::CONVERSION);
  w.set_size(10);
  w.set_focused_index(4);
  auto* row = w.add_candidate();
  row->set_index(4);
  auto* action = row->mutable_annotation();
  action->set_deletable(true);
  footer->set_label("Alt+Bkspで履歴削除");
  const std::string text = "Alt+Bkspで履歴削除 2/3  Tabキーで選択";
  EXPECT_EQ(LocalizeFooter(w, text, false),
            "Alt+Bksp to delete from history 2/3  Tabキーで選択");
  EXPECT_EQ(LocalizeFooter(w, text, true), text);
  action->set_deletable(false);
  action->set_suppressible(true);
  EXPECT_EQ(LocalizeFooter(w, text, false), text);
  w.set_category(commands::PREDICTION);
  footer->set_label("Ctrl+Delで候補非表示");
  EXPECT_EQ(LocalizeFooter(w, "Ctrl+Delで候補非表示 5/10", false),
            "Ctrl+Del to hide candidate 5/10");
  footer->set_label("新しい操作");
  EXPECT_EQ(LocalizeFooter(w, "新しい操作", false), "新しい操作");
  footer->clear_label();
  EXPECT_EQ(LocalizeFooter(w, "5/10", false), "5/10");
  EXPECT_EQ(LocalizeFooter(w, "Tabキーで選択", false), "Tabキーで選択");
}

TEST(OutputUtilTest, OnlyLocalizeAProvenGroupAndItsOwnFooter) {
  commands::Output output;
  auto* window = output.mutable_candidate_window();
  window->set_size(6);
  window->set_position(0);
  window->set_category(commands::CONVERSION);
  auto* row = window->add_candidate();
  row->set_id(-2);
  row->set_index(5);
  row->set_value("そのほかの文字種");
  row->mutable_annotation()->set_shortcut("3");
  const auto en = [&] { return CandidateText(output, *row, false); };
  EXPECT_EQ(en(), row->value());  // No flat list to witness a group.
  auto* all = output.mutable_all_candidate_words();
  for (int i = 0; i < 6; ++i) all->add_candidates()->set_index(i);
  auto* child = all->mutable_candidates(5);
  child->set_id(-2);
  child->set_value("カナ");
  EXPECT_EQ(en(), "Other character forms");
  const auto rendered = RendererWindow(output, false);
  EXPECT_EQ(CandidateText(rendered.candidate(0)), "Other character forms");
  EXPECT_EQ(rendered.candidate(0).value(), row->value());
  EXPECT_EQ(rendered.candidate(0).id(), row->id());
  EXPECT_EQ(RendererWindow(output, true).SerializeAsString(),
            window->SerializeAsString());
  EXPECT_EQ(CandidateText(output, *row, true), "そのほかの文字種");
  EXPECT_EQ(row->value(), "そのほかの文字種");
  EXPECT_EQ(CandidateLabel(*row, false), "3");
  child->set_value(row->value());
  EXPECT_EQ(en(), row->value());  // A literal transliteration.
  child->set_value("カナ");
  child->set_id(-3);
  EXPECT_EQ(en(), row->value());
  child->set_id(10);
  row->set_id(10);
  EXPECT_EQ(en(), row->value());  // Never rewrite a dictionary entry.
  child->set_id(-2);
  row->set_id(-2);
  row->mutable_annotation()->set_display_value("別表示");
  EXPECT_EQ(en(), "別表示");
  row->mutable_annotation()->clear_display_value();
  window->mutable_footer()->set_label(row->value());
  const std::string footer = "そのほかの文字種 2/4";
  EXPECT_EQ(LocalizeFooter(*window, footer, false), footer);
  window->set_category(commands::TRANSLITERATION);
  EXPECT_EQ(en(), row->value());
  EXPECT_EQ(LocalizeFooter(*window, footer, true), footer);
  EXPECT_EQ(LocalizeFooter(*window, footer, false), "Other character forms 2/4");
}

TEST(OutputUtilTest, RendererLocalizesOnlyDisplayFieldsAndKeepsPassiveHint) {
  commands::Output output;
  auto* window = output.mutable_candidate_window();
  window->set_size(1);
  window->set_position(0);
  window->set_category(commands::CONVERSION);
  window->set_focused_index(0);
  auto* item = window->add_candidate();
  item->set_id(5);
  item->set_index(0);
  item->set_value("カナ");
  item->set_pinned(true);
  item->mutable_annotation()->set_shortcut("1");
  item->mutable_annotation()->set_suppressible(true);
  window->mutable_footer()->set_label("Ctrl+Delで候補非表示");
  const auto en = RendererWindow(output, false);
  EXPECT_EQ(en.candidate(0).annotation().shortcut(), "Pin");
  EXPECT_EQ(en.footer().label(), "Ctrl+Del to hide candidate");
  EXPECT_EQ(RendererWindow(output, true).candidate(0).annotation().shortcut(),
            "固");
  EXPECT_EQ(item->annotation().shortcut(), "1");
  EXPECT_EQ(window->footer().label(), "Ctrl+Delで候補非表示");
  window->set_category(commands::SUGGESTION);
  window->mutable_footer()->set_label("Tabキーで選択");
  EXPECT_EQ(RendererWindow(output, false).footer().label(), "Tabキーで選択");
}

TEST(OutputUtilTest, UsageFollowsLinkedFocusOnlyAndRespectsVisibility) {
  commands::CandidateWindow window;
  window.set_size(20);
  window.set_focused_index(12);
  auto* item = window.add_candidate();
  item->set_id(22);
  item->set_index(12);
  item->set_value("開いた");
  item->set_information_id(0);
  auto* list = window.mutable_usages();
  list->set_category(commands::USAGE);
  list->set_focused_index(0);
  auto* entry = list->add_information();
  entry->set_id(0);
  entry->set_title("開く");
  entry->set_description("一行目\n二行目");
  entry->add_candidate_id(4);
  EXPECT_TRUE(CandidateFooter(window, true).empty());
  entry->add_candidate_id(22);
  EXPECT_TRUE(CandidateFooter(window, false).empty());
  EXPECT_EQ(CandidateFooter(window, true), "開く  一行目 二行目");
  entry->set_description(std::string(47, 'a') + "𠮷田");
  entry->set_title(item->value());
  EXPECT_EQ(CandidateFooter(window, true), std::string(47, 'a') + "𠮷…");
  entry->set_description("a\0b", 3);
  EXPECT_TRUE(CandidateFooter(window, true).empty());
  entry->set_description("\xff");
  EXPECT_TRUE(CandidateFooter(window, true).empty());
  entry->set_description("説明");
  list->set_focused_index(1);
  EXPECT_TRUE(CandidateFooter(window, true).empty());
  list->set_focused_index(0);
  item->clear_information_id();
  EXPECT_TRUE(CandidateFooter(window, true).empty());
  item->set_information_id(0);
  window.set_focused_index(11);
  EXPECT_TRUE(CandidateFooter(window, true).empty());
  window.clear_focused_index();
  EXPECT_TRUE(CandidateFooter(window, true).empty());
}

commands::CandidateWindow UsageWindow(const std::string& description) {
  commands::CandidateWindow window;
  window.set_size(30);
  window.set_focused_index(13);
  auto* list = window.mutable_usages();
  list->set_category(commands::USAGE);
  list->set_focused_index(0);
  auto* entry = list->add_information();
  entry->set_id(33);
  entry->set_title("開く");
  entry->set_description(description);
  for (int i : {12, 13}) {
    auto* item = window.add_candidate();
    item->set_index(i);
    item->set_id(i + 2);
    item->set_information_id(33);
    item->set_value(i == 13 ? "開く" : "開いた");
    entry->add_candidate_id(item->id());
  }
  return window;
}

TEST(OutputUtilTest, CandidatePreviewsAreIndependentAndRespectIncognito) {
  config::Config prefs;
  EXPECT_FALSE(CandidatePreview(prefs).reading);
  EXPECT_TRUE(CandidatePreview(prefs).usage);
  prefs.set_show_live_conversion_ruby_window(false);
  prefs.set_linux_show_focused_reading(true);
  prefs.set_linux_show_usage_preview(false);
  config::Config restored;
  ASSERT_TRUE(restored.ParseFromString(prefs.SerializeAsString()));
  EXPECT_TRUE(CandidatePreview(restored).reading);
  EXPECT_FALSE(CandidatePreview(restored).usage);
  restored.set_incognito_mode(true);
  restored.set_linux_show_usage_preview(true);
  EXPECT_FALSE(CandidatePreview(restored).reading);
  EXPECT_FALSE(CandidatePreview(restored).usage);
}

TEST(OutputUtilTest, OnDemandDictionaryPreservesMenuAndNeverExportsPinKey) {
  commands::Output out;
  auto& page = *out.mutable_candidate_window();
  page = UsageWindow("用例");
  page.set_position(0);
  page.set_pin_reading("ひらく");
  page.mutable_footer()->set_index_visible(true);
  const auto original = page.SerializeAsString();
  UsagePages usage;
  EXPECT_EQ(CandidateFooter(page, true, &usage, false), "14/30");
  EXPECT_EQ(usage.text, (std::vector<std::string>{"用例"}));
  const auto hidden = RendererWindow(out, true, false);
  EXPECT_FALSE(hidden.has_usages());
  EXPECT_FALSE(hidden.has_pin_reading());
  EXPECT_FALSE(hidden.candidate(1).has_information_id());
  const auto visible = RendererWindow(out, false);
  EXPECT_TRUE(visible.has_usages());
  EXPECT_FALSE(visible.has_pin_reading());
  EXPECT_TRUE(visible.candidate(1).has_information_id());
  EXPECT_EQ(page.SerializeAsString(), original);
}

TEST(OutputUtilTest, FullUsageWindowRejectsUnlinkedAndUnsafeOtherEntries) {
  const auto good = UsageWindow("1. 活用形\n2. 説明");
  ASSERT_TRUE(HasRenderableUsageList(good));
  auto page = good;
  auto* list = page.mutable_usages();
  auto* second = list->add_information();
  second->set_id(34);
  second->set_description("別の意味");
  second->add_candidate_id(14);
  EXPECT_FALSE(HasRenderableUsageList(page));
  list->mutable_information(0)->clear_candidate_id();
  list->mutable_information(0)->add_candidate_id(15);
  page.mutable_candidate(0)->set_information_id(34);
  EXPECT_TRUE(HasRenderableUsageList(page));
  second->set_description("前\u202e後");
  EXPECT_FALSE(HasRenderableUsageList(page));
  second->set_description("用例");
  second->set_id(33);
  page.mutable_candidate(0)->set_information_id(33);
  EXPECT_FALSE(HasRenderableUsageList(page));
  EXPECT_TRUE(CandidateFooter(UsageWindow("例\u2066文"), true).empty());
  EXPECT_TRUE(CandidateFooter(UsageWindow("A\u200dB"), true) == "A\u200dB");
}

std::vector<std::string> CandidateUsagePages(
    const commands::CandidateWindow& window) {
  UsagePages result;
  CandidateFooter(window, true, &result);
  return result.text;
}

TEST(OutputUtilTest, UsagePagesAreReplacedAndClearedOnRevocation) {
  auto window = UsageWindow("例");
  UsagePages pages{{"古い情報"}, {0}};
  EXPECT_EQ(CandidateFooter(window, true, &pages), "例");
  EXPECT_EQ(pages.text, std::vector<std::string>{"例"});
  EXPECT_TRUE(pages.headings.empty());
  pages.headings = {0};
  EXPECT_TRUE(CandidateFooter(window, false, &pages).empty());
  EXPECT_TRUE(pages.text.empty());
  EXPECT_TRUE(pages.headings.empty());
  pages.text.push_back("再表示不可");
  pages.headings = {0};
  window.clear_usages();
  EXPECT_TRUE(CandidateFooter(window, true, &pages).empty());
  EXPECT_TRUE(pages.text.empty());
  EXPECT_TRUE(pages.headings.empty());
}

TEST(OutputUtilTest, UsageIncludesHeadwordAndSanitizesOnlyPanelText) {
  const std::string raw = "甲\t乙\n丙\x7F丁\u0085戊\u2028己\u2029庚";
  auto window = UsageWindow(raw);
  window.set_focused_index(12);
  EXPECT_EQ(CandidateUsagePages(window),
            std::vector<std::string>{"開く  甲 乙 丙 丁 戊 己 庚"});
  EXPECT_EQ(CandidateFooter(window, true), "開く  甲 乙 丙 丁 戊 己 庚");
  EXPECT_EQ(window.usages().information(0).description(), raw);
}

TEST(OutputUtilTest, UsageBreaksPreferSentencesAndRespectBrackets) {
  const std::string sentence = "選択した候補に対応する意味を表示する。";
  const std::string clause = "候補を変更すると、別の用例に移る。";
  EXPECT_EQ(CandidateUsagePages(UsageWindow(sentence + clause)),
            (std::vector<std::string>{sentence, clause}));
  const std::string prefix(31, 'a');
  EXPECT_EQ(CandidateUsagePages(UsageWindow(prefix + "「文」")),
            (std::vector<std::string>{prefix, "「文」"}));
  EXPECT_EQ(CandidateUsagePages(UsageWindow(prefix + "文。")),
            (std::vector<std::string>{prefix, "文。"}));
  // A long run with no suitable break must not stall or lose punctuation.
  EXPECT_EQ(CandidateUsagePages(UsageWindow(std::string(65, '!'))),
            (std::vector<std::string>{std::string(32, '!'),
                                      std::string(32, '!'), "!"}));
}

TEST(OutputUtilTest, UsageAvoidsSeparatingKanaAndJapanesePunctuation) {
  const std::string prefix(31, 'a');
  for (const std::string suffix : {"きゃく", "キュウ", "コーヒー", "ｼｮｯﾌﾟ",
                                   "人々の", "あっという", "カㇺ", "山・川",
                                   "……続く", "――続く", "｢半角｣", "語｣後",
                                   "〖例〗", "字〙次", "“語”", "文．次",
                                   "８％増", "7%分", "￥８円", "1２個"}) {
    EXPECT_EQ(CandidateUsagePages(UsageWindow(prefix + suffix)),
              (std::vector<std::string>{prefix, suffix})) << suffix;
  }
  std::string marks;
  for (int i = 0; i < 32; ++i) marks += "ー";
  EXPECT_EQ(CandidateUsagePages(UsageWindow(marks + marks + "ー")),
            (std::vector<std::string>{marks, marks, "ー"}));
}

TEST(OutputUtilTest, UsageKeepsOnlyNumericSeparatorsInsideNumbers) {
  for (const std::string suffix : {"３．１４％", "1,200円", "2：30発",
                                   "3/4頁", "５／６日", "9.8倍", "１，２３４"}) {
    for (int count : {30, 31}) {
      const std::string prefix(count, 'a');
      EXPECT_EQ(CandidateUsagePages(UsageWindow(prefix + suffix)),
                (std::vector<std::string>{prefix, suffix})) << suffix << count;
    }
  }
  const std::string sentence = std::string(28, 'a') + "１．";
  EXPECT_EQ(CandidateUsagePages(UsageWindow(sentence + "次の項目")),
            (std::vector<std::string>{sentence, "次の項目"}));
}

TEST(OutputUtilTest, PreviewMatchesFullPagesAndValidatesTheHiddenTail) {
  const std::string prefix = "1. 甲\n2. " + std::string(39, 'a') + "か\u3099";
  const auto good = UsageWindow(prefix + "後" + std::string(3000, 'b'));
  UsagePages pages;
  const auto short_form = CandidateFooter(good, true);
  EXPECT_EQ(short_form, CandidateFooter(good, true, &pages));
  EXPECT_EQ(short_form, "1. 甲 2. " + std::string(39, 'a') + "か\u3099…");
  EXPECT_GT(pages.text.size(), 90);
  EXPECT_TRUE(CandidateFooter(UsageWindow(prefix + "後\u2066"), true).empty());
}

TEST(OutputUtilTest, NumberedSensesStayWithTheirExplanation) {
  for (const std::string number : {"2. ", "12. "}) {
    for (int from = 16; from <= 32; ++from) {
      const std::string lead = std::string(from - 1, 'a') + " ";
      const std::string sense = number + "建物の中へ入る。玄関で靴を脱ぐ。";
      EXPECT_EQ(CandidateUsagePages(UsageWindow(lead + sense)),
                (std::vector<std::string>{lead, sense}));
    }
  }
  const std::string first = std::string(24, 'a') + " 3.14 ";
  EXPECT_EQ(CandidateUsagePages(UsageWindow(first + "円周率の近似値。")),
            (std::vector<std::string>{first, "円周率の近似値。"}));
}

TEST(OutputUtilTest, UsageHeadingsKeepCompleteSensesAndNotes) {
  const std::string first = "1. " + std::string(38, 'a');
  const std::string rest = "2. 次\n※注記\n3. 末";
  const auto window = UsageWindow(first + "\n" + rest);
  UsagePages pages;
  EXPECT_EQ(CandidateFooter(window, true, &pages),
            first + " 2. 次 ※…");
  EXPECT_EQ(pages.text,
            (std::vector<std::string>{first.substr(0, 32),
                                      first.substr(32) + " ", "2. 次 ※注記 ",
                                      "3. 末"}));
  EXPECT_EQ(pages.headings, (std::vector<int>{0, 2, 3}));
  auto inflected = UsageWindow("〈注〉\n1. 甲\n2. 乙");
  inflected.set_focused_index(12);
  CandidateFooter(inflected, true, &pages);
  EXPECT_EQ(pages.text,
            (std::vector<std::string>{"開く  〈注〉 1. 甲 ", "2. 乙"}));
  EXPECT_EQ(pages.headings, (std::vector<int>{0, 1}));
}

TEST(OutputUtilTest, UsageHeadingsRequireCompleteConsecutiveNumbering) {
  UsagePages pages;
  for (const std::string body :
       {"1. 甲 2. 乙", "1. 例\n3.14 値", "2. 甲\n3. 乙", "1. 甲\n3. 乙",
        "1. 甲\n2. 乙\n2. 丙", "1. 甲\n2. ", "1. 甲\n02. 乙",
        "1. 甲\n2. 乙\n123456789012345678901234567890. 丙"}) {
    CandidateFooter(UsageWindow(body), true, &pages);
    EXPECT_FALSE(pages.text.empty());
    EXPECT_TRUE(pages.headings.empty());
  }
  const std::string intro(16, 'a');
  CandidateFooter(UsageWindow(intro + "\n1. 甲\n2. 乙"), true, &pages);
  EXPECT_EQ(pages.text,
            (std::vector<std::string>{intro + " ", "1. 甲 ", "2. 乙"}));
  EXPECT_EQ(pages.headings, (std::vector<int>{1, 2}));
}

TEST(OutputUtilTest, JapaneseSenseMarkersPreserveOriginalSpelling) {
  for (const std::string line : {"①道具\n②手段", "① 端\n②　橋",
                                 "１．　移動\n２．　経過"}) {
    UsagePages pages;
    const auto split = line.find('\n');
    CandidateFooter(UsageWindow(line), true, &pages);
    EXPECT_EQ(pages.headings, (std::vector<int>{0, 1}));
    EXPECT_EQ(pages.text, (std::vector<std::string>{line.substr(0, split) + " ",
                                                  line.substr(split + 1)}));
  }
  for (const std::string line :
       {"①甲 ②乙", "①例\n③例", "①甲\n2. 乙", "①甲\n②　", "①甲\n②乙\n②丙",
        "１． 甲\n０２． 乙", "１．２倍\n２．３倍", "①\uFE0F甲\n②乙",
        "1\u20E3. 甲\n2. 乙", "1. 甲\n2. 乙\n③丙"}) {
    UsagePages pages;
    CandidateFooter(UsageWindow(line), true, &pages);
    EXPECT_FALSE(pages.text.empty());
    EXPECT_TRUE(pages.headings.empty());
  }
}

TEST(OutputUtilTest, UsagePreservesJapaneseClustersAndEmojiAtBothLimits) {
  for (const std::string cluster :
       {"か\u3099", "葛\U000E0101", "👩🏾‍💻", "🇯🇵", "ｶﾞ", "ﾊﾟ", "e\u0301",
        "1\u20E3", "\u1100\u1161\u11A8"}) {
    const auto first = std::string(31, 'a') + cluster;
    const auto rest = std::string(15, 'b') + cluster;
    const auto window = UsageWindow(first + rest + "終");
    EXPECT_EQ(CandidateUsagePages(window),
              (std::vector<std::string>{first, rest + "終"}));
    EXPECT_EQ(CandidateFooter(window, true), first + rest + "…");
    EXPECT_EQ(CandidateFooter(UsageWindow(first + rest), true), first + rest);
  }
}

TEST(OutputUtilTest, UsageRejectsAmbiguousLinksAndOversizedText) {
  auto reject = [](const auto& window) {
    EXPECT_TRUE(CandidateUsagePages(window).empty());
    EXPECT_TRUE(CandidateFooter(window, true).empty());
  };
  auto window = UsageWindow("例");
  window.mutable_candidate(0)->set_index(13);
  reject(window);
  window = UsageWindow("例");
  window.mutable_candidate(0)->set_id(15);
  reject(window);
  window = UsageWindow("例");
  window.mutable_usages()->mutable_information(0)->add_candidate_id(15);
  reject(window);
  window = UsageWindow("例");
  auto* other = window.mutable_usages()->add_information();
  other->set_id(33);
  reject(window);
  other->set_id(44);
  other->add_candidate_id(15);
  reject(window);
  reject(UsageWindow(std::string("x\0y", 3)));
  reject(UsageWindow("\xff"));
  window = UsageWindow(std::string(4090, 'x'));  // Plus a 6-byte headword.
  EXPECT_EQ(CandidateUsagePages(window).size(), 128);
  reject(UsageWindow(std::string(4091, 'x')));
  window.mutable_usages()->mutable_information(0)->set_title(
      std::string(4097, 'y'));
  reject(window);
}

TEST(OutputUtilTest, NeighborsRequireMatchingFocusAndUseVisibleIdsLocally) {
  commands::Output output;
  auto* window = output.mutable_candidate_window();
  window->set_size(11);
  for (const auto id : {25, -2, 9}) {
    auto* row = window->add_candidate();
    row->set_index(6 + window->candidate_size());
    row->set_id(id);
  }
  EXPECT_EQ(Neighbors(output).next, 25);
  EXPECT_EQ(Neighbors(output).previous, 9);
  window->set_focused_index(8);
  EXPECT_EQ(Neighbors(output).next, 9);
  EXPECT_EQ(Neighbors(output).previous, 25);
  window->set_focused_index(9);
  auto* all = output.mutable_all_candidate_words();
  for (int id : {-2, 12, 32}) all->add_candidates()->set_id(id);
  all->set_focused_index(1);
  EXPECT_FALSE(Neighbors(output).next.has_value());
  all->mutable_candidates(1)->set_id(9);
  EXPECT_EQ(Neighbors(output).next, 32);
  EXPECT_EQ(Neighbors(output).previous, -2);
  all->mutable_candidates(2)->clear_id();
  EXPECT_FALSE(Neighbors(output).next.has_value());
}

}  // namespace
}  // namespace mozc::unix_frontend

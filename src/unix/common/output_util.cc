// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/common/output_util.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/strings/grapheme_boundary.h"
#include "base/strings/unicode.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "renderer/conversion_status_indicator.h"
#include "unix/common/japanese_break.h"
#include "unix/common/usage_pages.h"

namespace mozc::unix_frontend {

bool IsReadingOnly(const commands::Output& reply) {
  const auto& reading = reply.preedit();
  if (!reply.consumed() || reply.error_code() != commands::Output::SESSION_SUCCESS ||
      !reading.has_cursor() || reading.segment_size() == 0 ||
      reading.has_highlighted_position() || reading.has_transliteration_scope() ||
      reply.has_result() || reply.has_deletion_range() ||
      reply.has_candidate_window() || reply.has_all_candidate_words() ||
      reply.has_incognito_candidate_words() || reply.has_callback() ||
      reply.has_launch_tool_mode() || reply.has_command_sequence_resume_generation() ||
      reply.live_conversion() || reply.live_conversion_pending() ||
      reply.zenz_live_correction_applied() || reply.zenz_live_correction_pending()) {
    return false;
  }
  // FillPreedit emits the normalized reading itself, optionally split at
  // an unresolved Roman suffix. Positions here count code points, not bytes.
  size_t length = 0;
  for (const auto& part : reading.segment()) {
    if (part.value().empty() || part.value().find('\0') != std::string::npos ||
        !strings::IsValidUtf8(part.value()) ||
        strings::CharsLen(part.value()) != part.value_length() ||
        (part.has_key() && part.key() != part.value()) ||
        part.annotation() != commands::Preedit::Segment::UNDERLINE ||
        part.is_stable_mozc_clause()) {
      return false;
    }
    length += part.value_length();
  }
  return reading.cursor() <= length;
}

// The visible rows have consecutive absolute indices and unique IDs. Missing
// IDs are allowed for placeholders. Reject an ambiguous page as a whole so
// clicks, cursor moves, pinning and history actions agree on the same rows.
// Only the received rows count towards the allocation.
bool HasCoherentRows(const commands::CandidateWindow& window) {
  if (window.candidate_size() == 0) return false;
  const uint32_t start = window.candidate(0).index();
  uint32_t next = start;
  std::vector<int32_t> ids;
  ids.reserve(window.candidate_size());
  for (const auto& item : window.candidate()) {
    if (!item.has_index() || !item.has_value() || item.index() >= window.size() ||
        item.index() != next) {
      return false;
    }
    ++next;
    if (item.has_id()) ids.push_back(item.id());
  }
  if (window.has_focused_index() &&
      (window.focused_index() < start || window.focused_index() >= next)) {
    return false;
  }
  std::sort(ids.begin(), ids.end());
  return std::adjacent_find(ids.begin(), ids.end()) == ids.end();
}

uint64_t PassiveSuggestionPage(const commands::CandidateWindow& window) {
  if (!window.has_category() || window.category() != commands::SUGGESTION ||
      window.has_focused_index() || !window.candidate_page_generation() ||
      !HasCoherentRows(window)) {
    return 0;
  }
  return window.candidate_page_generation();
}

bool IsSuggestionCommit(const commands::Output& reply) {
  const auto& result = reply.result();
  const auto& text = result.value();
  return reply.consumed() && reply.error_code() == commands::Output::SESSION_SUCCESS &&
         result.type() == commands::Result::STRING && !text.empty() &&
         text.find('\0') == std::string::npos && strings::IsValidUtf8(text) &&
         result.cursor_offset() <= 0 &&
         -static_cast<int64_t>(result.cursor_offset()) <=
             static_cast<int64_t>(strings::CharsLen(text)) &&
         !reply.has_deletion_range() && !reply.has_callback() &&
         !reply.has_launch_tool_mode() &&
         !reply.has_command_sequence_resume_generation();
}

bool IsDelayedCommand(const commands::SessionCommand& command) {
  using Cmd = commands::SessionCommand;
  switch (command.type()) {
    case Cmd::APPLY_LIVE_CONVERSION:
    case Cmd::APPLY_ZENZ_LIVE_CORRECTION:
      return command.has_live_conversion_generation() &&
             command.has_live_conversion_key();
    case Cmd::RESUME_COMMAND_SEQUENCE:
      return command.has_command_sequence_generation();
    default:
      return false;
  }
}

PreeditRole ResolvePreeditRole(const commands::Output& output,
                               const commands::Preedit::Segment& segment) {
  // Match TSF's precedence even while an earlier result is retained during
  // a pending conversion. Never infer provenance from a key/value mismatch.
  using Preedit = commands::Preedit;
  if (segment.is_pending_roman()) return PreeditRole::kPendingRoman;
  if (output.zenz_live_correction_applied()) return PreeditRole::kCorrection;
  if (segment.annotation() == Preedit::Segment::HIGHLIGHT) {
    return PreeditRole::kConverted;
  }
  if (segment.annotation() == Preedit::Segment::UNDERLINE &&
      (output.preedit().transliteration_scope() ==
           Preedit::TRANSLITERATION_SCOPE_WHOLE ||
       (output.live_conversion() && segment.is_stable_mozc_clause()))) {
    return PreeditRole::kConverted;
  }
  return PreeditRole::kInput;
}

namespace {
constexpr size_t kMaxReadingBytes = 4096;
}  // namespace

// The caller supplies a separate, single-line caption. A malformed key must
// never split that line, truncate it at NUL or reorder adjacent status text.
// Keep legitimate combining marks, variation selectors and joiners intact.
bool IsPanelReading(std::string_view text) {
  if (text.empty() || text.size() > kMaxReadingBytes ||
      !strings::IsValidUtf8(text)) {
    return false;
  }
  for (char32_t c : Utf8AsChars32(text)) {
    if (c < 0x20 || (c >= 0x7f && c <= 0x9f) || c == 0x061c ||
        c == 0x200e || c == 0x200f || (c >= 0x2028 && c <= 0x202e) ||
        (c >= 0x2066 && c <= 0x2069)) {
      return false;
    }
  }
  return true;
}

std::string LiveReading(const commands::Output& output) {
  if (!output.live_conversion() && !output.live_conversion_pending() &&
      !output.pre_live_conversion_reading()) {
    return {};
  }
  // Match the Windows renderer for segments without a key, including
  // unresolved Roman input. Never infer, normalize or transliterate here.
  std::string text;
  for (const auto& segment : output.preedit().segment()) {
    const auto& part = segment.key().empty() ? segment.value() : segment.key();
    if (part.size() > kMaxReadingBytes - text.size() || !IsPanelReading(part)) {
      return {};
    }
    text += part;
  }
  return text;
}

std::string FocusedReading(const commands::Output& output) {
  const auto& page = output.candidate_window();
  const auto& preedit = output.preedit();
  // In single-panel mode EngineConverter replaces the parent with a
  // MAIN page of character forms. Only the child has the displayed value
  // and a local index. Never use a parent heading or a hidden cascade.
  const bool forms = page.category() == commands::TRANSLITERATION &&
                     page.has_display_type() && page.display_type() == commands::MAIN;
  if (!page.has_category() || (!forms && page.category() != commands::CONVERSION) ||
      !page.has_focused_index() || !preedit.has_highlighted_position() ||
      !HasCoherentRows(page)) {
    return {};
  }
  // FillConversion emits a source key on every clause, including compounds
  // covering multiple segments. A candidate's content key can omit a suffix.
  const commands::Preedit::Segment* selected = nullptr;
  size_t position = 0;
  for (const auto& part : preedit.segment()) {
    if (part.value().empty() || !strings::IsValidUtf8(part.value()) ||
        strings::CharsLen(part.value()) != part.value_length()) {
      return {};
    }
    if (part.annotation() == commands::Preedit::Segment::HIGHLIGHT) {
      if (selected || position != preedit.highlighted_position()) return {};
      selected = &part;
    }
    position += part.value_length();
  }
  if (!selected || selected->is_pending_roman() ||
      selected->key() == selected->value() || !IsPanelReading(selected->key())) {
    return {};
  }
  for (const auto& row : page.candidate()) {
    if (row.index() == page.focused_index() && row.has_id() &&
        (!forms || row.id() < 0) && row.value() == selected->value()) {
      return selected->key();
    }
  }
  return {};
}

// FocusedReading already validated this single-line key and bounded it to
// 4096 bytes. Keep every byte (including spaces) without interpreting digits
// as sense numbers. Count clusters, not bytes or UTF-8 code points.
std::vector<std::string> FocusedReadingPages(const commands::Output& output) {
  std::string reading = FocusedReading(output);
  constexpr size_t kWidth = 32;
  if (reading.empty()) return {};
  std::vector<std::string> pages;
  if (reading.size() <= kWidth) {
    pages.push_back(std::move(reading));
    return pages;
  }
  const std::string_view text = reading;
  size_t start = 0;
  size_t cluster = 0;
  size_t width = 0;
  size_t last_break = 0;
  size_t break_width = 0;
  char32_t previous = 0;
  for (size_t end = 1; end <= text.size(); ++end) {
    if (!strings::IsGraphemeBoundary(text.substr(cluster), end - cluster)) {
      continue;
    }
    // Reading pages do not interpret dictionary delimiters. Keep a kana
    // group together where possible, without rescanning or losing spaces.
    const char32_t current = Utf8AsChars32(text.substr(cluster)).front();
    if (width && japanese_break::Allowed(previous, current)) {
      last_break = cluster;
      break_width = width;
    }
    previous = current;
    if (width == kWidth) {
      // A pathological run of dependent marks must still make progress.
      if (last_break <= start) {
        last_break = cluster;
        break_width = width;
      }
      pages.emplace_back(text.substr(start, last_break - start));
      start = last_break;
      width -= break_width;
    }
    ++width;
    cluster = end;
  }
  pages.emplace_back(text.substr(start));
  return pages;
}

ConversionIndicator::ConversionIndicator(const config::Config& settings) {
  using Config = config::Config;
  const auto& style = settings.conversion_status_indicator_style();
  if (settings.incognito_mode() || !settings.show_conversion_status_indicator()) {
    return;
  }
  if (style.label() == Config::CONVERSION_STATUS_COLOR_ONLY) {
    style_ = Style::kColor;
    return;
  }
  const bool symbol = style.label() == Config::CONVERSION_STATUS_SYMBOL ||
                      style.shape() == Config::CONVERSION_STATUS_CIRCLE;
  style_ = symbol ? Style::kSymbol : Style::kFull;
}

std::string ConversionIndicator::Label(const commands::Output& output,
                                       bool japanese) const {
  if (!enabled() || style_ == Style::kColor ||
      renderer::ShouldHideConversionStatusForCandidate(
          output, output.candidate_window().candidate_size() > 0)) {
    return {};
  }
  // Same interpretation as the desktop renderers, including pending
  // corrections over retained text. No debug strings or field text.
  const bool symbol = style_ == Style::kSymbol;
  using Status = renderer::ConversionDisplayStatus;
  switch (renderer::ResolveConversionDisplayStatus(output)) {
    case Status::kReading:
      if (symbol) return "あ";
      return japanese ? "入力中" : "Composing";
    case Status::kMozc:
      return symbol ? "M" : "Mozc";
    case Status::kZenzPending:
      return symbol ? "…" : "AI…";
    case Status::kZenz:
      return symbol ? "A" : "AI";
    case Status::kHidden:
      return {};
  }
  return {};
}

namespace {
constexpr char kCharacterForms[] = "そのほかの文字種";
constexpr char kOtherForms[] = "Other character forms";

// The one-panel group is the final parent row. EngineConverter assigns
// it the first child's negative ID. At the same absolute index the flat
// list contains that actual child, not the heading. A matching string
// alone is never sufficient: it may be user text or a transliteration.
bool IsCharacterFormsGroup(const commands::Output& output,
                           const commands::CandidateWindow::Candidate& row) {
  const auto& window = output.candidate_window();
  const auto& words = output.all_candidate_words();
  if (window.category() != commands::CONVERSION || !row.has_id() ||
      row.id() >= 0 || row.value() != kCharacterForms ||
      !row.has_index() || !window.size() || row.index() != window.size() - 1 ||
      row.index() >= static_cast<uint32_t>(words.candidates_size())) {
    return false;
  }
  const auto& child = words.candidates(row.index());
  return child.has_index() && child.index() == row.index() &&
         child.has_id() && child.id() == row.id() && child.has_value() &&
         child.value() != row.value();
}
}  // namespace

std::string CandidateText(const commands::Output& output,
                          const commands::CandidateWindow::Candidate& item,
                          bool japanese) {
  const auto& a = item.annotation();
  if (!japanese && !a.has_display_value() && IsCharacterFormsGroup(output, item)) {
    return a.prefix() + kOtherForms + a.suffix();
  }
  return CandidateText(item);
}

std::string CandidateText(const commands::CandidateWindow::Candidate& item) {
  const auto& a = item.annotation();
  return a.prefix() + (a.has_display_value() ? a.display_value() : item.value()) +
         a.suffix();
}

bool HasRenderableUsageList(const commands::CandidateWindow& window) {
  const auto& list = window.usages();
  if (!list.has_focused_index() || list.category() != commands::USAGE ||
      list.focused_index() >= static_cast<uint32_t>(list.information_size()) ||
      list.information_size() > window.candidate_size() ||
      !window.has_focused_index() || !HasCoherentRows(window)) {
    return false;
  }
  using Link = std::pair<int32_t, int32_t>;
  std::vector<Link> forward, reverse;
  const auto& focused = list.information(list.focused_index());
  for (const auto& row : window.candidate()) {
    if (row.index() == window.focused_index() &&
        (!row.has_information_id() || row.information_id() != focused.id())) {
      return false;
    }
    if (!row.has_information_id()) continue;
    if (!row.has_id()) return false;
    forward.emplace_back(row.id(), row.information_id());
  }
  std::vector<int32_t> entries;
  for (const auto& entry : list.information()) {
    if (!entry.has_id() || entry.candidate_id_size() == 0 ||
        !IsUsageText(entry.title(), entry.description())) {
      return false;
    }
    entries.push_back(entry.id());
    for (int32_t id : entry.candidate_id()) {
      if (reverse.size() >= forward.size()) return false;
      reverse.emplace_back(id, entry.id());
    }
  }
  std::sort(entries.begin(), entries.end());
  std::sort(forward.begin(), forward.end());
  std::sort(reverse.begin(), reverse.end());
  return forward == reverse &&
         std::adjacent_find(entries.begin(), entries.end()) == entries.end();
}

commands::CandidateWindow RendererWindow(const commands::Output& output,
                                         bool japanese, bool show_usage) {
  commands::CandidateWindow visible = output.candidate_window();
  // The renderer sends page-local gestures. Pinning and candidate commands
  // belong to the input engine. Do not forward their private input reading.
  visible.clear_pin_reading();
  visible.clear_sub_candidate_window();
  show_usage = show_usage && HasRenderableUsageList(visible);
  if (!show_usage) visible.clear_usages();
  for (auto& row : *visible.mutable_candidate()) {
    if (!show_usage) row.clear_information_id();
    if (row.pinned()) {
      row.mutable_annotation()->set_shortcut(CandidateLabel(row, japanese));
    }
    if (!japanese && !row.annotation().has_display_value() &&
        IsCharacterFormsGroup(output, row)) {
      row.mutable_annotation()->set_display_value(kOtherForms);
    }
  }
  // Qt suppresses the passive suggestion hint by its original wire label.
  if (!japanese && visible.category() != commands::SUGGESTION &&
      visible.footer().has_label()) {
    const auto label = LocalizeFooter(visible, visible.footer().label(), false);
    visible.mutable_footer()->set_label(label);
  }
  return visible;
}

std::string CandidateLabel(const commands::CandidateWindow::Candidate& item,
                           bool japanese) {
  if (item.pinned()) return japanese ? "固" : "Pin";
  return item.annotation().shortcut();
}

// Translate only known server labels, never the adjoining dictionary text,
// page guide or active key binding. An absent action label may be intentional
// (e.g. an unbound shortcut). Do not synthesize one from an annotation.
std::string LocalizeFooter(const commands::CandidateWindow& window,
                           std::string text, bool japanese) {
  const auto& footer = window.footer();
  if (japanese || !footer.has_label() || footer.label().empty()) return text;
  const std::string_view label = footer.label();
  if (!text.starts_with(label)) return text;
  if (window.category() == commands::SUGGESTION && label == "Tabキーで選択") {
    text.replace(0, label.size(), "Tab to select");
  } else if (window.category() == commands::TRANSLITERATION &&
             label == kCharacterForms) {
    text.replace(0, label.size(), kOtherForms);
  } else if ((window.category() == commands::CONVERSION ||
              window.category() == commands::PREDICTION) &&
             window.has_focused_index() && window.focused_index() < window.size()) {
    for (const auto& item : window.candidate()) {
      if (item.index() != window.focused_index()) continue;
      const bool history = item.annotation().deletable();
      if (!history && !item.annotation().suppressible()) break;
      const std::string_view suffix = history ? "で履歴削除" : "で候補非表示";
      if (label.size() > suffix.size() && label.ends_with(suffix)) {
        text.replace(label.size() - suffix.size(), suffix.size(),
                     history ? " to delete from history" : " to hide candidate");
      }
      break;
    }
  }
  return text;
}

namespace {
// The server decides whether to supply dictionary entries. Several inflected
// forms can share the same entry. The two focus indices are in different
// spaces, so verify the linkage in both directions before showing a gloss.
std::string FocusedUsage(const commands::CandidateWindow& window,
                         UsagePages* usage_pages) {
  const auto& list = window.usages();
  if (list.category() != commands::USAGE || !list.has_focused_index() ||
      list.focused_index() >= static_cast<uint32_t>(list.information_size()) ||
      !window.has_focused_index() || window.focused_index() >= window.size()) {
    return {};
  }
  const auto& entry = list.information(list.focused_index());
  if (!entry.has_id() || entry.description().empty()) return {};
  const commands::CandidateWindow::Candidate* selected = nullptr;
  for (const auto& row : window.candidate()) {
    if (!row.has_index() || row.index() != window.focused_index()) continue;
    if (selected || !row.has_id() || !row.has_information_id() ||
        row.information_id() != entry.id()) {
      return {};
    }
    selected = &row;
  }
  if (!selected) return {};
  for (const auto& row : window.candidate()) {
    if (&row != selected && row.has_id() && row.id() == selected->id()) {
      return {};
    }
  }
  for (const auto& info : list.information()) {
    const auto& ids = info.candidate_id();
    if (&info == &entry) {
      if (std::count(ids.begin(), ids.end(), selected->id()) != 1) return {};
    } else if ((info.has_id() && info.id() == entry.id()) ||
               std::find(ids.begin(), ids.end(), selected->id()) != ids.end()) {
      return {};
    }
  }

  return FormatUsage(entry.title(), selected->value(), entry.description(),
                     usage_pages);
}

}  // namespace

std::string CandidateFooter(const commands::CandidateWindow& window,
                            bool show_usage,
                            UsagePages* usage_pages, bool preview_usage) {
  if (usage_pages) *usage_pages = {};
  const auto& footer = window.footer();
  std::string text = footer.has_label() ? footer.label() : footer.sub_label();
  if (footer.index_visible() && window.has_focused_index() &&
      window.focused_index() < window.size()) {
    if (!text.empty()) text += " ";
    if (!footer.page_guide().empty()) {
      text += footer.page_guide();
    } else {
      text += std::to_string(window.focused_index() + 1);
      text += "/";
      text += std::to_string(window.size());
    }
  }
  if (show_usage) {
    const auto preview = FocusedUsage(window, usage_pages);
    if (!preview_usage) return text;
    if (!text.empty() && !preview.empty()) text += "  ";
    text += preview;
  }
  return text;
}

std::vector<commands::SessionCommand> CandidateActions(
    const commands::CandidateWindow& window,
    const commands::CandidateWindow::Candidate& item) {
  using Cmd = commands::SessionCommand;
  std::vector<Cmd> actions;
  if (!item.has_id()) return actions;
  if (window.category() == commands::CONVERSION &&
      !window.pin_reading().empty() && !item.value().empty() &&
      (item.pinned() || item.pin_eligible())) {
    const auto add = [&](Cmd::CommandType type) -> Cmd& {
      auto& cmd = actions.emplace_back();
      cmd.set_type(type);
      cmd.set_id(item.id());
      cmd.set_pin_reading(window.pin_reading());
      cmd.set_text(item.value());
      return cmd;
    };
    add(item.pinned() ? Cmd::UNPIN_CANDIDATE : Cmd::PIN_CANDIDATE);
    // Only ordinary single-segment rows carry a verified key and value.
    // Require unpinning first and never substitute a history deletion.
    if (!item.pinned() && item.id() >= 0 && window.candidate_page_generation() &&
        item.annotation().suppressible() && !item.annotation().deletable()) {
      add(Cmd::SUPPRESS_CANDIDATE)
          .set_candidate_page_generation(window.candidate_page_generation());
    }
  }
  if (item.annotation().deletable()) {
    auto& cmd = actions.emplace_back();
    cmd.set_type(Cmd::DELETE_CANDIDATE_FROM_HISTORY);
    cmd.set_id(item.id());
  }
  return actions;
}

CandidateNeighbors Neighbors(const commands::Output& output) {
  CandidateNeighbors result;
  const auto& page = output.candidate_window();
  const int size = page.candidate_size();
  if (size == 0) return result;
  const auto assign = [](const auto& item, auto& slot) {
    if (item.has_id()) slot = item.id();
  };
  if (!page.has_focused_index()) {
    assign(page.candidate(0), result.next);
    assign(page.candidate(size - 1), result.previous);
    return result;
  }
  const auto& all = output.all_candidate_words();
  const uint32_t count = all.candidates_size();
  for (int i = 0; i < size; ++i) {
    const auto& row = page.candidate(i);
    if (row.index() != page.focused_index()) continue;
    // The flat list can have a different index space for cascading entries.
    const uint32_t focus = all.focused_index();
    if (all.has_focused_index() && focus < count && row.has_id() &&
        all.candidates(focus).has_id() &&
        all.candidates(focus).id() == row.id()) {
      assign(all.candidates((focus + 1) % count), result.next);
      assign(all.candidates((focus + count - 1) % count), result.previous);
    } else {
      if (i + 1 < size) assign(page.candidate(i + 1), result.next);
      if (i > 0) assign(page.candidate(i - 1), result.previous);
    }
    break;
  }
  return result;
}

}  // namespace mozc::unix_frontend

// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_COMMON_OUTPUT_UTIL_H_
#define MOZC_UNIX_COMMON_OUTPUT_UTIL_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "unix/common/usage_pages.h"

namespace mozc::unix_frontend {

// Mode changes are independent of conversion status. These fixed labels
// contain no input text and must never be inserted in a client preedit.
class ModeIndicator {
 public:
  static constexpr unsigned kDurationMs = 800;
  ModeIndicator() = default;
  explicit ModeIndicator(const config::Config& config)
      : enabled_(!config.incognito_mode() && !config.presentation_mode() &&
                 config.use_mode_indicator()),
        // The inherited Windows default must not opt existing Linux
        // profiles into a popup on every focus change.
        on_focus_(config.has_use_mode_indicator_on_focus() &&
                  config.use_mode_indicator_on_focus()) {}
  bool enabled() const { return enabled_; }
  bool on_focus() const { return enabled_ && on_focus_; }
  static const char* Label(commands::CompositionMode mode, bool japanese) {
    switch (mode) {
      case commands::DIRECT: return japanese ? "直接入力" : "Direct input";
      case commands::HIRAGANA: return japanese ? "ひらがな" : "Hiragana";
      case commands::FULL_KATAKANA: return japanese ? "全角カタカナ" : "Katakana";
      case commands::HALF_KATAKANA:
        return japanese ? "半角カタカナ" : "Half-width katakana";
      case commands::FULL_ASCII: return japanese ? "全角英数" : "Wide Latin";
      case commands::HALF_ASCII: return japanese ? "半角英数" : "Latin";
      default: return "";
    }
  }

 private:
  bool enabled_ = false;
  bool on_focus_ = false;
};

// Validate the narrow RESTRICT_COMPOSITION acknowledgement before updating
// either frontend. Only the preedit can be applied, never a command or edit.
bool IsReadingOnly(const commands::Output& reply);

// Nonempty, consecutive absolute row indices and unambiguous IDs. An
// unselectable placeholder may lack an ID, including on suggestion pages.
bool HasCoherentRows(const commands::CandidateWindow& window);

// A nonzero server generation authorizes only an explicit gesture on an
// unfocused suggestion. Neither an ordinary selection nor a row ID is a ticket.
uint64_t PassiveSuggestionPage(const commands::CandidateWindow& window);

// A partial suggestion may leave a preedit, never a second edit or callback.
bool IsSuggestionCommit(const commands::Output& reply);

// Only commands with a stale-generation guard may run from a timer.
// The caller also has to check focus and cancel timers on context changes.
bool IsDelayedCommand(const commands::SessionCommand& command);

// Presentation only. A converted clause need not be focused. Keep the
// original segment annotation for underline, selection and cursor handling.
enum class PreeditRole { kInput, kConverted, kCorrection, kPendingRoman };
PreeditRole ResolvePreeditRole(const commands::Output& output,
                               const commands::Preedit::Segment& segment);

// Single-line display validation shared by panel producers and the Qt sink.
bool IsPanelReading(std::string_view text);

// The caller controls visibility according to config, privacy and UI support.
std::string LiveReading(const commands::Output& output);

// Original input of a highlighted clause, including its active character
// forms page. Call only in an ordinary field with candidate details. This
// is not a dictionary pronunciation or a substitute for a session key.
std::string FocusedReading(const commands::Output& output);

// Explicit panel navigation and the capped automatic preview always use
// the same validated reading. Each page holds at most 32 whole graphemes.
std::vector<std::string> FocusedReadingPages(const commands::Output& output);

// A color-only badge cannot be expressed by a native text panel. By default
// (e.g. before GetConfig succeeds), no indicator is shown. The caller must
// also honor privacy and must never include this text in the preedit.
class ConversionIndicator final {
 public:
  ConversionIndicator() = default;
  explicit ConversionIndicator(const config::Config& config);
  bool enabled() const { return style_ != Style::kOff; }
  std::string Label(const commands::Output& output, bool japanese) const;

 private:
  enum class Style : uint8_t { kOff, kFull, kSymbol, kColor };
  Style style_ = Style::kOff;
};

// Only govern automatic disclosure. A menu remains available under the
// frontend's existing authorization and lifetime checks.
struct CandidatePreview {
  bool reading = false;
  bool usage = false;
  CandidatePreview() = default;
  explicit CandidatePreview(const config::Config& config)
      : reading(!config.incognito_mode() && config.linux_show_focused_reading()),
        usage(!config.incognito_mode() && config.linux_show_usage_preview()) {}
};

// Display fields are never used as command payloads.
std::string CandidateText(const commands::CandidateWindow::Candidate& item);
// The Qt info window renders the entire visible page. Validate all
// forward and reverse links, including shared entries, before publishing.
bool HasRenderableUsageList(const commands::CandidateWindow& window);

// Localize a visible-only copy for the external renderer. No flat candidates
// or other unneeded parts of Output leave the frontend.
commands::CandidateWindow RendererWindow(const commands::Output& output,
                                         bool japanese,
                                         bool show_usage = true);
std::string CandidateText(const commands::Output& output,
                          const commands::CandidateWindow::Candidate& item,
                          bool japanese);
std::string CandidateLabel(const commands::CandidateWindow::Candidate& item,
                           bool japanese);
std::string LocalizeFooter(const commands::CandidateWindow& window,
                           std::string text, bool japanese);

// If requested, replace usage_pages with the complete dictionary text
// underlying the preview. Each page contains at most 32 Mozkey graphemes,
// without numbering or extra separators. Check privacy before enabling.
std::string CandidateFooter(const commands::CandidateWindow& window,
                            bool show_usage = false,
                            UsagePages* usage_pages = nullptr,
                            bool preview_usage = true);

// Only the frontend holding the original page may build these commands.
// The caller must suppress the menu in private and incognito contexts.
std::vector<commands::SessionCommand> CandidateActions(
    const commands::CandidateWindow& window,
    const commands::CandidateWindow::Candidate& item);

// Cursor movement is by candidate, not by page. IDs can be negative.
struct CandidateNeighbors {
  std::optional<int32_t> previous;
  std::optional<int32_t> next;
};
CandidateNeighbors Neighbors(const commands::Output& output);

}  // namespace mozc::unix_frontend

#endif  // MOZC_UNIX_COMMON_OUTPUT_UTIL_H_

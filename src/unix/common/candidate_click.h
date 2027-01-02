// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_COMMON_CANDIDATE_CLICK_H_
#define MOZC_UNIX_COMMON_CANDIDATE_CLICK_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace mozc::unix_frontend {

// Linux Qt -> IBus. Only a row on the visible page or a direction.
// The engine owns page navigation. No text, candidate ID or general command.
enum class PageStep : uint8_t {
  kPrevious = 1, kNext = 2,
  // For a clipped page, request only the direction of a highlight change.
  // Keep the one-byte envelope disjoint from the four-byte click payload.
  kPreviousRow = 3, kNextRow = 4,
};
struct CandidateGesture {
  std::optional<PageStep> step;
  uint32_t row = 0;  // Used only for a click.
};

// Qt expresses one standard wheel detent as 120 eighths of a degree.
// Keep fractional motion local to one page and one continuous direction.
// Pixel-only devices use one logical row as their threshold. Never replay
// surplus motion against a page whose ticket has not yet been issued.
std::optional<PageStep> AccumulateWheel(int delta, int& pending, int threshold = 120);
std::string NewPageTicket();
int OpenClickReceiver();
bool SendClick(uint32_t engine_pid, std::string_view ticket, uint32_t row);
bool SendPageStep(uint32_t engine_pid, std::string_view ticket, PageStep step);
std::optional<CandidateGesture> ReceiveGesture(
    int fd, std::string_view ticket, const std::string& renderer_path);

}  // namespace mozc::unix_frontend
#endif  // MOZC_UNIX_COMMON_CANDIDATE_CLICK_H_

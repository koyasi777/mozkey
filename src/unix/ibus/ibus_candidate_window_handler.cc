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

#include "unix/ibus/ibus_candidate_window_handler.h"

#include <algorithm>
#include <cstddef>
#include <string>

#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "unix/common/output_util.h"
#include "unix/ibus/ibus_wrapper.h"

namespace mozc {
namespace ibus {

namespace {

// libibus requires 1 <= page_size <= 16 (ibuslookuptable.h).
constexpr size_t kMaxPageSize = 16;

}  // namespace

void IBusCandidateWindowHandler::Update(IbusEngineWrapper* engine,
                                        const commands::Output& output) {
  UpdateCandidateWindow(engine, output);
}

void IBusCandidateWindowHandler::UpdateCursorRect(IbusEngineWrapper* engine) {
  // Nothing to do because IBus takes care of where to show its candidate
  // window.
}

void IBusCandidateWindowHandler::Hide(IbusEngineWrapper* engine) {
  engine->HideLookupTable();
}

void IBusCandidateWindowHandler::Show(IbusEngineWrapper* engine) {
  engine->ShowLookupTable();
}

bool IBusCandidateWindowHandler::UpdateCandidateWindow(
    IbusEngineWrapper* engine, const commands::Output& output) {
  if (!output.has_candidate_window() ||
      output.candidate_window().candidate_size() == 0) {
    engine->HideLookupTable();
    return true;
  }

  const commands::CandidateWindow& candidate_window = output.candidate_window();
  const bool cursor_visible = candidate_window.has_focused_index();
  int cursor_pos = 0;
  if (candidate_window.has_focused_index()) {
    for (int i = 0; i < candidate_window.candidate_size(); ++i) {
      if (candidate_window.focused_index() ==
          candidate_window.candidate(i).index()) {
        cursor_pos = i;
      }
    }
  }

  // The supplied rows represent the server's visible window, including
  // incomplete final pages and user-configured suggestion counts.
  const size_t page_size =
      std::min<size_t>(candidate_window.candidate_size(), kMaxPageSize);
  IbusLookupTableWrapper table(page_size, cursor_pos, cursor_visible);
  if (candidate_window.direction() == commands::CandidateWindow::VERTICAL) {
    table.SetOrientation(IBUS_ORIENTATION_VERTICAL);
  } else {
    table.SetOrientation(IBUS_ORIENTATION_HORIZONTAL);
  }

  for (int i = 0; i < candidate_window.candidate_size(); ++i) {
    const commands::CandidateWindow::Candidate& candidate =
        candidate_window.candidate(i);
    std::string text =
        unix_frontend::CandidateText(output, candidate, japanese_labels_);
    if (!candidate.annotation().description().empty()) {
      text += "  " + candidate.annotation().description();
    }
    table.AppendCandidate(text);
    // Append empty labels too, otherwise IBus invents numeric shortcuts.
    table.AppendLabel(unix_frontend::CandidateLabel(candidate, japanese_labels_));
  }

  // `table` is released by UpdateLookupTable.
  engine->UpdateLookupTable(&table);
  return true;
}

void IBusCandidateWindowHandler::OnIBusCustomFontDescriptionChanged(
    const std::string& custom_font_description) {
  // Do nothing
  // The custom font description is managed by ibus directly.
}

void IBusCandidateWindowHandler::OnIBusUseCustomFontDescriptionChanged(
    bool use_custom_font_description) {
  // Do nothing
  // The custom font description is managed by ibus directly.
}

}  // namespace ibus
}  // namespace mozc

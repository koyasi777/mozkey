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

#ifndef MOZC_UNIX_IBUS_PREEDIT_HANDLER_H_
#define MOZC_UNIX_IBUS_PREEDIT_HANDLER_H_

#include <cstdint>
#include <optional>

#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "unix/ibus/ibus_wrapper.h"

namespace mozc {
namespace ibus {

namespace internal {
// Returns the position to report as the IBus preedit caret (UTF-32 character
// index). The active editing caret must win over the highlighted segment when
// displaying live conversion; ordinary conversion retains Mozc's legacy IBus
// candidate-window positioning behavior.
uint32_t GetPreeditCursorPosition(const commands::Output& output);
}  // namespace internal

// Copy only supported presentation attributes from the active config.
// IBus has no RGB channel for the underline.
struct PreeditColors {
  std::optional<uint32_t> foreground;
  std::optional<uint32_t> background;
  // Used only for a highlight without a custom background.
  uint32_t highlight_background = 0xd1eaff;
};

class PreeditHandler {
 public:
  PreeditHandler() = default;
  ~PreeditHandler() = default;

  // A new input context cannot inherit the previous one's visible preedit.
  void BeginFocus() { visible_ = false; }
  bool visible() const { return visible_; }
  void SetColors(const config::Config& config);
  bool Update(IbusEngineWrapper* engine, const commands::Output& output);

 private:
  PreeditColors input_;
  PreeditColors pending_;
  PreeditColors target_;
  PreeditColors correction_;
  bool visible_ = false;
};

}  // namespace ibus
}  // namespace mozc
#endif  // MOZC_UNIX_IBUS_PREEDIT_HANDLER_H_

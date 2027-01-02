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

#include "unix/ibus/preedit_handler.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

#include "absl/log/log.h"
#include "base/strings/unicode.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "unix/common/output_util.h"
#include "unix/ibus/ibus_wrapper.h"

namespace mozc {
namespace ibus {

namespace {
constexpr double kMinimumContrast = 4.5;

double LinearComponent(uint32_t byte) {
  const double x = (byte & 255) / 255.0;
  return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
}

double Luminance(uint32_t color) {
  return 0.2126 * LinearComponent(color >> 16) +
         0.7152 * LinearComponent(color >> 8) +
         0.0722 * LinearComponent(color);
}

double Contrast(double a, double b) {
  return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

bool PreferWhite(double luminance) {
  return Contrast(luminance, 1.0) > Contrast(luminance, 0.0);
}

// With an explicit background, inheriting the application's text color
// could make even unselected clauses disappear. Resolve only the missing
// channel on config refresh. Preserve user pairs and system theme defaults.
void ResolveColors(PreeditColors& colors) {
  if (colors.background && !colors.foreground) {
    colors.foreground = PreferWhite(Luminance(*colors.background)) ? 0xffffff : 0;
  } else if (colors.foreground && !colors.background) {
    // Firefox needs both channels for a highlight. Keep the usual pale
    // blue when readable, without changing the background of plain input.
    const double fg = Luminance(*colors.foreground);
    if (Contrast(fg, Luminance(colors.highlight_background)) < kMinimumContrast) {
      colors.highlight_background = PreferWhite(fg) ? 0xffffff : 0;
    }
  }
}

// IBus supplies no application background. Only derive a muted foreground
// when we supply the background as well. Scale the slider to the readable
// part of the range, so 100% cannot turn a pending letter invisible.
uint32_t PendingForeground(uint32_t background, uint32_t percent) {
  const double luminance = Luminance(background);
  const bool dark = PreferWhite(luminance);
  // Find the furthest neutral tone retaining at least 4.5:1 contrast
  // with the configured sRGB background. This is done on config refresh.
  int low = 0;
  int high = 256;
  while (high - low > 1) {
    const int step = (low + high) / 2;
    const double tone = LinearComponent(dark ? 255 - step : step);
    if (Contrast(luminance, tone) >= kMinimumContrast) {
      low = step;
    } else {
      high = step;
    }
  }
  const uint32_t shift = low * std::min(percent, 100u) / 100;
  return (dark ? 255 - shift : shift) * 0x010101u;
}
}  // namespace

void PreeditHandler::SetColors(const config::Config& config) {
  input_ = {};
  target_ = {};
  if (config.use_custom_preedit_text_color()) {
    input_.foreground = config.preedit_text_color();
  }
  if (config.use_custom_preedit_background_color()) {
    input_.background = config.preedit_background_color();
  }
  pending_ = input_;
  if (config.dim_pending_roman_input() && input_.background) {
    pending_.foreground = PendingForeground(
        *input_.background, config.pending_roman_dimness_percent());
  }
  if (config.use_custom_preedit_target_text_color()) {
    target_.foreground = config.preedit_target_text_color();
  }
  if (config.use_custom_preedit_target_background_color()) {
    target_.background = config.preedit_target_background_color();
  }
  correction_ = target_;
  if (config.use_custom_zenz_live_correction_text_color()) {
    correction_.foreground = config.zenz_live_correction_text_color();
  }
  if (config.use_custom_zenz_live_correction_background_color()) {
    correction_.background = config.zenz_live_correction_background_color();
  }
  for (auto* colors : {&input_, &pending_, &target_, &correction_}) {
    ResolveColors(*colors);
  }
}

namespace {
std::pair<IbusTextWrapper, int> ComposePreeditText(
    const commands::Output& output, const PreeditColors& input,
    const PreeditColors& target, const PreeditColors& correction,
    const PreeditColors& pending) {
  const auto& preedit = output.preedit();
  std::string data;
  for (int i = 0; i < preedit.segment_size(); ++i) {
    data.append(preedit.segment(i).value());
  }
  IbusTextWrapper text(data);

  int start = 0;
  int end = 0;
  for (int i = 0; i < preedit.segment_size(); ++i) {
    const commands::Preedit::Segment& segment = preedit.segment(i);
    IBusAttrUnderline attr = IBUS_ATTR_UNDERLINE_ERROR;
    switch (segment.annotation()) {
      case commands::Preedit::Segment::NONE:
        attr = IBUS_ATTR_UNDERLINE_NONE;
        break;
      case commands::Preedit::Segment::UNDERLINE:
        attr = IBUS_ATTR_UNDERLINE_SINGLE;
        break;
      case commands::Preedit::Segment::HIGHLIGHT:
        attr = IBUS_ATTR_UNDERLINE_DOUBLE;
        break;
      default:
        LOG(ERROR) << "unknown annotation:" << segment.annotation();
        break;
    }
    // IBus indexes Unicode code points in the displayed string, including
    // combining marks. Derive both style runs and the final caret bound
    // from that same string instead of trusting a second length field.
    if (segment.value().empty()) continue;
    end += strings::CharsLen(segment.value());
    text.AppendAttribute(IBUS_ATTR_TYPE_UNDERLINE, attr, start, end);

    using unix_frontend::PreeditRole;
    PreeditColors colors;
    switch (unix_frontend::ResolvePreeditRole(output, segment)) {
      case PreeditRole::kInput:
        colors = input;
        break;
      case PreeditRole::kConverted:
        colors = target;
        break;
      case PreeditRole::kCorrection:
        colors = correction;
        break;
      case PreeditRole::kPendingRoman:
        colors = pending;
        break;
    }
    if (segment.annotation() == commands::Preedit::Segment::HIGHLIGHT) {
      if (!colors.background) colors.background = colors.highlight_background;
      if (!colors.foreground) colors.foreground = 0;
    }
    if (colors.background) {
      text.AppendAttribute(IBUS_ATTR_TYPE_BACKGROUND, *colors.background & 0xffffff,
                           start, end);
    }
    if (colors.foreground) {
      text.AppendAttribute(IBUS_ATTR_TYPE_FOREGROUND, *colors.foreground & 0xffffff,
                           start, end);
    }
    start = end;
  }

  const uint32_t cursor = internal::GetPreeditCursorPosition(output);
  return {text, static_cast<int>(std::min<uint32_t>(cursor, end))};
}

}  // namespace

namespace internal {

uint32_t GetPreeditCursorPosition(const commands::Output& output) {
  if (!output.has_preedit()) {
    return 0;
  }

  // Live conversion is an editable composition. Its highlighted segment is
  // not the insertion caret: using that position makes the caret jump to the
  // beginning as a delayed conversion reply materializes or a clause changes.
  // Windows TSF likewise positions the caret from Preedit::cursor.
  if (output.live_conversion() || output.live_conversion_pending()) {
    return output.preedit().cursor();
  }

  // In conventional conversion, IBus also uses this position to anchor its
  // candidate panel. Preserve the existing upstream Mozc behavior there.
  if (output.preedit().has_highlighted_position()) {
    return output.preedit().highlighted_position();
  }
  return output.preedit().cursor();
}

}  // namespace internal

bool PreeditHandler::Update(IbusEngineWrapper* engine,
                            const commands::Output& output) {
  const auto& segments = output.preedit().segment();
  if (std::none_of(segments.begin(), segments.end(), [](const auto& segment) {
        return !segment.value().empty();
      })) {
    // An idle clear can reach a newly focused Wayland client as an empty
    // preedit-start, replacing its selection. Only end a real composition.
    // ClearPreeditText sends visible=false and drops the focus commit mode.
    if (visible_) {
      visible_ = false;
      engine->ClearPreeditText();
    }
    return true;
  }
  auto [text, cursor] =
      ComposePreeditText(output, input_, target_, correction_, pending_);
  visible_ = true;
  engine->UpdatePreeditTextWithMode(&text, cursor);
  // |text| is released by ibus_engine_update_preedit_text.
  return true;
}

}  // namespace ibus
}  // namespace mozc

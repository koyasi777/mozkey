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

#include "renderer/renderer_style_config.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

#include "config/config_handler.h"
#include "protocol/config.pb.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/candidate_appearance_metrics.h"
#include "renderer/renderer_color_theme.h"
#include "renderer/renderer_style_handler.h"
#include "renderer/window_effect_util.h"

namespace mozc {
namespace renderer {
namespace {

using ColorTheme = config::Config::RendererWindowColorTheme;
using CandidatePalette = config::Config::CandidateWindowColorPalette;
using RubyPalette = config::Config::RubyWindowColorPalette;

constexpr uint32_t kMaxCornerRadius = 24;
constexpr uint32_t kMinWindowSizePercent = 80;
constexpr uint32_t kMaxWindowSizePercent = 300;
constexpr uint32_t kMinWindowOpacityPercent = 20;
constexpr uint32_t kMaxWindowOpacityPercent = 100;
constexpr uint32_t kMaxRubyHorizontalPadding = 40;
constexpr uint32_t kMaxRubyVerticalPadding = 24;
constexpr uint32_t kMaxRubyCompositionGap = 32;
constexpr uint32_t kMinFontWeight = 100;
constexpr uint32_t kMaxFontWeight = 900;
constexpr uint32_t kFontWeightStep = 100;

ColorTheme GetConfiguredCandidateWindowColorTheme(
    const config::Config& config) {
  if (config.has_candidate_window_color_theme()) {
    return config.candidate_window_color_theme();
  }
  if (config.has_use_dark_mode_candidate_window()) {
    return config.use_dark_mode_candidate_window()
               ? config::Config::RENDERER_WINDOW_COLOR_DARK
               : config::Config::RENDERER_WINDOW_COLOR_LIGHT;
  }
  return config::Config::RENDERER_WINDOW_COLOR_AUTO;
}

uint32_t ClampCornerRadius(uint32_t radius) {
  return std::clamp(radius, 0u, kMaxCornerRadius);
}

uint32_t ClampWindowSizePercent(uint32_t percent) {
  return std::clamp(percent, kMinWindowSizePercent, kMaxWindowSizePercent);
}

uint32_t ClampWindowOpacityPercent(uint32_t percent) {
  return std::clamp(percent, kMinWindowOpacityPercent,
                    kMaxWindowOpacityPercent);
}

uint32_t ClampRubyHorizontalPadding(uint32_t padding) {
  return std::clamp(padding, 0u, kMaxRubyHorizontalPadding);
}

uint32_t ClampRubyVerticalPadding(uint32_t padding) {
  return std::clamp(padding, 0u, kMaxRubyVerticalPadding);
}

uint32_t ClampRubyCompositionGap(uint32_t gap) {
  return std::clamp(gap, 0u, kMaxRubyCompositionGap);
}

uint32_t NormalizeFontWeight(uint32_t weight) {
  const uint32_t clamped =
      std::clamp(weight, kMinFontWeight, kMaxFontWeight);
  return ((clamped + kFontWeightStep / 2) / kFontWeightStep) *
         kFontWeightStep;
}

RendererStyleHandler::WindowShadowStyle BuildShadowStyle(
    uint32_t size, uint32_t opacity_percent, uint32_t angle_degrees,
    uint32_t distance) {
  RendererStyleHandler::WindowShadowStyle style;
  style.size = std::clamp(size, 0u, kMaxWindowShadowSize);
  style.opacity_percent =
      std::clamp(opacity_percent, 0u, kMaxWindowShadowOpacityPercent);
  style.angle_degrees = angle_degrees % 360u;
  style.distance = std::clamp(distance, 0u, kMaxWindowShadowDistance);
  return style;
}

RendererStyleHandler::CandidateWindowEffectStyle BuildCandidateEffectStyle(
    uint32_t opacity_percent, uint32_t shadow_size,
    uint32_t shadow_opacity_percent, uint32_t shadow_angle_degrees,
    uint32_t shadow_distance) {
  RendererStyleHandler::CandidateWindowEffectStyle style;
  style.opacity_percent = ClampWindowOpacityPercent(opacity_percent);
  style.shadow = BuildShadowStyle(shadow_size, shadow_opacity_percent,
                                  shadow_angle_degrees, shadow_distance);
  return style;
}

void ApplyPaletteToCandidateStyle(const CandidatePalette& palette,
                                  RendererStyle* style) {
  RendererStyleHandler::ApplyCandidateWindowCustomColors(
      palette.background_color(), palette.text_color(),
      palette.selected_background_color(), palette.selected_border_color(),
      palette.border_color(), palette.shortcut_text_color(),
      palette.shortcut_background_color(), palette.description_text_color(),
      palette.footer_text_color(), palette.footer_background_color(),
      palette.footer_border_color(), palette.scrollbar_background_color(),
      palette.scrollbar_indicator_color(), style);
}

void ApplyCandidatePresentation(
    const config::Config::CandidatePresentation& options,
    ColorTheme theme,
    const config::Config::CandidatePresentation& palette_options,
    RendererStyle* style) {
  namespace appearance = candidate_appearance;
  using Presentation = config::Config::CandidatePresentation;
  static_assert(static_cast<int>(Presentation::SELECTION_ACCENT) ==
                static_cast<int>(appearance::SelectionMode::kAccent));
  static_assert(static_cast<int>(Presentation::SELECTION_BACKGROUND) ==
                static_cast<int>(appearance::SelectionMode::kBackground));
  static_assert(static_cast<int>(Presentation::SELECTION_OUTLINE) ==
                static_cast<int>(appearance::SelectionMode::kOutline));
  style->set_candidate_spacing_adjustment(
      appearance::ClampSpacingAdjustment(options.spacing_adjustment()));
  style->set_candidate_selection_style(static_cast<int>(
      appearance::NormalizeSelectionMode(options.selection_style())));
  // The decoration is the 14th custom color. Built-in themes must not
  // accidentally inherit a stored custom decoration. Follow-candidate uses
  // the candidate palette, while spacing and selection mode stay independent.
  if (theme == config::Config::RENDERER_WINDOW_COLOR_CUSTOM &&
      palette_options.has_selection_color()) {
    style->set_candidate_selection_color(palette_options.selection_color() & 0xffffff);
  } else {
    style->clear_candidate_selection_color();
  }
}

void BuildCandidateLikeStyle(ColorTheme theme, const CandidatePalette& palette,
                             const std::string& font_name,
                             uint32_t font_weight, uint32_t size_percent,
                             RendererStyle* style) {
  RendererStyleHandler::GetDefaultRendererStyle(style);
  RendererStyleHandler::ApplyCandidateWindowTheme(
      theme == config::Config::RENDERER_WINDOW_COLOR_DARK, style);
  if (theme == config::Config::RENDERER_WINDOW_COLOR_CUSTOM) {
    ApplyPaletteToCandidateStyle(palette, style);
  }
  RendererStyleHandler::ApplyCandidateRubyFont(font_name, style);
  style->mutable_candidate_style()->set_font_weight(
      static_cast<int32_t>(NormalizeFontWeight(font_weight)));
  RendererStyleHandler::ApplyCandidateWindowSize(
      ClampWindowSizePercent(size_percent), style);
}

uint32_t RgbFromColor(const RendererStyle::RGBAColor& color,
                      uint32_t fallback) {
  if (!color.IsInitialized()) {
    return fallback;
  }
  return ((static_cast<uint32_t>(color.r()) & 0xff) << 16) |
         ((static_cast<uint32_t>(color.g()) & 0xff) << 8) |
         (static_cast<uint32_t>(color.b()) & 0xff);
}

RendererStyleHandler::RubyWindowStyle RubyStyleFromCandidateStyle(
    const RendererStyle& style, uint32_t corner_radius, uint32_t size_percent) {
  RendererStyleHandler::RubyWindowStyle ruby_style;
  ruby_style.corner_radius = corner_radius;
  ruby_style.size_percent = ClampWindowSizePercent(size_percent);
  if (style.has_border_color()) {
    ruby_style.border_color = RgbFromColor(style.border_color(),
                                           ruby_style.border_color);
  }
  if (style.candidate_style().has_background_color()) {
    ruby_style.background_color = RgbFromColor(
        style.candidate_style().background_color(), ruby_style.background_color);
  }
  if (style.candidate_style().has_foreground_color()) {
    ruby_style.text_color = RgbFromColor(style.candidate_style().foreground_color(),
                                         ruby_style.text_color);
  }
  return ruby_style;
}

RendererStyleHandler::RubyWindowStyle BuildRubyStyle(
    ColorTheme theme, const RubyPalette& palette, const RendererStyle& candidate_style,
    uint32_t corner_radius, uint32_t size_percent) {
  const uint32_t clamped_size_percent = ClampWindowSizePercent(size_percent);
  if (theme == config::Config::RENDERER_WINDOW_COLOR_FOLLOW_CANDIDATE) {
    return RubyStyleFromCandidateStyle(candidate_style, corner_radius,
                                      clamped_size_percent);
  }

  if (theme == config::Config::RENDERER_WINDOW_COLOR_CUSTOM) {
    RendererStyleHandler::RubyWindowStyle ruby_style;
    ruby_style.background_color = palette.background_color();
    ruby_style.text_color = palette.text_color();
    ruby_style.border_color = palette.border_color();
    ruby_style.corner_radius = corner_radius;
    ruby_style.size_percent = clamped_size_percent;
    return ruby_style;
  }

  RendererStyle preset_style;
  RendererStyleHandler::GetDefaultRendererStyle(&preset_style);
  RendererStyleHandler::ApplyCandidateWindowTheme(
      theme == config::Config::RENDERER_WINDOW_COLOR_DARK, &preset_style);
  return RubyStyleFromCandidateStyle(preset_style, corner_radius,
                                    clamped_size_percent);
}

}  // namespace

static void UpdateRendererStyleFromConfigImpl(
    std::optional<SystemColorTheme> platform_theme) {
  config::ConfigHandler::Reload();

  const auto shared_config = config::ConfigHandler::GetSharedConfig();

  const ColorTheme candidate_configured_theme =
      GetConfiguredCandidateWindowColorTheme(*shared_config);
  const ColorTheme suggest_configured_theme =
      shared_config->suggest_window_color_theme();
  const ColorTheme ruby_configured_theme =
      shared_config->ruby_window_color_theme();

  // Read the platform appearance at most once per renderer update, and only
  // when AUTO is selected. This gives candidate/suggestion/ruby one coherent
  // appearance snapshot.
  SystemColorTheme system_color_theme = SystemColorTheme::kLight;
  if (candidate_configured_theme ==
          config::Config::RENDERER_WINDOW_COLOR_AUTO ||
      suggest_configured_theme ==
          config::Config::RENDERER_WINDOW_COLOR_AUTO ||
      ruby_configured_theme == config::Config::RENDERER_WINDOW_COLOR_AUTO) {
    system_color_theme = platform_theme.has_value()
                             ? *platform_theme
                             : GetSystemColorTheme();
  }

  const ColorTheme candidate_color_theme = ResolveRendererWindowColorTheme(
      candidate_configured_theme, system_color_theme);
  const ColorTheme suggest_color_theme =
      ResolveDependentRendererWindowColorTheme(
          suggest_configured_theme, candidate_color_theme, system_color_theme);
  // Keep FOLLOW_CANDIDATE distinct here: ruby copies the already-built
  // candidate style, including a custom candidate palette.
  const ColorTheme ruby_color_theme =
      ruby_configured_theme ==
              config::Config::RENDERER_WINDOW_COLOR_FOLLOW_CANDIDATE
          ? ruby_configured_theme
          : ResolveRendererWindowColorTheme(ruby_configured_theme,
                                            system_color_theme);

  // Keep existing users' common font until they save independent choices.
  // A present but empty per-window font deliberately selects the system font.
  const std::string& legacy_font = shared_config->candidate_ruby_font_name();
  const std::string candidate_font =
      shared_config->has_candidate_window_font_name()
          ? shared_config->candidate_window_font_name()
          : legacy_font;
  const std::string suggest_font =
      shared_config->has_suggest_window_font_name()
          ? shared_config->suggest_window_font_name()
          : legacy_font;
  const std::string ruby_font =
      shared_config->has_ruby_window_font_name()
          ? shared_config->ruby_window_font_name()
          : legacy_font;

  RendererStyle candidate_style;
  BuildCandidateLikeStyle(candidate_color_theme,
                          shared_config->candidate_window_custom_color_palette(),
                          candidate_font,
                          shared_config->candidate_window_font_weight(),
                          shared_config->candidate_window_size_percent(),
                          &candidate_style);

  const bool suggest_follows_candidate =
      shared_config->suggest_window_color_theme() ==
      config::Config::RENDERER_WINDOW_COLOR_FOLLOW_CANDIDATE;
  RendererStyle suggestion_style;
  BuildCandidateLikeStyle(
      suggest_color_theme,
      suggest_follows_candidate
          ? shared_config->candidate_window_custom_color_palette()
          : shared_config->suggest_window_custom_color_palette(),
      suggest_font,
      shared_config->suggest_window_font_weight(),
      shared_config->suggest_window_size_percent(), &suggestion_style);

  ApplyCandidatePresentation(shared_config->candidate_window_presentation(),
                             candidate_color_theme,
                             shared_config->candidate_window_presentation(),
                             &candidate_style);
  ApplyCandidatePresentation(shared_config->suggest_window_presentation(),
                             suggest_color_theme,
                             suggest_follows_candidate
                                 ? shared_config->candidate_window_presentation()
                                 : shared_config->suggest_window_presentation(),
                             &suggestion_style);

  const uint32_t candidate_corner_radius =
      ClampCornerRadius(shared_config->candidate_window_custom_corner_radius());
  const uint32_t suggestion_corner_radius =
      ClampCornerRadius(shared_config->suggest_window_custom_corner_radius());
  const uint32_t ruby_corner_radius =
      ClampCornerRadius(shared_config->ruby_window_custom_corner_radius());

  RendererStyleHandler::RubyWindowStyle ruby_style = BuildRubyStyle(
      ruby_color_theme, shared_config->ruby_window_custom_color_palette(),
      candidate_style, ruby_corner_radius,
      shared_config->ruby_window_size_percent());
  ruby_style.enabled =
      shared_config->show_live_conversion_ruby_window();
  ruby_style.corner_radius = ruby_corner_radius;
  ruby_style.size_percent =
      ClampWindowSizePercent(shared_config->ruby_window_size_percent());
  ruby_style.font_weight =
      NormalizeFontWeight(shared_config->ruby_window_font_weight());
  ruby_style.font_name = ruby_font;
  ruby_style.opacity_percent =
      ClampWindowOpacityPercent(shared_config->ruby_window_opacity_percent());
  ruby_style.horizontal_padding = ClampRubyHorizontalPadding(
      shared_config->ruby_window_horizontal_padding());
  ruby_style.vertical_padding = ClampRubyVerticalPadding(
      shared_config->ruby_window_vertical_padding());
  ruby_style.composition_gap = ClampRubyCompositionGap(
      shared_config->ruby_window_composition_gap());
  ruby_style.shadow = BuildShadowStyle(
      shared_config->ruby_window_shadow_size(),
      shared_config->ruby_window_shadow_opacity_percent(),
      shared_config->ruby_window_shadow_angle_degrees(),
      shared_config->ruby_window_shadow_distance());

  const RendererStyleHandler::CandidateWindowEffectStyle
      candidate_effect_style = BuildCandidateEffectStyle(
          shared_config->candidate_window_opacity_percent(),
          shared_config->candidate_window_shadow_size(),
          shared_config->candidate_window_shadow_opacity_percent(),
          shared_config->candidate_window_shadow_angle_degrees(),
          shared_config->candidate_window_shadow_distance());
  const RendererStyleHandler::CandidateWindowEffectStyle
      suggestion_effect_style = BuildCandidateEffectStyle(
          shared_config->suggest_window_opacity_percent(),
          shared_config->suggest_window_shadow_size(),
          shared_config->suggest_window_shadow_opacity_percent(),
          shared_config->suggest_window_shadow_angle_degrees(),
          shared_config->suggest_window_shadow_distance());

  RendererStyleHandler::SetRendererWindowStyles(
      candidate_style, suggestion_style, ruby_style, candidate_corner_radius,
      suggestion_corner_radius, candidate_effect_style, suggestion_effect_style);
}

void UpdateRendererStyleFromConfig() {
  UpdateRendererStyleFromConfigImpl(std::nullopt);
}

void UpdateRendererStyleFromConfig(SystemColorTheme system_color_theme) {
  UpdateRendererStyleFromConfigImpl(system_color_theme);
}

}  // namespace renderer
}  // namespace mozc

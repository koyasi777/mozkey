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

#include "renderer/mac/mac_view_util.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include "renderer/candidate_selection_layout.h"
#include "renderer/candidate_window_chrome_layout.h"

#include "base/coordinates.h"
#include "protocol/renderer_style.pb.h"

namespace {

NSFontWeight ToNSFontWeight(int renderer_weight) {
  const int weight = std::clamp(renderer_weight, 100, 900);

  if (weight < 150) {
    return NSFontWeightUltraLight;
  }
  if (weight < 250) {
    return NSFontWeightThin;
  }
  if (weight < 350) {
    return NSFontWeightLight;
  }
  if (weight < 450) {
    return NSFontWeightRegular;
  }
  if (weight < 550) {
    return NSFontWeightMedium;
  }
  if (weight < 650) {
    return NSFontWeightSemibold;
  }
  if (weight < 750) {
    return NSFontWeightBold;
  }
  if (weight < 850) {
    return NSFontWeightHeavy;
  }
  return NSFontWeightBlack;
}

NSFont *CreateFont(
    const mozc::renderer::RendererStyle::TextStyle &style) {
  const CGFloat font_size =
      std::max<CGFloat>(1.0, static_cast<CGFloat>(style.font_size()));
  const NSFontWeight font_weight = ToNSFontWeight(style.font_weight());

  if (style.has_font_name() && !style.font_name().empty()) {
    NSString *family =
        [NSString stringWithUTF8String:style.font_name().c_str()];

    NSDictionary *traits = [NSDictionary
        dictionaryWithObject:[NSNumber numberWithDouble:font_weight]
                      forKey:NSFontWeightTrait];
    NSDictionary *attributes = [NSDictionary
        dictionaryWithObjectsAndKeys:
            family, NSFontFamilyAttribute,
            traits, NSFontTraitsAttribute,
            nil];

    NSFontDescriptor *descriptor =
        [NSFontDescriptor fontDescriptorWithFontAttributes:attributes];
    NSFont *font =
        [NSFont fontWithDescriptor:descriptor size:font_size];

    if (font != nil) {
      return font;
    }

    // Preserve the selected family even when the family does not publish
    // the requested weight through its font descriptor.
    font = [NSFont fontWithName:family size:font_size];
    if (font != nil) {
      return font;
    }
  }

  return [NSFont systemFontOfSize:font_size weight:font_weight];
}

}  // namespace

namespace mozc {
namespace renderer {
namespace mac {

namespace appearance = mozc::renderer::candidate_appearance;

uint32_t PackedRgb(const RendererStyle::RGBAColor &color) {
  const auto channel = [](double value) -> uint32_t {
    return static_cast<uint32_t>(std::lround(std::clamp(value, 0.0, 255.0)));
  };
  return (channel(color.r()) << 16) | (channel(color.g()) << 8) |
         channel(color.b());
}

NSColor *PackedColor(uint32_t rgb) {
  return [NSColor colorWithCalibratedRed:((rgb >> 16) & 0xff) / 255.0
                                 green:((rgb >> 8) & 0xff) / 255.0
                                  blue:(rgb & 0xff) / 255.0
                                 alpha:1.0];
}

void FillRoundedShape(const mozc::Rect &rect, int radius, NSColor *color) {
  if (rect.IsRectEmpty()) return;
  const CGFloat r = std::clamp(radius, 0,
                               std::min(rect.Width(), rect.Height()) / 2);
  [color setFill];
  [[NSBezierPath bezierPathWithRoundedRect:MacViewUtil::ToNSRect(rect)
                                  xRadius:r yRadius:r] fill];
}

void DrawRefinedSelection(const mozc::Rect &body, bool vertical,
                          int first_text, const RendererStyle &style,
                          const RendererStyle::RGBAColor &background_color,
                          const RendererStyle::RGBAColor &border_color,
                          int horizontal_inset, bool extend_left) {
  const auto mode = appearance::NormalizeSelectionMode(
      style.candidate_selection_style());
  auto geometry = appearance::MakeCandidateSelectionGeometry(
      body, vertical, first_text,
      horizontal_inset,
      appearance::kSelectionVerticalInset, appearance::kSelectionAccentMargin,
      mode == appearance::SelectionMode::kAccent
          ? appearance::kSelectionAccentThickness : 0,
      appearance::kSelectionTextGap, appearance::kSelectionRadius);
  if (!vertical && extend_left) {
    appearance::ExtendHorizontalSelection(geometry, 1.0);
  }
  NSColor *background = MacViewUtil::ToNSColor(background_color);
  const uint32_t preferred = style.has_candidate_selection_color()
      ? style.candidate_selection_color() : PackedRgb(border_color);
  const uint32_t bg = PackedRgb(background_color);
  if (mode == appearance::SelectionMode::kOutline) {
    const auto interior = appearance::MakeCandidateSelectionInterior(geometry, 1);
    FillRoundedShape(geometry.background, geometry.radius,
        PackedColor(appearance::ResolveSelectionContrastColor(
            preferred, bg, appearance::kSelectionOutlineContrast)));
    FillRoundedShape(interior.background, interior.radius, background);
  } else {
    FillRoundedShape(geometry.background, geometry.radius, background);
    if (mode == appearance::SelectionMode::kAccent) {
      FillRoundedShape(geometry.accent,
          appearance::CandidateScrollbarRadius(geometry.accent),
          PackedColor(appearance::ResolveSelectionAccent(preferred, bg)));
    }
  }
}

NSPoint MacViewUtil::ToNSPoint(const mozc::Point &point) { return NSMakePoint(point.x, point.y); }

mozc::Point MacViewUtil::ToPoint(const NSPoint &nspoint) {
  return mozc::Point(nspoint.x, nspoint.y);
}

NSSize MacViewUtil::ToNSSize(const mozc::Size &size) { return NSMakeSize(size.width, size.height); }

mozc::Size MacViewUtil::ToSize(const NSSize &nssize) {
  return mozc::Size(nssize.width, nssize.height);
}

NSRect MacViewUtil::ToNSRect(const mozc::Rect &rect) {
  return NSMakeRect(rect.origin.x, rect.origin.y, rect.size.width, rect.size.height);
}

mozc::Rect MacViewUtil::ToRect(const NSRect &nsrect) {
  return mozc::Rect(ToPoint(nsrect.origin), ToSize(nsrect.size));
}

NSSize MacViewUtil::applyTheme(const NSSize &size, const RendererStyle::TextStyle &style) {
  return NSMakeSize(size.width + style.left_padding() + style.right_padding(), size.height);
}

NSColor *MacViewUtil::MacViewUtil::ToNSColor(
    const mozc::renderer::RendererStyle::RGBAColor &color) {
  return [NSColor colorWithCalibratedRed:color.r() / 255.0
                                   green:color.g() / 255.0
                                    blue:color.b() / 255.0
                                   alpha:color.a()];
}

NSAttributedString *MacViewUtil::ToNSAttributedString(
    const std::string &str,
    const RendererStyle::TextStyle &style) {
  NSString *nsstr = [NSString stringWithUTF8String:str.c_str()];
  NSFont *font = CreateFont(style);

  NSMutableDictionary *attributes =
      [NSMutableDictionary dictionaryWithObject:font
                                         forKey:NSFontAttributeName];

  if (style.has_foreground_color()) {
    [attributes setObject:ToNSColor(style.foreground_color())
                   forKey:NSForegroundColorAttributeName];
  }

  return [[NSAttributedString alloc] initWithString:nsstr
                                         attributes:attributes];
}
}  // namespace mozc::renderer::mac
}  // namespace mozc::renderer
}  // namespace mozc

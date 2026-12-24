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

#import "renderer/mac/CandidateView.h"

#import <CoreText/CoreText.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_format.h"
#include "client/client_interface.h"
#include "protocol/commands.pb.h"
#include "protocol/renderer_style.pb.h"
#include "renderer/candidate_appearance_metrics.h"
#include "renderer/candidate_selection_layout.h"
#include "renderer/candidate_window_chrome_layout.h"
#include "renderer/mac/mac_candidate_interaction.h"
#include "renderer/mac/mac_vertical_candidate_layout.h"
#include "renderer/mac/mac_view_util.h"
#include "renderer/renderer_style_handler.h"
#include "renderer/table_layout.h"

using mozc::client::SendCommandInterface;
using mozc::commands::CandidateWindow;
using mozc::commands::Output;
using mozc::commands::SessionCommand;
using mozc::renderer::RendererStyleHandler;
using mozc::renderer::ColumnType;
using mozc::renderer::kColumnAccentGutter;
using mozc::renderer::kColumnInformationGutter;
using mozc::renderer::kColumnShortcut;
using mozc::renderer::kColumnGap1;
using mozc::renderer::kColumnCandidate;
using mozc::renderer::kColumnDescription;
using mozc::renderer::kNumberOfColumns;
using mozc::renderer::TableLayout;
using mozc::renderer::mac::ContainsPassiveSuggestionCandidateIdentity;
using mozc::renderer::mac::GetPassiveSuggestionCandidateIdentity;
using mozc::renderer::mac::IsPassiveSuggestionCandidateWindow;
using mozc::renderer::mac::MacVerticalCandidateLayout;
using mozc::renderer::mac::PassiveSuggestionCandidateIdentity;
using mozc::renderer::mac::MacViewUtil;
using mozc::renderer::mac::PackedRgb;
using mozc::renderer::mac::PackedColor;
using mozc::renderer::mac::FillRoundedShape;
using mozc::renderer::mac::DrawRefinedSelection;
using mozc::renderer::mac::WritingDirection;

namespace {

namespace appearance = mozc::renderer::candidate_appearance;
using mozc::renderer::RendererStyle;

// AppKit view coordinates are logical points, not backing-store pixels.
// The window server scales these shapes on Retina displays.
bool UsesComfortableDensity(const CandidateWindow &window) {
  return window.category() == mozc::commands::CONVERSION ||
         window.category() == mozc::commands::TRANSLITERATION;
}

bool UsesRefinedChrome(const CandidateWindow &window) {
  return UsesComfortableDensity(window) ||
         window.category() == mozc::commands::PREDICTION ||
         window.category() == mozc::commands::SUGGESTION;
}

bool ReservesAccentGutter(const CandidateWindow &window,
                          appearance::SelectionMode mode) {
  return UsesRefinedChrome(window) && mode == appearance::SelectionMode::kAccent &&
         (window.category() != mozc::commands::SUGGESTION ||
          window.has_focused_index());
}

int ContentInset(const CandidateWindow &window, const RendererStyle &style,
                 CGFloat radius) {
  if (!UsesRefinedChrome(window)) return style.window_border();
  return std::max(style.window_border(), appearance::CandidateChromeSafeInset(
      static_cast<int>(std::ceil(std::clamp<CGFloat>(radius, 0, 24))), 1));
}

NSColor *CandidateFrameColor(const CandidateWindow &window,
                             const RendererStyle &style) {
  if (!UsesRefinedChrome(window)) return MacViewUtil::ToNSColor(style.border_color());
  return PackedColor(appearance::ResolveSelectionContrastColor(
      PackedRgb(style.border_color()),
      PackedRgb(style.candidate_style().background_color()),
      appearance::kFrameContrast));
}

constexpr int kVerticalCrossAxisEdgePadding = 2;
constexpr int kVerticalCandidateGap = 1;
constexpr int kVerticalCardHorizontalPadding = 2;
constexpr int kVerticalCardVerticalPadding = 7;
constexpr int kVerticalShortcutBodyGap = 5;
constexpr int kVerticalValueDescriptionGap = 12;

constexpr int kVerticalSuggestionCrossAxisEdgePadding = 2;
constexpr int kVerticalSuggestionCandidateGap = 1;
constexpr int kVerticalSuggestionCardVerticalPadding = 4;
constexpr int kVerticalSuggestionShortcutBodyGap = 3;
constexpr int kVerticalSuggestionValueDescriptionGap = 7;

constexpr int kVerticalCoreTextSafety = 4;
constexpr int kVerticalInformationMarkerGap = 2;
constexpr int kVerticalInformationMarkerWidth = 14;
constexpr int kVerticalInformationMarkerHeight = 2;

NSDictionary *VerticalFrameAttributes() {
  return @{
    (__bridge id)kCTFrameProgressionAttributeName :
        @(kCTFrameProgressionRightToLeft)
  };
}

bool ShouldRenderFooterText(const std::string &text) {
  return text != "Tabキーで選択";
}

// The shortcut is configurable. Use the focused candidate's metadata, not
// an exact match against a particular spelling of the footer.
bool IsHistoryDeletionFooter(const CandidateWindow &window) {
  if (!window.has_focused_index()) return false;
  for (const auto &candidate : window.candidate()) {
    if (candidate.index() == window.focused_index()) {
      return candidate.has_annotation() && candidate.annotation().deletable();
    }
  }
  return false;
}

RendererStyle::TextStyle FooterLabelStyle(const RendererStyle::TextStyle &style,
                                         bool refined, bool history) {
  auto result = style;
  if (result.has_font_size() && (refined || history)) {
    result.set_font_size(std::max(1.0, result.font_size() *
        (refined ? appearance::kFooterLabelFontScale : 6.0 / 7.0)));
  }
  return result;
}

struct FooterText {
  NSAttributedString *text = nil;
  int left = 0;
  int right = 0;
  mozc::Size size;
  int Width() const { return text ? left + size.width + right : 0; }
};

mozc::Size CeilSize(NSSize size) {
  return mozc::Size(static_cast<int>(std::ceil(size.width)),
                    static_cast<int>(std::ceil(size.height)));
}

FooterText MakeFooterText(const std::string &text,
                          const RendererStyle::TextStyle &style) {
  FooterText result;
  if (text.empty() || !ShouldRenderFooterText(text)) return result;
  result.text = MacViewUtil::ToNSAttributedString(text, style);
  result.size = CeilSize([result.text size]);
  result.left = std::max(0, style.left_padding());
  result.right = std::max(0, style.right_padding());
  return result;
}

struct FooterContent {
  FooterText label;
  FooterText sub_label;
  FooterText index;
  mozc::Size logo;
  int gap = 0;
  int horizontal = 0;
  int vertical = 0;
  int separator = 0;
  bool refined = false;

  int TextWidth() const { return label.Width() + sub_label.Width(); }
  mozc::Size Measure() const {
    return appearance::PadCandidateFooter(
        mozc::Size(logo.width + TextWidth() + gap + index.Width(),
                   std::max({logo.height, label.size.height,
                             sub_label.size.height, index.size.height})),
        horizontal, vertical, separator);
  }
};

FooterContent MakeFooterContent(const CandidateWindow &window,
                                const RendererStyle &style,
                                const NSImage *logo, bool vertical,
                                CGFloat available_width) {
  FooterContent content;
  if (!window.has_footer()) return content;
  const auto &footer = window.footer();
  content.refined = UsesRefinedChrome(window);
  content.horizontal = content.refined ? appearance::kFooterHorizontalPadding : 0;
  content.vertical = content.refined ? appearance::kFooterVerticalPadding : 0;
  content.separator = content.refined ? appearance::kFooterSeparatorHeight
                                     : style.footer_border_colors_size();
  const bool history = vertical && footer.has_label() &&
                       IsHistoryDeletionFooter(window);
  if (footer.has_label()) {
    content.label = MakeFooterText(footer.label(), FooterLabelStyle(
        style.footer_style(), content.refined, history));
  }
  if (footer.has_sub_label()) {
    content.sub_label = MakeFooterText(footer.sub_label(), FooterLabelStyle(
        style.footer_sub_label_style(), content.refined, false));
  }
  if (footer.index_visible()) {
    const std::string guide = footer.has_page_guide()
        ? footer.page_guide()
        : absl::StrFormat("%d/%d", window.focused_index() + 1, window.size());
    content.index = MakeFooterText(
        guide, FooterLabelStyle(style.footer_style(), content.refined, false));
  }
  if (content.TextWidth() > 0 && content.index.Width() > 0) {
    content.gap = content.refined ? appearance::kFooterHorizontalPadding : 0;
    if (history) content.gap = std::max(content.gap, content.index.right * 2);
  }
  if (footer.logo_visible() && logo) {
    content.logo = CeilSize([logo size]);
    if (vertical && content.TextWidth() > 0 && available_width > 0 &&
        content.Measure().width > available_width) {
      content.logo = mozc::Size();
    }
  }
  return content;
}

void DrawFooterText(const FooterText &text, const mozc::Rect &slot) {
  if (!text.text || slot.IsRectEmpty()) return;
  const int width = std::min(text.size.width, slot.Width() - text.left - text.right);
  if (width <= 0) return;
  const NSRect rect = NSMakeRect(slot.Left() + text.left,
      slot.Top() + (slot.Height() - text.size.height) / 2.0,
      width, text.size.height);
  // Keep the original single-line AppKit drawing behavior. Clip only as a
  // defensive fallback if the allocated slot is unexpectedly narrower.
  [NSGraphicsContext saveGraphicsState];
  NSRectClip(MacViewUtil::ToNSRect(slot));
  [text.text drawAtPoint:rect.origin];
  [NSGraphicsContext restoreGraphicsState];
}

void PaintFooter(const mozc::Rect &body, int window_height,
                 const FooterContent &footer,
                 const RendererStyle &style, const NSImage *logo) {
  if (body.IsRectEmpty()) return;
  const int separator = std::min(body.Height(), footer.separator);
  for (int i = 0; i < separator; ++i) {
    const auto &preferred = style.footer_border_colors_size() > i
        ? style.footer_border_colors(i) : style.border_color();
    NSColor *color = footer.refined ? PackedColor(
        appearance::ResolveSelectionContrastColor(PackedRgb(preferred),
            PackedRgb(style.candidate_style().background_color()),
            appearance::kFooterSeparatorContrast)) : MacViewUtil::ToNSColor(preferred);
    FillRoundedShape(appearance::InsetCandidateFooter(
        mozc::Rect(body.Left(), body.Top() + i, body.Width(), 1),
        footer.horizontal, 0), 0, color);
  }
  const mozc::Rect background(body.Left(), body.Top() + separator,
                             body.Width(), body.Height() - separator);
  if (background.IsRectEmpty()) return;
  if (footer.refined) {
    FillRoundedShape(background, 0, MacViewUtil::ToNSColor(style.footer_top_color()));
  } else {
    NSGradient *gradient = [[NSGradient alloc]
        initWithStartingColor:MacViewUtil::ToNSColor(style.footer_top_color())
                  endingColor:MacViewUtil::ToNSColor(style.footer_bottom_color())];
    [gradient drawInRect:MacViewUtil::ToNSRect(background) angle:90.0];
  }
  // The outer frame is drawn with a one-point stroke.
  const int bottom_space = window_height - body.Bottom() - 1;
  const auto content = appearance::CandidateFooterContentRect(
      background, footer.horizontal, footer.vertical, bottom_space);
  const auto geometry = appearance::MakeCandidateFooterGeometry(
      content, footer.logo, footer.index.Width());
  if (logo && !geometry.logo.IsRectEmpty()) {
    [logo drawInRect:MacViewUtil::ToNSRect(geometry.logo) fromRect:NSZeroRect
           operation:NSCompositingOperationSourceOver fraction:1.0
       respectFlipped:YES hints:nil];
  }
  DrawFooterText(footer.index, geometry.index);
  if (geometry.label.IsRectEmpty()) return;
  const int right = std::max(geometry.label.Left(), geometry.label.Right() - footer.gap);
  int left = geometry.label.Left();
  const int label_width = std::min(footer.label.Width(), right - left);
  DrawFooterText(footer.label, mozc::Rect(left, geometry.label.Top(), label_width, geometry.label.Height()));
  left += label_width;
  DrawFooterText(footer.sub_label, mozc::Rect(left, geometry.label.Top(),
      std::min(footer.sub_label.Width(), right - left), geometry.label.Height()));
}

void DrawRefinedScrollbar(const mozc::Rect &reserved, bool vertical,
                           const CandidateWindow &window, const RendererStyle &style) {
  if (reserved.IsRectEmpty() || window.candidate_size() <= 0) return;
  const auto geometry = appearance::MakeCandidateScrollbarGeometry(
      reserved, vertical, 0, appearance::kScrollbarInset,
      window.candidate(0).index(), window.candidate(window.candidate_size() - 1).index(),
      window.size());
  FillRoundedShape(geometry.track, appearance::CandidateScrollbarRadius(geometry.track),
      MacViewUtil::ToNSColor(style.scrollbar_background_color()));
  FillRoundedShape(geometry.thumb, appearance::CandidateScrollbarRadius(geometry.thumb),
      PackedColor(appearance::ResolveSelectionContrastColor(
          PackedRgb(style.scrollbar_indicator_color()),
          PackedRgb(style.scrollbar_background_color()), appearance::kScrollbarThumbContrast)));
}

NSAttributedString *MakeVerticalAttributedString(
    const std::string &text,
    const mozc::renderer::RendererStyle::TextStyle &style) {
  NSAttributedString *base =
      MacViewUtil::ToNSAttributedString(text, style);
  NSMutableAttributedString *vertical =
      [[NSMutableAttributedString alloc] initWithAttributedString:base];
  if ([vertical length] == 0) {
    return vertical;
  }

  const NSRange full_range = NSMakeRange(0, [vertical length]);
  [vertical addAttribute:(__bridge id)kCTVerticalFormsAttributeName
                   value:@YES
                   range:full_range];

  NSFont *font =
      [base attribute:NSFontAttributeName atIndex:0 effectiveRange:nullptr];
  if (font != nil) {
    CTFontRef ct_font = CTFontCreateWithName(
        (__bridge CFStringRef)[font fontName], [font pointSize], nullptr);
    if (ct_font != nullptr) {
      [vertical addAttribute:(__bridge id)kCTFontAttributeName
                       value:(__bridge id)ct_font
                       range:full_range];
      CFRelease(ct_font);
    }
  }

  NSColor *foreground = [base attribute:NSForegroundColorAttributeName
                                atIndex:0
                         effectiveRange:nullptr];
  if (foreground != nil) {
    NSColor *rgb = [foreground colorUsingColorSpace:
        [NSColorSpace deviceRGBColorSpace]];
    if (rgb != nil && [rgb CGColor] != nullptr) {
      [vertical addAttribute:(__bridge id)kCTForegroundColorAttributeName
                       value:(__bridge id)[rgb CGColor]
                       range:full_range];
    }
  }

  return vertical;
}

CFIndex VisibleVerticalStringLength(
    CTFramesetterRef framesetter, CGFloat width, CGFloat height) {
  if (framesetter == nullptr || width <= 0 || height <= 0) {
    return 0;
  }

  const CGRect local_rect = CGRectMake(0, 0, width, height);
  CGPathRef path = CGPathCreateWithRect(local_rect, nullptr);
  if (path == nullptr) {
    return 0;
  }

  CTFrameRef frame = CTFramesetterCreateFrame(
      framesetter, CFRangeMake(0, 0), path,
      (__bridge CFDictionaryRef)VerticalFrameAttributes());
  CGPathRelease(path);
  if (frame == nullptr) {
    return 0;
  }

  const CFRange visible = CTFrameGetVisibleStringRange(frame);
  CFRelease(frame);
  return visible.length;
}

struct VerticalTextMeasurement {
  mozc::Size layout_size;
  int frame_width = 0;
};

VerticalTextMeasurement MeasureVerticalAttributedString(
    const NSAttributedString *text) {
  if (text == nil || [text length] == 0) {
    return VerticalTextMeasurement();
  }

  CTFramesetterRef framesetter = CTFramesetterCreateWithAttributedString(
      (__bridge CFAttributedStringRef)text);
  if (framesetter == nullptr) {
    return VerticalTextMeasurement();
  }

  CFRange fit_range = CFRangeMake(0, 0);
  const CGSize suggested = CTFramesetterSuggestFrameSizeWithConstraints(
      framesetter, CFRangeMake(0, 0),
      (__bridge CFDictionaryRef)VerticalFrameAttributes(),
      CGSizeMake(CGFLOAT_MAX, CGFLOAT_MAX), &fit_range);

  NSFont *font =
      [text attribute:NSFontAttributeName atIndex:0 effectiveRange:nullptr];
  const CGFloat line_floor =
      font != nil
          ? std::ceil(std::max<CGFloat>(
                1.0, [font ascender] - [font descender] + [font leading]))
          : 1.0;
  const CGFloat point_size =
      font != nil ? std::max<CGFloat>(1.0, [font pointSize]) : 16.0;

  // Core Text needs this technical frame width for reliable vertical
  // full-fit. Keep it independent from the visible candidate-card width.
  const CGFloat frame_width = std::ceil(std::max<CGFloat>(
      line_floor, std::max<CGFloat>(1.0, suggested.width) + 1.0));

  CGFloat low = 1.0;
  CGFloat high = std::max({
      std::ceil(std::max<CGFloat>(1.0, suggested.height)) + 4.0,
      line_floor + 4.0,
      point_size * std::max<NSUInteger>(1, [text length]) * 2.5 + 32.0,
  });

  const CFIndex total_length = static_cast<CFIndex>([text length]);
  while (VisibleVerticalStringLength(framesetter, frame_width, high) <
         total_length) {
    high *= 2.0;
    if (high > 20000.0) {
      break;
    }
  }

  for (int iteration = 0; iteration < 24; ++iteration) {
    const CGFloat middle = (low + high) / 2.0;
    if (VisibleVerticalStringLength(framesetter, frame_width, middle) >=
        total_length) {
      high = middle;
    } else {
      low = middle;
    }
  }

  const CGFloat visible_fit_height = std::ceil(high + 1.0);
  const CGFloat frame_height = std::ceil(std::max({
      std::max<CGFloat>(1.0, suggested.height),
      visible_fit_height,
      line_floor,
  }));

  const CFIndex visible_length =
      VisibleVerticalStringLength(framesetter, frame_width, frame_height);

  // Keep the visible card width independent from Core Text's technical
  // typographic cross-axis.  In vertical mode ASCII can report about twice the
  // nominal CJK cross-axis even though its rasterized glyph ink is much
  // narrower.  Use one normal line box as the floor and expand only when the
  // actual glyph-path ink really exceeds it.  The full-fit technical frame
  // width above remains unchanged.
  CGFloat visual_width = line_floor;
  CTLineRef line = CTLineCreateWithAttributedString(
      (__bridge CFAttributedStringRef)text);
  if (line != nullptr) {
    const CGRect glyph_bounds =
        CTLineGetBoundsWithOptions(line, kCTLineBoundsUseGlyphPathBounds);
    if (std::isfinite(glyph_bounds.size.height)) {
      visual_width = std::ceil(std::max<CGFloat>(
          line_floor, std::max<CGFloat>(1.0, glyph_bounds.size.height)));
    }
    CFRelease(line);
  }

  CFRelease(framesetter);

  if (fit_range.location != 0 ||
      fit_range.length != total_length ||
      visible_length != total_length) {
    LOG(WARNING) << "Core Text vertical measurement mismatch: suggested="
                 << fit_range.location << "+" << fit_range.length
                 << " visible=" << visible_length
                 << " total=" << total_length;
  }

  return VerticalTextMeasurement{
      mozc::Size(
          std::max(1, static_cast<int>(visual_width)),
          std::max(1, static_cast<int>(frame_height))),
      std::max(1, static_cast<int>(frame_width)),
  };
}

void DrawVerticalAttributedString(const NSAttributedString *text,
                                  const NSRect &rect,
                                  CGFloat frame_width) {
  if (text == nil || [text length] == 0 ||
      rect.size.width <= 0 || rect.size.height <= 0) {
    return;
  }

  CTFramesetterRef framesetter = CTFramesetterCreateWithAttributedString(
      (__bridge CFAttributedStringRef)text);
  if (framesetter == nullptr) {
    return;
  }

  // Keep the proven full-fit Core Text frame width even when the visible
  // layout/card is narrower. Center that technical frame over the visual rect,
  // then apply the existing direct CTFrame line-origin correction.
  const CGFloat draw_width =
      std::max<CGFloat>(1.0, frame_width) + kVerticalCoreTextSafety;
  const NSRect draw_rect = NSMakeRect(
      NSMidX(rect) - draw_width / 2.0, rect.origin.y,
      draw_width, rect.size.height);
  const CGRect local_rect =
      CGRectMake(0, 0, draw_rect.size.width, draw_rect.size.height);
  CGPathRef path = CGPathCreateWithRect(local_rect, nullptr);
  if (path == nullptr) {
    CFRelease(framesetter);
    return;
  }
  CTFrameRef frame = CTFramesetterCreateFrame(
      framesetter, CFRangeMake(0, 0), path,
      (__bridge CFDictionaryRef)VerticalFrameAttributes());

  CGFloat correction_x = 0.0;
  if (frame != nullptr) {
    CFArrayRef lines = CTFrameGetLines(frame);
    const CFIndex line_count =
        lines != nullptr ? CFArrayGetCount(lines) : 0;
    if (line_count > 0) {
      std::vector<CGPoint> origins(static_cast<size_t>(line_count));
      CTFrameGetLineOrigins(
          frame, CFRangeMake(0, 0), origins.data());

      // kCTFrameProgressionRightToLeft places the vertical line off the
      // geometric center of the frame.  Center the actual CTFrame line origin
      // directly; adding or subtracting half a glyph width over-corrects it.
      correction_x = draw_rect.size.width / 2.0 - origins[0].x;
    }
    if (line_count != 1) {
      LOG(WARNING) << "Unexpected vertical CTFrame line count: "
                   << line_count;
    }
  }

  CGContextRef context = [[NSGraphicsContext currentContext] CGContext];
  if (context != nullptr && frame != nullptr) {
    // CandidateView is flipped. Core Text draws in Quartz coordinates, so
    // compensate locally rather than changing the NSView's global geometry.
    CGContextSaveGState(context);
    CGContextSetTextMatrix(context, CGAffineTransformIdentity);
    CGContextTranslateCTM(
        context, NSMinX(draw_rect) + correction_x, NSMaxY(draw_rect));
    CGContextScaleCTM(context, 1.0, -1.0);
    CTFrameDraw(frame, context);
    CGContextRestoreGState(context);
  }

  if (frame != nullptr) {
    CFRelease(frame);
  }
  CGPathRelease(path);
  CFRelease(framesetter);
}

}  // namespace

// Those constants and most rendering logic is as same as Windows
// native candidate window.
// TODO(mukai): integrate and share the code among Win and Mac.

// Private method declarations.
@interface CandidateView ()
- (void)initializeDefaultStyle;
- (void)reloadStyleForCandidateWindow;
- (void)updateStyleDependentResources;
- (NSSize)updateVerticalLayout;

- (void)drawVerticalRect:(NSRect)rect;
- (void)drawVerticalCandidate:(int)row;
- (void)drawVerticalFooter;

// Draw the |row|-th row.
- (void)drawRow:(int)row;

// Draw footer
- (void)drawFooter;

// Draw scroll bar
- (void)drawVScrollBar;

// Returns the candidate row under |localPos|, or -1 outside all rows.
- (int)candidateRowAtPoint:(mozc::Point)localPos;
@end

@implementation CandidateView {
  const NSImage *logoImage_;
  int columnMinimumWidth_;

  mozc::commands::CandidateWindow candidate_window_;
  mozc::renderer::TableLayout tableLayout_;
  mozc::renderer::mac::MacVerticalCandidateLayout verticalLayout_;
  mozc::renderer::RendererStyle style_;
  mozc::renderer::mac::WritingDirection writingDirection_;
  CGFloat cornerRadius_;
  mozc::Size verticalFooterLogoSize_;

  // The row which has focused background.
  int focusedRow_;

  // Cache of attributed strings which is allocated at updateLayout.
  NSArray *candidateStringsCache_;

  // Core Text's technical vertical frame widths are intentionally wider than
  // the visual card widths. Keep them per candidate so drawing can preserve
  // full-fit while MacVerticalCandidateLayout stays purely visual.
  std::vector<int> verticalValueFrameWidths_;
  std::vector<int> verticalDescriptionFrameWidths_;

  // |command_sender_| holds a callback for mouse clicks.
  mozc::client::SendCommandInterface *command_sender_;

  // Passive suggestions are generated from a cloned Session context. Keep the
  // exact ID selected during the mouse gesture so an asynchronous renderer
  // refresh cannot reinterpret mouse-up against an unrelated candidate list.
  bool suggestionMouseGestureActive_;
  std::optional<PassiveSuggestionCandidateIdentity>
      pressedSuggestionCandidate_;

  // Captured identity for the synchronous native context menu.
  int32_t pinMenuCandidateId_;
  std::string pinMenuCandidateValue_;
  std::string pinMenuReading_;
  bool pinMenuWasPinned_;
}

#pragma mark initialization

- (id)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (self) {
    [self initializeDefaultStyle];
    focusedRow_ = -1;
    verticalFooterLogoSize_ = mozc::Size();
    writingDirection_ = WritingDirection::kHorizontal;
    suggestionMouseGestureActive_ = false;
  }
  return self;
}

- (void)initializeDefaultStyle {
  if (!RendererStyleHandler::GetRendererStyleForWindowType(
          RendererStyleHandler::RendererStyleType::kCandidate, &style_)) {
    RendererStyleHandler::GetDefaultRendererStyle(&style_);
  }
  cornerRadius_ = static_cast<CGFloat>(
      RendererStyleHandler::GetCandidateWindowCornerRadius(
          RendererStyleHandler::RendererStyleType::kCandidate));
  [self updateStyleDependentResources];

  // Default line width is specified as 1.0 pt, but the renderer expects
  // a one-pixel logical border.
  [NSBezierPath setDefaultLineWidth:1.0];
  [NSBezierPath setDefaultLineJoinStyle:NSLineJoinStyleMiter];
}

- (void)reloadStyleForCandidateWindow {
  const RendererStyleHandler::RendererStyleType style_type =
      RendererStyleHandler::GetRendererStyleTypeForCandidateWindow(
          candidate_window_);

  if (!RendererStyleHandler::GetRendererStyleForWindowType(style_type,
                                                            &style_)) {
    RendererStyleHandler::GetDefaultRendererStyle(&style_);
  }
  cornerRadius_ = static_cast<CGFloat>(
      RendererStyleHandler::GetCandidateWindowCornerRadius(style_type));

  [self updateStyleDependentResources];
}

- (void)updateStyleDependentResources {
  const std::string &logo_file_name = style_.logo_file_name();
  logoImage_ =
      [NSImage imageNamed:[NSString stringWithUTF8String:logo_file_name.c_str()]];

  if (logoImage_) {
    // Fix the image size. Sometimes the logical size can be smaller than the
    // underlying representation because of transparent margins.
    const NSArray *logoReps = [logoImage_ representations];
    if (logoReps && [logoReps count] > 0) {
      const NSImageRep *representation = [logoReps objectAtIndex:0];
      [logoImage_
          setSize:NSMakeSize([representation pixelsWide],
                             [representation pixelsHigh])];
    }
  }

  const NSAttributedString *minimumWidthText =
      MacViewUtil::ToNSAttributedString(
          style_.column_minimum_width_string(), style_.candidate_style());
  columnMinimumWidth_ =
      std::max(1, static_cast<int>([minimumWidthText size].width));
}

- (void)setCandidateWindow:(const CandidateWindow *)candidate_window {
  if (suggestionMouseGestureActive_ &&
      pressedSuggestionCandidate_.has_value() &&
      !ContainsPassiveSuggestionCandidateIdentity(
          *candidate_window, *pressedSuggestionCandidate_)) {
    pressedSuggestionCandidate_.reset();
  }

  candidate_window_ = *candidate_window;
  [self reloadStyleForCandidateWindow];
}

- (void)setWritingDirection:(WritingDirection)writing_direction {
  if (writingDirection_ == writing_direction) {
    return;
  }
  writingDirection_ = writing_direction;
  candidateStringsCache_ = nil;
}

- (void)setSendCommandInterface:(SendCommandInterface *)command_sender {
  command_sender_ = command_sender;
}

// Override of NSView.
- (BOOL)isFlipped {
  return YES;
}

- (void)dealloc {
  candidateStringsCache_ = nil;
}

- (const TableLayout *)tableLayout {
  return &tableLayout_;
}

- (mozc::Point)candidateAnchorOffset {
  if (writingDirection_ == WritingDirection::kVertical) {
    if (verticalLayout_.candidate_count() == 0) {
      return mozc::Point();
    }
    const mozc::Rect value_rect = verticalLayout_.GetValueRect(0);
    if (!value_rect.IsRectEmpty()) {
      return mozc::Point(value_rect.Left(), value_rect.Top());
    }
    const mozc::Rect candidate_rect = verticalLayout_.GetCandidateRect(0);
    return mozc::Point(candidate_rect.Left(), candidate_rect.Top());
  }

  return mozc::Point(
      tableLayout_.GetColumnRect(kColumnCandidate).Left(), 0);
}

- (mozc::Rect)cascadingAnchorRectForRow:(size_t)row {
  if (writingDirection_ == WritingDirection::kVertical) {
    return verticalLayout_.GetCandidateRect(row);
  }

  if (row >= static_cast<size_t>(tableLayout_.number_of_rows())) {
    return mozc::Rect();
  }
  mozc::Rect rect = tableLayout_.GetRowRect(static_cast<int>(row));
  // Preserve CandidateController's historical behavior: cascading placement
  // treats the scrollbar as part of the selected horizontal row.
  rect.size.width += tableLayout_.GetVScrollBarRect().Width();
  return rect;
}

#pragma mark drawing

- (NSSize)updateLayout {
  if (writingDirection_ == WritingDirection::kVertical) {
    return [self updateVerticalLayout];
  }

  candidateStringsCache_ = nil;
  verticalValueFrameWidths_.clear();
  verticalDescriptionFrameWidths_.clear();
  tableLayout_.Initialize(candidate_window_.candidate_size(), kNumberOfColumns);
  const bool refined = UsesRefinedChrome(candidate_window_);
  const auto mode = appearance::NormalizeSelectionMode(
      style_.candidate_selection_style());
  tableLayout_.SetWindowBorder(ContentInset(candidate_window_, style_, cornerRadius_));

  // calculating focusedRow_
  if (candidate_window_.has_focused_index() && candidate_window_.candidate_size() > 0) {
    const int focusedIndex = candidate_window_.focused_index();
    focusedRow_ = focusedIndex - candidate_window_.candidate(0).index();
  } else {
    focusedRow_ = -1;
  }

  // Measurement and drawing use the same text styles and lane widths.
  tableLayout_.EnsureFooterSize(MakeFooterContent(
      candidate_window_, style_, logoImage_, false, 0).Measure());

  int horizontal_padding = std::max(0, style_.row_rect_padding());
  if (UsesComfortableDensity(candidate_window_)) {
    horizontal_padding = std::max(horizontal_padding,
                                  appearance::kHorizontalConversionPadding);
  }
  int vertical_padding = horizontal_padding;
  if (refined) {
    vertical_padding = appearance::AdjustCandidateSpacing(
        horizontal_padding, style_.candidate_spacing_adjustment(), 1.0, mode,
        appearance::CandidateStandardSpacingAdjustment(
            false, UsesComfortableDensity(candidate_window_)));
    horizontal_padding = appearance::CandidateSelectionHorizontalPadding(
        horizontal_padding, 1.0, mode);
  }
  tableLayout_.SetRowRectPadding(horizontal_padding, vertical_padding);
  const bool scrollable = candidate_window_.candidate_size() < candidate_window_.size();
  if (scrollable) {
    tableLayout_.SetVScrollBar(refined ? appearance::CandidateScrollbarReservation(
        style_.scrollbar_width(), appearance::kScrollbarExtraWidth,
        appearance::kScrollbarMinimumVisibleWidth, appearance::kScrollbarInset)
        : style_.scrollbar_width());
  }
  bool information_lane_needed = scrollable;
  for (const auto &candidate : candidate_window_.candidate()) {
    information_lane_needed |= candidate.has_information_id();
  }
  if (refined && information_lane_needed) {
    tableLayout_.EnsureCellSize(kColumnInformationGutter, mozc::Size(
        appearance::CandidateInformationMarkerReservation(
            appearance::kInformationMarkerThickness,
            appearance::kInformationMarkerTrailingGap,
            appearance::kInformationMarkerTextGap, horizontal_padding), 0));
  }

  const NSAttributedString *gap1 =
      MacViewUtil::ToNSAttributedString(" ", style_.gap1_style());
  bool has_shortcut = false;

  NSMutableArray *newCache = [[NSMutableArray array] init];
  const NSAttributedString *empty = [[NSAttributedString alloc] initWithString:@""];
  for (int i = 0; i < candidate_window_.candidate_size(); ++i) {
    const CandidateWindow::Candidate &candidate = candidate_window_.candidate(i);
    const NSAttributedString *shortcut = MacViewUtil::ToNSAttributedString(
        (candidate.pinned() ? "固" : candidate.annotation().shortcut()),
        style_.shortcut_style());
    std::string value = candidate.value();
    if (candidate.annotation().has_prefix()) {
      value.insert(0, candidate.annotation().prefix());  // Prepend the prefix() to value.
    }
    if (candidate.annotation().has_suffix()) {
      value.append(candidate.annotation().suffix());
    }
    if (!value.empty()) {
      value.append("  ");
    }

    const NSAttributedString *candidateValue =
        MacViewUtil::ToNSAttributedString(value, style_.candidate_style());
    const NSAttributedString *description = MacViewUtil::ToNSAttributedString(
        candidate.annotation().description(), style_.description_style());
    if ([shortcut length] > 0) {
      has_shortcut = true;
      const NSSize shortcutSize =
          MacViewUtil::applyTheme([shortcut size], style_.shortcut_style());
      tableLayout_.EnsureCellSize(kColumnShortcut, MacViewUtil::ToSize(shortcutSize));
    }
    if ([candidateValue length] > 0) {
      const NSSize valueSize =
          MacViewUtil::applyTheme([candidateValue size], style_.candidate_style());
      tableLayout_.EnsureCellSize(kColumnCandidate, MacViewUtil::ToSize(valueSize));
    }
    if ([description length] > 0) {
      const NSSize descriptionSize =
          MacViewUtil::applyTheme([description size], style_.description_style());
      tableLayout_.EnsureCellSize(kColumnDescription, MacViewUtil::ToSize(descriptionSize));
    }

    [newCache
        addObject:[NSArray arrayWithObjects:empty, shortcut, gap1, candidateValue,
                                  description, empty, nil]];
  }

  const mozc::Size gap1_size = MacViewUtil::ToSize([gap1 size]);
  const auto spacing = appearance::HorizontalShortcutSpacing(
      ReservesAccentGutter(candidate_window_, mode), has_shortcut,
      horizontal_padding, gap1_size.width, 1.0);
  tableLayout_.EnsureCellSize(kColumnAccentGutter, mozc::Size(spacing.gutter, 0));
  tableLayout_.EnsureCellSize(kColumnGap1,
                              mozc::Size(spacing.gap, gap1_size.height));
  tableLayout_.EnsureColumnsWidth(kColumnCandidate, kColumnDescription, columnMinimumWidth_);

  candidateStringsCache_ = newCache;
  tableLayout_.FreezeLayout();
  return MacViewUtil::ToNSSize(tableLayout_.GetTotalSize());
}

- (NSSize)updateVerticalLayout {
  candidateStringsCache_ = nil;
  verticalValueFrameWidths_.clear();
  verticalDescriptionFrameWidths_.clear();
  verticalValueFrameWidths_.reserve(candidate_window_.candidate_size());
  verticalDescriptionFrameWidths_.reserve(candidate_window_.candidate_size());

  if (candidate_window_.has_focused_index() &&
      candidate_window_.candidate_size() > 0) {
    const int focusedIndex = candidate_window_.focused_index();
    focusedRow_ = focusedIndex - candidate_window_.candidate(0).index();
  } else {
    focusedRow_ = -1;
  }

  std::vector<MacVerticalCandidateLayout::CandidateMetrics> metrics;
  metrics.reserve(candidate_window_.candidate_size());

  NSMutableArray *newCache = [[NSMutableArray array] init];
  const NSAttributedString *empty =
      [[NSAttributedString alloc] initWithString:@""];

  for (int i = 0; i < candidate_window_.candidate_size(); ++i) {
    const CandidateWindow::Candidate &candidate = candidate_window_.candidate(i);

    const NSAttributedString *shortcut = MacViewUtil::ToNSAttributedString(
        (candidate.pinned() ? "固" : candidate.annotation().shortcut()),
        style_.shortcut_style());

    std::string value = candidate.value();
    if (candidate.annotation().has_prefix()) {
      value.insert(0, candidate.annotation().prefix());
    }
    if (candidate.annotation().has_suffix()) {
      value.append(candidate.annotation().suffix());
    }

    const NSAttributedString *candidateValue = MakeVerticalAttributedString(
        value, style_.candidate_style());
    const NSAttributedString *description = MakeVerticalAttributedString(
        candidate.annotation().description(), style_.description_style());

    const NSSize shortcutSize = [shortcut length] > 0
        ? MacViewUtil::applyTheme([shortcut size], style_.shortcut_style())
        : NSZeroSize;
    const VerticalTextMeasurement valueMeasurement =
        MeasureVerticalAttributedString(candidateValue);
    const VerticalTextMeasurement descriptionMeasurement =
        MeasureVerticalAttributedString(description);
    const mozc::Size informationMarkerSize =
        candidate.has_information_id()
            ? mozc::Size(kVerticalInformationMarkerWidth,
                         UsesRefinedChrome(candidate_window_)
                             ? appearance::kInformationMarkerThickness
                             : kVerticalInformationMarkerHeight)
            : mozc::Size();

    metrics.push_back(MacVerticalCandidateLayout::CandidateMetrics{
        MacViewUtil::ToSize(shortcutSize), valueMeasurement.layout_size,
        descriptionMeasurement.layout_size, informationMarkerSize});
    verticalValueFrameWidths_.push_back(valueMeasurement.frame_width);
    verticalDescriptionFrameWidths_.push_back(
        descriptionMeasurement.frame_width);

    // Horizontal and vertical drawing share the same semantic string slots.
    // The gutter and gap entries are empty in vertical writing because the
    // vertical layout owns their geometry.
    [newCache addObject:[NSArray arrayWithObjects:empty, shortcut, empty, candidateValue,
                                                   description, empty, nil]];
  }

  const bool isPassiveSuggestion =
      candidate_window_.category() == mozc::commands::SUGGESTION;

  MacVerticalCandidateLayout::Parameters parameters;
  parameters.window_border = ContentInset(candidate_window_, style_, cornerRadius_);
  parameters.cross_axis_edge_padding =
      isPassiveSuggestion ? kVerticalSuggestionCrossAxisEdgePadding
                          : kVerticalCrossAxisEdgePadding;
  parameters.candidate_gap =
      isPassiveSuggestion ? kVerticalSuggestionCandidateGap
                          : kVerticalCandidateGap;
  parameters.card_horizontal_padding = kVerticalCardHorizontalPadding;
  parameters.card_vertical_padding =
      isPassiveSuggestion ? kVerticalSuggestionCardVerticalPadding
                          : kVerticalCardVerticalPadding;
  parameters.shortcut_body_gap =
      isPassiveSuggestion ? kVerticalSuggestionShortcutBodyGap
                          : kVerticalShortcutBodyGap;
  parameters.value_description_gap =
      isPassiveSuggestion ? kVerticalSuggestionValueDescriptionGap
                          : kVerticalValueDescriptionGap;
  parameters.information_marker_gap = kVerticalInformationMarkerGap;
  if (UsesRefinedChrome(candidate_window_)) {
    const auto mode = appearance::NormalizeSelectionMode(style_.candidate_selection_style());
    parameters.card_horizontal_padding = appearance::AdjustCandidateSpacing(
        parameters.card_horizontal_padding, style_.candidate_spacing_adjustment(),
        1.0, mode, appearance::CandidateStandardSpacingAdjustment(
            true, UsesComfortableDensity(candidate_window_)));
    // The leading decoration must stay above the first actual text rect.
    if (ReservesAccentGutter(candidate_window_, mode)) {
      parameters.card_vertical_padding = std::max(
          parameters.card_vertical_padding, appearance::kAccentGutter);
    }
  }

  // Establish the candidate body's natural cross-axis width first. Footer
  // content reuses that width before it is allowed to enlarge the window.
  parameters.footer_size = mozc::Size();
  verticalLayout_.Initialize(metrics, parameters);

  const CGFloat naturalInnerWidth = std::max<CGFloat>(
      0.0, verticalLayout_.GetTotalSize().width -
               parameters.window_border * 2);

  const auto footer = MakeFooterContent(candidate_window_, style_, logoImage_,
                                        true, naturalInnerWidth);
  verticalFooterLogoSize_ = footer.logo;
  parameters.footer_size = footer.Measure();
  if (UsesRefinedChrome(candidate_window_) &&
      candidate_window_.candidate_size() < candidate_window_.size()) {
    parameters.scrollbar_height = appearance::CandidateScrollbarReservation(
        style_.scrollbar_width(), appearance::kScrollbarExtraWidth,
        appearance::kScrollbarMinimumVisibleWidth, appearance::kScrollbarInset);
  }

  verticalLayout_.Initialize(metrics, parameters);
  candidateStringsCache_ = newCache;
  return MacViewUtil::ToNSSize(verticalLayout_.GetTotalSize());
}

- (void)drawRect:(NSRect)rect {
  if (!Category_IsValid(candidate_window_.category())) {
    LOG(WARNING) << "Unknown candidates category: "
                 << candidate_window_.category();
    return;
  }

  if (writingDirection_ == WritingDirection::kVertical) {
    [self drawVerticalRect:rect];
    return;
  }

  // The NSPanel is transparent so the rounded silhouette must explicitly
  // clear stale pixels before drawing a new frame.
  NSRectFillUsingOperation(self.bounds, NSCompositingOperationClear);

  const NSRect pathBounds = NSInsetRect(self.bounds, 0.5, 0.5);
  const CGFloat maximumRadius = std::max<CGFloat>(
      0.0, std::min(NSWidth(pathBounds), NSHeight(pathBounds)) / 2.0);
  const CGFloat effectiveRadius =
      std::min(std::max<CGFloat>(cornerRadius_, 0.0), maximumRadius);
  NSBezierPath *windowPath =
      [NSBezierPath bezierPathWithRoundedRect:pathBounds
                                     xRadius:effectiveRadius
                                     yRadius:effectiveRadius];

  [NSGraphicsContext saveGraphicsState];
  [windowPath addClip];

  // Paint the complete view before drawing individual cells. Otherwise,
  // column gaps and unused layout regions would remain transparent.
  if (style_.candidate_style().has_background_color()) {
    [MacViewUtil::ToNSColor(
        style_.candidate_style().background_color()) set];
  } else {
    [NSColor.windowBackgroundColor set];
  }
  [NSBezierPath fillRect:self.bounds];

  for (int i = 0; i < candidate_window_.candidate_size(); ++i) {
    [self drawRow:i];
  }

  if (candidate_window_.candidate_size() < candidate_window_.size()) {
    [self drawVScrollBar];
  }
  [self drawFooter];

  [NSGraphicsContext restoreGraphicsState];

  // Draw the rounded outer border last so it remains crisp at the clip edge.
  [CandidateFrameColor(candidate_window_, style_) setStroke];
  [windowPath setLineWidth:1.0];
  [windowPath stroke];
}

- (void)drawVerticalRect:(NSRect)rect {
  (void)rect;
  // The outer silhouette intentionally mirrors the proven horizontal path.
  NSRectFillUsingOperation(self.bounds, NSCompositingOperationClear);

  const NSRect pathBounds = NSInsetRect(self.bounds, 0.5, 0.5);
  const CGFloat maximumRadius = std::max<CGFloat>(
      0.0, std::min(NSWidth(pathBounds), NSHeight(pathBounds)) / 2.0);
  const CGFloat effectiveRadius =
      std::min(std::max<CGFloat>(cornerRadius_, 0.0), maximumRadius);
  NSBezierPath *windowPath =
      [NSBezierPath bezierPathWithRoundedRect:pathBounds
                                     xRadius:effectiveRadius
                                     yRadius:effectiveRadius];

  [NSGraphicsContext saveGraphicsState];
  [windowPath addClip];

  if (style_.candidate_style().has_background_color()) {
    [MacViewUtil::ToNSColor(
        style_.candidate_style().background_color()) set];
  } else {
    [NSColor.windowBackgroundColor set];
  }
  [NSBezierPath fillRect:self.bounds];

  for (int i = 0; i < candidate_window_.candidate_size(); ++i) {
    [self drawVerticalCandidate:i];
  }
  DrawRefinedScrollbar(verticalLayout_.GetScrollbarRect(), true, candidate_window_, style_);
  [self drawVerticalFooter];

  [NSGraphicsContext restoreGraphicsState];

  [CandidateFrameColor(candidate_window_, style_) setStroke];
  [windowPath setLineWidth:1.0];
  [windowPath stroke];
}

- (void)drawVerticalCandidate:(int)row {
  if (row < 0 ||
      static_cast<size_t>(row) >= verticalLayout_.candidate_count()) {
    return;
  }

  NSRect candidateRect =
      MacViewUtil::ToNSRect(verticalLayout_.GetCandidateRect(row));

  if (row == focusedRow_ && UsesRefinedChrome(candidate_window_)) {
    const mozc::Rect body = verticalLayout_.GetCandidateRect(row);
    int first_text = body.Bottom();
    for (const mozc::Rect text : {verticalLayout_.GetShortcutRect(row),
                                 verticalLayout_.GetValueRect(row),
                                 verticalLayout_.GetDescriptionRect(row)}) {
      if (!text.IsRectEmpty()) first_text = std::min(first_text, text.Top());
    }
    DrawRefinedSelection(body, true, first_text, style_,
        style_.focused_background_color(), style_.focused_border_color(), 0);
  } else if (row == focusedRow_) {
    [MacViewUtil::ToNSColor(style_.focused_background_color()) set];
    [NSBezierPath fillRect:candidateRect];
    [MacViewUtil::ToNSColor(style_.focused_border_color()) set];
    NSRect borderRect = candidateRect;
    borderRect.origin.x += 0.5;
    borderRect.origin.y += 0.5;
    borderRect.size.width -= 1.0;
    borderRect.size.height -= 1.0;
    if (borderRect.size.width > 0 && borderRect.size.height > 0) {
      [NSBezierPath strokeRect:borderRect];
    }
  } else {
    auto drawBackground = [&](const mozc::Rect &logical_rect,
                              const mozc::renderer::RendererStyle::TextStyle
                                  &text_style) {
      if (!logical_rect.IsRectEmpty() &&
          text_style.has_background_color()) {
        [MacViewUtil::ToNSColor(text_style.background_color()) set];
        [NSBezierPath fillRect:MacViewUtil::ToNSRect(logical_rect)];
      }
    };
    drawBackground(verticalLayout_.GetShortcutRect(row),
                   style_.shortcut_style());
    drawBackground(verticalLayout_.GetValueRect(row),
                   style_.candidate_style());
    drawBackground(verticalLayout_.GetDescriptionRect(row),
                   style_.description_style());
  }

  NSArray<NSAttributedString *> *candidate =
      [candidateStringsCache_ objectAtIndex:row];

  const NSAttributedString *shortcut =
      [candidate objectAtIndex:kColumnShortcut];
  const NSRect shortcutRect =
      MacViewUtil::ToNSRect(verticalLayout_.GetShortcutRect(row));
  if ([shortcut length] > 0 && shortcutRect.size.width > 0 &&
      shortcutRect.size.height > 0) {
    NSPoint position = shortcutRect.origin;
    position.x += style_.shortcut_style().left_padding();
    position.y += (shortcutRect.size.height - [shortcut size].height) / 2;
    [shortcut drawAtPoint:position];
  }

  const size_t verticalRow = static_cast<size_t>(row);
  const CGFloat valueFrameWidth =
      verticalRow < verticalValueFrameWidths_.size()
          ? verticalValueFrameWidths_[verticalRow]
          : verticalLayout_.GetValueRect(verticalRow).Width();
  const CGFloat descriptionFrameWidth =
      verticalRow < verticalDescriptionFrameWidths_.size()
          ? verticalDescriptionFrameWidths_[verticalRow]
          : verticalLayout_.GetDescriptionRect(verticalRow).Width();

  DrawVerticalAttributedString(
      [candidate objectAtIndex:kColumnCandidate],
      MacViewUtil::ToNSRect(verticalLayout_.GetValueRect(verticalRow)),
      valueFrameWidth);
  DrawVerticalAttributedString(
      [candidate objectAtIndex:kColumnDescription],
      MacViewUtil::ToNSRect(verticalLayout_.GetDescriptionRect(verticalRow)),
      descriptionFrameWidth);

  const mozc::Rect informationRect =
      verticalLayout_.GetInformationMarkerRect(row);
  if (!informationRect.IsRectEmpty()) {
    if (UsesRefinedChrome(candidate_window_)) {
      FillRoundedShape(informationRect,
          appearance::CandidateScrollbarRadius(informationRect),
          MacViewUtil::ToNSColor(style_.focused_border_color()));
    } else {
      [MacViewUtil::ToNSColor(style_.focused_border_color()) set];
      [NSBezierPath fillRect:MacViewUtil::ToNSRect(informationRect)];
    }
  }
}

- (void)drawVerticalFooter {
  auto footer = MakeFooterContent(candidate_window_, style_, logoImage_, true, 0);
  footer.logo = verticalFooterLogoSize_;
  PaintFooter(verticalLayout_.GetFooterRect(), verticalLayout_.GetTotalSize().height,
              footer, style_, logoImage_);
}

#pragma mark drawing aux methods

- (void)drawRow:(int)row {
  if (row == focusedRow_ && UsesRefinedChrome(candidate_window_)) {
    DrawRefinedSelection(tableLayout_.GetRowRect(row), false,
        tableLayout_.GetColumnRect(kColumnShortcut).Left(), style_,
        style_.focused_background_color(), style_.focused_border_color(),
        appearance::kSelectionHorizontalInset, /*extend_left=*/true);
  } else if (row == focusedRow_) {
    // Draw focused background
    NSRect focusedRect = MacViewUtil::ToNSRect(tableLayout_.GetRowRect(focusedRow_));
    [MacViewUtil::ToNSColor(style_.focused_background_color()) set];
    [NSBezierPath fillRect:focusedRect];
    [MacViewUtil::ToNSColor(style_.focused_border_color()) set];
    // Fix the border position.  Because a line should be drawn at the
    // middle point of the pixel, origin should be shifted by 0.5 unit
    // and the size should be shrinked by 1.0 unit.
    focusedRect.origin.x += 0.5;
    focusedRect.origin.y += 0.5;
    focusedRect.size.width -= 1.0;
    focusedRect.size.height -= 1.0;
    [NSBezierPath strokeRect:focusedRect];
  } else {
    // Draw normal background
    const mozc::Rect rowRect = tableLayout_.GetRowRect(row);
    auto drawBackground = [&](ColumnType type,
                              const mozc::renderer::RendererStyle::TextStyle &text_style) {
      mozc::Rect cellRect = tableLayout_.GetCellRect(row, type);
      cellRect.origin.y = rowRect.origin.y;
      cellRect.size.height = rowRect.size.height;
      if (cellRect.size.width > 0 && cellRect.size.height > 0 &&
          text_style.has_background_color()) {
        [MacViewUtil::ToNSColor(text_style.background_color()) set];
        [NSBezierPath fillRect:MacViewUtil::ToNSRect(cellRect)];
      }
    };
    drawBackground(kColumnShortcut, style_.shortcut_style());
    drawBackground(kColumnGap1, style_.gap1_style());
    drawBackground(kColumnCandidate, style_.candidate_style());
    drawBackground(kColumnDescription, style_.description_style());
  }

  NSArray<NSAttributedString *> *candidate = [candidateStringsCache_ objectAtIndex:row];

  auto drawText = [&](ColumnType type,
                      const mozc::renderer::RendererStyle::TextStyle& text_style) {
    const NSAttributedString *text = [candidate objectAtIndex:type];
    NSRect cellRect = MacViewUtil::ToNSRect(tableLayout_.GetCellRect(row, type));
    NSPoint position = cellRect.origin;
    position.x += text_style.left_padding();
    position.y += (cellRect.size.height - [text size].height) / 2;
    [text drawAtPoint:position];
  };

  drawText(kColumnShortcut, style_.shortcut_style());
  drawText(kColumnGap1, style_.gap1_style());
  drawText(kColumnCandidate, style_.candidate_style());
  drawText(kColumnDescription, style_.description_style());

  if (candidate_window_.candidate(row).has_information_id()) {
    if (UsesRefinedChrome(candidate_window_)) {
      const auto marker = appearance::MakeCandidateInformationMarkerRect(
          tableLayout_.GetRowRect(row), false,
          appearance::kInformationMarkerThickness,
          appearance::kInformationMarkerTrailingGap,
          appearance::kInformationMarkerCrossInset);
      FillRoundedShape(marker, appearance::CandidateScrollbarRadius(marker),
                       MacViewUtil::ToNSColor(style_.focused_border_color()));
      return;
    }
    NSRect rect = MacViewUtil::ToNSRect(tableLayout_.GetRowRect(row));
    [MacViewUtil::ToNSColor(style_.focused_border_color()) set];
    rect.origin.x += rect.size.width - 6.0;
    rect.size.width = 4.0;
    rect.origin.y += 2.0;
    rect.size.height -= 4.0;
    [NSBezierPath fillRect:rect];
  }
}

- (void)drawFooter {
  const auto footer = MakeFooterContent(candidate_window_, style_, logoImage_, false, 0);
  PaintFooter(tableLayout_.GetFooterRect(), tableLayout_.GetTotalSize().height,
              footer, style_, logoImage_);
}

- (void)drawVScrollBar {
  const mozc::Rect vscrollRect = tableLayout_.GetVScrollBarRect();
  if (vscrollRect.IsRectEmpty() || candidate_window_.candidate_size() <= 0) {
    return;
  }

  const int beginIndex = candidate_window_.candidate(0).index();
  const int candidatesTotal = candidate_window_.size();
  const int endIndex = candidate_window_.candidate(candidate_window_.candidate_size() - 1).index();

  if (UsesRefinedChrome(candidate_window_)) {
    DrawRefinedScrollbar(vscrollRect, false, candidate_window_, style_);
    return;
  }
  [MacViewUtil::ToNSColor(style_.scrollbar_background_color()) set];
  [NSBezierPath fillRect:MacViewUtil::ToNSRect(vscrollRect)];

  const mozc::Rect indicatorRect =
      tableLayout_.GetVScrollIndicatorRect(beginIndex, endIndex, candidatesTotal);
  [MacViewUtil::ToNSColor(style_.scrollbar_indicator_color()) set];
  [NSBezierPath fillRect:MacViewUtil::ToNSRect(indicatorRect)];
}

- (int)candidateRowAtPoint:(mozc::Point)localPos {
  if (writingDirection_ == WritingDirection::kVertical) {
    if (candidate_window_.candidate_size() <
        static_cast<int>(verticalLayout_.candidate_count())) {
      return -1;
    }
    for (size_t i = 0; i < verticalLayout_.candidate_count(); ++i) {
      if (verticalLayout_.GetCandidateRect(i).PtrInRect(localPos)) {
        return static_cast<int>(i);
      }
    }
    return -1;
  }

  if (candidate_window_.candidate_size() < tableLayout_.number_of_rows()) {
    return -1;
  }
  for (int i = 0; i < tableLayout_.number_of_rows(); ++i) {
    if (tableLayout_.GetRowRect(i).PtrInRect(localPos)) {
      return i;
    }
  }
  return -1;
}

#pragma mark event handling callbacks

- (void)togglePinFromContextMenu:(id)sender {
  if (command_sender_ == nullptr || pinMenuCandidateValue_.empty()) return;
  SessionCommand command;
  command.set_type(pinMenuWasPinned_ ? SessionCommand::UNPIN_CANDIDATE
                                   : SessionCommand::PIN_CANDIDATE);
  command.set_id(pinMenuCandidateId_);
  command.set_text(pinMenuCandidateValue_);
  command.set_pin_reading(pinMenuReading_);
  Output output;
  command_sender_->SendCommand(command, &output);
}

- (void)rightMouseDown:(NSEvent *)event {
  if (command_sender_ == nullptr ||
      candidate_window_.category() != mozc::commands::CONVERSION) return;
  const NSPoint location = [self convertPoint:[event locationInWindow]
                                   fromView:nil];
  const int clicked = [self candidateRowAtPoint:MacViewUtil::ToPoint(location)];
  if (clicked < 0) return;
  const auto& candidate = candidate_window_.candidate(clicked);
  if (!candidate.has_id() || candidate.value().empty() ||
      (!candidate.pinned() && !candidate.pin_eligible())) return;

  pinMenuCandidateId_ = candidate.id();
  pinMenuCandidateValue_ = candidate.value();
  pinMenuReading_ = candidate_window_.pin_reading();
  if (pinMenuReading_.empty()) return;
  pinMenuWasPinned_ = candidate.pinned();
  NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
  NSMenuItem* item = [menu addItemWithTitle:(pinMenuWasPinned_
                       ? @"固定を解除" : @"先頭に固定")
                                      action:@selector(togglePinFromContextMenu:)
                               keyEquivalent:@""];
  [item setTarget:self];
  [menu popUpMenuPositioningItem:nil atLocation:location inView:self];
#if !__has_feature(objc_arc)
  [menu release];
#endif
}

- (void)mouseDown:(NSEvent *)event {
  const mozc::Point localPos =
      MacViewUtil::ToPoint([self convertPoint:[event locationInWindow]
                                     fromView:nil]);
  const int clickedRow = [self candidateRowAtPoint:localPos];

  if (IsPassiveSuggestionCandidateWindow(candidate_window_)) {
    suggestionMouseGestureActive_ = true;
    pressedSuggestionCandidate_ =
        GetPassiveSuggestionCandidateIdentity(candidate_window_, clickedRow);
  } else {
    suggestionMouseGestureActive_ = false;
    pressedSuggestionCandidate_.reset();
  }

  if (clickedRow >= 0 && clickedRow != focusedRow_) {
    focusedRow_ = clickedRow;
    [self setNeedsDisplay:YES];
  }
}

- (void)mouseUp:(NSEvent *)event {
  if (suggestionMouseGestureActive_) {
    suggestionMouseGestureActive_ = false;
    const std::optional<PassiveSuggestionCandidateIdentity> candidate =
        pressedSuggestionCandidate_;
    pressedSuggestionCandidate_.reset();

    if (command_sender_ != nullptr && candidate.has_value()) {
      SessionCommand command;
      command.set_type(SessionCommand::SUBMIT_CANDIDATE);
      command.set_id(candidate->id);
      Output dummy_output;
      command_sender_->SendCommand(command, &dummy_output);
    }
    return;
  }

  if (command_sender_ == nullptr) {
    return;
  }

  const mozc::Point localPos =
      MacViewUtil::ToPoint([self convertPoint:[event locationInWindow]
                                     fromView:nil]);
  const int clickedRow = [self candidateRowAtPoint:localPos];
  if (clickedRow < 0) {
    return;
  }

  SessionCommand command;
  command.set_type(SessionCommand::SELECT_CANDIDATE);
  command.set_id(candidate_window_.candidate(clickedRow).id());
  Output dummy_output;
  command_sender_->SendCommand(command, &dummy_output);
}

- (void)mouseDragged:(NSEvent *)event {
  if (!suggestionMouseGestureActive_) {
    [self mouseDown:event];
    return;
  }

  const mozc::Point localPos =
      MacViewUtil::ToPoint([self convertPoint:[event locationInWindow]
                                     fromView:nil]);

  if (!IsPassiveSuggestionCandidateWindow(candidate_window_)) {
    pressedSuggestionCandidate_.reset();
    return;
  }

  const int clickedRow = [self candidateRowAtPoint:localPos];
  pressedSuggestionCandidate_ =
      GetPassiveSuggestionCandidateIdentity(candidate_window_, clickedRow);
  if (pressedSuggestionCandidate_.has_value() &&
      clickedRow != focusedRow_) {
    focusedRow_ = clickedRow;
    [self setNeedsDisplay:YES];
  }
}
@end

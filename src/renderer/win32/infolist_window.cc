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

#include "renderer/win32/infolist_window.h"

#include <atlbase.h>
#include <atltypes.h>
#include <atlwin.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "base/coordinates.h"
#include "base/vlog.h"
#include "base/win32/wide_char.h"
#include "client/client_interface.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/renderer_command.pb.h"
#include "protocol/renderer_style.pb.h"
#include "renderer/candidate_appearance_metrics.h"
#include "renderer/renderer_style_handler.h"
#include "renderer/win32/candidate_selection_layout.h"
#include "renderer/win32/candidate_window_chrome_layout.h"
#include "renderer/win32/text_renderer.h"
#include "renderer/win32/vertical_infolist_layout.h"
#include "renderer/win32/win32_dpi_util.h"
#include "renderer/win32/win32_renderer_util.h"

namespace mozc {
namespace renderer {
namespace win32 {

using mozc::commands::Information;
using mozc::commands::InformationList;
using mozc::commands::Output;
using mozc::commands::SessionCommand;
using mozc::renderer::RendererStyle;

namespace {
const COLORREF kDefaultBackgroundColor = RGB(0xff, 0xff, 0xff);
const UINT_PTR kIdDelayShowHideTimer = 100;

void FillSolidRect(HDC dc, const RECT* rect, COLORREF color) {
  COLORREF old_color = ::SetBkColor(dc, color);
  if (old_color != CLR_INVALID) {
    ::ExtTextOut(dc, 0, 0, ETO_OPAQUE, rect, nullptr, 0, nullptr);
    ::SetBkColor(dc, old_color);
  }
}

int ScaleMetric(int dip, uint32_t dpi) {
  return std::max(1, static_cast<int>(std::lround(
                         dip * GetDPIScalingFactor(dpi))));
}

int FrameStroke(uint32_t dpi) { return ScaleMetric(1, dpi); }

int CornerRadius(uint32_t dpi, int width, int height) {
  return GetRendererWindowCornerRadiusInPixels(
      RendererStyleHandler::GetCandidateWindowCornerRadius(
          RendererStyleHandler::RendererStyleType::kCandidate),
      dpi, width, height);
}

int ContentInset(const RendererStyle::InfolistStyle& style, uint32_t dpi) {
  const int radius = CornerRadius(dpi, std::numeric_limits<int>::max(),
                                  std::numeric_limits<int>::max());
  return std::max(style.window_border(),
                  CandidateChromeSafeInset(radius, FrameStroke(dpi)));
}

COLORREF Color(const RendererStyle::RGBAColor& c) {
  return RGB(c.r(), c.g(), c.b());
}

COLORREF Background(const RendererStyle::InfolistStyle& style) {
  return style.title_style().has_background_color()
             ? Color(style.title_style().background_color())
             : kDefaultBackgroundColor;
}

COLORREF ChromeColor(COLORREF preferred, COLORREF background, double ratio) {
  const auto packed = [](COLORREF c) -> uint32_t {
    return (static_cast<uint32_t>(GetRValue(c)) << 16) |
           (static_cast<uint32_t>(GetGValue(c)) << 8) | GetBValue(c);
  };
  const uint32_t c = ResolveSelectionContrastColor(
      packed(preferred), packed(background), ratio);
  return RGB((c >> 16) & 0xff, (c >> 8) & 0xff, c & 0xff);
}

COLORREF FrameColor(const RendererStyle::InfolistStyle& style) {
  return ChromeColor(Color(style.border_color()), Background(style), 1.7);
}

void FillRectColor(HDC dc, const Rect& rect, COLORREF color) {
  if (rect.IsRectEmpty()) {
    return;
  }
  const CRect native(rect.Left(), rect.Top(), rect.Right(), rect.Bottom());
  FillSolidRect(dc, &native, color);
}

void FillRounded(HDC dc, const Rect& rect, int radius, COLORREF color) {
  if (rect.IsRectEmpty()) {
    return;
  }
  const auto pen = wil::SelectObject(
      dc, static_cast<HPEN>(::GetStockObject(NULL_PEN)));
  const auto brush = wil::SelectObject(
      dc, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
  ::SetDCBrushColor(dc, color);
  if (radius == 0) {
    ::Rectangle(dc, rect.Left(), rect.Top(), rect.Right(), rect.Bottom());
  } else {
    ::RoundRect(dc, rect.Left(), rect.Top(), rect.Right(), rect.Bottom(),
                radius * 2, radius * 2);
  }
}

void DrawUsageSelection(HDC dc, const Rect& body, bool vertical,
                        int first_text, uint32_t dpi,
                        const RendererStyle& style) {
  const auto& info = style.infolist_style();
  const auto mode = candidate_appearance::NormalizeSelectionMode(
      style.candidate_selection_style());
  const auto g = MakeCandidateSelectionGeometry(
      body, vertical, first_text, ScaleMetric(1, dpi), ScaleMetric(1, dpi),
      ScaleMetric(2, dpi),
      mode == candidate_appearance::SelectionMode::kAccent ? ScaleMetric(3, dpi) : 0,
      ScaleMetric(1, dpi), ScaleMetric(6, dpi));
  const COLORREF bg = Color(info.focused_background_color());
  if (mode != candidate_appearance::SelectionMode::kOutline) {
    FillRounded(dc, g.background, g.radius, bg);
  }
  if (mode == candidate_appearance::SelectionMode::kBackground) {
    return;
  }
  const uint32_t rgb = style.candidate_selection_color();
  const COLORREF preferred = style.has_candidate_selection_color()
      ? RGB((rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff)
      : Color(info.focused_border_color());
  if (mode == candidate_appearance::SelectionMode::kOutline) {
    const auto inner = candidate_appearance::MakeCandidateSelectionInterior(
        g, std::max(1, ScaleMetric(1, dpi)));
    FillRounded(dc, g.background, g.radius, ChromeColor(preferred, bg, candidate_appearance::kSelectionOutlineContrast));
    FillRounded(dc, inner.background, inner.radius, bg);
  } else if (!g.accent.IsRectEmpty()) {
    FillRounded(dc, g.accent, CandidateScrollbarRadius(g.accent),
                ChromeColor(preferred, bg, candidate_appearance::kSelectionAccentContrast));
  }
}

// WM_PRINTCLIENT / explicit HDC only. Layered presentation uses the alpha
// mask below; keep the same frame color and configured corner radius.
void DrawUsageFrame(HDC dc, Size size, uint32_t dpi,
                    const RendererStyle::InfolistStyle& style) {
  const int radius = CornerRadius(dpi, size.width, size.height);
  const auto brush = wil::SelectObject(
      dc, static_cast<HBRUSH>(::GetStockObject(HOLLOW_BRUSH)));
  const auto pen = wil::SelectObject(
      dc, static_cast<HPEN>(::GetStockObject(DC_PEN)));
  ::SetDCPenColor(dc, FrameColor(style));
  if (radius == 0) {
    ::Rectangle(dc, 0, 0, size.width, size.height);
  } else {
    ::RoundRect(dc, 0, 0, size.width, size.height, radius * 2, radius * 2);
  }
}

}  // namespace

// ------------------------------------------------------------------------
// InfolistWindow
// ------------------------------------------------------------------------

InfolistWindow::InfolistWindow()
    : send_command_interface_(nullptr),
      candidate_window_(new commands::CandidateWindow),
      dpi_(::GetDpiForSystem()),
      text_renderer_(TextRenderer::Create(dpi_)),
      style_(new RendererStyle),
      layout_mode_(LayoutMode::kHorizontal),
      metrics_changed_(false),
      visible_(false),
      post_quit_message_on_destroy_(true) {
  GetScaledRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kCandidate, style_.get(), dpi_);
}

InfolistWindow::~InfolistWindow() {}

void InfolistWindow::UpdateDpi(uint32_t dpi) {
  if (dpi == dpi_) {
    return;
  }
  dpi_ = dpi;
  GetScaledRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kCandidate, style_.get(), dpi_);
  text_renderer_->OnDpiChanged(dpi_);
  ClearBitmapCache();
}

void InfolistWindow::OnDestroy() {
  ClearBitmapCache();
  shadow_window_.Destroy();
  // Standalone mozc_renderer.exe uses window destruction to terminate its
  // message loop. Embedded/in-process rendering manages shutdown explicitly,
  // so destroying an individual renderer window must not post WM_QUIT.
  if (post_quit_message_on_destroy_) {
    ::PostQuitMessage(0);
  }
}

BOOL InfolistWindow::OnEraseBkgnd(HDC dc) {
  // We do not have to erase background
  // because all pixels in client area will be drawn in the DoPaint method.
  return TRUE;
}

void InfolistWindow::OnGetMinMaxInfo(MINMAXINFO* min_max_info) {
  // Do not restrict the window size in case the candidate window must be
  // very small size.
  min_max_info->ptMinTrackSize.x = 1;
  min_max_info->ptMinTrackSize.y = 1;
  SetMsgHandled(TRUE);
}

void InfolistWindow::OnPaint(HDC dc) {
  if (dc != nullptr) {
    DoPaint(dc, true);
    return;
  }

  // The on-screen surface belongs to UpdateLayeredWindow. WM_PAINT only
  // validates the region and restores the cached layered surface if needed.
  wil::unique_hdc_paint paint_dc = wil::BeginPaint(this->m_hWnd);
  if (!cached_bitmap_valid_ && !RenderToBitmapCache()) {
    return;
  }
  PresentCachedBitmapImmediately();
}

void InfolistWindow::OnPrintClient(HDC dc, UINT /*uFlags*/) {
  if (dc != nullptr) {
    DoPaint(dc, true);
  }
}

bool InfolistWindow::IsVerticalLayout() const {
  return layout_mode_ == LayoutMode::kVertical;
}

Size InfolistWindow::DoPaint(HDC dc, bool draw_frame) {
  if (dc != nullptr && draw_frame && !IsVerticalLayout()) {
    const Size size = DoPaintHorizontal(nullptr, false);
    FillRectColor(dc, Rect(0, 0, size.width, size.height),
                  Background(style_->infolist_style()));
  }
  return IsVerticalLayout() ? DoPaintVertical(dc, draw_frame)
                            : DoPaintHorizontal(dc, draw_frame);
}

Size InfolistWindow::DoPaintHorizontal(HDC dc, bool draw_frame) {
  if (dc != nullptr) {
    ::SetBkMode(dc, TRANSPARENT);
  }
  const auto& infostyle = style_->infolist_style();
  const InformationList& usages = candidate_window_->usages();
  const int border = ContentInset(infostyle, dpi_);
  const int old_padding = std::max(0, infostyle.row_rect_padding());
  const int padding = std::max(old_padding, ScaleMetric(4, dpi_));
  const int gutter = ScaleMetric(8, dpi_);
  const int caption_padding = std::max(infostyle.caption_padding(),
                                       ScaleMetric(3, dpi_));
  const int separator = FrameStroke(dpi_);
  const auto& caption_style = infostyle.caption_style();
  const std::wstring caption =
      mozc::win32::Utf8ToWide(infostyle.caption_string());
  const bool has_caption = infostyle.has_caption_string() && !caption.empty();
  const Size caption_size = has_caption
      ? text_renderer_->MeasureString(TextRenderer::FONTSET_INFOLIST_CAPTION,
                                      caption)
      : Size();
  const int caption_left = std::max(0, caption_style.left_padding());
  const int caption_right = std::max(0, caption_style.right_padding());
  const auto horizontal_text_padding = [](const RendererStyle::TextStyle& text) {
    return std::max(0, text.left_padding()) + std::max(0, text.right_padding());
  };
  const int row_min_width = 2 * border + 2 * padding + gutter + 1 +
      std::max(horizontal_text_padding(infostyle.title_style()),
               horizontal_text_padding(infostyle.description_style()));
  const int width = std::max({
      ExpandInfolistExtent(infostyle.window_width(), infostyle.window_border(),
                           border, gutter + 2 * (padding - old_padding)),
      2 * border + caption_size.width + caption_left + caption_right +
          2 * caption_padding,
      row_min_width});
  const int body_width = width - 2 * border;
  int ypos = border;
  if (has_caption) {
    const int caption_height = std::max(
        infostyle.caption_height(), caption_size.height + 2 * caption_padding);
    if (dc != nullptr) {
      const Rect caption_body(border, ypos, body_width, caption_height);
      const COLORREF caption_bg = Color(infostyle.caption_background_color());
      FillRectColor(dc, caption_body, caption_bg);
      const Rect text_rect = InfolistTextRect(
          caption_body, caption_padding, 0, caption_left, caption_right,
          caption_padding, caption_height - 2 * caption_padding);
      text_renderer_->RenderText(dc, caption, text_rect,
                                 TextRenderer::FONTSET_INFOLIST_CAPTION);
      FillRectColor(dc,
                    Rect(border, ypos + caption_height, body_width, separator),
                    ChromeColor(Color(infostyle.border_color()),
                                Background(infostyle), 1.5));
    }
    ypos += caption_height + separator;
  }
  for (int i = 0; i < usages.information_size(); ++i) {
    ypos += DoPaintHorizontalRow(dc, i, ypos, border, body_width, padding,
                                 gutter).height;
  }
  const Size size(width, ypos + border);
  if (dc != nullptr && draw_frame) {
    DrawUsageFrame(dc, size, dpi_, infostyle);
  }
  return size;
}

Size InfolistWindow::DoPaintHorizontalRow(HDC dc, int row, int ypos,
                                         int border, int width, int padding,
                                         int gutter) {
  const auto& infostyle = style_->infolist_style();
  const InformationList& usages = candidate_window_->usages();
  const auto& title_style = infostyle.title_style();
  const auto& desc_style = infostyle.description_style();
  const Information& info = usages.information(row);
  const std::wstring title = mozc::win32::Utf8ToWide(info.title());
  const std::wstring desc = mozc::win32::Utf8ToWide(info.description());
  const Rect row_origin(border, ypos, width, 0);
  Rect title_rect = InfolistTextRect(row_origin, padding, gutter,
                                    title_style.left_padding(),
                                    title_style.right_padding(), padding, 0);
  title_rect.size.height = title.empty() || title_rect.Width() <= 0
      ? 0
      : text_renderer_->MeasureStringMultiLine(
            TextRenderer::FONTSET_INFOLIST_TITLE, title, title_rect.Width())
            .height;
  Rect desc_rect = InfolistTextRect(row_origin, padding, gutter,
                                   desc_style.left_padding(),
                                   desc_style.right_padding(),
                                   padding + title_rect.Height(), 0);
  desc_rect.size.height = desc.empty() || desc_rect.Width() <= 0
      ? 0
      : text_renderer_->MeasureStringMultiLine(
            TextRenderer::FONTSET_INFOLIST_DESCRIPTION, desc, desc_rect.Width())
            .height;
  const int row_height = title_rect.Height() + desc_rect.Height() + 2 * padding;
  if (dc == nullptr) {
    return Size(0, row_height);
  }
  const Rect body(border, ypos, width, row_height);
  if (usages.has_focused_index() && row == usages.focused_index()) {
    const int first_text = std::min(title_rect.Left(), desc_rect.Left());
    DrawUsageSelection(dc, body, false, first_text, dpi_, *style_);
  } else {
    const int split = desc_rect.Top();
    FillRectColor(dc, Rect(border, ypos, width, split - ypos),
                  Background(infostyle));
    FillRectColor(dc, Rect(border, split, width, body.Bottom() - split),
                  desc_style.has_background_color()
                      ? Color(desc_style.background_color())
                      : kDefaultBackgroundColor);
  }
  if (!title_rect.IsRectEmpty()) {
    text_renderer_->RenderText(dc, title, title_rect,
                               TextRenderer::FONTSET_INFOLIST_TITLE);
  }
  if (!desc_rect.IsRectEmpty()) {
    text_renderer_->RenderText(dc, desc, desc_rect,
                               TextRenderer::FONTSET_INFOLIST_DESCRIPTION);
  }
  return Size(0, row_height);
}

Size InfolistWindow::DoPaintVertical(HDC dc, bool draw_frame) {
  if (dc != nullptr) {
    ::SetBkMode(dc, TRANSPARENT);
  }

  const RendererStyle::InfolistStyle& infostyle = style_->infolist_style();
  const InformationList& usages = candidate_window_->usages();
  const int border = ContentInset(infostyle, dpi_);
  const int style_row_padding = std::max(0, infostyle.row_rect_padding());

  // Derive vertical-writing whitespace from the actual configured font at the
  // current DPI instead of hard-coding pixels. "日" is used only as an em-like
  // CJK advance probe; no content-dependent layout decision is made.
  const Size description_em = text_renderer_->MeasureStringVertical(
      TextRenderer::FONTSET_INFOLIST_DESCRIPTION, L"\u65E5");
  const int em_inline = std::max(1, description_em.height);
  const int em_cross = std::max(1, description_em.width);

  // About 0.2em cross-axis padding, 0.4em inline-axis padding, 0.25em between
  // title/body columns, and a full 1.0em body indent. The full CJK-em indent
  // gives the description a clear one-character visual step below its title,
  // matching conventional Japanese paragraph hierarchy without inserting
  // artificial spaces into the text.
  const int row_padding =
      std::max(style_row_padding, std::max(1, (em_cross + 4) / 5));
  const int old_vertical_padding =
      std::max(style_row_padding, std::max(1, (em_inline * 2 + 4) / 5));
  const int vertical_padding = std::max(old_vertical_padding,
                                        ScaleMetric(8, dpi_));
  int window_height = ExpandInfolistExtent(
      infostyle.window_width(), infostyle.window_border(), border,
      2 * (vertical_padding - old_vertical_padding));
  const int section_gap = std::max(1, (em_cross + 3) / 4);
  const int description_indent = em_inline;

  const RendererStyle::TextStyle& caption_style = infostyle.caption_style();
  const RendererStyle::TextStyle& title_style = infostyle.title_style();
  const RendererStyle::TextStyle& desc_style = infostyle.description_style();

  const int caption_padding = std::max(infostyle.caption_padding(),
                                       ScaleMetric(3, dpi_));
  const int separator = FrameStroke(dpi_);
  int caption_width = 0;
  if (infostyle.has_caption_string() && !infostyle.caption_string().empty()) {
    const std::wstring caption =
        mozc::win32::Utf8ToWide(infostyle.caption_string());
    const Size caption_size = text_renderer_->MeasureStringVertical(
        TextRenderer::FONTSET_INFOLIST_CAPTION, caption);
    caption_width = std::max(
        infostyle.caption_height(),
        caption_size.width + caption_padding * 2 +
            std::max(0, caption_style.left_padding()) +
            std::max(0, caption_style.right_padding())) + separator;
    window_height = std::max(window_height,
        2 * border + caption_size.height +
        2 * std::max(caption_padding, vertical_padding));
  }
  window_height = std::max(window_height, 2 * border + 2 * vertical_padding + 1);
  const int text_height = window_height - 2 * border - 2 * vertical_padding;

  std::vector<VerticalInfolistLayout::ItemMetrics> metrics;
  metrics.reserve(usages.information_size());
  for (int i = 0; i < usages.information_size(); ++i) {
    const Information& info = usages.information(i);
    VerticalInfolistLayout::ItemMetrics item;

    const std::wstring title = mozc::win32::Utf8ToWide(info.title());
    item.title_size = text_renderer_->MeasureStringVerticalWrapped(
        TextRenderer::FONTSET_INFOLIST_TITLE, title, text_height);
    item.title_left_padding = title_style.left_padding();
    item.title_right_padding = title_style.right_padding();

    item.description_top_indent =
        title.empty()
            ? 0
            : std::clamp(description_indent, 0, std::max(0, text_height - 1));
    const int description_height =
        std::max(1, text_height - item.description_top_indent);

    const std::wstring description =
        mozc::win32::Utf8ToWide(info.description());
    item.description_size = text_renderer_->MeasureStringVerticalWrapped(
        TextRenderer::FONTSET_INFOLIST_DESCRIPTION, description,
        description_height);
    item.description_left_padding = desc_style.left_padding();
    item.description_right_padding = desc_style.right_padding();

    metrics.push_back(item);
  }

  VerticalInfolistLayout::Parameters parameters;
  parameters.window_border = border;
  parameters.row_padding = row_padding;
  parameters.vertical_padding = vertical_padding;
  parameters.section_gap = section_gap;
  parameters.caption_width = caption_width;
  parameters.window_height = window_height;

  VerticalInfolistLayout layout;
  layout.Layout(metrics, parameters);
  const Size layout_size = layout.window_size();

  if (dc == nullptr) {
    return layout_size;
  }

  COLORREF default_background = kDefaultBackgroundColor;
  if (title_style.has_background_color()) {
    default_background =
        RGB(title_style.background_color().r(),
            title_style.background_color().g(),
            title_style.background_color().b());
  }
  const RECT full_rect = {0, 0, layout_size.width, layout_size.height};
  FillSolidRect(dc, &full_rect, default_background);

  const Rect caption_rect = layout.caption_rect();
  if (!caption_rect.IsRectEmpty()) {
    const CRect caption_background(
        caption_rect.Left(), caption_rect.Top(),
        caption_rect.Right(), caption_rect.Bottom());
    FillSolidRect(dc, &caption_background,
                  RGB(infostyle.caption_background_color().r(),
                      infostyle.caption_background_color().g(),
                      infostyle.caption_background_color().b()));

    if (infostyle.has_caption_string()) {
      const int caption_inline_padding =
          std::max(caption_padding, vertical_padding);
      const int caption_left =
          caption_rect.Left() + separator + caption_padding +
          std::max(0, caption_style.left_padding());
      const int caption_width_for_text = std::max(
          1, caption_rect.Right() - caption_padding -
                 std::max(0, caption_style.right_padding()) - caption_left);
      const int caption_top = caption_rect.Top() + caption_inline_padding;
      const int caption_height_for_text = std::max(
          1, caption_rect.Bottom() - caption_inline_padding - caption_top);
      const Rect caption_text_rect(
          caption_left, caption_top, caption_width_for_text,
          caption_height_for_text);
      text_renderer_->RenderTextVertical(
          dc, mozc::win32::Utf8ToWide(infostyle.caption_string()),
          caption_text_rect, TextRenderer::FONTSET_INFOLIST_CAPTION);
    }
    FillRectColor(dc, Rect(caption_rect.Left(), caption_rect.Top(), separator,
                           caption_rect.Height()),
                  ChromeColor(Color(infostyle.border_color()),
                              Background(infostyle), 1.5));
  }

  for (int i = 0; i < usages.information_size(); ++i) {
    const Information& info = usages.information(i);
    const Rect item_rect = layout.GetItemRect(i);
    const Rect title_rect = layout.GetTitleRect(i);
    const Rect description_rect = layout.GetDescriptionRect(i);

    if (usages.has_focused_index() && i == usages.focused_index()) {
      int first_text = item_rect.Bottom();
      if (!title_rect.IsRectEmpty()) {
        first_text = std::min(first_text, title_rect.Top());
      }
      if (!description_rect.IsRectEmpty()) {
        first_text = std::min(first_text, description_rect.Top());
      }
      DrawUsageSelection(dc, item_rect, true, first_text, dpi_, *style_);
    }

    const std::wstring title = mozc::win32::Utf8ToWide(info.title());
    if (!title.empty() && !title_rect.IsRectEmpty()) {
      text_renderer_->RenderTextVerticalWrapped(
          dc, title, title_rect, TextRenderer::FONTSET_INFOLIST_TITLE);
    }

    const std::wstring description =
        mozc::win32::Utf8ToWide(info.description());
    if (!description.empty() && !description_rect.IsRectEmpty()) {
      text_renderer_->RenderTextVerticalWrapped(
          dc, description, description_rect,
          TextRenderer::FONTSET_INFOLIST_DESCRIPTION);
    }
  }

  if (draw_frame) {
    DrawUsageFrame(dc, layout_size, dpi_, infostyle);
  }

  return layout_size;
}

void InfolistWindow::OnShowWindow(BOOL shown, UINT /*status*/) {
  if (!shown) {
    shadow_window_.Hide();
  }
}

void InfolistWindow::OnSettingChange(UINT uFlags, LPCTSTR /*lpszSection*/) {
  // Since TextRenderer uses dialog font to render,
  // we monitor font-related parameters to know when the font style is changed.
  switch (uFlags) {
    case 0x1049:  // = SPI_SETCLEARTYPE
    case SPI_SETFONTSMOOTHING:
    case SPI_SETFONTSMOOTHINGCONTRAST:
    case SPI_SETFONTSMOOTHINGORIENTATION:
    case SPI_SETFONTSMOOTHINGTYPE:
    case SPI_SETNONCLIENTMETRICS:
      metrics_changed_ = true;
      ClearBitmapCache();
      break;
    default:
      // We ignore other changes.
      break;
  }
}

void InfolistWindow::OnTimer(UINT_PTR nIDEvent) {
  if (nIDEvent != kIdDelayShowHideTimer) {
    return;
  }
  if (visible_) {
    DelayShow(0);
  } else {
    DelayHide(0);
  }
}

void InfolistWindow::DelayShow(UINT mseconds) {
  visible_ = true;
  KillTimer(kIdDelayShowHideTimer);
  if (mseconds <= 0) {
    // Prepare the layered pixels before exposing the window so delayed usage
    // UI cannot flash an empty or rectangular first frame.
    PresentCachedBitmapImmediately();
    SetWindowPos(HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SendMessageW(WM_NCACTIVATE, FALSE);
    UpdateEffectWindows();
  } else {
    SetTimer(kIdDelayShowHideTimer, mseconds, nullptr);
  }
}

void InfolistWindow::DelayHide(UINT mseconds) {
  visible_ = false;
  KillTimer(kIdDelayShowHideTimer);
  if (mseconds <= 0) {
    shadow_window_.Hide();
    ShowWindow(SW_HIDE);
  } else {
    SetTimer(kIdDelayShowHideTimer, mseconds, nullptr);
  }
}

void InfolistWindow::UpdateLayout(
    const commands::CandidateWindow& candidate_window) {
  UpdateLayout(candidate_window, LayoutMode::kHorizontal);
}

void InfolistWindow::UpdateLayout(
    const commands::CandidateWindow& candidate_window,
    LayoutMode layout_mode) {
  ClearBitmapCache();
  *candidate_window_ = candidate_window;

  // InfolistWindow caches both RendererStyle and TextRenderer.  Mozkey's
  // candidate/ruby font setting updates RendererStyle without sending
  // WM_SETTINGCHANGE, so refresh them whenever the infolist layout is updated.
  GetScaledRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kCandidate, style_.get(), dpi_);
  text_renderer_->OnThemeChanged();

  layout_mode_ = layout_mode;
  if (layout_mode_ == LayoutMode::kVertical &&
      (!text_renderer_->SupportsVerticalText(
           TextRenderer::FONTSET_INFOLIST_CAPTION) ||
       !text_renderer_->SupportsVerticalWrappedText(
           TextRenderer::FONTSET_INFOLIST_TITLE) ||
       !text_renderer_->SupportsVerticalWrappedText(
           TextRenderer::FONTSET_INFOLIST_DESCRIPTION))) {
    layout_mode_ = LayoutMode::kHorizontal;
  }

  metrics_changed_ = false;
  RenderToBitmapCache();
}

bool InfolistWindow::RenderToBitmapCache() {
  ClearBitmapCache();
  if (metrics_changed_) {
    GetScaledRendererStyleForWindowType(
        RendererStyleHandler::RendererStyleType::kCandidate, style_.get(),
        dpi_);
    text_renderer_->OnThemeChanged();
    metrics_changed_ = false;
  }
  const Size layout_size = DoPaint(nullptr, false);
  if (layout_size.width <= 0 || layout_size.height <= 0) {
    return false;
  }

  HDC screen_dc = ::GetDC(nullptr);
  if (screen_dc == nullptr) {
    return false;
  }
  wil::unique_hdc memory_dc(::CreateCompatibleDC(screen_dc));
  uint32_t* pixels = nullptr;
  wil::unique_hbitmap bitmap(CreateRendererLayeredWindowBitmap(
      screen_dc, layout_size.width, layout_size.height, &pixels));
  ::ReleaseDC(nullptr, screen_dc);
  if (!memory_dc.is_valid() || !bitmap.is_valid() || pixels == nullptr) {
    return false;
  }

  std::fill_n(pixels, static_cast<size_t>(layout_size.width) *
                          static_cast<size_t>(layout_size.height),
              0u);
  wil::unique_select_object old_bitmap =
      wil::SelectObject(memory_dc.get(), bitmap.get());

  const RendererStyle::InfolistStyle& infostyle = style_->infolist_style();
  COLORREF background_color = kDefaultBackgroundColor;
  if (infostyle.title_style().has_background_color()) {
    const RendererStyle::RGBAColor& background =
        infostyle.title_style().background_color();
    background_color = RGB(background.r(), background.g(), background.b());
  }
  const RECT background_rect = {0, 0, layout_size.width, layout_size.height};
  FillSolidRect(memory_dc.get(), &background_rect, background_color);
  DoPaint(memory_dc.get(), false);
  ::GdiFlush();

  const int corner_radius = CornerRadius(dpi_, layout_size.width,
                                         layout_size.height);
  ApplyRoundedRectAlphaAndBorder(pixels, layout_size.width, layout_size.height,
                                 corner_radius, FrameStroke(dpi_),
                                 FrameColor(infostyle));

  cached_bitmap_ = std::move(bitmap);
  cached_bitmap_size_ = layout_size;
  cached_bitmap_valid_ = true;
  return true;
}

void InfolistWindow::ClearBitmapCache() {
  cached_bitmap_.reset();
  cached_bitmap_size_ = Size(0, 0);
  cached_bitmap_valid_ = false;
}

void InfolistWindow::PresentCachedBitmapImmediately() {
  if (m_hWnd == nullptr || !::IsWindow(m_hWnd)) {
    return;
  }
  if (!cached_bitmap_valid_ && !RenderToBitmapCache()) {
    return;
  }
  if (!cached_bitmap_.is_valid() || cached_bitmap_size_.width <= 0 ||
      cached_bitmap_size_.height <= 0) {
    return;
  }
  const RendererStyleHandler::CandidateWindowEffectStyle effect_style =
      RendererStyleHandler::GetCandidateWindowEffectStyle(
          RendererStyleHandler::RendererStyleType::kCandidate);
  PresentRendererLayeredWindowBitmap(
      m_hWnd, cached_bitmap_.get(), cached_bitmap_size_.width,
      cached_bitmap_size_.height,
      RendererWindowOpacityToAlpha(effect_style.opacity_percent));
}

void InfolistWindow::UpdateEffectWindows() {
  if (m_hWnd == nullptr || !::IsWindow(m_hWnd)) {
    return;
  }
  const RendererStyleHandler::CandidateWindowEffectStyle effect_style =
      RendererStyleHandler::GetCandidateWindowEffectStyle(
          RendererStyleHandler::RendererStyleType::kCandidate);
  PresentCachedBitmapImmediately();
  RECT window_rect = {};
  if (!::GetWindowRect(m_hWnd, &window_rect)) {
    shadow_window_.Hide();
    return;
  }
  RendererWindowShadowStyle shadow_style;
  shadow_style.size = effect_style.shadow.size;
  shadow_style.opacity_percent = effect_style.shadow.opacity_percent;
  shadow_style.angle_degrees = effect_style.shadow.angle_degrees;
  shadow_style.distance = effect_style.shadow.distance;
  const int corner_radius = GetRendererWindowCornerRadiusInPixels(
      RendererStyleHandler::GetCandidateWindowCornerRadius(
          RendererStyleHandler::RendererStyleType::kCandidate),
      dpi_, window_rect.right - window_rect.left,
      window_rect.bottom - window_rect.top);
  shadow_window_.Update(m_hWnd, window_rect, dpi_, corner_radius, shadow_style,
                        shadow_z_order_anchor_);
}

void InfolistWindow::SetSendCommandInterface(
    client::SendCommandInterface* send_command_interface) {
  send_command_interface_ = send_command_interface;
}

Size InfolistWindow::GetLayoutSize() {
  if (cached_bitmap_valid_) {
    return cached_bitmap_size_;
  }
  return DoPaint(nullptr, false);
}
}  // namespace win32
}  // namespace renderer
}  // namespace mozc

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

#ifndef MOZC_RENDERER_WIN32_TEXT_RENDERER_H_
#define MOZC_RENDERER_WIN32_TEXT_RENDERER_H_

#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/types/span.h"
#include "base/coordinates.h"
#include "renderer/renderer_style_handler.h"

namespace mozc {
namespace renderer {
namespace win32 {

// text-rect pair for batch text rendering.
struct TextRenderingInfo {
  TextRenderingInfo(std::wstring str, Rect r)
      : text(std::move(str)), rect(std::move(r)) {}

  std::wstring text;
  Rect rect;
};

// An interface which manages text rendering for Windows. This class
// is currently implemented with Win32 GDI and Direct2D.
class TextRenderer {
 public:
  // Text rendering styles for a candidate window
  enum FONT_TYPE {
    FONTSET_SHORTCUT = 0,
    FONTSET_CANDIDATE,
    FONTSET_DESCRIPTION,
    FONTSET_FOOTER_INDEX,
    FONTSET_FOOTER_LABEL,
    FONTSET_FOOTER_SUBLABEL,
    FONTSET_INFOLIST_CAPTION,
    FONTSET_INFOLIST_TITLE,
    FONTSET_INFOLIST_DESCRIPTION,
    FONTSET_RUBY,
    SIZE_OF_FONT_TYPE,  // DO NOT DELETE THIS
  };

  TextRenderer() = default;
  TextRenderer(TextRenderer&&) = default;
  TextRenderer& operator=(TextRenderer&&) = default;
  virtual ~TextRenderer() = default;

  // Returns an instance of TextRenderer.
  static std::unique_ptr<TextRenderer> Create(uint32_t dpi);

  // Selects candidate/suggestion appearance for text rendering.
  virtual void SetRendererStyleType(
      RendererStyleHandler::RendererStyleType style_type) = 0;

  // Updates font cache.
  virtual void OnThemeChanged() = 0;

  // If |dpi| differs from the previously seen DPI, updates the stored DPI
  // and rebuilds the font cache. No-op otherwise.
  virtual void OnDpiChanged(uint32_t dpi) = 0;

  // Retrieves the bounding box for a given string.
  virtual Size MeasureString(FONT_TYPE font_type,
                             std::wstring_view str) const = 0;
  virtual Size MeasureStringMultiLine(FONT_TYPE font_type,
                                      std::wstring_view str,
                                      int width) const = 0;

  // Returns whether this renderer can shape and draw native vertical text.
  virtual bool SupportsVerticalText(FONT_TYPE font_type) const = 0;

  // Returns whether this renderer can flow vertical text into multiple
  // right-to-left columns. Kept separate so candidate single-column support
  // never depends on Infolist wrapping support.
  virtual bool SupportsVerticalWrappedText(FONT_TYPE font_type) const = 0;

  // Retrieves the physical bounding box of a single vertical text column.
  virtual Size MeasureStringVertical(FONT_TYPE font_type,
                                     std::wstring_view str) const = 0;

  // Measures native vertical text constrained by |height|. Text that does not
  // fit the first top-to-bottom column flows into additional columns to the
  // left according to Japanese vertical-writing order.
  virtual Size MeasureStringVerticalWrapped(FONT_TYPE font_type,
                                            std::wstring_view str,
                                            int height) const = 0;

  // Stable optical correction for horizontal conversion candidate text only.
  // Other callers and compatibility renderers retain their existing layout.
  virtual float GetHorizontalCandidateTextOffset(FONT_TYPE /*font_type*/) const {
    return 0.0f;
  }

  // Renders the given |text|.
  virtual void RenderText(HDC dc, std::wstring_view text, const Rect& rect,
                          FONT_TYPE font_type) const = 0;
  virtual void RenderTextVertical(HDC dc, std::wstring_view text,
                                  const Rect& rect,
                                  FONT_TYPE font_type) const = 0;
  virtual void RenderTextVerticalWrapped(HDC dc, std::wstring_view text,
                                         const Rect& rect,
                                         FONT_TYPE font_type) const = 0;
  // Full native vertical layout, clipped to a smaller visible rectangle.
  // Right-to-left columns leave the latest reading at the layout's left edge.
  // full_layout_width comes from MeasureStringVerticalWrapped using the same
  // height, so this method never slices a UTF-16 character/grapheme.
  virtual void RenderTextVerticalWrappedViewport(
      HDC dc, std::wstring_view text, const Rect& viewport,
      int full_layout_width, FONT_TYPE font_type) const = 0;
  virtual void RenderTextList(HDC dc,
                              absl::Span<const TextRenderingInfo> display_list,
                              FONT_TYPE font_type) const = 0;
};

}  // namespace win32
}  // namespace renderer
}  // namespace mozc
#endif  // MOZC_RENDERER_WIN32_TEXT_RENDERER_H_

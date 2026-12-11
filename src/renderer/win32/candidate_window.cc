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

#include "renderer/win32/candidate_window.h"

#include <atlbase.h>
#include <atltypes.h>
#include <atlwin.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <utility>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "base/coordinates.h"
#include "base/win32/wide_char.h"
#include "client/client_interface.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/renderer_command.pb.h"
#include "protocol/renderer_style.pb.h"
#include "renderer/renderer_style_handler.h"
#include "renderer/table_layout.h"
#include "renderer/win32/resource.h"
#include "renderer/win32/text_renderer.h"
#include "renderer/win32/vertical_candidate_layout.h"
#include "renderer/win32/win32_dpi_util.h"
#include "renderer/win32/win32_renderer_util.h"

namespace mozc {
namespace renderer {
namespace win32 {
namespace {

// layout size constants in pixel unit in the default DPI.
constexpr int kIndicatorWidthInDefaultDPI = 4;

// Vertical candidate geometry mirrors the native macOS contract.  These are
// logical pixels at 96 DPI and are scaled with the candidate font DPI.
constexpr int kVerticalCrossAxisEdgePadding = 2;
constexpr int kVerticalCandidateGap = 1;
constexpr int kVerticalCardHorizontalPadding = 2;
constexpr int kVerticalCardVerticalPadding = 7;
constexpr int kVerticalShortcutBodyGap = 5;
constexpr int kVerticalValueDescriptionGap = 12;
constexpr int kVerticalSuggestionCardVerticalPadding = 4;
constexpr int kVerticalSuggestionShortcutBodyGap = 3;
constexpr int kVerticalSuggestionValueDescriptionGap = 7;
// DrawInformationIcon places the top of a vertical information marker 6 DIP
// above the candidate bottom. Reserve one additional DIP between text and the
// marker. This matters for PARTIAL_PREDICTION: it runs prediction-capable
// rewriters but is presented as the compact SUGGESTION category.
constexpr int kVerticalInformationMarkerTailReserve = 7;

// DPI-invariant layout size constants in pixel unit.
constexpr int kWindowBorder = 1;
constexpr int kFooterSeparatorHeight = 1;
constexpr int kRowRectPadding = 4;

// usage type for each column.
enum COLUMN_TYPE {
  COLUMN_SHORTCUT = 0,  // show shortcut key
  COLUMN_GAP1,          // padding region
  COLUMN_CANDIDATE,     // show candidate string
  COLUMN_GAP2,          // padding region
  COLUMN_DESCRIPTION,   // show description message
  NUMBER_OF_COLUMNS,    // number of columns. (this item should be last)
};

constexpr char kMinimumCandidateAndDescriptionWidthAsString[] =
    "そのほかの文字種";

using ::mozc::renderer::RendererStyle;

// ------------------------------------------------------------------------
// Utility functions
// ------------------------------------------------------------------------

CRect ToCRect(const Rect& rect) {
  return CRect(rect.Left(), rect.Top(), rect.Right(), rect.Bottom());
}

COLORREF ToColorRef(const RendererStyle::RGBAColor& color) {
  return RGB(static_cast<int>(color.r()), static_cast<int>(color.g()),
             static_cast<int>(color.b()));
}

RendererStyleHandler::RendererStyleType GetRendererStyleType(
    const commands::CandidateWindow& candidate_window) {
  return RendererStyleHandler::GetRendererStyleTypeForCandidateWindow(
      candidate_window);
}

RendererStyle GetCurrentRendererStyle(
    RendererStyleHandler::RendererStyleType style_type) {
  RendererStyle style;
  if (!RendererStyleHandler::GetRendererStyleForWindowType(style_type, &style)) {
    RendererStyleHandler::GetDefaultRendererStyle(&style);
  }
  return style;
}

RendererStyle GetCurrentScaledRendererStyle(
    RendererStyleHandler::RendererStyleType style_type, uint32_t dpi) {
  RendererStyle style;
  GetScaledRendererStyleForWindowType(style_type, &style, dpi);
  return style;
}

COLORREF GetFrameColor(const RendererStyle& style) {
  return ToColorRef(style.border_color());
}

COLORREF GetShortcutBackgroundColor(const RendererStyle& style) {
  return ToColorRef(
      style.shortcut_style().background_color());
}

COLORREF GetSelectedRowBackgroundColor(const RendererStyle& style) {
  return ToColorRef(style.focused_background_color());
}

COLORREF GetDefaultBackgroundColor(const RendererStyle& style) {
  return ToColorRef(
      style.candidate_style().background_color());
}

COLORREF GetSelectedRowFrameColor(const RendererStyle& style) {
  return ToColorRef(style.focused_border_color());
}

COLORREF GetIndicatorBackgroundColor(const RendererStyle& style) {
  return ToColorRef(style.scrollbar_background_color());
}

COLORREF GetIndicatorColor(const RendererStyle& style) {
  return ToColorRef(style.scrollbar_indicator_color());
}

COLORREF GetFooterTopColor(const RendererStyle& style) {
  return ToColorRef(style.footer_top_color());
}

COLORREF GetFooterBottomColor(const RendererStyle& style) {
  return ToColorRef(style.footer_bottom_color());
}

COLORREF GetFooterBorderColor(const RendererStyle& style) {
  if (style.footer_border_colors_size() > 0) {
    return ToColorRef(style.footer_border_colors(0));
  }
  return GetFrameColor(style);
}

// Returns the smallest index of the given candidate list which satisfies
// candidates.candidate(i) == |candidate_index|.
// This function returns the size of the given candidate list when there
// aren't any candidates satisfying the above condition.
int GetCandidateArrayIndexByCandidateIndex(
    const commands::CandidateWindow& candidate_window, int candidate_index) {
  for (size_t i = 0; i < candidate_window.candidate_size(); ++i) {
    const commands::CandidateWindow::Candidate& candidate =
        candidate_window.candidate(i);

    if (candidate.index() == candidate_index) {
      return i;
    }
  }

  return candidate_window.candidate_size();
}

// Returns a text which includes the selected index number and
// the number of the candidates. For example, "13/123" means
// the selected index is "13" (in 1-origin) and the number of
// candidates is "123"
// Returns an empty string if index string should not be displayed.
std::string GetIndexGuideString(
    const commands::CandidateWindow& candidate_window) {
  if (!candidate_window.has_footer() ||
      !candidate_window.footer().index_visible()) {
    return "";
  }

  const int focused_index = candidate_window.focused_index();
  const int total_items = candidate_window.size();

  std::stringstream footer_string;
  footer_string << focused_index + 1 << "/" << total_items
                << " ";  // for padding.

  return footer_string.str();
}

bool ShouldRenderFooterText(const std::string& text) {
  return text != "Tabキーで選択";
}

// Returns the smallest index of the given candidate list which satisfies
// |candidates.focused_index| == |candidates.candidate(i).index()|.
// This function returns the size of the given candidate list when there
// aren't any candidates satisfying the above condition.
int GetFocusedArrayIndex(const commands::CandidateWindow& candidate_window) {
  const int invalid_index = candidate_window.candidate_size();

  if (!candidate_window.has_focused_index()) {
    return invalid_index;
  }

  const int focused_index = candidate_window.focused_index();

  return GetCandidateArrayIndexByCandidateIndex(candidate_window,
                                                focused_index);
}

// Retrieves the display string from the specified candidate for the specified
// column and returns it.
std::wstring GetDisplayStringByColumn(
    const commands::CandidateWindow::Candidate& candidate,
    COLUMN_TYPE column_type) {
  std::wstring display_string;

  switch (column_type) {
    case COLUMN_SHORTCUT:
      // A durable user pin uses the existing shortcut/auxiliary column.
      // No extra column or row height is introduced. Candidate selection
      // shortcut bindings themselves are unchanged.
      if (candidate.pinned()) return L"固";
      if (candidate.has_annotation()) {
        const commands::Annotation& annotation = candidate.annotation();
        if (annotation.has_shortcut()) {
          display_string = mozc::win32::Utf8ToWide(annotation.shortcut());
        }
      }
      break;
    case COLUMN_CANDIDATE:
      if (candidate.has_value()) {
        display_string = mozc::win32::Utf8ToWide(candidate.value());
      }
      if (candidate.has_annotation()) {
        const commands::Annotation& annotation = candidate.annotation();
        if (annotation.has_prefix()) {
          const std::wstring annotation_prefix =
              mozc::win32::Utf8ToWide(annotation.prefix());
          display_string = annotation_prefix + display_string;
        }
        if (annotation.has_suffix()) {
          const std::wstring annotation_suffix =
              mozc::win32::Utf8ToWide(annotation.suffix());
          display_string += annotation_suffix;
        }
      }
      break;
    case COLUMN_DESCRIPTION:
      if (candidate.has_annotation()) {
        const commands::Annotation& annotation = candidate.annotation();
        if (annotation.has_description()) {
          display_string = mozc::win32::Utf8ToWide(annotation.description());
        }
      }
      break;
    default:
      LOG(ERROR) << "Unknown column type: " << column_type;
      break;
  }

  return display_string;
}

// Loads a DIB from a Win32 resource in the specified module and returns its
// handle.  This function will fail if you try to load a top-down bitmap in
// Windows XP.
// Returns nullptr if failed to load the image.
// Caller must delete the object if this function returns non-null value.
HBITMAP LoadBitmapFromResource(HMODULE module, int resource_id) {
  // We can use LR_CREATEDIBSECTION to load a 32-bpp bitmap.
  // You cannot load a a top-down DIB with LoadImage in Windows XP.
  // http://b/2076264
  return reinterpret_cast<HBITMAP>(
      ::LoadImage(module, MAKEINTRESOURCE(resource_id), IMAGE_BITMAP, 0, 0,
                  LR_CREATEDIBSECTION));
}

void FillSolidRect(HDC dc, const RECT* rect, COLORREF color) {
  COLORREF old_color = ::SetBkColor(dc, color);
  if (old_color != CLR_INVALID) {
    ::ExtTextOut(dc, 0, 0, ETO_OPAQUE, rect, nullptr, 0, nullptr);
    ::SetBkColor(dc, old_color);
  }
}

}  // namespace

// ------------------------------------------------------------------------
// CandidateWindow
// ------------------------------------------------------------------------

// An IME cannot take foreground focus from the application receiving text.
// TrackPopupMenuEx on a NOACTIVATE candidate surface can leave a detached,
// unresponsive menu. This popup is a nonactivating owned window with an
// ordinary message loop; its owner verifies the selected candidate again.
class PinPopupWindow final
    : public ATL::CWindowImpl<
          PinPopupWindow, ATL::CWindow,
          ATL::CWinTraits<WS_POPUP,
                          WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST>> {
 public:
  DECLARE_WND_CLASS_EX(L"MozkeyPinPopupWindow", CS_DBLCLKS, COLOR_MENU)

  BEGIN_MSG_MAP(PinPopupWindow)
  MESSAGE_HANDLER(WM_MOUSEACTIVATE, OnMouseActivate)
  MESSAGE_HANDLER(WM_MOUSEMOVE, OnMouseMove)
  MESSAGE_HANDLER(WM_MOUSELEAVE, OnMouseLeave)
  MESSAGE_HANDLER(WM_ERASEBKGND, OnEraseBackground)
  MESSAGE_HANDLER(WM_LBUTTONUP, OnLButtonUp)
  MESSAGE_HANDLER(WM_PAINT, OnPaint)
  MESSAGE_HANDLER(WM_TIMER, OnTimer)
  END_MSG_MAP()

  ~PinPopupWindow() {
    if (m_hWnd != nullptr && ::IsWindow(m_hWnd)) {
      DestroyWindow();
    }
  }

  bool Open(HWND owner, const POINT& at, std::wstring label) {
    owner_ = owner;
    label_ = std::move(label);
    if (owner == nullptr || !::IsWindow(owner)) return false;

    dpi_ = ::GetDpiForWindow(owner);
    if (dpi_ == 0) dpi_ = 96;
    const auto dip = [this](int v) { return ::MulDiv(v, dpi_, 96); };
    int width = dip(158);
    const int height = dip(38);

    if (HDC dc = ::GetDC(nullptr)) {
      HFONT font = ::CreateFontW(-dip(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE,
                                FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
      HGDIOBJ old_font = ::SelectObject(
          dc, font != nullptr ? static_cast<HGDIOBJ>(font)
                              : ::GetStockObject(DEFAULT_GUI_FONT));
      SIZE text_size = {};
      if (::GetTextExtentPoint32W(dc, label_.c_str(),
                                  static_cast<int>(label_.size()),
                                  &text_size)) {
        width = std::max(width, static_cast<int>(text_size.cx) + dip(64));
      }
      ::SelectObject(dc, old_font);
      if (font != nullptr) ::DeleteObject(font);
      ::ReleaseDC(nullptr, dc);
    }

    int left = at.x;
    int top = at.y;
    MONITORINFO monitor = {.cbSize = sizeof(MONITORINFO)};
    if (::GetMonitorInfoW(::MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST),
                          &monitor)) {
      const RECT& area = monitor.rcWork;
      left = std::clamp(left, static_cast<int>(area.left),
                        std::max(static_cast<int>(area.left),
                                 static_cast<int>(area.right) - width));
      top = std::clamp(top, static_cast<int>(area.top),
                       std::max(static_cast<int>(area.top),
                                static_cast<int>(area.bottom) - height));
    }
    RECT rect = {left, top, left + width, top + height};
    if (Create(owner, rect, nullptr, WS_POPUP,
               WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST) == nullptr) {
      return false;
    }
    HRGN rounded = ::CreateRoundRectRgn(0, 0, width + 1, height + 1,
                                       dip(12), dip(12));
    if (rounded != nullptr && !::SetWindowRgn(m_hWnd, rounded, FALSE)) {
      ::DeleteObject(rounded);
    }
    ::SetTimer(m_hWnd, 1, 60, nullptr);
    ::ShowWindow(m_hWnd, SW_SHOWNOACTIVATE);
    ::UpdateWindow(m_hWnd);
    return true;
  }

 private:
  int Dip(int v) const { return ::MulDiv(v, dpi_, 96); }

  LRESULT OnMouseActivate(UINT, WPARAM, LPARAM, BOOL&) {
    return MA_NOACTIVATE;
  }

  LRESULT OnMouseMove(UINT, WPARAM, LPARAM, BOOL&) {
    if (!hovered_) {
      hovered_ = true;
      ::InvalidateRect(m_hWnd, nullptr, FALSE);
    }
    TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE, m_hWnd, 0};
    ::TrackMouseEvent(&track);
    return 0;
  }

  LRESULT OnMouseLeave(UINT, WPARAM, LPARAM, BOOL&) {
    hovered_ = false;
    ::InvalidateRect(m_hWnd, nullptr, FALSE);
    return 0;
  }

  LRESULT OnEraseBackground(UINT, WPARAM, LPARAM, BOOL&) { return 1; }

  LRESULT OnLButtonUp(UINT, WPARAM, LPARAM lp, BOOL&) {
    const POINT point = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    RECT rect = {};
    if (::GetClientRect(m_hWnd, &rect) && ::PtInRect(&rect, point)) {
      ::PostMessageW(owner_, kPinPopupSelectedMessage, 0,
                     reinterpret_cast<LPARAM>(m_hWnd));
    }
    return 0;
  }

  LRESULT OnPaint(UINT, WPARAM, LPARAM, BOOL&) {
    PAINTSTRUCT paint = {};
    const HDC dc = ::BeginPaint(m_hWnd, &paint);
    if (dc == nullptr) return 0;
    RECT rect = {};
    ::GetClientRect(m_hWnd, &rect);
    const COLORREF base = ::GetSysColor(COLOR_WINDOW);
    const COLORREF selection = ::GetSysColor(COLOR_HIGHLIGHT);
    // A 9% tint is legible without looking like a selected candidate row.
    const auto mix = [](BYTE a, BYTE b) -> BYTE {
      return static_cast<BYTE>((91 * static_cast<int>(a) +
                                9 * static_cast<int>(b)) / 100);
    };
    const COLORREF fill = hovered_
        ? RGB(mix(GetRValue(base), GetRValue(selection)),
              mix(GetGValue(base), GetGValue(selection)),
              mix(GetBValue(base), GetBValue(selection)))
        : base;
    HBRUSH background = ::CreateSolidBrush(fill);
    HPEN border = ::CreatePen(PS_SOLID, 1, ::GetSysColor(COLOR_3DSHADOW));
    HGDIOBJ old_brush = ::SelectObject(dc, background);
    HGDIOBJ old_pen = ::SelectObject(dc, border);
    ::RoundRect(dc, 0, 0, rect.right, rect.bottom, Dip(12), Dip(12));
    ::SelectObject(dc, old_brush);
    ::SelectObject(dc, old_pen);
    ::DeleteObject(background);
    ::DeleteObject(border);

    const COLORREF text_color = ::GetSysColor(COLOR_WINDOWTEXT);
    HPEN icon_pen = ::CreatePen(PS_SOLID, std::max(1, Dip(1)), text_color);
    HGDIOBJ previous_pen = ::SelectObject(dc, icon_pen);
    const int x = Dip(20);
    const int y = (rect.bottom - rect.top) / 2;
    // Draw a compact, monochrome pushpin icon; never depend on emoji fonts.
    ::MoveToEx(dc, x - Dip(5), y - Dip(7), nullptr);
    ::LineTo(dc, x + Dip(5), y - Dip(7));
    ::MoveToEx(dc, x - Dip(3), y - Dip(7), nullptr);
    ::LineTo(dc, x - Dip(3), y - Dip(1));
    ::LineTo(dc, x + Dip(3), y - Dip(1));
    ::LineTo(dc, x + Dip(3), y - Dip(7));
    ::MoveToEx(dc, x - Dip(6), y + Dip(1), nullptr);
    ::LineTo(dc, x + Dip(6), y + Dip(1));
    ::MoveToEx(dc, x, y + Dip(1), nullptr);
    ::LineTo(dc, x, y + Dip(9));
    ::SelectObject(dc, previous_pen);
    ::DeleteObject(icon_pen);

    HFONT font = ::CreateFontW(-Dip(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE,
                              FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HGDIOBJ old_font = ::SelectObject(
        dc, font != nullptr ? static_cast<HGDIOBJ>(font)
                            : ::GetStockObject(DEFAULT_GUI_FONT));
    ::SetBkMode(dc, TRANSPARENT);
    ::SetTextColor(dc, text_color);
    RECT label_rect = {Dip(40), 0, rect.right - Dip(12), rect.bottom};
    ::DrawTextW(dc, label_.c_str(), static_cast<int>(label_.size()),
                &label_rect, DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                                 DT_END_ELLIPSIS | DT_NOPREFIX);
    ::SelectObject(dc, old_font);
    if (font != nullptr) ::DeleteObject(font);
    ::EndPaint(m_hWnd, &paint);
    return 0;
  }

  LRESULT OnTimer(UINT, WPARAM, LPARAM, BOOL&) {
    if (::GetAsyncKeyState(VK_ESCAPE) & 0x8000) {
      ::PostMessageW(owner_, kPinPopupDismissMessage, 0,
                     reinterpret_cast<LPARAM>(m_hWnd));
      return 0;
    }
    if (::GetAsyncKeyState(VK_LBUTTON) & 0x8000) {
      RECT bounds = {};
      POINT cursor = {};
      if (::GetWindowRect(m_hWnd, &bounds) && ::GetCursorPos(&cursor) &&
          !::PtInRect(&bounds, cursor)) {
        ::PostMessageW(owner_, kPinPopupDismissMessage, 0,
                       reinterpret_cast<LPARAM>(m_hWnd));
      }
    }
    return 0;
  }

  HWND owner_ = nullptr;
  std::wstring label_;
  UINT dpi_ = 96;
  bool hovered_ = false;
};

CandidateWindow::CandidateWindow()
    : candidate_window_(std::make_unique<commands::CandidateWindow>()),
      footer_logo_display_size_(0, 0),
      send_command_interface_(nullptr),
      table_layout_(std::make_unique<TableLayout>()),
      vertical_layout_(std::make_unique<VerticalCandidateLayout>()),
      layout_mode_(LayoutMode::kHorizontal),
      cached_bitmap_size_(0, 0),
      cached_bitmap_valid_(false),
      dpi_(::GetDpiForSystem()),
      text_renderer_(TextRenderer::Create(dpi_)),
      indicator_width_(0),
      metrics_changed_(false),
      mouse_moving_(true),
      post_quit_message_on_destroy_(true) {
  UpdateDpiDependentResources();
}

CandidateWindow::~CandidateWindow() = default;

void CandidateWindow::UpdateDpiDependentResources() {
  const double scale_factor = GetDPIScalingFactor(dpi_);
  double image_scale_factor = 1.0;
  if (scale_factor < 1.125) {
    footer_logo_.reset(LoadBitmapFromResource(::GetModuleHandle(nullptr),
                                              IDB_FOOTER_LOGO_COLOR_100));
    image_scale_factor = 1.0;
  } else if (scale_factor < 1.375) {
    footer_logo_.reset(LoadBitmapFromResource(::GetModuleHandle(nullptr),
                                              IDB_FOOTER_LOGO_COLOR_125));
    image_scale_factor = 1.25;
  } else if (scale_factor < 1.75) {
    footer_logo_.reset(LoadBitmapFromResource(::GetModuleHandle(nullptr),
                                              IDB_FOOTER_LOGO_COLOR_150));
    image_scale_factor = 1.5;
  } else {
    footer_logo_.reset(LoadBitmapFromResource(::GetModuleHandle(nullptr),
                                              IDB_FOOTER_LOGO_COLOR_200));
    image_scale_factor = 2.0;
  }

  footer_logo_display_size_ = Size(0, 0);
  if (footer_logo_.is_valid()) {
    BITMAP bm = {};
    if (::GetObject(footer_logo_.get(), sizeof(bm), &bm)) {
      footer_logo_display_size_ =
          Size(bm.bmWidth * (scale_factor / image_scale_factor),
               bm.bmHeight * (scale_factor / image_scale_factor));
    }
  }

  indicator_width_ = kIndicatorWidthInDefaultDPI * scale_factor;
}

LRESULT CandidateWindow::OnCreate(LPCREATESTRUCT create_struct) {
  EnableOrDisableWindowForWorkaround();
  return 0;
}

void CandidateWindow::UpdateDpi(uint32_t dpi) {
  if (dpi == dpi_) {
    return;
  }
  ClearBitmapCache();
  dpi_ = dpi;
  UpdateDpiDependentResources();
  text_renderer_->OnDpiChanged(dpi_);
}

void CandidateWindow::EnableOrDisableWindowForWorkaround() {
  // Disable the window if SPI_GETACTIVEWINDOWTRACKING is enabled.
  // See b/2317702 for details.
  // TODO(yukawa): Support mouse operations before we add a GUI feature which
  //   requires UI interaction by mouse and/or touch. (b/2954874)
  BOOL is_tracking_enabled = FALSE;
  if (::SystemParametersInfo(SPI_GETACTIVEWINDOWTRACKING, 0,
                             &is_tracking_enabled, 0)) {
    EnableWindow(!is_tracking_enabled);
  }
}

void CandidateWindow::OnDestroy() {
  DismissPinPopup();
  ClearBitmapCache();
  shadow_window_.Destroy();
  // Standalone mozc_renderer.exe uses window destruction to terminate its
  // message loop. Embedded/in-process rendering manages shutdown explicitly,
  // so destroying an individual renderer window must not post WM_QUIT.
  if (post_quit_message_on_destroy_) {
    ::PostQuitMessage(0);
  }
}

BOOL CandidateWindow::OnEraseBkgnd(HDC dc) {
  // We do not have to erase background
  // because all pixels in client area will be drawn in the DoPaint method.
  return TRUE;
}

void CandidateWindow::OnGetMinMaxInfo(MINMAXINFO* min_max_info) {
  // Do not restrict the window size in case the candidate window must be
  // very small size.
  min_max_info->ptMinTrackSize.x = 1;
  min_max_info->ptMinTrackSize.y = 1;
  SetMsgHandled(TRUE);
}

bool CandidateWindow::IsVerticalLayout() const {
  return layout_mode_ == LayoutMode::kVertical;
}

bool CandidateWindow::IsLayoutReady() const {
  if (IsVerticalLayout()) {
    return vertical_layout_->candidate_count() ==
           static_cast<size_t>(candidate_window_->candidate_size());
  }
  return table_layout_->IsLayoutFrozen();
}

Rect CandidateWindow::GetCandidateRect(size_t index) const {
  if (IsVerticalLayout()) {
    return vertical_layout_->GetCandidateRect(index);
  }
  return table_layout_->GetRowRect(index);
}

Rect CandidateWindow::GetFooterRect() const {
  if (IsVerticalLayout()) {
    return vertical_layout_->GetFooterRect();
  }
  return table_layout_->GetFooterRect();
}

Size CandidateWindow::MeasureVerticalFooterSize() const {
  Size footer_size(0, 0);
  if (!candidate_window_->has_footer()) {
    return footer_size;
  }

  if (candidate_window_->footer().has_label() &&
      ShouldRenderFooterText(candidate_window_->footer().label())) {
    const std::wstring footer_label =
        mozc::win32::Utf8ToWide(candidate_window_->footer().label());
    const Size label_size = text_renderer_->MeasureString(
        TextRenderer::FONTSET_FOOTER_LABEL, L" " + footer_label + L" ");
    footer_size.width += label_size.width;
    footer_size.height = std::max(footer_size.height, label_size.height);
  } else if (candidate_window_->footer().has_sub_label() &&
             ShouldRenderFooterText(candidate_window_->footer().sub_label())) {
    const std::wstring footer_sub_label =
        mozc::win32::Utf8ToWide(candidate_window_->footer().sub_label());
    const Size label_size = text_renderer_->MeasureString(
        TextRenderer::FONTSET_FOOTER_SUBLABEL,
        L" " + footer_sub_label + L" ");
    footer_size.width += label_size.width;
    footer_size.height = std::max(footer_size.height, label_size.height);
  }

  if (candidate_window_->footer().index_visible()) {
    const std::wstring index_guide_string =
        mozc::win32::Utf8ToWide(GetIndexGuideString(*candidate_window_));
    const Size index_size = text_renderer_->MeasureString(
        TextRenderer::FONTSET_FOOTER_INDEX, index_guide_string);
    footer_size.width += index_size.width;
    footer_size.height = std::max(footer_size.height, index_size.height);
  }

  if (footer_logo_.is_valid()) {
    if (candidate_window_->footer().logo_visible()) {
      footer_size.width += footer_logo_display_size_.width;
      footer_size.height =
          std::max(footer_size.height, footer_logo_display_size_.height);
    } else if (footer_size.height > 0) {
      footer_size.height =
          std::max(footer_size.height, footer_logo_display_size_.height);
    }
  }

  if (footer_size.height > 0) {
    footer_size.height += kFooterSeparatorHeight;
  }
  return footer_size;
}

bool CandidateWindow::TryUpdateVerticalLayout(int scrollbar_height) {
  if (!text_renderer_->SupportsVerticalText(TextRenderer::FONTSET_CANDIDATE)) {
    return false;
  }

  std::vector<VerticalCandidateLayout::CandidateMetrics> metrics;
  metrics.reserve(candidate_window_->candidate_size());

  for (size_t i = 0; i < candidate_window_->candidate_size(); ++i) {
    const commands::CandidateWindow::Candidate& candidate =
        candidate_window_->candidate(i);
    const std::wstring shortcut =
        GetDisplayStringByColumn(candidate, COLUMN_SHORTCUT);
    const std::wstring value =
        GetDisplayStringByColumn(candidate, COLUMN_CANDIDATE);
    const std::wstring description =
        GetDisplayStringByColumn(candidate, COLUMN_DESCRIPTION);

    if (!description.empty() &&
        !text_renderer_->SupportsVerticalText(
            TextRenderer::FONTSET_DESCRIPTION)) {
      return false;
    }

    VerticalCandidateLayout::CandidateMetrics item;
    if (!shortcut.empty()) {
      item.shortcut_size =
          text_renderer_->MeasureString(TextRenderer::FONTSET_SHORTCUT,
                                        shortcut);
    }
    if (!value.empty()) {
      item.value_size = text_renderer_->MeasureStringVertical(
          TextRenderer::FONTSET_CANDIDATE, value);
    }
    if (!description.empty()) {
      item.description_size = text_renderer_->MeasureStringVertical(
          TextRenderer::FONTSET_DESCRIPTION, description);
    }
    item.has_information_marker = candidate.has_information_id();
    metrics.push_back(item);
  }

  const double dpi_scale = GetDPIScalingFactor(dpi_);
  const auto scale_metric = [dpi_scale](int value) {
    return std::max(
        0, static_cast<int>(std::lround(value * dpi_scale)));
  };

  const bool is_passive_suggestion =
      candidate_window_->category() == commands::SUGGESTION;

  VerticalCandidateLayout::Parameters parameters;
  parameters.window_border = kWindowBorder;
  parameters.cross_axis_edge_padding =
      scale_metric(kVerticalCrossAxisEdgePadding);
  parameters.candidate_gap = scale_metric(kVerticalCandidateGap);
  parameters.card_horizontal_padding =
      scale_metric(kVerticalCardHorizontalPadding);
  parameters.card_vertical_padding =
      scale_metric(is_passive_suggestion
                       ? kVerticalSuggestionCardVerticalPadding
                       : kVerticalCardVerticalPadding);
  parameters.shortcut_body_gap =
      scale_metric(is_passive_suggestion
                       ? kVerticalSuggestionShortcutBodyGap
                       : kVerticalShortcutBodyGap);
  parameters.value_description_gap =
      scale_metric(is_passive_suggestion
                       ? kVerticalSuggestionValueDescriptionGap
                       : kVerticalValueDescriptionGap);
  parameters.information_marker_tail_reserve =
      scale_metric(kVerticalInformationMarkerTailReserve);
  parameters.footer_size = MeasureVerticalFooterSize();
  parameters.scrollbar_height = scrollbar_height;

  vertical_layout_->Initialize(metrics, parameters);
  layout_mode_ = LayoutMode::kVertical;
  return true;
}

std::optional<int32_t> CandidateWindow::GetCandidateIdAtPoint(
    const CPoint& point) const {
  (void)GetFocusedArrayIndex(*candidate_window_);

  for (size_t i = 0; i < candidate_window_->candidate_size(); ++i) {
    const commands::CandidateWindow::Candidate& candidate =
        candidate_window_->candidate(i);
    const CRect rect = ToCRect(GetCandidateRect(i));
    if (rect.PtInRect(point)) {
      return candidate.id();
    }
  }
  return std::nullopt;
}

std::optional<CandidateWindow::PressedSuggestionCandidateIdentity>
CandidateWindow::GetPassiveSuggestionCandidateIdentityAtPoint(
    const CPoint& point) const {
  if (candidate_window_->category() != commands::SUGGESTION ||
      candidate_window_->has_focused_index()) {
    return std::nullopt;
  }

  for (size_t i = 0; i < candidate_window_->candidate_size(); ++i) {
    const auto& candidate = candidate_window_->candidate(i);
    if (!candidate.has_id()) {
      continue;
    }
    const CRect rect = ToCRect(GetCandidateRect(i));
    if (rect.PtInRect(point)) {
      return PressedSuggestionCandidateIdentity{
          .id = candidate.id(),
          .value = candidate.value(),
      };
    }
  }
  return std::nullopt;
}

bool CandidateWindow::ContainsPassiveSuggestionCandidateIdentity(
    const commands::CandidateWindow& candidate_window,
    const PressedSuggestionCandidateIdentity& identity) {
  if (candidate_window.category() != commands::SUGGESTION ||
      candidate_window.has_focused_index()) {
    return false;
  }
  for (const auto& candidate : candidate_window.candidate()) {
    if (candidate.has_id() &&
        candidate.id() == identity.id &&
        candidate.value() == identity.value) {
      return true;
    }
  }
  return false;
}

void CandidateWindow::SendCandidateCommand(
    commands::SessionCommand::CommandType type, int32_t candidate_id) {
  if (send_command_interface_ == nullptr) {
    LOG(ERROR) << "send_command_interface_ is nullptr";
    return;
  }

  commands::SessionCommand command;
  command.set_type(type);
  command.set_id(candidate_id);
  commands::Output output;
  send_command_interface_->SendCommand(command, &output);
}

void CandidateWindow::HandleMouseEvent(UINT nFlags, const CPoint& point,
                                       bool close_candidatewindow) {
  const std::optional<int32_t> candidate_id = GetCandidateIdAtPoint(point);
  if (!candidate_id.has_value()) {
    return;
  }

  SendCandidateCommand(
      close_candidatewindow ? commands::SessionCommand::SELECT_CANDIDATE
                            : commands::SessionCommand::HIGHLIGHT_CANDIDATE,
      *candidate_id);
}

void CandidateWindow::OnLButtonDown(UINT nFlags, CPoint point) {
  DismissPinPopup();
  // Suggestion is a sub-mode of COMPOSITION with no focused candidate.
  // HIGHLIGHT_CANDIDATE calls Session::SelectCandidateInternal(), which
  // switches the session to CONVERSION.  With the in-process renderer that
  // round-trip can complete before WM_LBUTTONUP and replace candidate_window_,
  // causing mouse-up to hit-test an unrelated conversion candidate.
  //
  // Do not mutate the session on suggestion mouse-down. Latch both ID and
  // value so an asynchronous renderer update cannot reuse the integer ID for
  // a different logical suggestion before mouse-up.
  if (candidate_window_->category() == commands::SUGGESTION &&
      !candidate_window_->has_focused_index()) {
    suggestion_mouse_gesture_active_ = true;
    pressed_suggestion_candidate_ =
        GetPassiveSuggestionCandidateIdentityAtPoint(point);
    return;
  }

  suggestion_mouse_gesture_active_ = false;
  pressed_suggestion_candidate_.reset();
  HandleMouseEvent(nFlags, point, false);
}

void CandidateWindow::OnLButtonUp(UINT nFlags, CPoint point) {
  if (suggestion_mouse_gesture_active_) {
    suggestion_mouse_gesture_active_ = false;
    const std::optional<PressedSuggestionCandidateIdentity> candidate =
        pressed_suggestion_candidate_;
    pressed_suggestion_candidate_.reset();

    if (candidate.has_value()) {
      SendCandidateCommand(commands::SessionCommand::SUBMIT_CANDIDATE,
                           candidate->id);
    }
    return;
  }

  HandleMouseEvent(nFlags, point, true);
}

void CandidateWindow::DismissPinPopup() {
  pin_popup_window_.reset();
  pin_menu_selection_.reset();
}

void CandidateWindow::OnPinPopupDismissed(HWND popup) {
  if (pin_popup_window_ != nullptr &&
      popup == pin_popup_window_->m_hWnd) {
    DismissPinPopup();
  }
}

void CandidateWindow::OnPinPopupSelected(HWND popup) {
  if (pin_popup_window_ == nullptr ||
      popup != pin_popup_window_->m_hWnd ||
      !pin_menu_selection_.has_value()) {
    return;
  }
  const PinMenuSelection selection = *pin_menu_selection_;
  DismissPinPopup();

  // Reject delayed clicks after renderer updates or candidate-ID reuse.
  if (send_command_interface_ == nullptr ||
      candidate_window_->category() != commands::CONVERSION ||
      candidate_window_->pin_reading() != selection.reading) {
    return;
  }
  bool visible = false;
  for (const auto& candidate : candidate_window_->candidate()) {
    if (candidate.has_id() && candidate.id() == selection.id &&
        candidate.value() == selection.value &&
        candidate.pinned() == selection.pinned &&
        (selection.pinned || candidate.pin_eligible())) {
      visible = true;
      break;
    }
  }
  if (!visible) return;

  commands::SessionCommand command;
  command.set_type(selection.pinned
                       ? commands::SessionCommand::UNPIN_CANDIDATE
                       : commands::SessionCommand::PIN_CANDIDATE);
  command.set_id(selection.id);
  command.set_text(selection.value);
  command.set_pin_reading(selection.reading);
  commands::Output output;
  const bool success = send_command_interface_->SendCommand(command, &output);
  // This bridge queues a Windows message; the Output is not a synchronous
  // acknowledgement from Session. Only transport rejection is known here.
  if (!success) {
    LOG(WARNING) << "[mozkey-pin] renderer callback rejected the command";
  }
}

void CandidateWindow::OnRButtonUp(CPoint point) {
  // Close an older popup before accepting another click.
  DismissPinPopup();
  if (send_command_interface_ == nullptr ||
      candidate_window_->category() != commands::CONVERSION ||
      candidate_window_->pin_reading().empty()) {
    return;
  }

  for (size_t i = 0; i < candidate_window_->candidate_size(); ++i) {
    const auto& candidate = candidate_window_->candidate(i);
    if (!candidate.has_id() || candidate.value().empty() ||
        (!candidate.pinned() && !candidate.pin_eligible()) ||
        !ToCRect(GetCandidateRect(i)).PtInRect(point)) {
      continue;
    }

    const PinMenuSelection selection = {
        .id = candidate.id(),
        .reading = candidate_window_->pin_reading(),
        .value = candidate.value(),
        .pinned = candidate.pinned(),
    };
    CPoint screen_point = point;
    ClientToScreen(&screen_point);
    auto menu = std::make_unique<PinPopupWindow>();
    const POINT screen = {screen_point.x, screen_point.y};
    if (!menu->Open(m_hWnd, screen, selection.pinned
                                       ? L"固定を解除"
                                       : L"先頭に固定")) {
      return;
    }
    pin_menu_selection_ = selection;
    pin_popup_window_ = std::move(menu);
    return;
  }
}

void CandidateWindow::OnMouseMove(UINT nFlags, CPoint point) {
  // Window manager sometimes generates WM_MOUSEMOVE message when the contents
  // under the mouse cursor has been changed (e.g. the window is moved) so that
  // the mouse handler can change its cursor image based on the contents to
  // which the cursor is newly pointing.  In order to filter these pseudo
  // WM_MOUSEMOVE out, |mouse_moving_| is checked here.
  // See http://blogs.msdn.com/b/oldnewthing/archive/2003/10/01/55108.aspx for
  // details about such an artificial WM_MOUSEMOVE.  See also b/3104996.
  if (!mouse_moving_) {
    return;
  }
  if ((nFlags & MK_LBUTTON) != MK_LBUTTON) {
    return;
  }

  // Keep suggestion clicks side-effect free until mouse-up. Update the full
  // logical identity as drag-and-release moves across the current list.
  if (suggestion_mouse_gesture_active_) {
    pressed_suggestion_candidate_ =
        GetPassiveSuggestionCandidateIdentityAtPoint(point);
    return;
  }

  HandleMouseEvent(nFlags, point, false);
}

void CandidateWindow::OnPaint(HDC dc) {
  if (dc != nullptr) {
    DoPaint(dc, true);
    return;
  }

  // UpdateLayeredWindow owns the on-screen candidate surface. WM_PAINT only
  // validates the invalid region and re-presents the cache when necessary.
  wil::unique_hdc_paint paint_dc = wil::BeginPaint(this->m_hWnd);
  if (!cached_bitmap_valid_ && !RenderToBitmapCache()) {
    return;
  }
  PresentCachedBitmapImmediately();
}

void CandidateWindow::OnPrintClient(HDC dc, UINT /*uFlags*/) {
  if (dc != nullptr) {
    DoPaint(dc, true);
  }
}

bool CandidateWindow::RenderToBitmapCache() {
  ClearBitmapCache();

  if (!IsLayoutReady()) {
    return false;
  }

  const Size layout_size = GetLayoutSize();
  if (layout_size.width <= 0 || layout_size.height <= 0) {
    return false;
  }

  HDC screen_dc = ::GetDC(nullptr);
  if (screen_dc == nullptr) {
    return false;
  }

  wil::unique_hdc memdc(::CreateCompatibleDC(screen_dc));

  uint32_t* pixels = nullptr;
  wil::unique_hbitmap bitmap(CreateRendererLayeredWindowBitmap(
      screen_dc, layout_size.width, layout_size.height, &pixels));
  ::ReleaseDC(nullptr, screen_dc);

  if (!memdc.is_valid() || !bitmap.is_valid() || pixels == nullptr) {
    return false;
  }

  std::fill_n(pixels, static_cast<size_t>(layout_size.width) *
                          static_cast<size_t>(layout_size.height),
              0u);

  wil::unique_select_object old_bitmap =
      wil::SelectObject(memdc.get(), bitmap.get());
  DoPaint(memdc.get(), false);

  // GDI may batch writes to a DIB section. Flush before touching the backing
  // memory directly so the alpha/border pass observes the completed frame.
  ::GdiFlush();

  const RendererStyleHandler::RendererStyleType style_type =
      GetRendererStyleType(*candidate_window_);
  const RendererStyle style = GetCurrentRendererStyle(style_type);
  const int corner_radius = GetRendererWindowCornerRadiusInPixels(
      RendererStyleHandler::GetCandidateWindowCornerRadius(style_type), dpi_,
      layout_size.width, layout_size.height);
  ApplyRoundedRectAlphaAndBorder(pixels, layout_size.width, layout_size.height,
                                 corner_radius, kWindowBorder,
                                 GetFrameColor(style));

  cached_bitmap_ = std::move(bitmap);
  cached_bitmap_size_ = layout_size;
  cached_bitmap_valid_ = true;
  return true;
}

void CandidateWindow::ClearBitmapCache() {
  cached_bitmap_.reset();
  cached_bitmap_size_ = Size(0, 0);
  cached_bitmap_valid_ = false;
}

void CandidateWindow::PresentCachedBitmapImmediately() {
  if (m_hWnd == nullptr || !::IsWindow(m_hWnd) || !cached_bitmap_valid_ ||
      !cached_bitmap_.is_valid() || cached_bitmap_size_.width <= 0 ||
      cached_bitmap_size_.height <= 0) {
    return;
  }

  const RendererStyleHandler::RendererStyleType style_type =
      GetRendererStyleType(*candidate_window_);
  const RendererStyleHandler::CandidateWindowEffectStyle effect_style =
      RendererStyleHandler::GetCandidateWindowEffectStyle(style_type);
  PresentRendererLayeredWindowBitmap(
      m_hWnd, cached_bitmap_.get(), cached_bitmap_size_.width,
      cached_bitmap_size_.height,
      RendererWindowOpacityToAlpha(effect_style.opacity_percent));
}

void CandidateWindow::DoPaint(HDC dc, bool draw_frame) {
  switch (candidate_window_->category()) {
    case commands::CONVERSION:
    case commands::PREDICTION:
    case commands::TRANSLITERATION:
    case commands::SUGGESTION:
    case commands::USAGE:
      break;
    default:
      LOG(INFO) << "Unknown candidates category: "
                << candidate_window_->category();
      return;
  }

  if (!IsLayoutReady()) {
    LOG(WARNING) << "Candidate layout is not ready.";
    return;
  }

  ::SetBkMode(dc, TRANSPARENT);

  DrawBackground(dc);
  DrawShortcutBackground(dc);
  DrawSelectedRect(dc);
  DrawCells(dc);
  DrawInformationIcon(dc);
  DrawScrollBar(dc);
  DrawFooter(dc);
  if (draw_frame) {
    DrawFrame(dc);
  }
}

void CandidateWindow::OnShowWindow(BOOL shown, UINT /*status*/) {
  if (!shown) {
    DismissPinPopup();
    shadow_window_.Hide();
  }
}

void CandidateWindow::HideWithEffects() {
  DismissPinPopup();
  shadow_window_.Hide();
  if (m_hWnd != nullptr && ::IsWindow(m_hWnd)) {
    ShowWindow(SW_HIDE);
  }
}

void CandidateWindow::OnSettingChange(UINT uFlags, LPCTSTR /*lpszSection*/) {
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
    case SPI_SETACTIVEWINDOWTRACKING:
      EnableOrDisableWindowForWorkaround();
      [[fallthrough]];
    default:
      // We ignore other changes.
      break;
  }
}

void CandidateWindow::UpdateLayout(
    const commands::CandidateWindow& candidates) {
  UpdateLayout(candidates, LayoutMode::kHorizontal);
}

void CandidateWindow::UpdateLayout(
    const commands::CandidateWindow& candidates,
    LayoutMode requested_layout_mode) {
  DismissPinPopup();
  ClearBitmapCache();

  if (suggestion_mouse_gesture_active_ &&
      pressed_suggestion_candidate_.has_value() &&
      !ContainsPassiveSuggestionCandidateIdentity(
          candidates, *pressed_suggestion_candidate_)) {
    pressed_suggestion_candidate_.reset();
  }

  *candidate_window_ = candidates;
  layout_mode_ = LayoutMode::kHorizontal;

  const RendererStyleHandler::RendererStyleType style_type =
      GetRendererStyleType(*candidate_window_);
  const RendererStyle layout_style = GetCurrentScaledRendererStyle(style_type,
                                                                   dpi_);

  // Refresh text renderer so color/font cache follows the latest renderer style.
  text_renderer_->SetRendererStyleType(style_type);
  text_renderer_->OnThemeChanged();

  if (metrics_changed_) {
    metrics_changed_ = false;
  }

  switch (candidate_window_->category()) {
    case commands::CONVERSION:
    case commands::PREDICTION:
    case commands::TRANSLITERATION:
    case commands::SUGGESTION:
    case commands::USAGE:
      break;
    default:
      LOG(INFO) << "Unknown candidates category: "
                << candidate_window_->category();
      return;
  }

  // Both writing directions use the same scaled scrollbar thickness.
  const int scrollbar_thickness =
      candidate_window_->candidate_size() < candidate_window_->size()
          ? std::max(1, layout_style.has_scrollbar_width()
                            ? layout_style.scrollbar_width()
                            : indicator_width_)
          : 0;
  if (requested_layout_mode == LayoutMode::kVertical &&
      TryUpdateVerticalLayout(scrollbar_thickness)) {
    RenderToBitmapCache();
    return;
  }

  table_layout_->Initialize(candidate_window_->candidate_size(),
                            NUMBER_OF_COLUMNS);

  table_layout_->SetWindowBorder(kWindowBorder);

  if (scrollbar_thickness > 0) {
    table_layout_->SetVScrollBar(scrollbar_thickness);
  }

  if (candidate_window_->has_footer()) {
    Size footer_size(0, 0);

    // Reserve space for important footer labels.
    // Keep hiding the simple suggestion hint such as "Tabキーで選択",
    // but preserve operational hints such as "Ctrl+Delで履歴から削除".
    if (candidate_window_->footer().has_label() &&
        ShouldRenderFooterText(candidate_window_->footer().label())) {
      const std::wstring footer_label =
          mozc::win32::Utf8ToWide(candidate_window_->footer().label());
      const Size label_string_size = text_renderer_->MeasureString(
          TextRenderer::FONTSET_FOOTER_LABEL, L" " + footer_label + L" ");
      footer_size.width += label_string_size.width;
      footer_size.height = std::max(footer_size.height, label_string_size.height);
    } else if (candidate_window_->footer().has_sub_label() &&
              ShouldRenderFooterText(candidate_window_->footer().sub_label())) {
      const std::wstring footer_sub_label =
          mozc::win32::Utf8ToWide(candidate_window_->footer().sub_label());
      const Size label_string_size = text_renderer_->MeasureString(
          TextRenderer::FONTSET_FOOTER_SUBLABEL, L" " + footer_sub_label + L" ");
      footer_size.width += label_string_size.width;
      footer_size.height = std::max(footer_size.height, label_string_size.height);
    }

    // Calculate the size to display a index string.
    if (candidate_window_->footer().index_visible()) {
      const std::wstring index_guide_string =
          mozc::win32::Utf8ToWide(GetIndexGuideString(*candidate_window_));
      const Size index_guide_size = text_renderer_->MeasureString(
          TextRenderer::FONTSET_FOOTER_INDEX, index_guide_string);
      footer_size.width += index_guide_size.width;
      footer_size.height =
          std::max(footer_size.height, index_guide_size.height);
    }

    // Calculate the size to display a Footer logo.
    if (footer_logo_.is_valid()) {
      if (candidate_window_->footer().logo_visible()) {
        footer_size.width += footer_logo_display_size_.width;
        footer_size.height =
            std::max(footer_size.height, footer_logo_display_size_.height);
      } else if (footer_size.height > 0) {
        // Ensure the footer height is greater than the Footer logo height
        // even if the Footer logo is absent.  This hack prevents the footer
        // from changing its height too frequently.
        footer_size.height =
            std::max(footer_size.height, footer_logo_display_size_.height);
      }
    }

    // Ensure minimum columns width if candidate list consists of more than
    // one page.
    if (candidate_window_->candidate_size() < candidate_window_->size()) {
      // We use FONTSET_CANDIDATE for calculating the minimum width.
      const std::wstring minimum_width_as_wstring =
          mozc::win32::Utf8ToWide(kMinimumCandidateAndDescriptionWidthAsString);
      const Size minimum_size = text_renderer_->MeasureString(
          TextRenderer::FONTSET_CANDIDATE, minimum_width_as_wstring.c_str());
      table_layout_->EnsureColumnsWidth(COLUMN_CANDIDATE, COLUMN_DESCRIPTION,
                                        minimum_size.width);
    }

    if (footer_size.height > 0) {
      // Add separator height only when footer content actually exists.
      footer_size.height += kFooterSeparatorHeight;
      table_layout_->EnsureFooterSize(footer_size);
    }
  }

  const int row_rect_padding = layout_style.has_row_rect_padding()
                                   ? layout_style.row_rect_padding()
                                   : kRowRectPadding;
  table_layout_->SetRowRectPadding(std::max(0, row_rect_padding));

  // put a padding in COLUMN_GAP1.
  // the width is determined to be equal to the width of " ".
  const Size gap1_size =
      text_renderer_->MeasureString(TextRenderer::FONTSET_CANDIDATE, L" ");
  table_layout_->EnsureCellSize(COLUMN_GAP1, gap1_size);

  bool description_found = false;

  // calculate table size.
  for (size_t i = 0; i < candidate_window_->candidate_size(); ++i) {
    const commands::CandidateWindow::Candidate& candidate =
        candidate_window_->candidate(i);
    const std::wstring shortcut =
        GetDisplayStringByColumn(candidate, COLUMN_SHORTCUT);
    const std::wstring description =
        GetDisplayStringByColumn(candidate, COLUMN_DESCRIPTION);
    const std::wstring candidate_string =
        GetDisplayStringByColumn(candidate, COLUMN_CANDIDATE);

    if (!shortcut.empty()) {
      std::wstring text;
      text.push_back(L' ');  // put a space for padding
      text.append(shortcut);
      text.push_back(L' ');  // put a space for padding
      const Size rendering_size =
          text_renderer_->MeasureString(TextRenderer::FONTSET_SHORTCUT, text);
      table_layout_->EnsureCellSize(COLUMN_SHORTCUT, rendering_size);
    }

    if (!candidate_string.empty()) {
      std::wstring text;
      text.append(candidate_string);

      const Size rendering_size =
          text_renderer_->MeasureString(TextRenderer::FONTSET_CANDIDATE, text);
      table_layout_->EnsureCellSize(COLUMN_CANDIDATE, rendering_size);
    }

    if (!description.empty()) {
      std::wstring text;
      text.append(description);
      text.push_back(L' ');  // put a space for padding
      const Size rendering_size = text_renderer_->MeasureString(
          TextRenderer::FONTSET_DESCRIPTION, text);
      table_layout_->EnsureCellSize(COLUMN_DESCRIPTION, rendering_size);

      description_found = true;
    }
  }

  // Put a padding in COLUMN_GAP2.
  // We use wide padding if there is any description column.
  const wchar_t* gap2_string = (description_found ? L"   " : L" ");
  const Size gap2_size = text_renderer_->MeasureString(
      TextRenderer::FONTSET_CANDIDATE, gap2_string);
  table_layout_->EnsureCellSize(COLUMN_GAP2, gap2_size);

  table_layout_->FreezeLayout();

  RenderToBitmapCache();
}

void CandidateWindow::UpdateEffectWindows() {
  if (m_hWnd == nullptr || !::IsWindow(m_hWnd)) {
    return;
  }
  const RendererStyleHandler::RendererStyleType style_type =
      GetRendererStyleType(*candidate_window_);
  const RendererStyleHandler::CandidateWindowEffectStyle effect_style =
      RendererStyleHandler::GetCandidateWindowEffectStyle(style_type);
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
      RendererStyleHandler::GetCandidateWindowCornerRadius(style_type), dpi_,
      window_rect.right - window_rect.left, window_rect.bottom - window_rect.top);
  shadow_window_.Update(m_hWnd, window_rect, dpi_, corner_radius, shadow_style,
                        shadow_z_order_anchor_);
}

void CandidateWindow::SetSendCommandInterface(
    client::SendCommandInterface* send_command_interface) {
  send_command_interface_ = send_command_interface;
}

Size CandidateWindow::GetLayoutSize() const {
  DCHECK(IsLayoutReady()) << "Candidate layout is not ready.";
  if (IsVerticalLayout()) {
    return vertical_layout_->GetTotalSize();
  }
  return table_layout_->GetTotalSize();
}

Rect CandidateWindow::GetSelectionRectInScreenCord() const {
  const int focused_array_index = GetFocusedArrayIndex(*candidate_window_);

  if (0 <= focused_array_index &&
      focused_array_index < candidate_window_->candidate_size()) {
    (void)candidate_window_->candidate(focused_array_index);

    CRect rect = ToCRect(GetCandidateRect(focused_array_index));
    ClientToScreen(&rect);
    return Rect(rect.left, rect.top, rect.Width(), rect.Height());
  }

  return Rect();
}

Rect CandidateWindow::GetCandidateColumnInClientCord() const {
  DCHECK(IsLayoutReady()) << "Candidate layout is not ready.";
  if (IsVerticalLayout()) {
    const Rect value_rect = vertical_layout_->GetValueRect(0);
    if (!value_rect.IsRectEmpty()) {
      return value_rect;
    }
    return vertical_layout_->GetCandidateRect(0);
  }
  return table_layout_->GetCellRect(0, COLUMN_CANDIDATE);
}

Rect CandidateWindow::GetFirstRowInClientCord() const {
  DCHECK(IsLayoutReady()) << "Candidate layout is not ready.";
  if (IsVerticalLayout()) {
    DCHECK_GT(vertical_layout_->candidate_count(), 0);
    return vertical_layout_->GetCandidateRect(0);
  }
  DCHECK_GT(table_layout_->number_of_rows(), 0)
      << "number of rows should be positive";
  return table_layout_->GetRowRect(0);
}

void CandidateWindow::DrawCells(HDC dc) {
  if (IsVerticalLayout()) {
    for (size_t i = 0; i < candidate_window_->candidate_size(); ++i) {
      const commands::CandidateWindow::Candidate& candidate =
          candidate_window_->candidate(i);

      const std::wstring shortcut =
          GetDisplayStringByColumn(candidate, COLUMN_SHORTCUT);
      if (!shortcut.empty()) {
        text_renderer_->RenderText(
            dc, shortcut, vertical_layout_->GetShortcutRect(i),
            TextRenderer::FONTSET_SHORTCUT);
      }

      const std::wstring value =
          GetDisplayStringByColumn(candidate, COLUMN_CANDIDATE);
      if (!value.empty()) {
        text_renderer_->RenderTextVertical(
            dc, value, vertical_layout_->GetValueRect(i),
            TextRenderer::FONTSET_CANDIDATE);
      }

      const std::wstring description =
          GetDisplayStringByColumn(candidate, COLUMN_DESCRIPTION);
      if (!description.empty()) {
        text_renderer_->RenderTextVertical(
            dc, description, vertical_layout_->GetDescriptionRect(i),
            TextRenderer::FONTSET_DESCRIPTION);
      }
    }
    return;
  }

  COLUMN_TYPE kColumnTypes[] = {COLUMN_SHORTCUT, COLUMN_CANDIDATE,
                                COLUMN_DESCRIPTION};
  TextRenderer::FONT_TYPE kFontTypes[] = {TextRenderer::FONTSET_SHORTCUT,
                                          TextRenderer::FONTSET_CANDIDATE,
                                          TextRenderer::FONTSET_DESCRIPTION};

  DCHECK_EQ(std::size(kColumnTypes), std::size(kFontTypes));
  for (size_t type_index = 0; type_index < std::size(kColumnTypes);
       ++type_index) {
    const COLUMN_TYPE column_type = kColumnTypes[type_index];
    const TextRenderer::FONT_TYPE font_type = kFontTypes[type_index];

    std::vector<TextRenderingInfo> display_list;
    for (size_t i = 0; i < candidate_window_->candidate_size(); ++i) {
      const commands::CandidateWindow::Candidate& candidate =
          candidate_window_->candidate(i);
      const std::wstring display_string =
          GetDisplayStringByColumn(candidate, column_type);
      const Rect text_rect = table_layout_->GetCellRect(i, column_type);
      display_list.push_back(TextRenderingInfo(display_string, text_rect));
    }
    text_renderer_->RenderTextList(dc, display_list, font_type);
  }
}

void CandidateWindow::DrawScrollBar(HDC dc) {
  const bool vertical = IsVerticalLayout();
  const Rect scrollbar_rect =
      vertical ? vertical_layout_->GetHorizontalScrollBarRect()
               : table_layout_->GetVScrollBarRect();
  if (scrollbar_rect.IsRectEmpty() || candidate_window_->candidate_size() == 0) {
    return;
  }

  const int begin_index = candidate_window_->candidate(0).index();
  const int candidates_in_page = candidate_window_->candidate_size();
  const int candidates_total = candidate_window_->size();
  const int end_index =
      candidate_window_->candidate(candidates_in_page - 1).index();
  const Rect indicator_rect =
      vertical ? vertical_layout_->GetHorizontalScrollIndicatorRect(
                     begin_index, end_index, candidates_total)
               : table_layout_->GetVScrollIndicatorRect(
                     begin_index, end_index, candidates_total);
  if (indicator_rect.IsRectEmpty()) {
    return;
  }

  const auto style = GetCurrentRendererStyle(
      GetRendererStyleType(*candidate_window_));
  const CRect background_crect = ToCRect(scrollbar_rect);
  FillSolidRect(dc, &background_crect, GetIndicatorBackgroundColor(style));
  const CRect indicator_crect = ToCRect(indicator_rect);
  FillSolidRect(dc, &indicator_crect, GetIndicatorColor(style));
}

void CandidateWindow::DrawShortcutBackground(HDC dc) {
  if (IsVerticalLayout()) {
    return;
  }

  if (table_layout_->number_of_columns() > 0) {
    Rect shortcut_colmun_rect = table_layout_->GetColumnRect(0);
    if (!shortcut_colmun_rect.IsRectEmpty()) {
      // Due to the mismatch of the implementation of the TableLayout class
      // and the design requiement, we have to *fix* the width and origin
      // of the rectangle.
      // If you remove this *fix*, an empty region appears between the
      // left window border and the colored region of the shortcut column.
      const Rect row_rect = table_layout_->GetRowRect(0);
      const int width = shortcut_colmun_rect.Right() - row_rect.Left();
      shortcut_colmun_rect.origin.x = row_rect.Left();
      shortcut_colmun_rect.size.width = width;
      const auto style = GetCurrentRendererStyle(
        GetRendererStyleType(*candidate_window_));
      const CRect shortcut_colmun_crect = ToCRect(shortcut_colmun_rect);
      FillSolidRect(dc, &shortcut_colmun_crect,
                    GetShortcutBackgroundColor(style));
    }
  }
}

void CandidateWindow::DrawFooter(HDC dc) {
  const Rect footer_rect = GetFooterRect();
  if (!candidate_window_->has_footer() || footer_rect.IsRectEmpty()) {
    return;
  }

  const auto style = GetCurrentRendererStyle(
        GetRendererStyleType(*candidate_window_));

  const COLORREF kFooterSeparatorColors[kFooterSeparatorHeight] = {
    GetFooterBorderColor(style)};

  // DC pen is available in Windows 2000 and later.
  {
    wil::unique_select_object prev_pen =
        wil::SelectObject(dc, static_cast<HPEN>(::GetStockObject(DC_PEN)));
    for (size_t i = 0, y = footer_rect.Top(); i < kFooterSeparatorHeight;
         y++, i++) {
      if (i < std::size(kFooterSeparatorColors)) {
        ::SetDCPenColor(dc, kFooterSeparatorColors[i]);
        ::MoveToEx(dc, footer_rect.Left(), y, nullptr);
        ::LineTo(dc, footer_rect.Right(), y);
      }
    }
  }

  const Rect footer_content_rect(
      footer_rect.Left(), footer_rect.Top() + kFooterSeparatorHeight,
      footer_rect.Width(), footer_rect.Height() - kFooterSeparatorHeight);

  // Draw flat footer background for a cleaner modern look.
  {
    const CRect footer_content_crect = ToCRect(footer_content_rect);
    FillSolidRect(dc, &footer_content_crect, GetFooterTopColor(style));
  }

  int left_used = 0;

  if (candidate_window_->footer().logo_visible() && footer_logo_.is_valid()) {
    const int top_offset =
        (footer_content_rect.Height() - footer_logo_display_size_.height) / 2;
    wil::unique_hdc src_dc(::CreateCompatibleDC(dc));
    wil::unique_select_object old_bitmap =
        wil::SelectObject(src_dc.get(), footer_logo_.get());

    BITMAP bm = {};
    ::GetObject(footer_logo_.get(), sizeof(bm), &bm);
    const CSize src_size(bm.bmWidth, bm.bmHeight);

    // NOTE: AC_SRC_ALPHA requires PBGRA (pre-multiplied alpha) DIB.
    const BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    ::AlphaBlend(
        dc, footer_content_rect.Left(), footer_content_rect.Top() + top_offset,
        footer_logo_display_size_.width, footer_logo_display_size_.height,
        src_dc.get(), 0, 0, src_size.cx, src_size.cy, bf);

    left_used = footer_content_rect.Left() + footer_logo_display_size_.width;
  }

  int right_used = 0;
  if (candidate_window_->footer().index_visible()) {
    const std::wstring index_guide_string =
        mozc::win32::Utf8ToWide(GetIndexGuideString(*candidate_window_));
    const Size index_guide_size = text_renderer_->MeasureString(
        TextRenderer::FONTSET_FOOTER_INDEX, index_guide_string);
    const Rect index_rect(footer_content_rect.Right() - index_guide_size.width,
                          footer_content_rect.Top(), index_guide_size.width,
                          footer_content_rect.Height());
    text_renderer_->RenderText(dc, index_guide_string, index_rect,
                               TextRenderer::FONTSET_FOOTER_INDEX);
    right_used = index_guide_size.width;
  }

  if (candidate_window_->footer().has_label() &&
      ShouldRenderFooterText(candidate_window_->footer().label())) {
    const Rect label_rect(left_used, footer_content_rect.Top(),
                          footer_content_rect.Width() - left_used - right_used,
                          footer_content_rect.Height());
    const std::wstring footer_label =
        mozc::win32::Utf8ToWide(candidate_window_->footer().label());
    text_renderer_->RenderText(dc, L" " + footer_label + L" ", label_rect,
                              TextRenderer::FONTSET_FOOTER_LABEL);
  } else if (candidate_window_->footer().has_sub_label() &&
            ShouldRenderFooterText(candidate_window_->footer().sub_label())) {
    const std::wstring footer_sub_label =
        mozc::win32::Utf8ToWide(candidate_window_->footer().sub_label());
    const Rect label_rect(left_used, footer_content_rect.Top(),
                          footer_content_rect.Width() - left_used - right_used,
                          footer_content_rect.Height());
    const std::wstring text = L" " + footer_sub_label + L" ";
    text_renderer_->RenderText(dc, text, label_rect,
                              TextRenderer::FONTSET_FOOTER_SUBLABEL);
  }
}

void CandidateWindow::DrawSelectedRect(HDC dc) {
  DCHECK(IsLayoutReady()) << "Candidate layout is not ready.";

  const int focused_array_index = GetFocusedArrayIndex(*candidate_window_);

  if (0 <= focused_array_index &&
      focused_array_index < candidate_window_->candidate_size()) {
    (void)candidate_window_->candidate(focused_array_index);

    const auto style = GetCurrentRendererStyle(
        GetRendererStyleType(*candidate_window_));

    CRect selected_rect;
    int radius = 0;
    if (IsVerticalLayout()) {
      // Keep natural candidate cards for text layout, but paint selection as
      // a full-height stripe to the end of the candidate body.  Focus then
      // remains visually stable when moving between short and long strings.
      selected_rect = ToCRect(
          vertical_layout_->GetCandidateSelectionRect(focused_array_index));
    } else {
      selected_rect = ToCRect(GetCandidateRect(focused_array_index));
      selected_rect.DeflateRect(4, 1);
      radius = GetRendererWindowCornerRadiusInPixels(
          RendererStyleHandler::GetCandidateWindowCornerRadius(
              GetRendererStyleType(*candidate_window_)),
          dpi_, selected_rect.Width(), selected_rect.Height());
    }

    wil::unique_select_object prev_pen =
        wil::SelectObject(dc, static_cast<HPEN>(::GetStockObject(DC_PEN)));
    wil::unique_select_object prev_brush =
        wil::SelectObject(dc, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));

    ::SetDCPenColor(dc, GetSelectedRowFrameColor(style));
    ::SetDCBrushColor(dc, GetSelectedRowBackgroundColor(style));
    if (radius <= 0) {
      ::Rectangle(dc, selected_rect.left, selected_rect.top,
                  selected_rect.right, selected_rect.bottom);
    } else {
      ::RoundRect(dc, selected_rect.left, selected_rect.top,
                  selected_rect.right, selected_rect.bottom, radius, radius);
    }
  }
}

void CandidateWindow::DrawInformationIcon(HDC dc) {
  DCHECK(IsLayoutReady()) << "Candidate layout is not ready.";
  const double scale_factor = GetDPIScalingFactor(dpi_);
  for (size_t i = 0; i < candidate_window_->candidate_size(); ++i) {
    if (candidate_window_->candidate(i).has_information_id()) {
      CRect rect = ToCRect(GetCandidateRect(i));
      if (IsVerticalLayout()) {
        rect.left += (2.0 * scale_factor);
        rect.right -= (2.0 * scale_factor);
        rect.top = rect.bottom - (6.0 * scale_factor);
        rect.bottom -= (2.0 * scale_factor);
      } else {
        rect.left = rect.right - (6.0 * scale_factor);
        rect.right -= (2.0 * scale_factor);
        rect.top += (2.0 * scale_factor);
        rect.bottom -= (2.0 * scale_factor);
      }
      const auto style = GetCurrentRendererStyle(
          GetRendererStyleType(*candidate_window_));

      FillSolidRect(dc, &rect, GetIndicatorColor(style));
      ::SetDCBrushColor(dc, GetIndicatorColor(style));
      ::FrameRect(dc, &rect, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
    }
  }
}

void CandidateWindow::DrawBackground(HDC dc) {
  const auto style = GetCurrentRendererStyle(
        GetRendererStyleType(*candidate_window_));
  const Rect client_rect(Point(0, 0), GetLayoutSize());
  const CRect client_crect = ToCRect(client_rect);
  FillSolidRect(dc, &client_crect, GetDefaultBackgroundColor(style));
}

void CandidateWindow::DrawFrame(HDC dc) {
  const auto style = GetCurrentRendererStyle(
        GetRendererStyleType(*candidate_window_));
  const Rect client_rect(Point(0, 0), GetLayoutSize());
  const CRect client_crect = ToCRect(client_rect);

  const int radius = GetRendererWindowCornerRadiusInPixels(
      RendererStyleHandler::GetCandidateWindowCornerRadius(
          GetRendererStyleType(*candidate_window_)),
      dpi_, client_crect.Width(), client_crect.Height());

  wil::unique_select_object prev_pen =
      wil::SelectObject(dc, static_cast<HPEN>(::GetStockObject(DC_PEN)));
  wil::unique_select_object prev_brush =
      wil::SelectObject(dc, static_cast<HBRUSH>(::GetStockObject(HOLLOW_BRUSH)));

  ::SetDCPenColor(dc, GetFrameColor(style));
  if (radius <= 0) {
    ::Rectangle(dc, client_crect.left, client_crect.top,
                client_crect.right, client_crect.bottom);
  } else {
    ::RoundRect(dc, client_crect.left, client_crect.top,
                client_crect.right, client_crect.bottom,
                radius * 2, radius * 2);
  }
}

void CandidateWindow::set_mouse_moving(bool moving) { mouse_moving_ = moving; }
}  // namespace win32
}  // namespace renderer
}  // namespace mozc

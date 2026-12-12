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

#ifndef MOZC_RENDERER_WIN32_CANDIDATE_WINDOW_H_
#define MOZC_RENDERER_WIN32_CANDIDATE_WINDOW_H_

#include <atlbase.h>
#include <atltypes.h>
#include <atlwin.h>
#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "base/const.h"
#include "base/coordinates.h"
#include "client/client_interface.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "renderer/table_layout.h"
#include "renderer/win32/text_renderer.h"
#include "renderer/win32/vertical_candidate_layout.h"
#include "renderer/win32/win32_renderer_util.h"

namespace mozc {
namespace renderer {
namespace win32 {

class PinPopupWindow;
// Dedicated messages to the candidate window. Never activate the IME UI.
inline constexpr UINT kPinPopupSelectedMessage = WM_APP + 0x542;
inline constexpr UINT kPinPopupDismissMessage = WM_APP + 0x543;

// As Discussed in b/2317702, UI windows are disabled by default because it is
// hard for a user to find out what caused the problem than finding that the
// operations seems to be disabled on the UI window when
// SPI_GETACTIVEWINDOWTRACKING is enabled.
// TODO(yukawa): Support mouse operations before we add a GUI feature which
//   requires UI interaction by mouse and/or touch. (b/2954874)
typedef ATL::CWinTraits<
    WS_POPUP | WS_DISABLED,
    WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED>
    CandidateWindowTraits;

// a class which implements an IME candidate window for Windows. This class
// is derived from an ATL CWindowImpl<T> class, which provides methods for
// creating a window and handling windows messages.
class CandidateWindow : public ATL::CWindowImpl<CandidateWindow, ATL::CWindow,
                                                CandidateWindowTraits> {
 public:
  DECLARE_WND_CLASS_EX(kCandidateWindowClassName, CS_SAVEBITS,
                       COLOR_WINDOW);

  BEGIN_MSG_MAP(CandidateWindow)
  MESSAGE_HANDLER(WM_CREATE, OnCreate)
  MESSAGE_HANDLER(WM_DESTROY, OnDestroy)
  MESSAGE_HANDLER(WM_ERASEBKGND, OnEraseBkgnd)
  MESSAGE_HANDLER(WM_GETMINMAXINFO, OnGetMinMaxInfo)
  MESSAGE_HANDLER(WM_MOUSEACTIVATE, OnMouseActivate)
  MESSAGE_HANDLER(WM_LBUTTONDOWN, OnLButtonDown)
  MESSAGE_HANDLER(WM_LBUTTONUP, OnLButtonUp)
  MESSAGE_HANDLER(WM_RBUTTONUP, OnRButtonUp)
  MESSAGE_HANDLER(kPinPopupSelectedMessage, OnPinPopupSelectMessage)
  MESSAGE_HANDLER(kPinPopupDismissMessage, OnPinPopupDismissMessage)
  MESSAGE_HANDLER(WM_MOUSEMOVE, OnMouseMove)
  MESSAGE_HANDLER(WM_SETTINGCHANGE, OnSettingChange)
  MESSAGE_HANDLER(WM_SHOWWINDOW, OnShowWindow)
  MESSAGE_HANDLER(WM_PAINT, OnPaint)
  MESSAGE_HANDLER(WM_PRINTCLIENT, OnPrintClient)
  END_MSG_MAP()

  CandidateWindow();
  CandidateWindow(const CandidateWindow&) = delete;
  CandidateWindow& operator=(const CandidateWindow&) = delete;
  ~CandidateWindow();
  LRESULT OnCreate(LPCREATESTRUCT create_struct);
  void OnDestroy();
  BOOL OnEraseBkgnd(HDC dc);
  void OnGetMinMaxInfo(MINMAXINFO* min_max_info);
  LRESULT OnMouseActivate(UINT, WPARAM, LPARAM, BOOL&) {
    return MA_NOACTIVATE;
  }
  void OnLButtonDown(UINT nFlags, CPoint point);
  void OnLButtonUp(UINT nFlags, CPoint point);
  void OnRButtonUp(CPoint point);
  void DismissPinPopup();
  void OnPinPopupSelected(HWND popup);
  void OnPinPopupDismissed(HWND popup);
  void OnMouseMove(UINT nFlags, CPoint point);
  void OnPaint(HDC dc);
  void OnPrintClient(HDC dc, UINT uFlags);
  void OnSettingChange(UINT uFlags, LPCTSTR lpszSection);
  void OnShowWindow(BOOL shown, UINT status);

  void set_mouse_moving(bool moving);

  // If |dpi| differs from the cached DPI, updates the cached DPI, refreshes
  // DPI-dependent resources, and flags the text renderer for refresh on the
  // next UpdateLayout. Idempotent — safe to call unconditionally before
  // UpdateLayout.
  void UpdateDpi(uint32_t dpi);

  enum class LayoutMode {
    kHorizontal,
    kVertical,
  };

  void UpdateLayout(const commands::CandidateWindow& candidate_window);
  void UpdateLayout(const commands::CandidateWindow& candidate_window,
                    LayoutMode layout_mode);
  void UpdateEffectWindows();
  void SetShadowZOrderAnchor(HWND hwnd) { shadow_z_order_anchor_ = hwnd; }
  HWND GetWindowHandle() const { return m_hWnd; }
  // Presents the pre-rendered PBGRA candidate surface with per-pixel alpha.
  // The rounded silhouette and the configured whole-window opacity are both
  // composed by UpdateLayeredWindow, so this must be used instead of BitBlt or
  // SetLayeredWindowAttributes for candidate-like windows.
  void PresentCachedBitmapImmediately();
  // Hides both the candidate window and its renderer-owned visual effects.
  // This avoids one-frame shadow remnants when WindowManager suppresses or
  // relocates candidate UI during live-conversion ruby updates.
  void HideWithEffects();
  void SetSendCommandInterface(
      client::SendCommandInterface* send_command_interface);
  void set_post_quit_message_on_destroy(bool enabled) {
    post_quit_message_on_destroy_ = enabled;
  }

  // Layout information for the WindowManager class.
  Size GetLayoutSize() const;
  Rect GetSelectionRectInScreenCord() const;
  Rect GetCandidateColumnInClientCord() const;
  Rect GetFirstRowInClientCord() const;

 private:
  void DoPaint(HDC dc, bool draw_frame);

  bool RenderToBitmapCache();
  void ClearBitmapCache();

  bool IsVerticalLayout() const;
  bool IsLayoutReady() const;
  Rect GetCandidateRect(size_t index) const;
  Rect GetFooterRect() const;
  Size MeasureFooterSize() const;
  bool TryUpdateVerticalLayout(int scrollbar_height, int spacing_adjustment,
                               int selection_style);

  void DrawCells(HDC dc);
  void DrawScrollBar(HDC dc);
  void DrawShortcutBackground(HDC dc);
  void DrawFooter(HDC dc);
  void DrawSelectedRect(HDC dc);
  void DrawInformationIcon(HDC dc);
  void DrawBackground(HDC dc);
  void DrawFrame(HDC dc);

  // Recomputes DPI-dependent cached resources (footer logo and indicator
  // width) for the current |dpi_|.
  void UpdateDpiDependentResources();

  struct PressedSuggestionCandidateIdentity {
    int32_t id = 0;
    std::string value;
  };

  // Returns the candidate ID under |point| in the currently rendered list.
  std::optional<int32_t> GetCandidateIdAtPoint(const CPoint& point) const;

  std::optional<PressedSuggestionCandidateIdentity>
  GetPassiveSuggestionCandidateIdentityAtPoint(const CPoint& point) const;

  static bool ContainsPassiveSuggestionCandidateIdentity(
      const commands::CandidateWindow& candidate_window,
      const PressedSuggestionCandidateIdentity& identity);

  // Sends a candidate mouse command without re-reading the rendered list.
  void SendCandidateCommand(commands::SessionCommand::CommandType type,
                            int32_t candidate_id);

  // Handles ordinary conversion/prediction candidate selection by mouse.
  void HandleMouseEvent(UINT nFlags, const CPoint& point,
                        bool close_candidatewindow);

  // A suggestion has no focused candidate yet.  Sending
  // HIGHLIGHT_CANDIDATE on mouse-down promotes the session to CONVERSION and
  // can replace the rendered list before WM_LBUTTONUP.  Keep the suggestion
  // mouse gesture local until mouse-up instead.
  bool suggestion_mouse_gesture_active_ = false;
  std::optional<PressedSuggestionCandidateIdentity>
      pressed_suggestion_candidate_;

  // Even though the candidate window supports limited mouse operations, we
  // accept them when and only when SPI_GETACTIVEWINDOWTRACKING is disabled
  // to avoid problematic side effect as discussed in b/2317702.
  void EnableOrDisableWindowForWorkaround();

  inline LRESULT OnCreate(UINT msg_id, WPARAM wparam, LPARAM lparam,
                          BOOL& handled) {
    return static_cast<LRESULT>(
        OnCreate(reinterpret_cast<LPCREATESTRUCT>(lparam)));
  }
  inline LRESULT OnDestroy(UINT msg_id, WPARAM wparam, LPARAM lparam,
                           BOOL& handled) {
    OnDestroy();
    return 0;
  }
  inline LRESULT OnEraseBkgnd(UINT msg_id, WPARAM wparam, LPARAM lparam,
                              BOOL& handled) {
    return static_cast<LRESULT>(OnEraseBkgnd(reinterpret_cast<HDC>(wparam)));
  }
  inline LRESULT OnGetMinMaxInfo(UINT msg_id, WPARAM wparam, LPARAM lparam,
                                 BOOL& handled) {
    OnGetMinMaxInfo(reinterpret_cast<MINMAXINFO*>(lparam));
    return 0;
  }
  inline LRESULT OnLButtonDown(UINT msg_id, WPARAM wparam, LPARAM lparam,
                               BOOL& handled) {
    OnLButtonDown(static_cast<UINT>(wparam),
                  CPoint(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)));
    return 0;
  }
  inline LRESULT OnLButtonUp(UINT msg_id, WPARAM wparam, LPARAM lparam,
                             BOOL& handled) {
    OnLButtonUp(static_cast<UINT>(wparam),
                CPoint(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)));
    return 0;
  }
  inline LRESULT OnRButtonUp(UINT msg_id, WPARAM wparam, LPARAM lparam,
                             BOOL& handled) {
    OnRButtonUp(CPoint(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)));
    return 0;
  }
  inline LRESULT OnPinPopupSelectMessage(UINT, WPARAM, LPARAM lparam, BOOL&) {
    OnPinPopupSelected(reinterpret_cast<HWND>(lparam));
    return 0;
  }
  inline LRESULT OnPinPopupDismissMessage(UINT, WPARAM, LPARAM lparam, BOOL&) {
    OnPinPopupDismissed(reinterpret_cast<HWND>(lparam));
    return 0;
  }
  inline LRESULT OnMouseMove(UINT msg_id, WPARAM wparam, LPARAM lparam,
                             BOOL& handled) {
    OnMouseMove(static_cast<UINT>(wparam),
                CPoint(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)));
    return 0;
  }
  inline LRESULT OnSettingChange(UINT msg_id, WPARAM wparam, LPARAM lparam,
                                 BOOL& handled) {
    OnSettingChange(static_cast<UINT>(wparam),
                    reinterpret_cast<LPCTSTR>(lparam));
    return 0;
  }
  inline LRESULT OnShowWindow(UINT msg_id, WPARAM wparam, LPARAM lparam,
                              BOOL& handled) {
    OnShowWindow(static_cast<BOOL>(wparam), static_cast<UINT>(lparam));
    return 0;
  }
  inline LRESULT OnPaint(UINT msg_id, WPARAM wparam, LPARAM lparam,
                         BOOL& handled) {
    OnPaint(reinterpret_cast<HDC>(wparam));
    return 0;
  }
  inline LRESULT OnPrintClient(UINT msg_id, WPARAM wparam, LPARAM lparam,
                               BOOL& handled) {
    OnPrintClient(reinterpret_cast<HDC>(wparam), static_cast<UINT>(lparam));
    return 0;
  }

  struct PinMenuSelection {
    int32_t id = 0;
    std::string reading;
    std::string value;
    bool pinned = false;
  };
  std::optional<PinMenuSelection> pin_menu_selection_;
  std::unique_ptr<PinPopupWindow> pin_popup_window_;

  std::unique_ptr<commands::CandidateWindow> candidate_window_;
  wil::unique_hbitmap footer_logo_;
  Size footer_logo_display_size_;
  client::SendCommandInterface* send_command_interface_;
  std::unique_ptr<TableLayout> table_layout_;
  std::unique_ptr<VerticalCandidateLayout> vertical_layout_;
  LayoutMode layout_mode_;
  wil::unique_hbitmap cached_bitmap_;
  Size cached_bitmap_size_;
  bool cached_bitmap_valid_;
  uint32_t dpi_;
  std::unique_ptr<TextRenderer> text_renderer_;
  int indicator_width_;
  bool metrics_changed_;
  bool mouse_moving_;
  bool post_quit_message_on_destroy_;
  HWND shadow_z_order_anchor_ = nullptr;
  RendererShadowWindow shadow_window_;
};

}  // namespace win32
}  // namespace renderer
}  // namespace mozc

#endif  // MOZC_RENDERER_WIN32_CANDIDATE_WINDOW_H_

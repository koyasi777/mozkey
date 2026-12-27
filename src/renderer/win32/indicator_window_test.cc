#include "renderer/win32/indicator_window.h"

#include <windows.h>

#include <iterator>
#include <string_view>

#include "base/const.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc::renderer::win32 {
namespace {

using IndicatorWindowTest = ::mozc::testing::TestWithTempUserProfile;

BOOL CALLBACK FindIndicator(HWND hwnd, LPARAM result) {
  wchar_t name[256];
  if (::GetClassNameW(hwnd, name, std::size(name)) > 0 &&
      std::wstring_view(name) == kIndicatorWindowClassName) {
    *reinterpret_cast<HWND*>(result) = hwnd;
    return FALSE;
  }
  return TRUE;
}

TEST_F(IndicatorWindowTest, UsesClickThroughLayeredStyle) {
  IndicatorWindow indicator;
  indicator.Initialize();

  // Inspect the hidden window created on this thread, never the user's IME.
  HWND hwnd = nullptr;
  ::EnumThreadWindows(::GetCurrentThreadId(), FindIndicator,
                      reinterpret_cast<LPARAM>(&hwnd));
  ASSERT_NE(hwnd, nullptr);
  const LONG ex_style = ::GetWindowLongW(hwnd, GWL_EXSTYLE);
  ASSERT_NE(ex_style & WS_EX_LAYERED, 0);
  EXPECT_NE(ex_style & WS_EX_TRANSPARENT, 0)
      << "The mode indicator must pass mouse clicks to the target window.";
}

}  // namespace
}  // namespace mozc::renderer::win32

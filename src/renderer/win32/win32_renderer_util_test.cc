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

#include "renderer/win32/win32_renderer_util.h"

#include <atlbase.h>
#include <atltypes.h>
#include <windows.h>

#include <bit>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <vector>

#include "protocol/commands.pb.h"
#include "protocol/renderer_command.pb.h"
#include "testing/gunit.h"

// Following functions should be placed in global namespace for Koenig look-up
// trick used in GTest.
void PrintTo(const POINT& point, ::std::ostream* os) {
  *os << "(" << point.x << ", " << point.y << ")";
}
void PrintTo(const RECT& rect, ::std::ostream* os) {
  *os << "(" << rect.left << ", " << rect.top << ", " << rect.right << ", "
      << rect.bottom << ")";
}

namespace mozc {
namespace renderer {
namespace win32 {
typedef mozc::commands::Output Output;
typedef mozc::commands::RendererCommand RendererCommand;
typedef mozc::commands::RendererCommand_ApplicationInfo ApplicationInfo;
typedef mozc::commands::RendererCommand_ApplicationInfo_InputFrameworkType
    InputFrameworkType;
typedef mozc::commands::RendererCommand_CharacterPosition CharacterPosition;
typedef mozc::commands::RendererCommand_Rectangle Rectangle;

namespace {

// Casts HWND to uint32_t. HWND can be 64 bits, but it's safe to downcast to
// uint32_t as 64-bit Windows still uses 32-bit handles.
// https://learn.microsoft.com/en-us/windows/win32/winprog64/interprocess-communication
inline uint32_t HwndToUint32(HWND hwnd) {
  return static_cast<uint32_t>(std::bit_cast<uintptr_t>(hwnd));
}

#define EXPECT_EXCLUDE_CANDIDATE_WINDOW_LAYOUT(                     \
    target_x, target_y, exclude_rect_left, exclude_rect_top,        \
    exclude_rect_right, exclude_rect_bottom, layout)                \
  do {                                                              \
    EXPECT_TRUE((layout).initialized());                            \
    EXPECT_EQ(CPoint((target_x), (target_y)), (layout).position()); \
    EXPECT_EQ(CRect((exclude_rect_left), (exclude_rect_top),        \
                    (exclude_rect_right), (exclude_rect_bottom)),   \
              (layout).exclude_region());                           \
  } while (false)

static CRect ToCRect(const RECT& rect) {
  return CRect(rect.left, rect.top, rect.right, rect.bottom);
}

std::unique_ptr<WindowPositionEmulator> CreateWindowEmulator(
    const RECT& window_rect, const POINT& client_area_offset,
    const SIZE& client_area_size, double scale_factor, HWND* hwnd) {
  std::unique_ptr<WindowPositionEmulator> emulator =
      WindowPositionEmulator::Create();
  *hwnd = emulator->RegisterWindow(window_rect, client_area_offset,
                                   client_area_size, scale_factor);
  return emulator;
}

class AppInfoUtil {
 public:
  AppInfoUtil() = delete;
  AppInfoUtil(const AppInfoUtil&) = delete;
  AppInfoUtil& operator=(const AppInfoUtil&) = delete;
  static void SetBasicApplicationInfo(ApplicationInfo* app_info, HWND hwnd,
                                      int visibility,
                                      InputFrameworkType framework_type) {
    app_info->set_ui_visibilities(visibility);
    app_info->set_process_id(1234);
    app_info->set_thread_id(5678);
    app_info->set_target_window_handle(HwndToUint32(hwnd));
    app_info->set_input_framework(framework_type);
  }

  static void SetCompositionTarget(ApplicationInfo* app_info, int position,
                                   int x, int y, uint32_t line_height, int left,
                                   int top, int right, int bottom) {
    CharacterPosition* char_pos = app_info->mutable_composition_target();
    char_pos->set_position(position);
    char_pos->mutable_top_left()->set_x(x);
    char_pos->mutable_top_left()->set_y(y);
    char_pos->set_line_height(line_height);
    Rectangle* area = char_pos->mutable_document_area();
    area->set_left(left);
    area->set_top(top);
    area->set_right(right);
    area->set_bottom(bottom);
  }
};

}  // namespace

TEST(Win32RendererUtilTest, GetPointInPhysicalCoordsTest) {
  const CPoint kClientOffset(8, 42);
  const CSize kClientSize(100, 200);
  const CRect kWindowRect(1000, 500, 1116, 750);

  const CPoint kInnerPoint(1100, 600);
  const CPoint kOuterPoint(10, 300);

  // Check DPI scale: 100%
  {
    HWND hwnd = nullptr;
    LayoutManager layout_mgr(CreateWindowEmulator(kWindowRect, kClientOffset,
                                                  kClientSize, 1.0, &hwnd));

    // Conversion from an outer point should be calculated by emulation.
    CPoint dest;
    layout_mgr.GetPointInPhysicalCoords(hwnd, kOuterPoint, &dest);

    // Should be the same position because DPI scaling is 100%.
    EXPECT_EQ(dest, kOuterPoint);

    // Conversion from an inner point should be calculated by API.
    layout_mgr.GetPointInPhysicalCoords(hwnd, kInnerPoint, &dest);

    // Should be the same position because DPI scaling is 100%.
    EXPECT_EQ(dest, kInnerPoint);
  }

  // Check DPI scale: 200%
  {
    HWND hwnd = nullptr;
    LayoutManager layout_mgr(CreateWindowEmulator(kWindowRect, kClientOffset,
                                                  kClientSize, 2.0, &hwnd));

    // Conversion from an outer point should be calculated by emulation.
    CPoint dest;
    layout_mgr.GetPointInPhysicalCoords(hwnd, kOuterPoint, &dest);

    // Should be doubled because DPI scaling is 200%.
    EXPECT_EQ(dest, CPoint(20, 600));

    // Conversion from an inner point should be calculated by API.
    layout_mgr.GetPointInPhysicalCoords(hwnd, kInnerPoint, &dest);

    // Should be doubled because DPI scaling is 200%.
    EXPECT_EQ(dest, CPoint(2200, 1200));
  }
}

TEST(Win32RendererUtilTest, GetRectInPhysicalCoordsTest) {
  const CPoint kClientOffset(8, 42);
  const CSize kClientSize(100, 200);
  const CRect kWindowRect(1000, 500, 1116, 750);

  const CRect kInnerRect(1100, 600, 1070, 630);
  const CRect kOuterRect(10, 300, 1110, 630);

  // Check DPI scale: 100%
  {
    HWND hwnd = nullptr;
    LayoutManager layout_mgr(CreateWindowEmulator(kWindowRect, kClientOffset,
                                                  kClientSize, 1.0, &hwnd));

    // Conversion from an outer rectangle should be calculated by emulation.
    CRect dest;
    layout_mgr.GetRectInPhysicalCoords(hwnd, kOuterRect, &dest);

    // Should be the same rectangle because DPI scaling is 100%.
    EXPECT_EQ(dest, kOuterRect);

    // Conversion from an inner rectangle should be calculated by API.
    layout_mgr.GetRectInPhysicalCoords(hwnd, kInnerRect, &dest);

    // Should be the same rectangle because DPI scaling is 100%.
    EXPECT_EQ(dest, kInnerRect);
  }

  // Check DPI scale: 200%
  {
    HWND hwnd = nullptr;
    LayoutManager layout_mgr(CreateWindowEmulator(kWindowRect, kClientOffset,
                                                  kClientSize, 2.0, &hwnd));

    // Conversion from an outer rectangle should be calculated by emulation.
    CRect dest;
    layout_mgr.GetRectInPhysicalCoords(hwnd, kOuterRect, &dest);

    // Should be doubled because DPI scaling is 200%.
    EXPECT_EQ(ToCRect(dest), CRect(20, 600, 2220, 1260));

    // Conversion from an inner rectangle should be calculated by API.
    layout_mgr.GetRectInPhysicalCoords(hwnd, kInnerRect, &dest);

    // Should be doubled because DPI scaling is 200%.
    EXPECT_EQ(ToCRect(dest), CRect(2200, 1200, 2140, 1260));
  }
}

TEST(Win32RendererUtilTest, GetCompositionTargetInPhysicalCoordsTest) {
  const CPoint kClientOffset(8, 42);
  const CSize kClientSize(100, 200);
  const CRect kWindowRect(1000, 500, 1116, 750);
  constexpr double kScaleFactors[] = {1.0, 2.0};

  for (const double scale_factor : kScaleFactors) {
    HWND hwnd = nullptr;
    LayoutManager layout_mgr(CreateWindowEmulator(
        kWindowRect, kClientOffset, kClientSize, scale_factor, &hwnd));

    ApplicationInfo app_info;
    AppInfoUtil::SetBasicApplicationInfo(
        &app_info, hwnd, ApplicationInfo::ShowCandidateWindow,
        ApplicationInfo::TSF);
    AppInfoUtil::SetCompositionTarget(&app_info, 0, 86, 122, 20, 83, 119,
                                      109, 525);

    const int expected_x = static_cast<int>(86 * scale_factor);
    const int expected_y = static_cast<int>(122 * scale_factor);
    POINT top_left = {};
    int line_height = 0;
    ASSERT_TRUE(layout_mgr.GetCompositionTargetInPhysicalCoords(
        app_info, 22, &top_left, &line_height));
    EXPECT_EQ(CPoint(expected_x, expected_y), CPoint(top_left));
    EXPECT_EQ(static_cast<int>(20 * scale_factor), line_height);

    // Vertical writing keeps CharacterPosition::top_left as its right-top
    // anchor and scales line_height along the x-axis.
    app_info.mutable_composition_target()->set_vertical_writing(true);
    ASSERT_TRUE(layout_mgr.GetCompositionTargetInPhysicalCoords(
        app_info, 22, &top_left, &line_height));
    EXPECT_EQ(CPoint(expected_x, expected_y), CPoint(top_left));
    EXPECT_EQ(static_cast<int>(20 * scale_factor), line_height);

    // A missing line height uses the caller-provided logical fallback before
    // DPI virtualization is applied.
    app_info.mutable_composition_target()->clear_vertical_writing();
    app_info.mutable_composition_target()->clear_line_height();
    ASSERT_TRUE(layout_mgr.GetCompositionTargetInPhysicalCoords(
        app_info, 22, &top_left, &line_height));
    EXPECT_EQ(static_cast<int>(22 * scale_factor), line_height);
  }
}

TEST(Win32RendererUtilTest, RendererWindowOpacityToAlphaClampsAndScales) {
  EXPECT_EQ(51, RendererWindowOpacityToAlpha(0));
  EXPECT_EQ(51, RendererWindowOpacityToAlpha(20));
  EXPECT_EQ(127, RendererWindowOpacityToAlpha(50));
  EXPECT_EQ(229, RendererWindowOpacityToAlpha(90));
  EXPECT_EQ(252, RendererWindowOpacityToAlpha(99));
  EXPECT_EQ(255, RendererWindowOpacityToAlpha(100));
  EXPECT_EQ(255, RendererWindowOpacityToAlpha(999));
}

TEST(Win32RendererUtilTest, RendererWindowCornerRadiusScalesAcrossDpi) {
  struct TestCase {
    uint32_t logical_radius;
    uint32_t dpi;
    int expected_radius;
  };
  constexpr TestCase kCases[] = {
      {0, 96, 0},   {0, 120, 0},  {0, 144, 0},  {0, 168, 0},
      {0, 192, 0},  {4, 96, 4},   {4, 120, 5},  {4, 144, 6},
      {4, 168, 7},  {4, 192, 8},  {6, 96, 6},   {6, 120, 8},
      {6, 144, 9},  {6, 168, 11}, {6, 192, 12}, {8, 96, 8},
      {8, 120, 10}, {8, 144, 12}, {8, 168, 14}, {8, 192, 16},
      {12, 96, 12}, {12, 120, 15}, {12, 144, 18}, {12, 168, 21},
      {12, 192, 24},
  };
  constexpr int kWidth = 200;
  constexpr int kHeight = 100;

  for (const TestCase& test_case : kCases) {
    EXPECT_EQ(test_case.expected_radius,
              GetRendererWindowCornerRadiusInPixels(
                  test_case.logical_radius, test_case.dpi, kWidth, kHeight))
        << "logical_radius=" << test_case.logical_radius
        << " dpi=" << test_case.dpi;
  }
}

TEST(Win32RendererUtilTest, RendererWindowCornerRadiusClampsToOwnerGeometry) {
  EXPECT_EQ(0, GetRendererWindowCornerRadiusInPixels(0, 192, 20, 14));
  EXPECT_EQ(0, GetRendererWindowCornerRadiusInPixels(12, 192, 0, 14));
  EXPECT_EQ(0, GetRendererWindowCornerRadiusInPixels(12, 192, 20, 0));
  EXPECT_EQ(7, GetRendererWindowCornerRadiusInPixels(12, 192, 20, 14));
}

TEST(Win32RendererUtilTest, RoundedRectMaskKeepsOpaqueInteriorAndBorder) {
  constexpr int kWidth = 5;
  constexpr int kHeight = 5;
  constexpr uint32_t kContent = 0x00112233;
  std::vector<uint32_t> pixels(kWidth * kHeight, kContent);

  ApplyRoundedRectAlphaAndBorder(pixels.data(), kWidth, kHeight,
                                 /*corner_radius=*/0, /*border_width=*/1,
                                 RGB(0xaa, 0xbb, 0xcc));

  EXPECT_EQ(0xffaabbccu, pixels[2]);
  EXPECT_EQ(0xffaabbccu, pixels[2 * kWidth]);
  EXPECT_EQ(0xff112233u, pixels[2 * kWidth + 2]);
}

TEST(Win32RendererUtilTest, RoundedRectMaskAntialiasesAndPremultiplies) {
  constexpr int kWidth = 7;
  constexpr int kHeight = 7;
  std::vector<uint32_t> pixels(kWidth * kHeight, 0x00ffffffu);

  ApplyRoundedRectAlphaAndBorder(pixels.data(), kWidth, kHeight,
                                 /*corner_radius=*/3, /*border_width=*/0,
                                 RGB(0, 0, 0));

  EXPECT_EQ(0u, pixels[0]);
  EXPECT_EQ(0xffffffffu, pixels[3]);
  EXPECT_EQ(0xffffffffu, pixels[3 * kWidth + 3]);

  const uint32_t edge = pixels[1];
  const uint32_t alpha = (edge >> 24) & 0xff;
  const uint32_t red = (edge >> 16) & 0xff;
  const uint32_t green = (edge >> 8) & 0xff;
  const uint32_t blue = edge & 0xff;
  EXPECT_GT(alpha, 0u);
  EXPECT_LT(alpha, 255u);
  EXPECT_EQ(alpha, red);
  EXPECT_EQ(alpha, green);
  EXPECT_EQ(alpha, blue);

  EXPECT_EQ(pixels[1], pixels[kWidth - 2]);
  EXPECT_EQ(pixels[1], pixels[(kHeight - 1) * kWidth + 1]);
  EXPECT_EQ(pixels[1], pixels[kHeight * kWidth - 2]);
}

TEST(Win32RendererUtilTest, RoundedRectMaskClampsOversizedRadius) {
  constexpr int kWidth = 4;
  constexpr int kHeight = 4;
  std::vector<uint32_t> clamped(kWidth * kHeight, 0x00ffffffu);
  std::vector<uint32_t> oversized(kWidth * kHeight, 0x00ffffffu);

  ApplyRoundedRectAlphaAndBorder(clamped.data(), kWidth, kHeight,
                                 /*corner_radius=*/2, /*border_width=*/0,
                                 RGB(0, 0, 0));
  ApplyRoundedRectAlphaAndBorder(oversized.data(), kWidth, kHeight,
                                 /*corner_radius=*/100, /*border_width=*/0,
                                 RGB(0, 0, 0));

  EXPECT_EQ(clamped, oversized);
}

TEST(Win32RendererUtilTest, GetScalingFactorTest) {
  constexpr double kScalingFactor = 1.5;

  {
    const CPoint kClientOffset(0, 0);
    const CSize kClientSize(100, 200);
    const CRect kWindowRect(1000, 500, 1100, 700);
    HWND hwnd = nullptr;
    LayoutManager layout_mgr(CreateWindowEmulator(
        kWindowRect, kClientOffset, kClientSize, kScalingFactor, &hwnd));

    ASSERT_DOUBLE_EQ(kScalingFactor, layout_mgr.GetScalingFactor(hwnd));
  }

  // Zero Width
  {
    const CPoint kClientOffset(0, 0);
    const CSize kClientSize(0, 200);
    const CRect kWindowRect(1000, 500, 1000, 700);

    HWND hwnd = nullptr;
    LayoutManager layout_mgr(CreateWindowEmulator(
        kWindowRect, kClientOffset, kClientSize, kScalingFactor, &hwnd));

    ASSERT_DOUBLE_EQ(kScalingFactor, layout_mgr.GetScalingFactor(hwnd));
  }

  // Zero Height
  {
    const CPoint kClientOffset(0, 0);
    const CSize kClientSize(100, 0);
    const CRect kWindowRect(1000, 500, 1100, 500);
    HWND hwnd = nullptr;
    LayoutManager layout_mgr(CreateWindowEmulator(
        kWindowRect, kClientOffset, kClientSize, kScalingFactor, &hwnd));

    ASSERT_DOUBLE_EQ(kScalingFactor, layout_mgr.GetScalingFactor(hwnd));
  }

  // Zero Size
  {
    const CPoint kClientOffset(0, 0);
    const CSize kClientSize(0, 0);
    const CRect kWindowRect(1000, 500, 1000, 500);
    HWND hwnd = nullptr;
    LayoutManager layout_mgr(CreateWindowEmulator(
        kWindowRect, kClientOffset, kClientSize, kScalingFactor, &hwnd));

    // If the window size is zero, the result should be fallen back 1.0.
    ASSERT_DOUBLE_EQ(1.0, layout_mgr.GetScalingFactor(hwnd));
  }
}

TEST(Win32RendererUtilTest, WindowPositionEmulatorTest) {
  const CPoint kClientOffset(8, 42);
  const CSize kClientSize(100, 200);
  const CRect kWindowRect(1000, 500, 1116, 750);

  const CPoint kInnerPoint(1100, 600);
  const CPoint kOuterPoint(10, 300);
  const CRect kInnerRect(1100, 600, 1070, 630);
  const CRect kOuterRect(10, 300, 1110, 630);

  // Check DPI scale: 100%
  {
    std::unique_ptr<WindowPositionEmulator> emulator(
        WindowPositionEmulator::Create());
    const HWND hwnd =
        emulator->RegisterWindow(kWindowRect, kClientOffset, kClientSize, 1.0);

    CRect rect;
    CPoint point;

    // You cannot pass nullptr to |window_handle|.
    EXPECT_FALSE(emulator->IsWindow(nullptr));
    EXPECT_FALSE(emulator->GetWindowRect(nullptr, &rect));
    EXPECT_FALSE(emulator->GetClientRect(nullptr, &rect));
    EXPECT_FALSE(emulator->ClientToScreen(nullptr, &point));

    EXPECT_TRUE(emulator->GetWindowRect(hwnd, &rect));
    EXPECT_EQ(rect, kWindowRect);

    EXPECT_TRUE(emulator->GetClientRect(hwnd, &rect));
    EXPECT_EQ(ToCRect(rect), CRect(CPoint(0, 0), kClientSize));

    point = CPoint(0, 0);
    EXPECT_TRUE(emulator->ClientToScreen(hwnd, &point));
    EXPECT_EQ(point, kWindowRect.TopLeft() + kClientOffset);
  }

  // Interestingly, the following results are independent of DPI scaling.
  {
    std::unique_ptr<WindowPositionEmulator> emulator(
        WindowPositionEmulator::Create());
    const HWND hwnd =
        emulator->RegisterWindow(kWindowRect, kClientOffset, kClientSize, 10.0);

    CRect rect;
    CPoint point;

    // You cannot pass nullptr to |window_handle|.
    EXPECT_FALSE(emulator->IsWindow(nullptr));
    EXPECT_FALSE(emulator->GetWindowRect(nullptr, &rect));
    EXPECT_FALSE(emulator->GetClientRect(nullptr, &rect));
    EXPECT_FALSE(emulator->ClientToScreen(nullptr, &point));

    EXPECT_TRUE(emulator->GetWindowRect(hwnd, &rect));
    EXPECT_EQ(rect, kWindowRect);

    EXPECT_TRUE(emulator->GetClientRect(hwnd, &rect));
    EXPECT_EQ(ToCRect(rect), CRect(CPoint(0, 0), kClientSize));

    point = CPoint(0, 0);
    EXPECT_TRUE(emulator->ClientToScreen(hwnd, &point));
    EXPECT_EQ(point, kWindowRect.TopLeft() + kClientOffset);
  }
}

// How |LayoutManager| works for TSF Mozc isn't that complicated.
//
// TSF Mozc sends |RendererCommand::Update| only when |composition_target|
// is available, and |composition_target| is sufficient for |LayoutManager| to
// determine all the UI positions.
TEST(Win32RendererUtilTest, TSF_NormalDPI) {
  const CRect kWindowRect(507, 588, 1024, 698);
  const CPoint kClientOffset(10, 12);
  const CSize kClientSize(517, 110);
  constexpr double kScaleFactor = 1.0;

  HWND hwnd = nullptr;
  LayoutManager layout_mgr(CreateWindowEmulator(
      kWindowRect, kClientOffset, kClientSize, kScaleFactor, &hwnd));

  ApplicationInfo app_info;

  AppInfoUtil::SetBasicApplicationInfo(
      &app_info, hwnd,
      ApplicationInfo::ShowCandidateWindow | ApplicationInfo::ShowSuggestWindow,
      ApplicationInfo::TSF);
  AppInfoUtil::SetCompositionTarget(&app_info, 0, 86, 122, 20, 83, 119, 109,
                                    525);

  IndicatorWindowLayout indicator_layout;
  EXPECT_TRUE(layout_mgr.LayoutIndicatorWindow(app_info, &indicator_layout));
  EXPECT_EQ(ToCRect(indicator_layout.window_rect), CRect(86, 122, 87, 142));
  EXPECT_FALSE(indicator_layout.is_vertical);

  CandidateWindowLayout candidate_window_layout;
  EXPECT_TRUE(
      layout_mgr.LayoutCandidateWindow(app_info, &candidate_window_layout));
  EXPECT_EXCLUDE_CANDIDATE_WINDOW_LAYOUT(86, 142, 86, 122, 87, 142,
                                         candidate_window_layout);
}

// How |LayoutManager| works for TSF Mozc isn't that complicated.
//
// TSF Mozc sends |RendererCommand::Update| only when |composition_target|
// is available, and |composition_target| is sufficient for |LayoutManager| to
// determine all the UI positions.
TEST(Win32RendererUtilTest, TSF_HighDPI) {
  const CRect kWindowRect(507, 588, 1024, 698);
  const CPoint kClientOffset(10, 12);
  const CSize kClientSize(517, 110);
  constexpr double kScaleFactor = 2.0;

  HWND hwnd = nullptr;
  LayoutManager layout_mgr(CreateWindowEmulator(
      kWindowRect, kClientOffset, kClientSize, kScaleFactor, &hwnd));

  ApplicationInfo app_info;

  AppInfoUtil::SetBasicApplicationInfo(
      &app_info, hwnd,
      ApplicationInfo::ShowCandidateWindow | ApplicationInfo::ShowSuggestWindow,
      ApplicationInfo::TSF);
  AppInfoUtil::SetCompositionTarget(&app_info, 0, 86, 122, 20, 83, 119, 109,
                                    525);

  IndicatorWindowLayout indicator_layout;
  EXPECT_TRUE(layout_mgr.LayoutIndicatorWindow(app_info, &indicator_layout));
  EXPECT_EQ(ToCRect(indicator_layout.window_rect), CRect(172, 244, 174, 284));
  EXPECT_FALSE(indicator_layout.is_vertical);

  // The independent insertion point uses the same DPI transform. Candidate
  // geometry below must still use the original composition target.
  auto* caret = app_info.mutable_indicator_info()->mutable_caret_origin();
  caret->set_x(98);
  caret->set_y(130);
  EXPECT_TRUE(layout_mgr.LayoutIndicatorWindow(app_info, &indicator_layout));
  EXPECT_EQ(ToCRect(indicator_layout.window_rect), CRect(196, 260, 198, 300));

  CandidateWindowLayout candidate_window_layout;
  EXPECT_TRUE(
      layout_mgr.LayoutCandidateWindow(app_info, &candidate_window_layout));
  EXPECT_EXCLUDE_CANDIDATE_WINDOW_LAYOUT(172, 284, 172, 244, 174, 284,
                                         candidate_window_layout);
}

namespace {

// Explicit screen origins exercise fallback mapping independently of the
// emulator's primary-monitor-only scaling model.
class OffsetWindowPosition : public WindowPositionInterface {
 public:
  OffsetWindowPosition(RECT logical, RECT physical, bool available = true)
      : logical_(logical), physical_(physical), available_(available) {}
  bool LogicalToPhysicalPoint(HWND, const POINT&, POINT*) override {
    return false;  // Native boundary/API failure.
  }
  bool GetWindowRect(HWND, RECT* rect) override {
    *rect = logical_;
    return available_;
  }
  bool GetWindowRectInPhysicalCoords(HWND, RECT* rect) override {
    *rect = physical_;
    return available_;
  }
  bool GetClientRect(HWND, RECT*) override { return false; }
  bool ClientToScreen(HWND, POINT*) override { return false; }
  bool IsWindow(HWND) override { return available_; }
  HWND GetRootWindow(HWND hwnd) override { return hwnd; }

 private:
  RECT logical_;
  RECT physical_;
  bool available_;
};

class TestDpiContext {
 public:
  explicit TestDpiContext(DPI_AWARENESS_CONTEXT context)
      : old_(::SetThreadDpiAwarenessContext(context)) {}
  ~TestDpiContext() {
    if (old_ != nullptr) ::SetThreadDpiAwarenessContext(old_);
  }
  bool valid() const { return old_ != nullptr; }

 private:
  DPI_AWARENESS_CONTEXT old_;
};

class TestWindow {
 public:
  explicit TestWindow(HWND hwnd) : hwnd_(hwnd) {}
  ~TestWindow() {
    if (hwnd_) ::DestroyWindow(hwnd_);
  }
  HWND get() const { return hwnd_; }

 private:
  HWND hwnd_;
};

}  // namespace

TEST(Win32RendererUtilTest, FallbackAtNonzeroAndNegativeOrigins) {
  for (const int percent : {100, 125, 150, 200}) {
    for (const int origin : {-2400, 1600}) {
      SCOPED_TRACE(::testing::Message() << percent << "% origin=" << origin);
      const CRect logical(origin + 100, 300, origin + 900, 700);
      const CRect physical(origin + 100, 450, origin + 100 + 8 * percent,
                           450 + 4 * percent);
      LayoutManager layout(
          std::make_unique<OffsetWindowPosition>(logical, physical));
      CPoint result;
      layout.GetPointInPhysicalCoords(
          nullptr, CPoint(logical.left - 20, logical.top + 500), &result);
      EXPECT_EQ(result, CPoint(physical.left - percent / 5,
                               physical.top + 5 * percent));
      EXPECT_DOUBLE_EQ(layout.GetScalingFactor(nullptr), percent / 100.0);
    }
  }
}

TEST(Win32RendererUtilTest, FallbackFailurePreservesInput) {
  LayoutManager unavailable(std::make_unique<OffsetWindowPosition>(
      CRect(0, 0, 100, 100), CRect(0, 0, 150, 150), false));
  LayoutManager empty(std::make_unique<OffsetWindowPosition>(
      CRect(7, 9, 7, 9), CRect(10, 14, 10, 14)));
  for (const LayoutManager* layout : {&unavailable, &empty}) {
    CPoint result;
    layout->GetPointInPhysicalCoords(nullptr, CPoint(-17, 234), &result);
    EXPECT_EQ(result, CPoint(-17, 234));
    EXPECT_DOUBLE_EQ(layout->GetScalingFactor(nullptr), 1.0);
  }
}

TEST(Win32RendererUtilTest, NativeDpiContextsAndWindowBoundaries) {
  const TestDpiContext caller(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  ASSERT_TRUE(caller.valid());
  const auto caller_context = ::GetThreadDpiAwarenessContext();
  for (const auto target_context :
       {DPI_AWARENESS_CONTEXT_UNAWARE, DPI_AWARENESS_CONTEXT_SYSTEM_AWARE,
        DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2}) {
    HWND hwnd;
    {
      const TestDpiContext target(target_context);
      ASSERT_TRUE(target.valid());
      hwnd = ::CreateWindowExW(
          WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED, L"STATIC", L"",
          WS_POPUP | WS_DISABLED, 1004, 603, 552, 185, nullptr, nullptr,
          ::GetModuleHandle(nullptr), nullptr);
    }
    const TestWindow window(hwnd);
    ASSERT_NE(hwnd, nullptr);
    ASSERT_TRUE(::SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA));
    ::ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    CPoint logical_origin(0, 0);
    CRect logical_client;
    {
      const TestDpiContext target(target_context);
      ASSERT_TRUE(::ClientToScreen(hwnd, &logical_origin));
      ASSERT_TRUE(::GetClientRect(hwnd, &logical_client));
    }
    CPoint physical_origin(0, 0);
    CRect physical_client;
    ASSERT_TRUE(::ClientToScreen(hwnd, &physical_origin));
    ASSERT_TRUE(::GetClientRect(hwnd, &physical_client));
    ASSERT_GT(logical_client.Width(), 0);
    const double scale =
        static_cast<double>(physical_client.Width()) / logical_client.Width();
    LayoutManager layout;
    // The expected mapping uses independently measured client origins/sizes,
    // including points rejected by LogicalToPhysicalPointForPerMonitorDPI.
    for (const CPoint offset :
         {CPoint(0, 0), CPoint(84, 50),
          CPoint(logical_client.Width() - 1, logical_client.Height() - 1),
          CPoint(-20, -20),
          CPoint(logical_client.Width() + 20, logical_client.Height() + 20)}) {
      CPoint result;
      layout.GetPointInPhysicalCoords(hwnd, logical_origin + offset, &result);
      EXPECT_NEAR(result.x, physical_origin.x + offset.x * scale, 1.0);
      EXPECT_NEAR(result.y, physical_origin.y + offset.y * scale, 1.0);
      EXPECT_TRUE(::AreDpiAwarenessContextsEqual(
          ::GetThreadDpiAwarenessContext(), caller_context));
    }
    ApplicationInfo app_info;
    AppInfoUtil::SetBasicApplicationInfo(&app_info, hwnd,
                                         ApplicationInfo::ShowCandidateWindow,
                                         ApplicationInfo::TSF);
    AppInfoUtil::SetCompositionTarget(
        &app_info, 0, logical_origin.x + 84, logical_origin.y + 50, 12,
        logical_origin.x, logical_origin.y,
        logical_origin.x + logical_client.Width(),
        logical_origin.y + logical_client.Height());
    CandidateWindowLayout candidate;
    ASSERT_TRUE(layout.LayoutCandidateWindow(app_info, &candidate));
    EXPECT_NEAR(candidate.position().x, physical_origin.x + 84 * scale, 1.0);
    EXPECT_NEAR(candidate.position().y, physical_origin.y + 62 * scale, 1.0);
    EXPECT_NEAR(layout.GetScalingFactor(hwnd), scale, 0.01);
    EXPECT_TRUE(::AreDpiAwarenessContextsEqual(::GetThreadDpiAwarenessContext(),
                                               caller_context));
  }
  LayoutManager layout;
  CPoint result;
  layout.GetPointInPhysicalCoords(nullptr, CPoint(11, 23), &result);
  EXPECT_EQ(result, CPoint(11, 23));
  EXPECT_TRUE(::AreDpiAwarenessContextsEqual(::GetThreadDpiAwarenessContext(),
                                             caller_context));
}

}  // namespace win32
}  // namespace renderer
}  // namespace mozc

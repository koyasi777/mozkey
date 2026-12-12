#include "renderer/win32/candidate_selection_layout.h"

#include <iterator>
#include <string_view>

#include "base/coordinates.h"
#include "renderer/candidate_color_presets.h"
#include "testing/gunit.h"

namespace mozc::renderer::win32 {
namespace {

void ExpectRect(const Rect& rect, int x, int y, int w, int h) {
  EXPECT_EQ(rect.Left(), x);
  EXPECT_EQ(rect.Top(), y);
  EXPECT_EQ(rect.Width(), w);
  EXPECT_EQ(rect.Height(), h);
}

TEST(CandidateSelectionLayoutTest, HorizontalAccentRespectsTextGutter) {
  const auto g = MakeCandidateSelectionGeometry(
      Rect(1, 1, 200, 36), false, 13, 3, 2, 2, 3, 1, 5);
  ExpectRect(g.background, 4, 3, 194, 32);
  ExpectRect(g.accent, 6, 9, 3, 20);
  EXPECT_EQ(g.radius, 5);
  EXPECT_TRUE(g.accent.Right() + 1 <= 13);
}

TEST(CandidateSelectionLayoutTest, VerticalAccentRespectsTopPadding) {
  const auto g = MakeCandidateSelectionGeometry(
      Rect(50, 1, 36, 150), true, 8, 1, 1, 2, 3, 1, 5);
  ExpectRect(g.background, 51, 2, 34, 148);
  ExpectRect(g.accent, 58, 4, 20, 3);
  EXPECT_EQ(g.radius, 5);
  EXPECT_TRUE(g.accent.Bottom() + 1 <= 8);
}

TEST(CandidateSelectionLayoutTest, InsufficientSpaceShrinksOrOmitsAccent) {
  const Rect body(0, 0, 30, 20);
  auto g = MakeCandidateSelectionGeometry(body, false, 6, 2, 1, 2, 3, 1, 5);
  EXPECT_EQ(g.accent.Width(), 1);
  g = MakeCandidateSelectionGeometry(body, false, 5, 2, 1, 2, 3, 1, 5);
  EXPECT_TRUE(g.accent.IsRectEmpty());
  EXPECT_FALSE(g.background.IsRectEmpty());
}

TEST(CandidateSelectionLayoutTest, DegenerateRectanglesAreSafe) {
  auto g = MakeCandidateSelectionGeometry(
      Rect(), false, 0, 3, 2, 2, 3, 1, 5);
  EXPECT_TRUE(g.background.IsRectEmpty());
  EXPECT_TRUE(g.accent.IsRectEmpty());
  g = MakeCandidateSelectionGeometry(
      Rect(0, 0, 1, 1), true, 1, 100, 100, 2, 3, 1, 100);
  ExpectRect(g.background, 0, 0, 1, 1);
  EXPECT_TRUE(g.accent.IsRectEmpty());
  EXPECT_EQ(g.radius, 0);
}

TEST(CandidateSelectionLayoutTest, PreviewUsesExpandedBackground) {
  const auto horizontal = MakeCandidateSelectionGeometry(
      Rect(1, 1, 200, 40), false, 17, 3, 2, 3, 5, 2, 9);
  ExpectRect(horizontal.background, 4, 3, 194, 36);
  ExpectRect(horizontal.accent, 7, 10, 5, 22);
  EXPECT_EQ(horizontal.radius, 7);
  const auto vertical = MakeCandidateSelectionGeometry(
      Rect(50, 1, 36, 150), true, 12, 0, 2, 3, 5, 2, 9);
  ExpectRect(vertical.background, 50, 3, 36, 146);
  ExpectRect(vertical.accent, 57, 6, 22, 4);
  EXPECT_EQ(vertical.radius, 7);
}

TEST(CandidateSelectionLayoutTest, ExactCenterForOddAndEvenExtents) {
  for (bool vertical : {false, true}) {
    for (int cross = 4; cross <= 256; ++cross) {
      const Rect body = vertical ? Rect(7, 13, cross, 180)
                                 : Rect(7, 13, 180, cross);
      const int text_start = vertical ? 30 : 24;
      const auto g = MakeCandidateSelectionGeometry(
          body, vertical, text_start, 0, 0, 2, 3, 1, 20);
      EXPECT_FALSE(g.accent.IsRectEmpty());
      const int bg_start = vertical ? g.background.Left() : g.background.Top();
      const int bg_end = vertical ? g.background.Right() : g.background.Bottom();
      const int start = vertical ? g.accent.Left() : g.accent.Top();
      const int end = vertical ? g.accent.Right() : g.accent.Bottom();
      EXPECT_EQ(start - bg_start, bg_end - end);
      EXPECT_TRUE(start - bg_start >= g.radius);
      EXPECT_TRUE((vertical ? g.accent.Bottom() : g.accent.Right()) + 1 <=
                  text_start);
    }
  }
}

TEST(CandidateSelectionLayoutTest, AccentPreservesReadableThemeColor) {
  EXPECT_EQ(ResolveSelectionAccent(0x85afe5, 0x242b34), 0x85afe5u);
  EXPECT_EQ(ResolveSelectionAccent(0x805000, 0xf8f4ee), 0x805000u);
}

TEST(CandidateSelectionLayoutTest, AccentCorrectsLowContrastInBothDirections) {
  for (uint32_t bg : {0x242b34u, 0xf4f4f4u, 0x777777u}) {
    const uint32_t accent = ResolveSelectionAccent(bg, bg);
    EXPECT_TRUE(SelectionContrast(SelectionLuminance(accent),
                                  SelectionLuminance(bg)) >= 4.0);
  }
  const uint32_t accent = ResolveSelectionAccent(0x444d58, 0x242b34);
  EXPECT_TRUE(SelectionContrast(SelectionLuminance(accent),
                                SelectionLuminance(0x242b34)) >= 4.0);
}

TEST(CandidateSelectionLayoutTest, ChromeContrastPreservesReadableColors) {
  for (double contrast : {1.5, 1.7, 3.0, 4.0}) {
    for (uint32_t bg : {0x181c1fu, 0xf8f8f8u, 0x777777u, 0x242b34u}) {
      for (uint32_t preferred : {bg, 0x434950u, 0x748395u, 0x000000u,
                                 0xffffffu}) {
        const uint32_t corrected = ResolveSelectionContrastColor(
            preferred, bg, contrast);
        EXPECT_TRUE(SelectionContrast(SelectionLuminance(corrected),
                                      SelectionLuminance(bg)) >= contrast);
        if (SelectionContrast(SelectionLuminance(preferred),
                              SelectionLuminance(bg)) >= contrast) {
          EXPECT_EQ(corrected, preferred);
        }
      }
    }
  }
}

TEST(CandidateSelectionLayoutTest, PresentationSpacingDefaultsAndClamp) {
  namespace appearance = candidate_appearance;
  using Mode = appearance::SelectionMode;
  for (double scale : {1.0, 1.25, 1.5, 2.0, 3.0}) {
    for (int base : {0, 1, 4, 20}) {
      EXPECT_EQ(appearance::AdjustCandidateSpacing(base, 0, scale, Mode::kAccent), base);
      EXPECT_EQ(appearance::AdjustCandidateSpacing(base, 0, scale, Mode::kBackground), base);
      EXPECT_GE(appearance::AdjustCandidateSpacing(base, -1000, scale, Mode::kAccent), 0);
      EXPECT_EQ(appearance::AdjustCandidateSpacing(base, 1000, scale, Mode::kAccent),
                base + static_cast<int>(std::lround(8 * scale)));
      EXPECT_GE(appearance::AdjustCandidateSpacing(base, -1000, scale, Mode::kOutline),
                2 * static_cast<int>(std::lround(scale)));
      EXPECT_EQ(appearance::CandidateSelectionHorizontalPadding(base, scale, Mode::kAccent), base);
      EXPECT_GE(appearance::CandidateSelectionHorizontalPadding(base, scale, Mode::kOutline),
                static_cast<int>(std::lround(2 * scale)) +
                    static_cast<int>(std::lround(scale)));
    }
  }
  EXPECT_EQ(Mode::kAccent, appearance::NormalizeSelectionMode(-1));
  EXPECT_EQ(Mode::kAccent, appearance::NormalizeSelectionMode(99));
  EXPECT_EQ(Mode::kBackground, appearance::NormalizeSelectionMode(1));
  EXPECT_EQ(Mode::kOutline, appearance::NormalizeSelectionMode(2));
}

TEST(CandidateSelectionLayoutTest, OutlineInteriorIsBoundedAndAccentIsOptional) {
  for (bool vertical : {false, true}) {
    for (int w : {1, 2, 3, 10, 80}) {
      for (int h : {1, 2, 3, 10, 80}) {
        const auto outer = MakeCandidateSelectionGeometry(
            Rect(4, 5, w, h), vertical, 14, 1, 1, 2, 0, 1, 6);
        EXPECT_TRUE(outer.accent.IsRectEmpty());
        for (int stroke : {0, 1, 3, 20}) {
          const auto inner = candidate_appearance::MakeCandidateSelectionInterior(outer, stroke);
          EXPECT_FALSE(inner.background.IsRectEmpty());
          EXPECT_GE(inner.background.Left(), outer.background.Left());
          EXPECT_GE(inner.background.Top(), outer.background.Top());
          EXPECT_LE(inner.background.Right(), outer.background.Right());
          EXPECT_LE(inner.background.Bottom(), outer.background.Bottom());
          EXPECT_LE(inner.radius, outer.radius);
        }
      }
    }
  }
}

TEST(CandidateSelectionLayoutTest, CalibratedStandardSpacingPerWritingDirection) {
  namespace a = candidate_appearance;
  using Mode = a::SelectionMode;
  for (double scale : {1.0, 1.25, 1.5, 2.0, 3.0}) {
    for (int base : {0, 2, 4, 12}) {
      for (auto mode : {Mode::kAccent, Mode::kBackground, Mode::kOutline}) {
        EXPECT_EQ(a::AdjustCandidateSpacing(base, 0, scale, mode,
                      a::CandidateStandardSpacingAdjustment(false, true)),
                  a::AdjustCandidateSpacing(base, -2, scale, mode));
        EXPECT_EQ(a::AdjustCandidateSpacing(base, 0, scale, mode,
                      a::CandidateStandardSpacingAdjustment(true, true)),
                  a::AdjustCandidateSpacing(base, 1, scale, mode));
        for (bool vertical : {false, true}) {
          EXPECT_EQ(a::AdjustCandidateSpacing(base, 0, scale, mode,
                        a::CandidateStandardSpacingAdjustment(vertical, false)),
                    a::AdjustCandidateSpacing(base, 0, scale, mode));
        }
        EXPECT_GE(a::AdjustCandidateSpacing(base, -4, scale, mode, -2), 0);
        EXPECT_EQ(a::AdjustCandidateSpacing(base, 8, scale, mode, 1),
                  base + static_cast<int>(std::lround(9 * scale)));
      }
    }
  }
}

TEST(CandidateSelectionLayoutTest, NewColorPresetsMeetContrastTargets) {
  namespace a = candidate_appearance;
  const auto ratio = [](uint32_t x, uint32_t y) {
    return a::SelectionContrast(a::SelectionLuminance(x), a::SelectionLuminance(y));
  };
  EXPECT_EQ(std::size(a::kCandidateColorPresets), 26u);
  int standard = 0;
  for (const auto& preset : a::kCandidateColorPresets) {
    EXPECT_FALSE(std::string_view(preset.english).empty());
    EXPECT_FALSE(std::string_view(preset.japanese).empty());
    const auto& p = preset.palette;
    if (preset.standard) {
      ++standard;
      // Legacy palettes are intentionally unchanged; runtime repairs their chrome.
      continue;
    }
    EXPECT_GE(ratio(p.text_color, p.background_color), 7.0);
    EXPECT_GE(ratio(p.text_color, p.selected_background_color), 7.0);
    EXPECT_GE(ratio(p.shortcut_text_color, p.shortcut_background_color), 4.5);
    EXPECT_GE(ratio(p.shortcut_text_color, p.selected_background_color), 4.5);
    EXPECT_GE(ratio(p.description_text_color, p.background_color), 4.5);
    EXPECT_GE(ratio(p.description_text_color, p.selected_background_color), 4.5);
    EXPECT_GE(ratio(p.footer_text_color, p.footer_background_color), 4.5);
    EXPECT_GE(ratio(p.selected_border_color, p.selected_background_color), 4.0);
    EXPECT_GE(ratio(p.border_color, p.background_color), 1.7);
    EXPECT_GE(ratio(p.footer_border_color, p.footer_background_color), 1.5);
    EXPECT_GE(ratio(p.scrollbar_indicator_color, p.scrollbar_background_color), 3.0);
  }
  EXPECT_EQ(standard, 2);
}

TEST(CandidateSelectionLayoutTest, PresetsRoundTripAllFourteenColors) {
  namespace a = candidate_appearance;
  for (int i = 0; i < static_cast<int>(std::size(a::kCandidateColorPresets)); ++i) {
    const auto& preset = a::kCandidateColorPresets[i];
    const auto& p = preset.palette;
    EXPECT_EQ(i, a::FindCandidateColorPreset(p, preset.selection_color));
    EXPECT_EQ(i, a::FindCandidateColorPreset(p));
    EXPECT_EQ(i, a::FindRubyColorPreset(p.background_color, p.text_color,
                                       p.border_color));
    // Editing any one of the 14 values must detach the name, including black.
    auto changed = p;
    uint32_t* fields[] = {
        &changed.background_color, &changed.text_color,
        &changed.selected_background_color, &changed.selected_border_color,
        &changed.border_color, &changed.shortcut_text_color,
        &changed.shortcut_background_color, &changed.description_text_color,
        &changed.footer_text_color, &changed.footer_background_color,
        &changed.footer_border_color, &changed.scrollbar_background_color,
        &changed.scrollbar_indicator_color};
    for (auto* field : fields) {
      *field ^= 1;
      EXPECT_EQ(-1, a::FindCandidateColorPreset(changed, preset.selection_color));
      *field ^= 1;
      EXPECT_EQ(i, a::FindCandidateColorPreset(changed, preset.selection_color));
    }
    EXPECT_EQ(-1, a::FindCandidateColorPreset(p, preset.selection_color ^ 1));
    EXPECT_EQ(-1, a::FindCandidateColorPreset(p, 0u));
    EXPECT_EQ(-1, a::FindRubyColorPreset(p.background_color ^ 1, p.text_color,
                                        p.border_color));
    EXPECT_EQ(-1, a::FindRubyColorPreset(p.background_color, p.text_color ^ 1,
                                        p.border_color));
    EXPECT_EQ(-1, a::FindRubyColorPreset(p.background_color, p.text_color,
                                        p.border_color ^ 1));
    EXPECT_EQ(i, a::FindCandidateColorPreset(p, preset.selection_color));
  }
}

}  // namespace
}  // namespace mozc::renderer::win32

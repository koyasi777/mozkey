#ifndef MOZC_RENDERER_CANDIDATE_COLOR_PRESETS_H_
#define MOZC_RENDERER_CANDIDATE_COLOR_PRESETS_H_

#include <array>
#include <cstdint>
#include <iterator>
#include <optional>

namespace mozc::renderer::candidate_appearance {

// Existing 13 custom palette colors, in 0xRRGGBB. The Windows selection
// decoration is stored separately in CandidatePresentation.
struct CandidateWindowPaletteDefaults {
  uint32_t background_color;
  uint32_t text_color;
  uint32_t selected_background_color;
  uint32_t selected_border_color;
  uint32_t border_color;
  uint32_t shortcut_text_color;
  uint32_t shortcut_background_color;
  uint32_t description_text_color;
  uint32_t footer_text_color;
  uint32_t footer_background_color;
  uint32_t footer_border_color;
  uint32_t scrollbar_background_color;
  uint32_t scrollbar_indicator_color;
};

inline constexpr CandidateWindowPaletteDefaults kLightCandidatePalette = {
    0xffffff, 0x000000, 0xd1eaff, 0x7facdd, 0x969696,
    0x777777, 0xf3f4ff, 0x888888, 0x4c4c4c, 0xffffff,
    0x606060, 0xe0e0e0, 0x7590b8};

inline constexpr CandidateWindowPaletteDefaults kDarkCandidatePalette = {
    0x181b20, 0xe6edf3, 0x242b34, 0x3f4b59, 0x323840,
    0x96a0aa, 0x181b20, 0x8b949e, 0xb7c0c9, 0x161a1f,
    0x2a3037, 0x1d2228, 0x4b5766};

struct CandidateColorPreset {
  const char* english;
  const char* japanese;
  CandidateWindowPaletteDefaults palette;
  bool standard;
  // Use the original preferred color to preserve C3 rendering. The renderer
  // still corrects contrast against the selection background.
  uint32_t selection_color = palette.selected_border_color;
};

inline constexpr CandidateColorPreset kCandidateColorPresets[] = {
    {"Standard Light", "標準・ライト", kLightCandidatePalette, true},
    {"Graphite Light", "墨色・ライト",
     {0xf4f4f5, 0x232429, 0xdcdde1, 0x555962, 0xbabcc0,
      0x606164, 0xebebed, 0x606164, 0x4d4e52, 0xf4f4f5,
      0xc8c9cc, 0xdfdfe1, 0x686c74}, false},
    {"Slate Light", "石板・ライト",
     {0xf0f4f8, 0x243346, 0xdce6f0, 0x435e7a, 0xb1beca,
      0x5d6873, 0xe8eff5, 0x5d6873, 0x4d5a6a, 0xf0f4f8,
      0xc1cad4, 0xdce1e6, 0x587089}, false},
    {"Ocean Light", "海色・ライト",
     {0xf1f8fc, 0x17354a, 0xd7edf9, 0x236488, 0xa7c2d1,
      0x586c79, 0xe7f4fb, 0x586c79, 0x435c6e, 0xf1f8fc,
      0xbacfdb, 0xdbe5ea, 0x3c7696}, false},
    {"Indigo Light", "藍色・ライト",
     {0xf5f6ff, 0x292e55, 0xe2e5fa, 0x4b52a0, 0xbabdde,
      0x63667f, 0xeef0fd, 0x63667f, 0x525677, 0xf5f6ff,
      0xc6c9e2, 0xe1e2ee, 0x5f66ab}, false},
    {"Lavender Light", "藤色・ライト",
     {0xfaf5ff, 0x43294f, 0xeee0f9, 0x77468e, 0xccb8d7,
      0x716079, 0xf5edfd, 0x716079, 0x685272, 0xfaf5ff,
      0xd5c5de, 0xe8e1ed, 0x875b9c}, false},
    {"Sakura Light", "桜色・ライト",
     {0xfff7fa, 0x4d2d3a, 0xf9e1eb, 0x9a4169, 0xdcb7c7,
      0x76636a, 0xfdeff4, 0x76636a, 0x715560, 0xfff7fa,
      0xe1c6d2, 0xede3e7, 0xa6577a}, false},
    {"Rose Light", "紅色・ライト",
     {0xfff4f3, 0x502e30, 0xfbe0dd, 0xa83c45, 0xe1b4b6,
      0x786263, 0xfdeceb, 0x786263, 0x735657, 0xfff4f3,
      0xe4c2c4, 0xeee0e0, 0xb2525a}, false},
    {"Amber Light", "琥珀・ライト",
     {0xfffaee, 0x4c361a, 0xf9e9bd, 0x8c5a16, 0xd3be9f,
      0x756754, 0xfdf4db, 0x756754, 0x705d44, 0xfffaee,
      0xdbccb2, 0xede6d9, 0x9a6d30}, false},
    {"Sepia Light", "セピア・ライト",
     {0xfaf4e8, 0x49392b, 0xede1ca, 0x826344, 0xcabbaa,
      0x6d6358, 0xf5eddd, 0x6d6358, 0x6c5e51, 0xfaf4e8,
      0xd3c8b7, 0xe8e1d5, 0x907458}, false},
    {"Matcha Light", "抹茶・ライト",
     {0xf5f8ed, 0x344426, 0xe5edcf, 0x5b7136, 0xb9c3a8,
      0x626b59, 0xeff4e2, 0x626b59, 0x5b684e, 0xf5f8ed,
      0xc6cdb7, 0xe2e6d9, 0x6d814c}, false},
    {"Forest Light", "深緑・ライト",
     {0xf0f8f2, 0x223e2e, 0xd9eddf, 0x32704b, 0xabc4b4,
      0x5a6c62, 0xe7f4eb, 0x5a6c62, 0x4b6355, 0xf0f8f2,
      0xbad0c2, 0xdbe5de, 0x49805f}, false},
    {"Teal Light", "青緑・ライト",
     {0xedf9f7, 0x173f3d, 0xd2eeea, 0x236d68, 0xa4c6c3,
      0x536d6b, 0xe3f5f2, 0x536d6b, 0x426462, 0xedf9f7,
      0xb4d0cd, 0xd8e6e4, 0x3b7e79}, false},
    {"Standard Dark", "標準・ダーク", kDarkCandidatePalette, true},
    {"Graphite Dark", "墨色・ダーク",
     {0x161719, 0xeceef0, 0x303236, 0xb0b5bd, 0x4c4e52,
      0xa1a3a5, 0x202124, 0xa1a3a5, 0xc1c3c5, 0x161719,
      0x3c3e42, 0x2b2c2e, 0x9ea2a9}, false},
    {"Slate Dark", "石板・ダーク",
     {0x161e29, 0xe5edf7, 0x2a3a50, 0xa4bad5, 0x485565,
      0x9da5af, 0x1e2938, 0x9da5af, 0xbcc4ce, 0x161e29,
      0x3a4554, 0x2b333e, 0x93a7c0}, false},
    {"Ocean Dark", "海色・ダーク",
     {0x10222f, 0xe1f1fa, 0x213c50, 0x8bc8e9, 0x3b5c70,
      0x98a9b3, 0x162c3c, 0x98a9b3, 0xb7c8d1, 0x10222f,
      0x2f4c5e, 0x253743, 0x7cb4d3}, false},
    {"Indigo Dark", "藍色・ダーク",
     {0x1b1d35, 0xe9eafa, 0x343858, 0xa9afff, 0x4d507c,
      0xa1a2b5, 0x242742, 0xa1a2b5, 0xc0c1d3, 0x1b1d35,
      0x3e4268, 0x303249, 0x989de7}, false},
    {"Lavender Dark", "藤色・ダーク",
     {0x281e35, 0xf1e7fb, 0x453152, 0xd5b0f5, 0x655178,
      0xaba1b6, 0x332540, 0xaba1b6, 0xc9bfd3, 0x281e35,
      0x534265, 0x3c3249, 0xc09ede}, false},
    {"Sakura Dark", "桜色・ダーク",
     {0x302129, 0xfae8f0, 0x513442, 0xf3a9cc, 0x745162,
      0xb3a2aa, 0x3d2832, 0xb3a2aa, 0xd2c0c8, 0x302129,
      0x614352, 0x44353d, 0xdc99b8}, false},
    {"Rose Dark", "紅色・ダーク",
     {0x321e21, 0xfbe8e8, 0x543137, 0xf3a3a7, 0x764d50,
      0xb5a1a2, 0x3f2529, 0xb5a1a2, 0xd3c0c0, 0x321e21,
      0x623f42, 0x463235, 0xdc9397}, false},
    {"Amber Dark", "琥珀・ダーク",
     {0x302719, 0xfbf0d9, 0x504023, 0xecca82, 0x72603e,
      0xb7ad9a, 0x3c301d, 0xb7ad9a, 0xd2c8b3, 0x302719,
      0x5f5033, 0x443b2c, 0xd5b675}, false},
    {"Sepia Dark", "セピア・ダーク",
     {0x29241e, 0xf4e8d5, 0x453b30, 0xd3b48e, 0x645645,
      0xafa597, 0x342d25, 0xafa597, 0xcbc1b0, 0x29241e,
      0x54483a, 0x3d3830, 0xbfa381}, false},
    {"Matcha Dark", "抹茶・ダーク",
     {0x242a1c, 0xeef2df, 0x3b492a, 0xc3d98f, 0x5c6744,
      0xaeb3a3, 0x2d3621, 0xaeb3a3, 0xc6cab8, 0x242a1c,
      0x4c5639, 0x383e30, 0xb0c481}, false},
    {"Forest Dark", "深緑・ダーク",
     {0x14261e, 0xe3f3e8, 0x284337, 0x9bd9b1, 0x436551,
      0x9caca2, 0x1c3128, 0x9caca2, 0xbacac0, 0x14261e,
      0x365343, 0x293a32, 0x8bc49f}, false},
    {"Teal Dark", "青緑・ダーク",
     {0x132b2d, 0xdff5f1, 0x264748, 0x8cdad0, 0x3d6866,
      0x9db2b0, 0x1a3637, 0x9db2b0, 0xb6cdca, 0x132b2d,
      0x315756, 0x273f41, 0x7dc5bc}, false},
};

// Match the editable RGB values, not the corrected on-screen colors.
inline constexpr std::array<uint32_t, 13> CandidatePaletteColors(
    const CandidateWindowPaletteDefaults& p) {
  return {p.background_color, p.text_color, p.selected_background_color,
          p.selected_border_color, p.border_color, p.shortcut_text_color,
          p.shortcut_background_color, p.description_text_color,
          p.footer_text_color, p.footer_background_color, p.footer_border_color,
          p.scrollbar_background_color, p.scrollbar_indicator_color};
}

// The optional argument is omitted by platforms that expose only 13 colors.
inline constexpr int FindCandidateColorPreset(
    const CandidateWindowPaletteDefaults& colors,
    std::optional<uint32_t> selection_color = std::nullopt) {
  const auto values = CandidatePaletteColors(colors);
  for (int i = 0; i < static_cast<int>(std::size(kCandidateColorPresets)); ++i) {
    const auto& preset = kCandidateColorPresets[i];
    if (values == CandidatePaletteColors(preset.palette) &&
        (!selection_color || *selection_color == preset.selection_color)) {
      return i;
    }
  }
  return -1;
}

inline constexpr int FindRubyColorPreset(uint32_t background, uint32_t text,
                                        uint32_t border) {
  for (int i = 0; i < static_cast<int>(std::size(kCandidateColorPresets)); ++i) {
    const auto& p = kCandidateColorPresets[i].palette;
    if (background == p.background_color && text == p.text_color &&
        border == p.border_color) {
      return i;
    }
  }
  return -1;
}

}  // namespace mozc::renderer::candidate_appearance

#endif  // MOZC_RENDERER_CANDIDATE_COLOR_PRESETS_H_

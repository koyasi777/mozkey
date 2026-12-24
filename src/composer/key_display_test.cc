// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "composer/key_display.h"

#include "base/port.h"
#include "testing/gunit.h"

namespace mozc::key_display {
namespace {

TEST(KeyDisplayTest, MacDistinguishesForwardAndBackwardDelete) {
  EXPECT_EQ(Format("Ctrl Delete", Style::kMac), "control fn delete");
  EXPECT_EQ(Format("Ctrl Backspace", Style::kMac), "control delete");
  EXPECT_EQ(Format(" Control   DEL ", Style::kMac), "control fn delete");
  EXPECT_EQ(Format("Ctrl BS", Style::kMac), "control delete");
  EXPECT_EQ(Format("Alt Delete", Style::kMac), "option fn delete");
  EXPECT_EQ(Format("Option Shift Backspace", Style::kMac), "option shift delete");
}

TEST(KeyDisplayTest, CommandIsNotOptionOrControl) {
  EXPECT_EQ(Format("Command k", Style::kMac), "command k");
  EXPECT_EQ(Format("LeftCommand k", Style::kMac), "left command k");
  EXPECT_EQ(Format("RightCommand LeftShift k", Style::kMac),
            "right command left shift k");
  EXPECT_EQ(Format("Meta k", Style::kMac), "option k");
  EXPECT_EQ(Format("Ctrl k", Style::kMac), "control k");
}

TEST(KeyDisplayTest, MacPreservesLiteralsAndModifierSides) {
  EXPECT_EQ(Format("Ctrl A", Style::kMac), "control A");
  EXPECT_EQ(Format("Ctrl a", Style::kMac), "control a");
  EXPECT_EQ(Format("Ctrl +", Style::kMac), "control +");
  EXPECT_EQ(Format("LeftCtrl RightShift F12", Style::kMac),
            "left control right shift F12");
  EXPECT_EQ(Format("Ctrl DeleteWord", Style::kMac), "control DeleteWord");
  EXPECT_EQ(Format("Shift PageDown", Style::kMac), "shift fn ↓");
  EXPECT_EQ(Format("Enter", Style::kMac), "return");
  EXPECT_EQ(Format("ESC", Style::kMac), "esc");
  EXPECT_EQ(Format("   ", Style::kMac), "");
}

TEST(KeyDisplayTest, MacFooterUsesShortLabelsOnlyForKeyNames) {
  EXPECT_EQ(Format("Ctrl Delete", Style::kMacFooter), "ctrl fn del");
  EXPECT_EQ(Format("Ctrl Backspace", Style::kMacFooter), "ctrl del");
  EXPECT_EQ(Format("Ctrl +", Style::kMacFooter), "ctrl +");
  EXPECT_EQ(Format("RightCommand k", Style::kMacFooter), "right command k");
}

TEST(KeyDisplayTest, CompactLabelsAreUnchanged) {
  EXPECT_EQ(Format("Ctrl Delete", Style::kCompact), "Ctrl+Del");
  EXPECT_EQ(Format("Ctrl Backspace", Style::kCompact), "Ctrl+Bksp");
  EXPECT_EQ(Format("Alt PageUp", Style::kCompact), "Alt+PgUp");
  EXPECT_EQ(Format("Shift Escape", Style::kCompact), "Shift+Esc");
}

TEST(KeyDisplayTest, NativeLabels) {
  EXPECT_EQ(EditorLabel("Ctrl Delete"),
            port::IsMacos() ? "control fn delete" : "Ctrl Delete");
  EXPECT_EQ(CandidateActionLabel("Ctrl Backspace", true),
            port::IsMacos() ? "ctrl delで履歴削除" : "Ctrl+Bkspで履歴削除");
  EXPECT_EQ(CandidateActionLabel("", false), "");
  if constexpr (port::IsMacos()) {
    EXPECT_EQ(DefaultCandidateActionLabel(false), "ctrl fn delで候補非表示");
    EXPECT_EQ(DefaultCandidateActionLabel(true), "ctrl fn delで履歴削除");
  }
}

}  // namespace
}  // namespace mozc::key_display

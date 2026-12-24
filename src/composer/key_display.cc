// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "composer/key_display.h"

#include <string>
#include <string_view>

#include "base/port.h"

namespace mozc::key_display {
namespace {

// Match KeyParser aliases case-insensitively. Preserve literal keys (including
// their case), unfamiliar tokens and the order chosen by the user.
std::string_view MacToken(std::string_view token, Style style) {
  if (token.size() <= 1) return token;
  std::string name(token);
  for (char& c : name) {
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  }
  const bool footer = style == Style::kMacFooter;
  if (name == "ctrl" || name == "control") return footer ? "ctrl" : "control";
  if (name == "alt" || name == "option" || name == "meta" ||
      name == "super" || name == "hyper") {
    return "option";
  }
  if (name == "shift") return "shift";
  if (name == "command") return "command";
  if (name == "leftcommand") return "left command";
  if (name == "rightcommand") return "right command";
  if (name == "leftctrl") return "left control";
  if (name == "rightctrl") return "right control";
  if (name == "leftalt") return "left option";
  if (name == "rightalt") return "right option";
  if (name == "leftshift") return "left shift";
  if (name == "rightshift") return "right shift";
  if (name == "delete" || name == "del") {
    return footer ? "fn del" : "fn delete";
  }
  if (name == "backspace" || name == "bs") {
    return footer ? "del" : "delete";
  }
  if (name == "enter" || name == "return") return "return";
  if (name == "escape" || name == "esc") return "esc";
  if (name == "space") return "space";
  if (name == "tab") return "tab";
  if (name == "left") return "←";
  if (name == "right") return "→";
  if (name == "up") return "↑";
  if (name == "down") return "↓";
  if (name == "home") return "fn ←";
  if (name == "end") return "fn →";
  if (name == "pageup") return "fn ↑";
  if (name == "pagedown") return "fn ↓";
  return token;
}

std::string_view CompactToken(std::string_view token) {
  if (token == "Control" || token == "control" || token == "Ctrl" ||
      token == "ctrl") {
    return "Ctrl";
  }
  if (token == "Delete" || token == "delete") return "Del";
  if (token == "Backspace" || token == "backspace") return "Bksp";
  if (token == "Escape" || token == "escape") return "Esc";
  if (token == "Insert" || token == "insert") return "Ins";
  if (token == "PageUp" || token == "pageup") return "PgUp";
  if (token == "PageDown" || token == "pagedown") return "PgDn";
  return token;
}

std::string WithAction(std::string label, bool deletable) {
  if (!label.empty()) {
    label += deletable ? "で履歴削除" : "で候補非表示";
  }
  return label;
}

}  // namespace

std::string Format(std::string_view binding, Style style) {
  std::string result;
  while (!binding.empty()) {
    const auto end = binding.find(' ');
    const auto token = binding.substr(0, end);
    if (!token.empty()) {
      const bool mac = style != Style::kCompact;
      if (!result.empty()) result.push_back(mac ? ' ' : '+');
      result.append(mac ? MacToken(token, style) : CompactToken(token));
    }
    if (end == std::string_view::npos) break;
    binding.remove_prefix(end + 1);
  }
  return result;
}

std::string CandidateActionLabel(std::string_view binding, bool deletable) {
  constexpr Style style = port::IsMacos() ? Style::kMacFooter : Style::kCompact;
  return WithAction(Format(binding, style), deletable);
}

std::string DefaultCandidateActionLabel(bool deletable) {
  if constexpr (port::IsChromeos()) {
    return WithAction("ctrl+search+backspace", deletable);
  }
  if constexpr (port::IsIos()) {
    return WithAction("control+fn+delete", deletable);
  }
  return CandidateActionLabel("Ctrl Delete", deletable);
}

}  // namespace mozc::key_display

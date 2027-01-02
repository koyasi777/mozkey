// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_IBUS_CANDIDATE_MENU_H_
#define MOZC_UNIX_IBUS_CANDIDATE_MENU_H_

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "unix/common/usage_pages.h"
#include "unix/ibus/ibus_header.h"

namespace mozc::unix_frontend {

// Match an exact chord after removing lock state in the native framework.
// Both frontends use the same logical Menu key. Keep Shift down transparent
// to a displayed menu until the next key decides the chord. A non-match (0)
// dismisses the prompt and still goes through normal key translation.
inline std::optional<uint32_t> CandidatePanelKey(
    config::Config::LinuxCandidateMenuKey binding, uint32_t sym, bool plain,
    bool shift_only) {
  if (binding == config::Config::MENU_KEY_OR_SHIFT_F10) {
    if (sym == IBUS_KEY_Shift_L || sym == IBUS_KEY_Shift_R) {
      return std::nullopt;
    }
    if (shift_only && sym == IBUS_KEY_F10) return IBUS_KEY_Menu;
  }
  if (!plain || (sym == IBUS_KEY_Menu &&
                 binding == config::Config::NO_CANDIDATE_MENU_KEY)) {
    return 0;
  }
  return sym;
}

// Shared X keysyms, just like KeyEventHandler. A choice holds a handle issued
// by the current native list, never an index into a future list. This object
// is built only for a menu key or while a menu is active, and lives one event.
template <class Handle>
struct CandidateMenu {
  struct Choice {
    Handle handle;
    std::string label;
  };
  std::optional<Choice> usage;
  std::optional<Choice> senses;
  std::optional<Choice> pin;
  std::optional<Choice> history;
  std::optional<Choice> hide;
  std::optional<Choice> reading;

  void AddCommand(int type, const Handle& handle, const std::string& label) {
    using Cmd = commands::SessionCommand;
    switch (type) {
      case Cmd::PIN_CANDIDATE:
      case Cmd::UNPIN_CANDIDATE:
        pin.emplace(handle, label);
        break;
      case Cmd::DELETE_CANDIDATE_FROM_HISTORY:
        history.emplace(handle, label);
        break;
      case Cmd::SUPPRESS_CANDIDATE:
        hide.emplace(handle, label);
        break;
    }
  }

  std::string Prompt() const {
    std::string result;
    const auto add = [&](const char* key, const auto& item) {
      if (!item) return;
      if (result.empty()) result = "Menu";
      result += key;
      result += item->label;
    };
    add("  U: ", usage);
    add("  S: ", senses);
    add("  P: ", pin);
    add("  D: ", history);
    add("  H: ", hide);
    add("  R: ", reading);
    return result;
  }

  const Choice* Match(uint32_t sym) const {
    if (sym == IBUS_KEY_u || sym == IBUS_KEY_U) return usage ? &*usage : nullptr;
    if (sym == IBUS_KEY_s || sym == IBUS_KEY_S) return senses ? &*senses : nullptr;
    if (sym == IBUS_KEY_p || sym == IBUS_KEY_P) return pin ? &*pin : nullptr;
    if (sym == IBUS_KEY_d || sym == IBUS_KEY_D) return history ? &*history : nullptr;
    if (sym == IBUS_KEY_h || sym == IBUS_KEY_H) return hide ? &*hide : nullptr;
    if (sym == IBUS_KEY_r || sym == IBUS_KEY_R) return reading ? &*reading : nullptr;
    return nullptr;
  }
};

// Previous/next *heading*, not previous/next page. On a continuation page,
// Up returns to the beginning of the current sense. These destinations also
// drive the native menus so a key cannot bypass page-scoped authorization.
struct UsageHeadings {
  std::optional<int> previous;
  std::optional<int> next;
};

inline UsageHeadings AdjacentHeadings(int page,
                                      const std::vector<int>& headings) {
  UsageHeadings result;
  const auto here = std::lower_bound(headings.begin(), headings.end(), page);
  if (here != headings.begin()) result.previous = *std::prev(here);
  auto next = here;
  if (next != headings.end() && *next == page) ++next;
  if (next != headings.end()) result.next = *next;
  return result;
}

// Nonnegative indices are usage pages and index pages. Reading pages
// descend from kReadingView so neither can be confused with the preview.
inline constexpr int kReadingView = -2;
inline constexpr int kPreviewView = -1;
constexpr int ReadingView(int offset) { return kReadingView - offset; }

// A null result leaves the candidate navigation and custom keymap untouched.
// -1 closes the usage. At either edge, consume the key without moving focus.
inline std::optional<int> UsagePage(uint32_t sym, int page, int count,
                                    const std::vector<int>& headings) {
  if (page < 0 || page >= count) return std::nullopt;
  switch (sym) {
    case IBUS_KEY_Menu:
    case IBUS_KEY_Escape:
      return -1;
    case IBUS_KEY_Home:
      return 0;
    case IBUS_KEY_End:
      return count - 1;
    case IBUS_KEY_Up:
    case IBUS_KEY_Down: {
      if (headings.empty()) return std::nullopt;
      const auto targets = AdjacentHeadings(page, headings);
      return (sym == IBUS_KEY_Up ? targets.previous : targets.next)
          .value_or(page);
    }
    case IBUS_KEY_Left:
    case IBUS_KEY_Page_Up:
      return page == 0 ? page : page - 1;
    case IBUS_KEY_Right:
    case IBUS_KEY_Page_Down:
      return page + 1 == count ? page : page + 1;
    default:
      return std::nullopt;
  }
}

// Keep normal candidate movement for a single reading page. A multi-page
// reading uses the same navigation as a gloss without sense headings.
inline std::optional<int> ReadingPage(uint32_t sym, int view, int count) {
  if (view > kReadingView) return std::nullopt;
  const int offset = kReadingView - view;
  if (offset >= count) return std::nullopt;
  if (sym == IBUS_KEY_Menu || sym == IBUS_KEY_Escape) return kPreviewView;
  if (count == 1) return std::nullopt;
  const auto page = UsagePage(sym, offset, count, {});
  if (!page) return std::nullopt;
  return ReadingView(*page);
}

// Append small index pages after the original usage pages. Display numbers
// are local to an explicitly opened index; digits everywhere else retain
// the user's candidate shortcuts. Heading offsets are from FormatUsage.
class SenseIndex {
 public:
  static constexpr int kRows = 9;

  explicit SenseIndex(const UsagePages& usage)
      : first(usage.text.size()), count(usage.headings.size()),
        last(first + (count + kRows - 1) / kRows - 1),
        headings_(usage.headings) {}
  bool Contains(int page) const { return page >= first && page <= last; }
  int Begin(int page) const { return (page - first) * kRows; }
  int End(int page) const { return std::min(Begin(page) + kRows, count); }

  std::string Arrows(int page) const {
    std::string result;
    if (page > first) result += "  ←";
    if (page < last) result += "  →";
    return result;
  }

  std::string Slots(int page) const {
    std::string slots;
    const int start = Begin(page);
    for (int i = start; i < End(page); ++i) {
      slots += " " + std::to_string(i - start + 1);
      if (start) slots += "→" + std::to_string(i + 1);
    }
    return slots;
  }

  // A sense may span several pages. Trust only the validated heading offsets.
  std::string Prefix(int page, const std::string& label) const {
    const auto next = std::upper_bound(headings_.begin(), headings_.end(), page);
    if (next == headings_.begin()) return {};
    return label + " " + std::to_string(next - headings_.begin()) + "/" +
           std::to_string(count) + "  ";
  }

  std::optional<int> Destination(uint32_t sym, int page,
                                 int reading_count) const {
    if (page <= kReadingView) return ReadingPage(sym, page, reading_count);
    if (!Contains(page)) return UsagePage(sym, page, first, headings_);
    if (sym >= IBUS_KEY_KP_0 && sym <= IBUS_KEY_KP_9) {
      sym = IBUS_KEY_0 + (sym - IBUS_KEY_KP_0);
    }
    if (sym >= IBUS_KEY_0 && sym <= IBUS_KEY_9) {
      const int slot = sym - IBUS_KEY_0;
      // An unused slot must not fall through to a candidate commit.
      if (!slot || slot > End(page) - Begin(page)) return page;
      return headings_[Begin(page) + slot - 1];
    }
    switch (sym) {
      case IBUS_KEY_Menu:
      case IBUS_KEY_Escape:
      case IBUS_KEY_Return:
      case IBUS_KEY_KP_Enter:
        return kPreviewView;
      case IBUS_KEY_Home:
        return first;
      case IBUS_KEY_End:
        return last;
      case IBUS_KEY_Left:
      case IBUS_KEY_Page_Up:
        return std::max(first, page - 1);
      case IBUS_KEY_Right:
      case IBUS_KEY_Page_Down:
        return std::min(last, page + 1);
      default:
        return std::nullopt;
    }
  }
  const int first;
  const int count;
  const int last;

 private:
  const std::vector<int>& headings_;
};

}  // namespace mozc::unix_frontend

#endif  // MOZC_UNIX_IBUS_CANDIDATE_MENU_H_

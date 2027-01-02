#include "session/zenz_context_selector.h"

#include <cstddef>
#include <string>

#include "absl/strings/string_view.h"
#include "base/strings/unicode.h"

namespace mozc::session {
namespace {

bool IsHorizontalBlank(absl::string_view c) {
  return c == " " || c == "\t" || c == "　";
}

bool IsLineBreak(absl::string_view c) { return c == "\r" || c == "\n"; }

bool IsSentenceTerminator(absl::string_view c) {
  return c == "。" || c == "！" || c == "？" || c == "!" || c == "?";
}

bool IsSentenceTrailingCloser(absl::string_view c) {
  return c == "」" || c == "』" || c == "）" || c == "］" || c == "】" ||
         c == "〉" || c == "》" || c == "”" || c == "’" || c == ")" ||
         c == "]" || c == "}";
}

}  // namespace

std::string ZenzContextSelector::SelectLeft(absl::string_view text,
                                            size_t max_chars) const {
  // Work backwards in the original bytes. If the budget ends in indentation,
  // inspect the rest of that whitespace run to decide whether to drop it.
  size_t start = text.size();
  size_t content_start = text.size();
  bool saw_break = false;
  bool next_is_lf = false;
  auto remaining = text;
  while (!remaining.empty() && (max_chars != 0 || content_start != start)) {
    const auto c = Utf8AsChars(remaining).back();
    remaining.remove_suffix(c.size());
    if (max_chars != 0) {
      start = remaining.size();
      --max_chars;
    }
    if (IsLineBreak(c)) {
      // CRLF is one logical break but consumes two scalar positions.
      if (!(c == "\r" && next_is_lf)) {
        if (saw_break) return std::string(text.substr(content_start));
        saw_break = true;
      }
    } else if (!IsHorizontalBlank(c)) {
      content_start = start;
      saw_break = false;
    }
    next_is_lf = c == "\n";
  }
  return std::string(text.substr(start));
}

std::string ZenzContextSelector::SelectRight(absl::string_view text,
                                             size_t max_chars) const {
  if (max_chars == 0) return {};
  // Keep a tentative break until the next nonblank or second logical break.
  // This also covers a blank line whose second break is beyond the budget.
  size_t end = 0;
  size_t first_break = text.npos;
  bool leading = true;
  bool previous_is_cr = false;
  bool closing = false;
  for (const auto c : Utf8AsChars(text)) {
    if (closing && !IsSentenceTerminator(c) && !IsSentenceTrailingCloser(c)) {
      break;
    }
    if (IsLineBreak(c)) {
      if (leading) return {};
      if (!(previous_is_cr && c == "\n")) {
        if (first_break != text.npos) {
          return std::string(text.substr(0, first_break));
        }
        first_break = end;
      }
    } else if (!IsHorizontalBlank(c)) {
      first_break = text.npos;
      leading = false;
      if (IsSentenceTerminator(c)) closing = true;
    }
    previous_is_cr = c == "\r";
    if (max_chars != 0) {
      end += c.size();
      --max_chars;
    }
    if (max_chars == 0 && !leading && first_break == text.npos) break;
  }
  return std::string(text.substr(0, end));
}

}  // namespace mozc::session

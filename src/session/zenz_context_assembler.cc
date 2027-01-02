#include "session/zenz_context_assembler.h"

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/strings/string_view.h"
#include "base/strings/grapheme_boundary.h"
#include "base/strings/unicode.h"

namespace mozc {
namespace session {

ZenzContextAssemblySide ZenzContextAssembler::ToAssemblySide(
    const ZenzContextSanitizationResult& result) {
  ZenzContextAssemblySide side;

  side.prompt_context =
      result.allowed_for_prompt
          ? result.sanitized_context
          : std::string();

  side.context_class = result.context_class;
  side.allowed_for_prompt = result.allowed_for_prompt;
  side.allowed_for_learning = result.allowed_for_learning;
  side.reason = result.reason;

  return side;
}

ZenzContextAssemblySide ZenzContextAssembler::AssembleSide(
    absl::string_view text, size_t max_chars, Side side) const {
  if (max_chars == 0 || text.empty() || !strings::IsValidUtf8(text)) {
    return ToAssemblySide(sanitizer_.SanitizeForZenz({}, max_chars));
  }

  const std::string selected = side == Side::kLeft
                                   ? selector_.SelectLeft(text, max_chars)
                                   : selector_.SelectRight(text, max_chars);
  auto checked = sanitizer_.SanitizeForZenz(selected, max_chars);
  // A budget can split a kana from its voicing mark, or a kanji from its
  // variation selector. Never expand the selection, and never turn an
  // original privacy rejection into consent by cutting off the last letter.
  if (checked.allowed_for_prompt && selected.size() < text.size()) {
    const std::string_view complete =
        side == Side::kLeft ? strings::CompleteSuffix(text, selected.size())
                            : strings::CompletePrefix(text, selected.size());
    if (complete.size() < selected.size()) {
      checked = sanitizer_.SanitizeForZenz(complete, max_chars);
    }
  }
  return ToAssemblySide(checked);
}

ZenzContextAssemblyResult ZenzContextAssembler::Assemble(
    const ZenzContextAssemblyInput& input) const {
  return {AssembleSide(input.preceding_text, input.left_max_chars, Side::kLeft),
          AssembleSide(input.following_text, input.right_max_chars,
                       Side::kRight)};
}

}  // namespace session
}  // namespace mozc

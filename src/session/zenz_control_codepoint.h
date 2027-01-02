#ifndef MOZC_SESSION_ZENZ_CONTROL_CODEPOINT_H_
#define MOZC_SESSION_ZENZ_CONTROL_CODEPOINT_H_

namespace mozc::session {

// Reserve the entire Zenz protocol range in both directions, including
// markers a particular model or wire version does not emit in its prompt.
constexpr bool IsZenzControlCodepoint(char32_t codepoint) {
  return 0xEE00 <= codepoint && codepoint <= 0xEE0F;
}

}  // namespace mozc::session

#endif  // MOZC_SESSION_ZENZ_CONTROL_CODEPOINT_H_

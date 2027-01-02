// Copyright 2026 Mozkey contributors.
#ifndef MOZC_DICTIONARY_SYSTEM_REVERSE_TOKEN_H_
#define MOZC_DICTIONARY_SYSTEM_REVERSE_TOKEN_H_

#include <array>
#include <cstdint>

namespace mozc::dictionary::internal {

inline constexpr uint8_t kSmallCostFlag = 0x80;

struct ReverseLayout {
  uint8_t cost;  // Byte offset of the cost field.
  uint8_t size;  // Encoded value length, zero for an implied value.
  uint8_t high;  // High six bits for the two-byte packed format.
  bool more;
};
extern const std::array<ReverseLayout, 256> kReverseLayouts;

// The bulk scanner and single-token codec share the same decoder. Read
// only the encoded bytes of this token, even at the end of a key's list.
inline bool ReadReverseToken(const uint8_t* ptr, int* id, int* bytes) {
  const ReverseLayout layout = kReverseLayouts[ptr[0]];
  const int value = layout.cost + ((ptr[layout.cost] & kSmallCostFlag) ? 1 : 2);
  *bytes = value + layout.size;
  if (layout.size == 0) {
    *id = -1;
  } else {
    const int high = layout.size == 2 ? layout.high : ptr[value + 2];
    *id = ptr[value] | (ptr[value + 1] << 8) | (high << 16);
  }
  return layout.more;
}

}  // namespace mozc::dictionary::internal
#endif  // MOZC_DICTIONARY_SYSTEM_REVERSE_TOKEN_H_

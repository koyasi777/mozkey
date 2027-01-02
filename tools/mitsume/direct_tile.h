// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause
//
// Included in mitsume_cpu on Linux x86-64. Write one 8x8 half of a
// [K,16] panel. Each stage interleaves pairs of 1, 2 and 4 source rows.
// No floating-point operations or alignment requirements on the panel.
inline void store_mozkey_f16_tile(const __m128i (&rows)[8], uint16_t* dst) {
  __m128i pairs[8], quads[8];
  for (int i = 0; i < 8; i += 2) {
    pairs[i] = _mm_unpacklo_epi16(rows[i], rows[i + 1]);
    pairs[i + 1] = _mm_unpackhi_epi16(rows[i], rows[i + 1]);
  }
  for (int i = 0; i < 8; i += 4) {
    quads[i] = _mm_unpacklo_epi32(pairs[i], pairs[i + 2]);
    quads[i + 1] = _mm_unpackhi_epi32(pairs[i], pairs[i + 2]);
    quads[i + 2] = _mm_unpacklo_epi32(pairs[i + 1], pairs[i + 3]);
    quads[i + 3] = _mm_unpackhi_epi32(pairs[i + 1], pairs[i + 3]);
  }
  for (int i = 0; i < 4; ++i) {
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 32 * i),
                     _mm_unpacklo_epi64(quads[i], quads[i + 4]));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 32 * i + 16),
                     _mm_unpackhi_epi64(quads[i], quads[i + 4]));
  }
}

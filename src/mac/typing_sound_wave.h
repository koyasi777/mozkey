// Copyright 2026 The Mozkey Authors.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#ifndef MOZC_MAC_TYPING_SOUND_WAVE_H_
#define MOZC_MAC_TYPING_SOUND_WAVE_H_
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace mozc::mac::typing_sound::wave {
inline constexpr size_t kMaxImportBytes = 128 * 1024;
inline constexpr int kMaxDurationMs = 250;
inline constexpr int kPeak = 26214;
inline uint32_t Read(const uint8_t* p, int n) {
  uint32_t v = 0;
  for (int i = 0; i < n; ++i) v |= uint32_t(p[i]) << (8 * i);
  return v;
}
inline void Put(std::vector<uint8_t>& out, uint32_t v, int n) {
  for (int i = 0; i < n; ++i) out.push_back(uint8_t(v >> (8 * i)));
}
inline void Tag(std::vector<uint8_t>& out, const char* s) {
  out.insert(out.end(), s, s + 4);
}
inline bool Is(const uint8_t* p, const char* s) {
  return std::memcmp(p, s, 4) == 0;
}
inline int Sample(const uint8_t* p) {
  int v = int(Read(p, 2));
  return v >= 32768 ? v - 65536 : v;
}
inline std::vector<uint8_t> Encode(const std::vector<int>& samples, int rate) {
  std::vector<uint8_t> out;
  const uint32_t bytes = uint32_t(samples.size() * 2);
  out.reserve(44 + bytes);
  Tag(out, "RIFF"); Put(out, 36 + bytes, 4); Tag(out, "WAVE");
  Tag(out, "fmt "); Put(out, 16, 4); Put(out, 1, 2); Put(out, 1, 2);
  Put(out, rate, 4); Put(out, rate * 2, 4); Put(out, 2, 2); Put(out, 16, 2);
  Tag(out, "data"); Put(out, bytes, 4);
  for (int s : samples) Put(out, uint16_t(s), 2);
  return out;
}
// Strict RIFF/PCM only; no OS decoder touches the imported container.
inline std::vector<uint8_t> Canonicalize(const uint8_t* p, size_t n) {
  if (!p || n < 44 || n > kMaxImportBytes || !Is(p, "RIFF") ||
      Read(p + 4, 4) != n - 8 || !Is(p + 8, "WAVE")) return {};
  const uint8_t* fmt = nullptr;
  const uint8_t* data = nullptr;
  size_t bytes = 0;
  for (size_t i = 12; i < n;) {
    if (n - i < 8) return {};
    const size_t len = Read(p + i + 4, 4);
    if (len > n - i - 8) return {};
    const size_t padded = len + (len & 1);
    if (padded > n - i - 8) return {};
    if (Is(p + i, "fmt ")) {
      if (fmt || len != 16) return {};
      fmt = p + i + 8;
    } else if (Is(p + i, "data")) {
      if (data) return {};
      data = p + i + 8;
      bytes = len;
    }
    i += 8 + padded;
  }
  if (!fmt || !data || Read(fmt, 2) != 1 || Read(fmt + 14, 2) != 16) return {};
  const int channels = int(Read(fmt + 2, 2));
  const uint32_t rate = Read(fmt + 4, 4);
  if ((channels != 1 && channels != 2) || (rate != 44100 && rate != 48000)) return {};
  const size_t stride = channels * 2;
  if (Read(fmt + 12, 2) != stride || Read(fmt + 8, 4) != rate * stride ||
      bytes % stride != 0) return {};
  const size_t frames = bytes / stride;
  if (frames < (rate + 199) / 200 || frames > rate * kMaxDurationMs / 1000) return {};
  std::vector<int> samples(frames);
  int peak = 1;
  for (size_t i = 0; i < frames; ++i) {
    int s = Sample(data + i * stride);
    if (channels == 2) s = (s + Sample(data + i * stride + 2)) / 2;
    samples[i] = s;
    peak = std::max(peak, s < 0 ? -s : s);
  }
  const size_t fade = rate / 1000;
  for (size_t i = 0; i < frames; ++i) {
    const size_t gain = std::min({i, frames - 1 - i, fade});
    samples[i] = int(int64_t(samples[i]) * std::min(peak, kPeak) * int64_t(gain) /
                     (int64_t(peak) * int64_t(fade)));
  }
  return Encode(samples, rate);
}
// Revalidate preference data before passing it to AVFoundation. Only our
// fixed canonical layout, sample count and amplitude are accepted.
inline bool IsCanonical(const uint8_t* p, size_t n) {
  if (!p || n < 44 || n > 44 + 48000 * kMaxDurationMs / 500 ||
      !Is(p, "RIFF") || Read(p + 4, 4) != n - 8 || !Is(p + 8, "WAVE") ||
      !Is(p + 12, "fmt ") || Read(p + 16, 4) != 16 || Read(p + 20, 2) != 1 ||
      Read(p + 22, 2) != 1 || Read(p + 32, 2) != 2 || Read(p + 34, 2) != 16 ||
      !Is(p + 36, "data") || Read(p + 40, 4) != n - 44 || (n - 44) % 2) return false;
  const uint32_t rate = Read(p + 24, 4);
  if ((rate != 44100 && rate != 48000) || Read(p + 28, 4) != rate * 2) return false;
  const size_t frames = (n - 44) / 2;
  // v2-v4 accepted 220 frames at 44.1 kHz (4.989 ms). Keep already
  // registered canonical sounds playable; new imports use the strict bound.
  if (frames < rate / 200 || frames > rate * kMaxDurationMs / 1000) return false;
  if (Sample(p + 44) != 0 || Sample(p + n - 2) != 0) return false;
  for (size_t i = 44; i < n; i += 2) {
    const int s = Sample(p + i);
    if (s < -kPeak || s > kPeak) return false;
  }
  return true;
}
}  // namespace mozc::mac::typing_sound::wave
#endif  // MOZC_MAC_TYPING_SOUND_WAVE_H_

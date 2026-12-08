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

#include "typing_sound/typing_sound_synthesis.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "typing_sound/typing_sound.h"

namespace mozc::typing_sound {
namespace {
constexpr int kSampleRate = 48000;
constexpr double kTwoPi = 6.283185307179586;

// Original synthetic samples, not recordings of commercial keyboards.
struct Tone {
  double low_hz;
  double high_hz;
  double low_decay;
  double high_decay;
  double low_gain;
  double high_gain;
  double noise_gain;
  double noise_decay;
  double second_hit;
  double duration;
  double level;
};
constexpr std::array<Tone, kBuiltinCount> kTones = {{
    {210,  860, .023, .006, .85, .22, .22, .003, .18, .095, .82}, // Deep Thock
    {320, 1250, .016, .007, .75, .27, .15, .004, .15, .080, .78}, // Creamy
    {490, 2050, .015, .009, .65, .44, .19, .003, .20, .080, .80}, // Marble
    {630, 2850, .008, .005, .42, .72, .40, .002, .22, .065, .80}, // Clacky
    {400, 1850, .012, .006, .65, .43, .32, .004, .43, .075, .80}, // Tactile
    {720, 3500, .007, .004, .30, .85, .55, .003, .66, .060, .78}, // Clicky
    {260,  920, .006, .003, .70, .12, .08, .003, .04, .045, .33}, // Silent
    {280, 1500, .017, .006, .73, .20, .17, .005, .28, .085, .70}, // Electrostatic
    {540, 2600, .022, .015, .50, .72, .42, .004, .62, .120, .80}, // Typewriter
    {880, 1760, .010, .008, .83, .30, .02, .002, .00, .055, .65}, // Digital
    {145,  620, .030, .008, .90, .19, .16, .003, .16, .115, .80}, // Ultra Thock
    {240,  760, .015, .005, .88, .16, .12, .003, .10, .075, .66}, // Soft Thock
    {350, 1080, .021, .008, .78, .30, .12, .004, .19, .090, .78}, // Creamy Pro
    {460, 1320, .010, .004, .83, .45, .25, .002, .26, .065, .77}, // Poppy
    {570,  970, .012, .008, .78, .25, .05, .002, .05, .080, .67}, // Bubble
    {300, 1700, .009, .004, .86, .29, .21, .003, .15, .065, .76}, // Wooden
    {540, 2150, .007, .004, .65, .53, .24, .002, .31, .065, .76}, // Bamboo
    {780, 3150, .014, .013, .33, .73, .13, .002, .24, .095, .72}, // Glass
    {430, 2400, .018, .015, .60, .48, .12, .003, .22, .105, .73}, // Ceramic
    {680, 4200, .012, .018, .33, .76, .27, .003, .45, .105, .75}, // Metallic
    {330, 2100, .020, .009, .69, .48, .41, .004, .45, .110, .79}, // Vintage
    {460, 3350, .018, .010, .55, .75, .49, .004, .85, .115, .80}, // Buckling Spring
    {380, 2600, .014, .006, .58, .68, .42, .004, .61, .090, .78}, // Alps
    {240, 1150, .012, .006, .76, .19, .10, .003, .15, .065, .58}, // Electrostatic Soft
    {390, 1500, .011, .005, .78, .25, .18, .003, .09, .065, .74}, // Linear
    {690, 2600, .006, .004, .45, .64, .31, .002, .17, .045, .68}, // Low Profile
    {520, 1950, .005, .003, .53, .53, .28, .002, .20, .040, .62}, // Laptop
    {720, 1440, .015, .010, .68, .49, .09, .003, .14, .090, .72}, // Retro Computer
    {330,  990, .004, .002, .78, .15, .06, .001, .00, .025, .43}, // Minimal
    {610, 1220, .023, .011, .84, .23, .03, .002, .13, .110, .65}, // Liquid
}};

void AppendLE(std::vector<uint8_t>& out, uint32_t value, int bytes) {
  for (int i = 0; i < bytes; ++i) {
    out.push_back(static_cast<uint8_t>(value >> (8 * i)));
  }
}

void AppendTag(std::vector<uint8_t>& out, const char* tag) {
  out.insert(out.end(), tag, tag + 4);
}

// Generate one tiny, deterministic PCM buffer on the audio worker, once per
// selected preset. Fade both ends to avoid discontinuities. No runtime sound assets.
std::vector<uint8_t> MakeWave(const Tone& tone) {
  const int count = static_cast<int>(tone.duration * kSampleRate);
  std::vector<double> samples(count);
  uint32_t rng = 0x6d2b79f5u;
  double previous_noise = 0.0;
  double peak = 0.0;
  for (int i = 0; i < count; ++i) {
    const double t = static_cast<double>(i) / kSampleRate;
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    const double noise = 2.0 * (static_cast<double>(rng) / 4294967295.0) - 1.0;
    const double transient = noise - 0.65 * previous_noise;
    previous_noise = noise;
    double value = tone.low_gain * std::sin(kTwoPi * tone.low_hz * t) *
                       std::exp(-t / tone.low_decay) +
                   tone.high_gain * std::sin(kTwoPi * tone.high_hz * t) *
                       std::exp(-t / tone.high_decay) +
                   tone.noise_gain * transient * std::exp(-t / tone.noise_decay);
    const double u = t - .007;
    if (u >= 0) {
      value += tone.second_hit * std::sin(kTwoPi * tone.high_hz * 0.77 * u) *
               std::exp(-u / .005);
    }
    const double attack = std::min(1.0, t / .00035);
    const double release = std::min(1.0, (count - 1 - i) / (kSampleRate * .006));
    samples[i] = value * attack * release;
    peak = std::max(peak, std::abs(samples[i]));
  }

  std::vector<uint8_t> wave;
  wave.reserve(44 + count * 2);
  AppendTag(wave, "RIFF");
  AppendLE(wave, 36 + count * 2, 4);
  AppendTag(wave, "WAVE");
  AppendTag(wave, "fmt ");
  AppendLE(wave, 16, 4);
  AppendLE(wave, 1, 2);  // PCM
  AppendLE(wave, 1, 2);  // Mono
  AppendLE(wave, kSampleRate, 4);
  AppendLE(wave, kSampleRate * 2, 4);
  AppendLE(wave, 2, 2);
  AppendLE(wave, 16, 2);
  AppendTag(wave, "data");
  AppendLE(wave, count * 2, 4);
  const double scale = peak > 0 ? 32767.0 * tone.level / peak : 0;
  for (const double sample : samples) {
    const int16_t pcm = static_cast<int16_t>(std::lround(sample * scale));
    AppendLE(wave, static_cast<uint16_t>(pcm), 2);
  }
  return wave;
}

}  // namespace

const char* PresetName(int preset) {
  static constexpr const char* kNames[] = {
      "Deep Thock", "Creamy", "Marble", "Clacky", "Tactile", "Clicky",
      "Silent", "Electrostatic", "Typewriter", "Digital", "Ultra Thock",
      "Soft Thock", "Creamy Pro", "Poppy", "Bubble", "Wooden", "Bamboo",
      "Glass", "Ceramic", "Metallic", "Vintage", "Buckling Spring", "Alps",
      "Electrostatic Soft", "Linear", "Low Profile", "Laptop", "Retro Computer",
      "Minimal", "Liquid"};
  static_assert(sizeof(kNames) / sizeof(kNames[0]) == kBuiltinCount);
  return preset >= 1 && preset <= kBuiltinCount ? kNames[preset - 1] : "";
}

std::vector<uint8_t> MakeBuiltinWave(int preset) {
  if (preset < 1 || preset > kBuiltinCount) return {};
  return MakeWave(kTones[preset - 1]);
}
}  // namespace mozc::typing_sound

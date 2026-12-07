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

#ifndef MOZC_WIN32_TYPING_SOUND_TYPING_SOUND_PLAYER_H_
#define MOZC_WIN32_TYPING_SOUND_TYPING_SOUND_PLAYER_H_

#include <cstdint>
#include <memory>
#include <span>

namespace mozc::win32::typing_sound {
// All operations, including destruction, belong to one dedicated MTA audio
// worker. Never call this object from a TSF callback or conversion thread.
// No settings, key codes, text, IPC or request queue are handled here.
class Player final {
 public:
  static constexpr int kMaxVoices = 4;
  enum class PlayResult { kSubmitted, kBusy, kUnavailable };

  Player();
  ~Player();
  Player(const Player&) = delete;
  Player& operator=(const Player&) = delete;

  // Invalid input, zero volume or native initialization failure leaves the
  // player stopped. Builtins are generated internally; untrusted custom WAV
  // data must pass the existing canonical-wave validator without re-encoding.
  bool PrepareBuiltin(int preset, int volume);
  bool PrepareCustom(std::span<const uint8_t> wave, int volume);
  bool SetVolume(int volume);
  bool Ready() const;
  PlayResult TryPlay();  // One buffer per free voice; never queues a backlog.
  void Reset();         // Destroy voices before releasing PCM storage.

 private:
  struct Impl;
  bool Prepare(std::span<const uint8_t> wave, int volume);
  std::unique_ptr<Impl> impl_;
};
}  // namespace mozc::win32::typing_sound
#endif  // MOZC_WIN32_TYPING_SOUND_TYPING_SOUND_PLAYER_H_

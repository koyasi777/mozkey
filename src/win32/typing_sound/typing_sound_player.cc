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

#include "win32/typing_sound/typing_sound_player.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <xaudio2.h>

#include <array>
#include <atomic>
#include <utility>
#include <vector>

#include "typing_sound/typing_sound_selection.h"
#include "typing_sound/typing_sound_synthesis.h"
#include "typing_sound/typing_sound_wave.h"

namespace mozc::win32::typing_sound {
namespace {
namespace core = ::mozc::typing_sound;
using XAudio2CreateFn = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);

XAudio2CreateFn GetXAudio2Create() {
  // Keep one module reference until process exit. Engine teardown releases
  // voices and audio resources, but unloading a DLL with background audio
  // threads can be unsafe. The system DLL is loaded only on first use.
  static const auto create = []() -> XAudio2CreateFn {
    HMODULE module = ::LoadLibraryExW(L"xaudio2_9.dll", nullptr,
                                      LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module == nullptr) return nullptr;
    return reinterpret_cast<XAudio2CreateFn>(
        ::GetProcAddress(module, "XAudio2Create"));
  }();
  return create;
}

// Native callbacks must never block or access settings/PCM storage.
class ErrorCallbacks final : public IXAudio2EngineCallback,
                             public IXAudio2VoiceCallback {
 public:
  void STDMETHODCALLTYPE OnProcessingPassStart() override {}
  void STDMETHODCALLTYPE OnProcessingPassEnd() override {}
  void STDMETHODCALLTYPE OnCriticalError(HRESULT) override { Fail(); }
  void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) override {}
  void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() override {}
  void STDMETHODCALLTYPE OnStreamEnd() override {}
  void STDMETHODCALLTYPE OnBufferStart(void*) override {}
  void STDMETHODCALLTYPE OnBufferEnd(void*) override {}
  void STDMETHODCALLTYPE OnLoopEnd(void*) override {}
  void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT) override { Fail(); }
  void Fail() { failed_.store(true, std::memory_order_release); }
  bool Failed() const { return failed_.load(std::memory_order_acquire); }

 private:
  std::atomic<bool> failed_{false};
};

bool ValidVolume(int volume) { return volume > 0 && volume <= 100; }
}  // namespace

struct Player::Impl {
  // PCM is immutable from the first SubmitSourceBuffer until every source
  // voice has been destroyed, including the error/partial-init paths.
  std::vector<uint8_t> pcm;
  ErrorCallbacks callbacks;
  IXAudio2* engine = nullptr;
  IXAudio2MasteringVoice* master = nullptr;
  std::array<IXAudio2SourceVoice*, kMaxVoices> voices{};
  bool com_initialized = false;
  bool callbacks_registered = false;

  ~Impl() {
    for (auto* voice : voices) {
      if (voice != nullptr) voice->DestroyVoice();
    }
    if (master != nullptr) master->DestroyVoice();
    if (engine != nullptr) {
      if (callbacks_registered) engine->UnregisterForCallbacks(&callbacks);
      engine->Release();
    }
    if (com_initialized) ::CoUninitialize();
  }

  bool Init(uint32_t rate, int volume) {
    if (FAILED(::CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return false;
    com_initialized = true;
    // Optional system component: never load a DLL from the current directory
    // or PATH and never add an XAudio2 import-time dependency to the server.
    const auto create = GetXAudio2Create();
    if (create == nullptr ||
        FAILED(create(&engine, 0, XAUDIO2_DEFAULT_PROCESSOR))) return false;
    if (FAILED(engine->RegisterForCallbacks(&callbacks))) return false;
    callbacks_registered = true;
    // Default endpoint (virtual audio client on supported Windows versions).
    if (FAILED(engine->CreateMasteringVoice(&master))) return false;
    if (FAILED(master->SetVolume(volume / 100.0f))) return false;

    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 1;
    format.nSamplesPerSec = rate;
    format.nAvgBytesPerSec = rate * 2;
    format.nBlockAlign = 2;
    format.wBitsPerSample = 16;
    for (auto& voice : voices) {
      if (FAILED(engine->CreateSourceVoice(&voice, &format, 0, 1.0f,
                                           &callbacks))) return false;
      // A started voice with an empty queue is silent; it resumes when a
      // buffer is submitted. Do not start/stop/re-create it on each key.
      if (FAILED(voice->Start())) return false;
    }
    return !callbacks.Failed();
  }
};

Player::Player() = default;
Player::~Player() = default;

bool Player::PrepareBuiltin(int preset, int volume) {
  Reset();
  if (!ValidVolume(volume)) return false;
  const auto wave = core::MakeBuiltinWave(preset);
  return !wave.empty() && Prepare(wave, volume);
}

bool Player::PrepareCustom(std::span<const uint8_t> wave, int volume) {
  Reset();
  if (!ValidVolume(volume) ||
      !core::wave::IsCanonical(wave.data(), wave.size())) return false;
  return Prepare(wave, volume);
}

bool Player::Prepare(std::span<const uint8_t> wave, int volume) {
  // Only the trusted generator and the validated canonical custom path can
  // reach here. Both produce a fixed 44-byte header and bounded mono PCM.
  auto next = std::make_unique<Impl>();
  next->pcm.assign(wave.begin() + 44, wave.end());
  if (!next->Init(core::wave::Read(wave.data() + 24, 4), volume)) return false;
  impl_ = std::move(next);
  return true;
}

bool Player::Ready() const {
  return impl_ != nullptr && !impl_->callbacks.Failed();
}

bool Player::SetVolume(int volume) {
  if (!ValidVolume(volume)) {
    Reset();
    return false;
  }
  if (!Ready()) return false;
  if (FAILED(impl_->master->SetVolume(volume / 100.0f))) {
    impl_->callbacks.Fail();
    return false;
  }
  return true;
}

Player::PlayResult Player::TryPlay() {
  if (!Ready()) return PlayResult::kUnavailable;
  for (auto* voice : impl_->voices) {
    XAUDIO2_VOICE_STATE state{};
    voice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    if (state.BuffersQueued != 0) continue;
    if (!Ready()) return PlayResult::kUnavailable;
    XAUDIO2_BUFFER buffer{};
    buffer.Flags = XAUDIO2_END_OF_STREAM;
    buffer.AudioBytes = static_cast<UINT32>(impl_->pcm.size());
    buffer.pAudioData = impl_->pcm.data();
    if (FAILED(voice->SubmitSourceBuffer(&buffer))) {
      impl_->callbacks.Fail();
      return PlayResult::kUnavailable;
    }
    return PlayResult::kSubmitted;
  }
  return PlayResult::kBusy;
}

void Player::Reset() { impl_.reset(); }
}  // namespace mozc::win32::typing_sound

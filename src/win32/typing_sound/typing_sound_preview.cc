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

#include "typing_sound/typing_sound.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>

#include "win32/typing_sound/typing_sound_player.h"


namespace mozc::win32::typing_sound {
namespace {
// Preview is independent of the conversion server. It is owned by the config
// process, starts only on demand and never waits for audio on the GUI thread.
// A replaceable, bounded request slot contains only the selected draft audio.
constexpr uint64_t kMaxAgeMs = 500;
constexpr DWORD kIdleReleaseMs = 350;
namespace core = ::mozc::typing_sound;
struct RequestData {
  int preset;
  int volume;
  uint64_t time;
  uint64_t generation;
  std::vector<uint8_t> custom;
};

bool OnDefaultInputDesktop() {
  const HDESK desktop = ::OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (!desktop) return false;
  wchar_t name[64] = {};
  DWORD needed = 0;
  const bool ordinary = ::GetUserObjectInformationW(
      desktop, UOI_NAME, name, sizeof(name), &needed) &&
      ::CompareStringOrdinal(name, -1, L"Default", -1, TRUE) == CSTR_EQUAL;
  ::CloseDesktop(desktop);
  return ordinary;
}

class PreviewWorker final {
 public:
  PreviewWorker() = default;
  PreviewWorker(const PreviewWorker&) = delete;
  PreviewWorker& operator=(const PreviewWorker&) = delete;
  ~PreviewWorker() {
    alive_.store(false, std::memory_order_release);
    if (thread_) {
      ::SetEvent(stop_);
      ::WaitForSingleObject(thread_, INFINITE);
      ::CloseHandle(thread_);
    }
    if (play_) ::CloseHandle(play_);
    if (stop_) ::CloseHandle(stop_);
  }

  // The settings UI calls this from its GUI thread only. A failed initialization
  // drops the audition and does not change the saved selection.
  bool Request(const core::EditState& edited, int preset) {
    if (!edited.valid || !edited.settings.enabled || edited.settings.volume <= 0 ||
        edited.settings.volume > 100 || !core::ValidPreset(preset, edited.settings.custom_mask)) return false;
    if (!thread_ && !Start()) return false;
    if (!alive_.load(std::memory_order_acquire)) return false;
    RequestData req{preset, edited.settings.volume, ::GetTickCount64(),
                    generation_.fetch_add(1, std::memory_order_acq_rel) + 1, {}};
    if (preset >= core::kFirstCustom) {
      req.custom = edited.sounds[preset - core::kFirstCustom];
      if (!core::wave::IsCanonical(req.custom.data(), req.custom.size())) return false;
    }
    {
      std::lock_guard lock(mutex_);
      pending_ = std::move(req);
    }
    return ::SetEvent(play_) != 0;
  }
  void Cancel() {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    { std::lock_guard lock(mutex_); pending_.reset(); }
    if (play_) ::SetEvent(play_);
  }

 private:
  bool Start() {
    // Retain failed initialization as a silent failure, not a per-hover retry.
    if (attempted_) return false;
    attempted_ = true;
    stop_ = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    play_ = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!stop_ || !play_) return false;
    alive_.store(true, std::memory_order_release);
    thread_ = reinterpret_cast<HANDLE>(
        ::_beginthreadex(nullptr, 0, Entry, this, 0, nullptr));
    if (thread_) return true;
    alive_.store(false, std::memory_order_release);
    return false;
  }

  static unsigned __stdcall Entry(void* self) {
    auto* worker = static_cast<PreviewWorker*>(self);
    worker->Run();
    worker->alive_.store(false, std::memory_order_release);

    return 0;
  }

  bool Fresh(const RequestData& request) const {
    return ::GetTickCount64() - request.time < kMaxAgeMs &&
           generation_.load(std::memory_order_acquire) == request.generation;
  }
  void Run() {
    const HANDLE handles[] = {stop_, play_};
    Player player;
    bool active = false;
    uint64_t active_generation = 0;
    for (;;) {
      const DWORD event = ::WaitForMultipleObjects(
          2, handles, FALSE, active ? kIdleReleaseMs : INFINITE);
      if (event == WAIT_OBJECT_0) break;
      if (event != WAIT_TIMEOUT && event != WAIT_OBJECT_0 + 1) break;
      if (event == WAIT_TIMEOUT) { player.Reset(); active = false; continue; }
      std::optional<RequestData> request;
      { std::lock_guard lock(mutex_); request.swap(pending_); }
      // A second wake can refer to the same request already taken.
      if (!request && active && active_generation == generation_.load(std::memory_order_acquire)) continue;
      player.Reset();
      active = false;
      if (!request || !Fresh(*request) || !OnDefaultInputDesktop()) continue;
      const bool ready = request->preset < core::kFirstCustom
          ? player.PrepareBuiltin(request->preset, request->volume)
          : player.PrepareCustom(request->custom, request->volume);
      if (!ready || !Fresh(*request) || !OnDefaultInputDesktop() ||
          ::WaitForSingleObject(stop_, 0) != WAIT_TIMEOUT ||
          player.TryPlay() != Player::PlayResult::kSubmitted) {
        player.Reset();
        continue;
      }
      active = true;
      active_generation = request->generation;
    }
    player.Reset();
  }

  HANDLE stop_ = nullptr;
  HANDLE play_ = nullptr;
  HANDLE thread_ = nullptr;
  bool attempted_ = false;
  std::atomic<bool> alive_{false};
  std::atomic<uint64_t> generation_{0};
  std::mutex mutex_;
  std::optional<RequestData> pending_;
};

PreviewWorker& GetPreviewWorker() {
  static PreviewWorker worker;
  return worker;
}
}  // namespace
}  // namespace mozc::win32::typing_sound

namespace mozc::typing_sound {
bool PreviewDraft(const EditState& edited, int preset) {
  return win32::typing_sound::GetPreviewWorker().Request(edited, preset);
}
void StopPreview() { win32::typing_sound::GetPreviewWorker().Cancel(); }
}  // namespace mozc::typing_sound

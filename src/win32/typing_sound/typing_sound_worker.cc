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

#include "win32/typing_sound/typing_sound_worker.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>

#include "win32/typing_sound/typing_sound_player.h"
#include "win32/typing_sound/typing_sound_store.h"

namespace mozc::win32::typing_sound {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr int64_t kMaxAgeMs = 50;
int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      Clock::now().time_since_epoch()).count() + 1;
}

// This runs only on the audio thread. A stale request must not be played on
// the Winlogon/UAC desktop, or if the current input desktop cannot be checked.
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

bool Prepare(Player& player, const Snapshot& s) {
  if (!Audible(s)) return false;
  const int preset = s.settings.preset;
  if (preset < core::kFirstCustom) return player.PrepareBuiltin(preset, s.settings.volume);
  return player.PrepareCustom(s.sounds[preset - core::kFirstCustom], s.settings.volume);
}
}  // namespace

struct Worker::Impl {
  HANDLE stop = nullptr;
  HANDLE play = nullptr;
  HANDLE thread = nullptr;
  std::atomic<bool> enabled{false};
  std::atomic<int64_t> pending{0};  // Zero or one request, never an unbounded queue.

  ~Impl() {
    enabled.store(false, std::memory_order_release);
    if (thread) {
      ::SetEvent(stop);
      ::WaitForSingleObject(thread, INFINITE);
      ::CloseHandle(thread);
    }
    if (play) ::CloseHandle(play);
    if (stop) ::CloseHandle(stop);
  }

  static unsigned __stdcall Entry(void* self) {
    static_cast<Impl*>(self)->Run();
    return 0;
  }

  bool Start() {
    stop = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    play = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!stop || !play) return false;
    thread = reinterpret_cast<HANDLE>(::_beginthreadex(nullptr, 0, Entry, this, 0, nullptr));
    return thread != nullptr;
  }

  void TryPlay() {
    if (!enabled.load(std::memory_order_acquire)) return;
    int64_t empty = 0;
    const int64_t now = NowMs();
    if (!pending.compare_exchange_strong(empty, now, std::memory_order_acq_rel)) return;
    if (!::SetEvent(play)) {
      int64_t expected = now;
      pending.compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
    }
  }

  void Run() {
    const auto dir = SettingsDirectory();
    if (!EnsureDirectory(dir)) return;
    const HANDLE change = ::FindFirstChangeNotificationW(dir.c_str(), FALSE,
        FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
    if (change == INVALID_HANDLE_VALUE) return;  // No watcher, no sound.
    // The audio engine, buffers and settings are confined to this thread.
    Player player;
    Snapshot current = InvalidSnapshot();
    Clock::time_point retry_at = Clock::now();
    const auto reload = [&] {
      Snapshot next = LoadSnapshot(dir);
      enabled.store(false, std::memory_order_release);
      pending.exchange(0, std::memory_order_acq_rel);
      if (!Audible(next)) {
        player.Reset();
      } else if (player.Ready() && SameSound(current, next)) {
        if (current.settings.volume != next.settings.volume &&
            !player.SetVolume(next.settings.volume)) player.Reset();
      } else {
        // Device failure or a different sound: keep all work off the IPC thread.
        player.Reset();
        Prepare(player, next);
      }
      retry_at = Clock::now() + 1s;
      current = std::move(next);
      enabled.store(Audible(current), std::memory_order_release);
    };
    reload();
    // Stop and settings changes take precedence over queued play events.
    const HANDLE handles[] = {stop, change, play};
    for (;;) {
      const DWORD result = ::WaitForMultipleObjects(3, handles, FALSE, INFINITE);
      if (result == WAIT_OBJECT_0) break;
      if (result == WAIT_OBJECT_0 + 1) {
        if (!::FindNextChangeNotification(change)) break;
        reload();
        continue;
      }
      if (result != WAIT_OBJECT_0 + 2) break;
      const int64_t requested = pending.exchange(0, std::memory_order_acq_rel);
      if (requested == 0 || !Audible(current) || NowMs() - requested >= kMaxAgeMs) continue;
      if (!player.Ready()) {
        // Recover from a disconnected/changed audio device on demand only.
        if (Clock::now() < retry_at) continue;
        Prepare(player, current);
        retry_at = Clock::now() + 1s;
      }
      if (!OnDefaultInputDesktop() || NowMs() - requested >= kMaxAgeMs ||
          ::WaitForSingleObject(stop, 0) != WAIT_TIMEOUT ||
          ::WaitForSingleObject(change, 0) != WAIT_TIMEOUT) continue;
      if (player.TryPlay() == Player::PlayResult::kUnavailable) {
        player.Reset();
        retry_at = Clock::now() + 1s;
      }
    }
    enabled.store(false, std::memory_order_release);
    pending.exchange(0, std::memory_order_acq_rel);
    player.Reset();
    ::FindCloseChangeNotification(change);
  }
};

Worker::Worker() = default;
Worker::~Worker() = default;
bool Worker::Start() {
  if (impl_) return true;
  auto next = std::make_unique<Impl>();
  if (!next->Start()) return false;
  impl_ = std::move(next);
  return true;
}
void Worker::TryPlay() { if (impl_) impl_->TryPlay(); }
}  // namespace mozc::win32::typing_sound

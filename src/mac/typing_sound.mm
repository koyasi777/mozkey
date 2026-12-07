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

#include "mac/typing_sound.h"
#include "typing_sound/typing_sound.h"
#include "typing_sound/typing_sound_synthesis.h"
#include "typing_sound/typing_sound_wave.h"

#import <AVFoundation/AVFoundation.h>
#import <Carbon/Carbon.h>
#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>
#include <notify.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mozc::typing_sound {
namespace {

constexpr int kVoices = 4;
using Clock = std::chrono::steady_clock;

// The preference contains only integers and bounded canonical PCM bytes. The
// import path is never persisted or sent to the input method.
constexpr char kChangeNotification[] = "org.mozc.MozkeyTypingSound.changed.v2";
CFStringRef Domain() { return CFSTR("org.mozc.inputmethod.Japanese"); }
CFStringRef SettingsKey() { return CFSTR("MozkeyTypingSoundSettingsV2"); }

id CopyPreference(CFStringRef key) {
  return CFBridgingRelease(CFPreferencesCopyValue(
      key, Domain(), kCFPreferencesCurrentUser, kCFPreferencesAnyHost));
}
bool Synchronize() {
  return CFPreferencesSynchronize(Domain(), kCFPreferencesCurrentUser,
                                  kCFPreferencesAnyHost);
}
int BoundedInteger(id value, int fallback, int max) {
  if (![value isKindOfClass:[NSNumber class]]) return fallback;
  const double d = [value doubleValue];
  if (!std::isfinite(d) || d < 0 || d > max || std::floor(d) != d) return fallback;
  return static_cast<int>(d);
}
NSString* SlotKey(int slot) {
  return [NSString stringWithFormat:@"sound%d", slot];
}
bool ValidSlot(int slot) { return slot >= 0 && slot < kCustomCount; }
bool ValidSound(id data) {
  if (![data isKindOfClass:[NSData class]]) return false;
  NSData* bytes = data;
  return wave::IsCanonical(static_cast<const uint8_t*>(bytes.bytes), bytes.length);
}
struct Snapshot {
  Settings settings;
  __strong NSMutableDictionary* dictionary = nil;
  bool valid = false;
};
Snapshot Load() {
  Snapshot s;
  s.dictionary = [NSMutableDictionary dictionary];
  if (!Synchronize()) {
    s.settings.enabled = false;  // Fail closed if preferences are unavailable.
    return s;
  }
  s.valid = true;
  int effective = 0;
  int remembered = kDefaultPreset;
  id raw = CopyPreference(SettingsKey());
  if ([raw isKindOfClass:[NSDictionary class]]) {
    NSDictionary* d = raw;
    effective = BoundedInteger(d[@"preset"], 0, kBuiltinCount + kCustomCount);
    remembered = BoundedInteger(d[@"selected_preset"], kDefaultPreset, kBuiltinCount + kCustomCount);
    s.settings.volume = BoundedInteger(d[@"volume"], kDefaultVolume, 100);
    for (int slot = 0; slot < kCustomCount; ++slot) {
      id data = d[SlotKey(slot)];
      if (ValidSound(data)) {
        s.dictionary[SlotKey(slot)] = data;
        s.settings.custom_mask |= uint32_t(1) << slot;
      }
    }
  } else if (!raw) {
    // Keep explicit v1 preferences (including OFF and its original volume).
    // Only an absent preference gets the new product defaults.
    id legacy = CopyPreference(CFSTR("MozkeyExperimentalTypingSoundPreset"));
    s.settings = ResolveInitialSelection(legacy != nil,
                                        BoundedInteger(legacy, 0, kBuiltinCount));
    return s;
  }
  s.settings = ResolveSelection(effective, remembered, s.settings.volume,
                                s.settings.custom_mask);
  return s;
}
SaveResult Save(Snapshot& s) {
  if (!s.valid) return SaveResult::kFailed;
  s.dictionary[@"preset"] = @(s.settings.enabled ? s.settings.preset : 0);
  s.dictionary[@"selected_preset"] = @(s.settings.preset);
  s.dictionary[@"volume"] = @(s.settings.volume);
  CFPreferencesSetValue(SettingsKey(), (__bridge CFPropertyListRef)s.dictionary,
                        Domain(), kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
  if (!Synchronize()) return SaveResult::kFailed;
  // No content, paths, input text or commands in this notification. A receiver
  // reloads only its own current-user settings and rate-limits refreshes.
  // Retry once, without polling or delaying the input path. Persistence and
  // notification are separate outcomes; neither implies receiver delivery.
  if (notify_post(kChangeNotification) == NOTIFY_STATUS_OK ||
      notify_post(kChangeNotification) == NOTIFY_STATUS_OK) {
    return SaveResult::kSaved;
  }
  return SaveResult::kSavedNotificationFailed;
}
NSData* DataFor(const Snapshot& s) {
  const int preset = s.settings.preset;
  if (preset >= 1 && preset <= kBuiltinCount) {
    const auto bytes = MakeBuiltinWave(preset);
    return [NSData dataWithBytes:bytes.data() length:bytes.size()];
  }
  if (preset >= kFirstCustom && preset < kFirstCustom + kCustomCount) {
    id data = s.dictionary[SlotKey(preset - kFirstCustom)];
    if (ValidSound(data)) return data;
  }
  return nil;
}

// Only the private serial queue accesses players. No input-dependent data
// crosses the queue. At most one key request and one preview are pending.
std::atomic<bool> gPending{false};
std::atomic<bool> gReady{false};
std::atomic<bool> gWarmPending{false};
std::atomic<bool> gPreviewPending{false};
std::atomic<uint64_t> gPreviewGeneration{0};
NSMutableArray<AVAudioPlayer*>* gPlayers = nil;
AVAudioPlayer* gPreviewPlayer = nil;
NSData* gCustomData = nil;
int gPreset = 0;
int gVolume = 0;
bool gReloadScheduled = false;
int gNotifyToken = 0;

dispatch_queue_t AudioQueue() {
  static dispatch_queue_t queue = dispatch_queue_create(
      "org.mozc.typing-sound", DISPATCH_QUEUE_SERIAL);
  return queue;
}
void StopVoices() {
  gReady.store(false, std::memory_order_release);
  for (AVAudioPlayer* player in gPlayers) [player stop];
  gPlayers = nil;
  gCustomData = nil;
  gPreset = 0;
  gVolume = 0;
}
void Reload() {
  const Snapshot s = Load();
  const int preset = s.settings.preset;
  const int volume = s.settings.volume;
  if (!s.valid || !s.settings.enabled || volume == 0) {
    StopVoices();
    return;
  }
  NSData* custom = preset >= kFirstCustom ? s.dictionary[SlotKey(preset - kFirstCustom)] : nil;
  if (gPreset == preset && gPlayers.count &&
      (!custom || [gCustomData isEqualToData:custom])) {
    if (gVolume != volume) {
      for (AVAudioPlayer* player in gPlayers) player.volume = volume / 100.0f;
      gVolume = volume;
    }
    return;
  }
  StopVoices();
  NSData* data = DataFor(s);
  if (!data) return;
  gPlayers = [[NSMutableArray alloc] initWithCapacity:kVoices];
  for (int i = 0; i < kVoices; ++i) {
    AVAudioPlayer* player = [[AVAudioPlayer alloc] initWithData:data error:nullptr];
    if (!player) continue;
    player.volume = volume / 100.0f;
    [gPlayers addObject:player];
  }
  [gPlayers.firstObject prepareToPlay];
  gPreset = preset;
  gVolume = volume;
  gCustomData = custom;
  gReady.store(gPlayers.count > 0, std::memory_order_release);
}
void ScheduleReload() {
  if (gReloadScheduled) return;
  gReloadScheduled = true;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), AudioQueue(), ^{
    @autoreleasepool {
      gReloadScheduled = false;
      Reload();
    }
  });
}
}  // namespace

static EditState ToEditState(const Snapshot& s) {
  EditState result;
  result.valid = s.valid;
  result.settings = s.settings;
  for (int slot = 0; slot < kCustomCount; ++slot) {
    NSData* data = s.dictionary[SlotKey(slot)];
    if (ValidSound(data)) {
      const auto* p = static_cast<const uint8_t*>(data.bytes);
      result.sounds[slot].assign(p, p + data.length);
    }
  }
  return result;
}
EditState ReadEditState() { @autoreleasepool { return ToEditState(Load()); } }
SaveResult SaveEditState(const EditState& expected, const EditState& edited) {
  @autoreleasepool {
    if (!ValidEditState(edited)) return SaveResult::kFailed;
    Snapshot current = Load();
    if (!(ToEditState(current) == expected)) return SaveResult::kFailed;
    Snapshot s;
    s.valid = true;
    s.settings = edited.settings;
    s.dictionary = [NSMutableDictionary dictionary];
    for (int slot = 0; slot < kCustomCount; ++slot) {
      const auto& bytes = edited.sounds[slot];
      if (!bytes.empty()) s.dictionary[SlotKey(slot)] =
          [NSData dataWithBytes:bytes.data() length:bytes.size()];
    }
    return Save(s);
  }
}
bool ImportDraftSound(EditState& edited, int slot, const std::string& path, std::string* error) {
  @autoreleasepool {
    auto fail = [error](const char* message) {
      if (error) *error = message;
      return false;
    };
    if (!ValidSlot(slot) || path.empty() || path.find('\0') != std::string::npos) return fail("Invalid slot or file path.");
    // Open only the chosen local file; never follow a final symlink or block
    // on a FIFO. The opened descriptor, not a second path lookup, is checked.
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return fail("Cannot open the selected regular file.");
    struct stat st{};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 44 ||
        st.st_size > static_cast<off_t>(wave::kMaxImportBytes)) {
      close(fd);
      return fail("Not a regular WAV file within the size limit.");
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(st.st_size));
    size_t read_bytes = 0;
    while (read_bytes < bytes.size()) {
      const ssize_t n = read(fd, bytes.data() + read_bytes, bytes.size() - read_bytes);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) break;
      read_bytes += static_cast<size_t>(n);
    }
    uint8_t extra = 0;
    const ssize_t tail = read(fd, &extra, 1);
    close(fd);
    if (read_bytes != bytes.size() || tail != 0) return fail("File changed or could not be read.");
    const auto canonical = wave::Canonicalize(bytes.data(), bytes.size());
    if (canonical.empty()) return fail("Use uncompressed 16-bit PCM WAV, mono/stereo, 44.1/48 kHz, 5–250 ms.");
    return EditImport(edited, slot, canonical) || fail("Slot unavailable.");
  }
}
void StopPreview() {
  gPreviewGeneration.fetch_add(1, std::memory_order_acq_rel);
  dispatch_async(AudioQueue(), ^{
    @autoreleasepool {
      [gPreviewPlayer stop];
      gPreviewPlayer = nil;
    }
  });
}
bool PreviewDraft(const EditState& edited, int preset) {
  if (!edited.valid || !edited.settings.enabled || edited.settings.volume <= 0 ||
      edited.settings.volume > 100 || !ValidPreset(preset, edited.settings.custom_mask)) return false;
  if (gPreviewPending.exchange(true, std::memory_order_acq_rel)) return false;
  const uint64_t generation = gPreviewGeneration.load(std::memory_order_acquire);
  const int volume = edited.settings.volume;
  std::vector<uint8_t> custom;
  if (preset >= kFirstCustom) custom = edited.sounds[preset - kFirstCustom];
  const auto requested = Clock::now();
  dispatch_async(AudioQueue(), ^{
    @autoreleasepool {
      [gPreviewPlayer stop];
      gPreviewPlayer = nil;
      if (generation == gPreviewGeneration.load(std::memory_order_acquire) &&
          Clock::now() - requested < std::chrono::milliseconds(500) &&
          !IsSecureEventInputEnabled()) {
        const auto bytes = preset < kFirstCustom ? MakeBuiltinWave(preset) : custom;
        if (!bytes.empty() && (preset < kFirstCustom || wave::IsCanonical(bytes.data(), bytes.size()))) {
          NSData* data = [NSData dataWithBytes:bytes.data() length:bytes.size()];
          gPreviewPlayer = [[AVAudioPlayer alloc] initWithData:data error:nullptr];
          gPreviewPlayer.volume = volume / 100.0f;
          if (generation == gPreviewGeneration.load(std::memory_order_acquire) &&
              !IsSecureEventInputEnabled()) [gPreviewPlayer play];
          else gPreviewPlayer = nil;
        }
      }
      gPreviewPending.store(false, std::memory_order_release);
    }
  });
  return true;
}
void WarmUp() {
  if (gWarmPending.exchange(true, std::memory_order_acq_rel)) return;
  dispatch_async(AudioQueue(), ^{
    @autoreleasepool {
      static bool registered = false;
      if (!registered) {
        registered = notify_register_dispatch(kChangeNotification, &gNotifyToken, AudioQueue(), ^(int) {
          ScheduleReload();
        }) == NOTIFY_STATUS_OK;
      }
      // Fail closed if changes (including OFF) cannot be received. A later
      // input-method activation retries registration and reloads preferences.
      if (registered) ScheduleReload();
      else StopVoices();
      gWarmPending.store(false, std::memory_order_release);
    }
  });
}
void TryPlay() {
  if (!gReady.load(std::memory_order_acquire) || gPending.exchange(true, std::memory_order_acq_rel)) return;
  const auto requested = Clock::now();
  dispatch_async(AudioQueue(), ^{
    @autoreleasepool {
      if (gReady.load(std::memory_order_acquire) &&
          Clock::now() - requested < std::chrono::milliseconds(50) &&
          !IsSecureEventInputEnabled()) {
        for (AVAudioPlayer* player in gPlayers) {
          if (![player isPlaying]) {
            player.currentTime = 0;
            if (!IsSecureEventInputEnabled()) [player play];
            break;
          }
        }
      }
      gPending.store(false, std::memory_order_release);
    }
  });
}
}  // namespace mozc::typing_sound

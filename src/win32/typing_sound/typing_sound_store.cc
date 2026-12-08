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

#include "win32/typing_sound/typing_sound_store.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#include <utility>
#include <vector>

#include "base/system_util.h"
#include "base/win32/wide_char.h"
#include "typing_sound/typing_sound.h"

namespace mozc::win32::typing_sound {
namespace {
constexpr wchar_t kSnapshotName[] = L"\\settings.v1.bin";

class File {
 public:
  explicit File(HANDLE handle) : handle_(handle) {}
  ~File() { Close(); }
  File(const File&) = delete;
  File& operator=(const File&) = delete;
  bool Valid() const { return handle_ != INVALID_HANDLE_VALUE; }
  HANDLE Get() const { return handle_; }
  void Close() {
    if (Valid()) ::CloseHandle(std::exchange(handle_, INVALID_HANDLE_VALUE));
  }
 private:
  HANDLE handle_;
};

bool IsRegular(HANDLE handle) {
  if (::GetFileType(handle) != FILE_TYPE_DISK) return false;
  BY_HANDLE_FILE_INFORMATION info{};
  return ::GetFileInformationByHandle(handle, &info) &&
         !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

// Bound the allocation using the opened handle; deny writers while reading.
// FILE_SHARE_DELETE permits our own atomic replacement while a reader runs.
std::vector<uint8_t> ReadBounded(HANDLE handle, size_t limit) {
  LARGE_INTEGER size{};
  if (!IsRegular(handle) || !::GetFileSizeEx(handle, &size) ||
      size.QuadPart <= 0 || static_cast<uint64_t>(size.QuadPart) > limit) return {};
  std::vector<uint8_t> bytes(static_cast<size_t>(size.QuadPart));
  DWORD got = 0;
  if (!::ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr) ||
      got != bytes.size()) return {};
  uint8_t extra = 0;
  if (!::ReadFile(handle, &extra, 1, &got, nullptr) || got != 0) return {};
  return bytes;
}

File OpenRead(const std::wstring& path) {
  return File(::CreateFileW(path.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
}

bool SaveSnapshot(const std::wstring& directory, const Snapshot& s) {
  const auto bytes = EncodeSnapshot(s);
  if (bytes.empty()) return false;
  // The writer holds the share-denying lock. CREATE_NEW prevents following a
  // preexisting temporary-file link or overwriting unrelated files.
  const std::wstring temp = directory + L"\\settings-" +
      std::to_wstring(::GetCurrentProcessId()) + L"-" +
      std::to_wstring(::GetTickCount64()) + L".tmp";
  File file(::CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
      FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!file.Valid()) return false;
  DWORD written = 0;
  const bool ok = ::WriteFile(file.Get(), bytes.data(), static_cast<DWORD>(bytes.size()),
                             &written, nullptr) && written == bytes.size() &&
                  ::FlushFileBuffers(file.Get());
  file.Close();
  const std::wstring target = directory + kSnapshotName;
  if (ok && ::MoveFileExW(temp.c_str(), target.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
  ::DeleteFileW(temp.c_str());
  return false;
}

// One read-modify-replace transaction, including across config processes.
// The lock is released by the OS even if the writer terminates unexpectedly.
template <typename Change>
core::SaveResult Update(Change change) {
  const auto dir = SettingsDirectory();
  if (!EnsureDirectory(dir)) return core::SaveResult::kFailed;
  File lock(::CreateFileW((dir + L"\\settings.lock").c_str(), GENERIC_READ | GENERIC_WRITE,
      0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!lock.Valid() || !IsRegular(lock.Get())) return core::SaveResult::kFailed;
  Snapshot s = LoadSnapshot(dir);
  if (!change(s) || !SaveSnapshot(dir, s)) return core::SaveResult::kFailed;
  // Directory notification is supplied by the OS, not a second custom IPC.
  return core::SaveResult::kSaved;
}
}  // namespace

std::wstring SettingsDirectory() {
  const std::string profile = SystemUtil::GetUserProfileDirectory();
  if (profile.empty()) return {};
  const auto path = Utf8ToWide(profile);
  if (path.empty()) return {};
  return path + L"\\typing_sound";
}

bool EnsureDirectory(const std::wstring& directory) {
  if (directory.empty()) return false;
  if (!::CreateDirectoryW(directory.c_str(), nullptr) &&
      ::GetLastError() != ERROR_ALREADY_EXISTS) return false;
  const DWORD attrs = ::GetFileAttributesW(directory.c_str());
  return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) &&
         !(attrs & FILE_ATTRIBUTE_REPARSE_POINT);
}

Snapshot LoadSnapshot(const std::wstring& directory) {
  if (directory.empty()) return InvalidSnapshot();
  const DWORD attrs = ::GetFileAttributesW(directory.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
      (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return InvalidSnapshot();
  const std::wstring path = directory + kSnapshotName;
  // Save the error before any other API can overwrite it.
  File file = OpenRead(path);
  if (!file.Valid()) {
    const DWORD error = ::GetLastError();
    return error == ERROR_FILE_NOT_FOUND ? Snapshot{} : InvalidSnapshot();
  }
  return DecodeSnapshot(ReadBounded(file.Get(), kMaxSnapshotBytes));
}

core::EditState ToEditState(const Snapshot& s) {
  return {s.valid, s.settings, s.sounds};
}
core::EditState ReadUserEditState() {
  const auto dir = SettingsDirectory();
  return ToEditState(EnsureDirectory(dir) ? LoadSnapshot(dir) : InvalidSnapshot());
}
core::SaveResult SaveUserEditState(const core::EditState& expected,
                                   const core::EditState& edited) {
  if (!core::ValidEditState(edited)) return core::SaveResult::kFailed;
  return Update([&](Snapshot& s) {
    if (!(ToEditState(s) == expected)) return false;
    s = Snapshot{edited.valid, edited.settings, edited.sounds};
    return true;
  });
}

bool ImportUserSound(core::EditState& edited, int slot, const std::string& path, std::string* error) {
  auto fail = [&](const char* message) {
    if (error) *error = message;
    return false;
  };
  if (slot < 0 || slot >= core::kCustomCount || path.empty() ||
      path.find('\0') != std::string::npos) return fail("Invalid slot or file path.");
  const std::wstring wide = Utf8ToWide(path);
  // The dialog supplies an absolute local drive path. Reject device names,
  // UNC paths and alternate data streams before opening anything.
  if (wide.size() < 3 || wide[1] != L':' ||
      (wide[2] != L'\\' && wide[2] != L'/') ||
      !((wide[0] >= L'A' && wide[0] <= L'Z') ||
        (wide[0] >= L'a' && wide[0] <= L'z')) ||
      wide.find(L':', 2) != std::wstring::npos) {
    return fail("Choose a regular file on a local drive.");
  }
  const wchar_t root[] = {wide[0], L':', L'\\', L'\0'};
  const UINT drive = ::GetDriveTypeW(root);
  if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE &&
      drive != DRIVE_RAMDISK && drive != DRIVE_CDROM) {
    return fail("Choose a regular file on a local drive.");
  }
  File file = OpenRead(wide);
  if (!file.Valid()) return fail("Cannot open the selected file.");
  const auto bytes = ReadBounded(file.Get(), core::wave::kMaxImportBytes);
  auto canonical = core::wave::Canonicalize(bytes.data(), bytes.size());
  if (canonical.empty()) return fail("Use PCM WAV, 16-bit, mono/stereo, 44.1/48 kHz, 5-250 ms.");
  file.Close();
  return core::EditImport(edited, slot, std::move(canonical)) || fail("Slot unavailable.");
}
}  // namespace mozc::win32::typing_sound

namespace mozc::typing_sound {
EditState ReadEditState() { return win32::typing_sound::ReadUserEditState(); }
SaveResult SaveEditState(const EditState& expected, const EditState& edited) {
  return win32::typing_sound::SaveUserEditState(expected, edited);
}
bool ImportDraftSound(EditState& edited, int slot, const std::string& path, std::string* error) {
  return win32::typing_sound::ImportUserSound(edited, slot, path, error);
}
}  // namespace mozc::typing_sound

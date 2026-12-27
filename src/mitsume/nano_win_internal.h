// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_MITSUME_NANO_WIN_INTERNAL_H_
#define MOZC_MITSUME_NANO_WIN_INTERNAL_H_

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>

namespace mozc::mitsume::internal {

// The universal MSI's server is x64 even when the native OS is ARM64.
// The caller has already checked the server directory and its mitsume child.
template <typename IsRegular>
std::wstring UniversalWorkerDirectory(const std::wstring& directory,
                                      USHORT native_machine, IsRegular regular) {
  if (native_machine == IMAGE_FILE_MACHINE_AMD64) return directory;
  if (native_machine != IMAGE_FILE_MACHINE_ARM64) return {};

  const auto arm64 = directory + L"\\mitsume\\arm64";
  if (!regular(arm64, true) || !regular(arm64 + L"\\msvcp140.dll", false) ||
      !regular(arm64 + L"\\vcruntime140.dll", false)) {
    return {};
  }
  return arm64;
}

}  // namespace mozc::mitsume::internal

#endif  // MOZC_MITSUME_NANO_WIN_INTERNAL_H_

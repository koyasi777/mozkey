// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/nano_win_internal.h"

#include <string>

#include "testing/gunit.h"

namespace mozc::mitsume::internal {
namespace {

constexpr wchar_t kServerDir[] = LR"(C:\Program Files\Mozkey)";

TEST(MitsumeWindowsTest, NativeX64UsesServerDirectory) {
  const auto unexpected = [](const std::wstring&, bool) {
    ADD_FAILURE();
    return false;
  };
  EXPECT_EQ(UniversalWorkerDirectory(kServerDir, IMAGE_FILE_MACHINE_AMD64,
                                     unexpected),
            kServerDir);
}

TEST(MitsumeWindowsTest, UnknownMachineDoesNotSelectX64) {
  constexpr USHORT machines[] = {IMAGE_FILE_MACHINE_UNKNOWN,
                                 IMAGE_FILE_MACHINE_I386};
  const auto present = [](const std::wstring&, bool) { return true; };
  for (USHORT machine : machines) {
    EXPECT_TRUE(UniversalWorkerDirectory(kServerDir, machine, present).empty());
  }
}

TEST(MitsumeWindowsTest, Arm64RequiresItsOwnRuntime) {
  const std::wstring arm64 = LR"(C:\Program Files\Mozkey\mitsume\arm64)";
  const auto msvcp = arm64 + L"\\msvcp140.dll";
  const auto vcruntime = arm64 + L"\\vcruntime140.dll";
  const auto resolve = [&](const std::wstring& missing) {
    return UniversalWorkerDirectory(
        kServerDir, IMAGE_FILE_MACHINE_ARM64,
        [&](const std::wstring& path, bool directory) {
          if (path == missing) return false;
          return directory ? path == arm64 : path == msvcp || path == vcruntime;
        });
  };
  EXPECT_EQ(resolve(L""), arm64);
  EXPECT_TRUE(resolve(arm64).empty());
  EXPECT_TRUE(resolve(msvcp).empty());
  EXPECT_TRUE(resolve(vcruntime).empty());
}

}  // namespace
}  // namespace mozc::mitsume::internal

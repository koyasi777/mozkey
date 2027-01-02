// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_MITSUME_LINUX_RUNTIME_H_
#define MOZC_MITSUME_LINUX_RUNTIME_H_

#include <functional>
#include <string>

namespace mozc::mitsume {

struct LinuxRuntime {
  std::string worker;
  std::string model_directory;
};

// Build and platform support, independent of the installed model packages.
bool LinuxRuntimeSupported();

// Cheap package and trust checks for the server and settings dialog.
// Does not read model contents or invoke executables.
LinuxRuntime InstalledLinuxRuntime(bool medium = false);

// Additional SHA-256 verification on the dispatch thread before loading a
// model. This may also be called by the package audit binary.
// A revoked startup fails closed. An audit without a callback always
// uses the whole-file digest. Startup can check fixed consecutive regions
// in parallel. Both modes require the exact size and verify every byte.
// The cancellation predicate is called only on the dispatching thread.
bool VerifyLinuxModel(const std::string& directory, bool medium,
                      const std::function<bool()>& cancelled = {});

}  // namespace mozc::mitsume

#endif  // MOZC_MITSUME_LINUX_RUNTIME_H_

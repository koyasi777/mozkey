// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_MITSUME_MAC_RUNTIME_H_
#define MOZC_MITSUME_MAC_RUNTIME_H_

#include <string>

namespace mozc::mitsume {

// The package flag applies to the IMK client, converter and settings tool.
// A normal package must ignore leftovers from an earlier in-place upgrade.
bool MacNanoEnabled();

struct MacRuntime {
  std::string worker;
  std::string model_directory;
};

// Returns empty paths for an incomplete, redirected or unsafe installation.
MacRuntime InstalledMacRuntime(bool medium = false);

}  // namespace mozc::mitsume

#endif  // MOZC_MITSUME_MAC_RUNTIME_H_

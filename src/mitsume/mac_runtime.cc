// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/mac_runtime.h"

#include <sys/stat.h>
#include <unistd.h>

#include <string>

#include "base/system_util.h"

namespace mozc::mitsume {
namespace {

bool InstallationParent(const char* path) {
  // macOS system directories may grant writes to wheel or admin.
  struct stat info;
  return ::lstat(path, &info) == 0 && S_ISDIR(info.st_mode) &&
         info.st_uid == 0 && !(info.st_mode & S_IWOTH) &&
         (!(info.st_mode & S_IWGRP) || info.st_gid == 0 || info.st_gid == 80);
}

bool Trusted(const std::string& path, bool directory) {
  struct stat info;
  if (::lstat(path.c_str(), &info) != 0 || info.st_uid != 0 ||
      (info.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
    return false;
  }
  return directory ? S_ISDIR(info.st_mode)
                   : S_ISREG(info.st_mode) && info.st_size > 0 &&
                         ::access(path.c_str(), R_OK) == 0;
}

}  // namespace

bool MacNanoEnabled() {
#ifdef MOZKEY_MACOS_MITSUME
  return true;
#else
  return false;
#endif
}

MacRuntime InstalledMacRuntime(bool medium) {
  if (!MacNanoEnabled()) return {};
#ifndef MOZKEY_MACOS_MITSUME_MEDIUM
  if (medium) return {};
#endif
  const std::string resources = SystemUtil::GetServerDirectory();
  const std::string root = resources + "/MitsumeRuntime";
  const std::string worker = root + "/mozkey_mitsume_worker";
  const std::string model = root + (medium ? "/medium" : "/nano");
  // Check each component without following links. Only the OSS bundle at
  // its fixed system location may provide code or data.
  const std::string app = "/Library/Input Methods/Mozc.app";
  if (resources != app + "/Contents/Resources" ||
      !InstallationParent("/Library") ||
      !InstallationParent("/Library/Input Methods") || !Trusted(app, true) ||
      !Trusted(app + "/Contents", true) || !Trusted(resources, true) ||
      !Trusted(root, true)) {
    return {};
  }
  if (!Trusted(worker, false) || ::access(worker.c_str(), X_OK) != 0 ||
      !Trusted(model, true) || !Trusted(model + "/config.json", false) ||
      !Trusted(model + "/vocab.json", false) ||
      !Trusted(model + "/model.safetensors", false)) {
    return {};
  }
  return {worker, model};
}

}  // namespace mozc::mitsume

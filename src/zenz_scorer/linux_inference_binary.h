// Copyright 2027 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_ZENZ_SCORER_LINUX_INFERENCE_BINARY_H_
#define MOZC_ZENZ_SCORER_LINUX_INFERENCE_BINARY_H_

#include <sys/stat.h>
#include <unistd.h>

#include <string>

#if defined(__x86_64__) && !defined(__ILP32__) && defined(__GNUC__)
#include <cpuid.h>
#endif

namespace mozc::zenz_scorer {

// Keep this code and the scorer at the baseline ISA. Only the optional
// sibling process uses the flags in build_linux_llama.sh. AVX builtins also
// require OS support for saving vector state. Check F16C separately for
// Clang versions that do not accept "f16c" in __builtin_cpu_supports.
inline bool SupportsLinuxAvx2Worker() {
#if defined(__x86_64__) && !defined(__ILP32__) && defined(__GNUC__)
  unsigned int a, b, c, d;
  return __get_cpuid(1, &a, &b, &c, &d) && (c & bit_F16C) &&
         __builtin_cpu_supports("sse4.2") && __builtin_cpu_supports("popcnt") &&
         __builtin_cpu_supports("avx") && __builtin_cpu_supports("avx2") &&
         __builtin_cpu_supports("fma");
#else
  return false;
#endif
}

// The directory comes from the running scorer image. Never search PATH,
// inspect environment overrides, or retry a submitted request on failure.
inline std::string SelectLinuxInferenceBinary(const std::string& portable,
                                               bool supported) {
  if (!supported || !portable.starts_with('/') ||
      !portable.ends_with("/llama-server")) {
    return portable;
  }
  const std::string dir = portable.substr(0, portable.rfind('/'));
  struct stat parent = {};
  if (::lstat(dir.c_str(), &parent) != 0 || !S_ISDIR(parent.st_mode) ||
      (parent.st_mode & (S_IWGRP | S_IWOTH)) ||
      (parent.st_uid != 0 && parent.st_uid != ::geteuid())) {
    return portable;
  }
  const std::string candidate = dir + "/llama-server-avx2";
  struct stat file = {};
  if (::lstat(candidate.c_str(), &file) != 0 || !S_ISREG(file.st_mode) ||
      file.st_uid != parent.st_uid || (file.st_mode & 07777) != 0755) {
    return portable;
  }
  return candidate;
}

}  // namespace mozc::zenz_scorer
#endif  // MOZC_ZENZ_SCORER_LINUX_INFERENCE_BINARY_H_

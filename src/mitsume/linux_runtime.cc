// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "mitsume/linux_runtime.h"

#include <sys/stat.h>
#include <unistd.h>

#include <functional>
#include <string>

// A normal package must ignore any remnants of a previous optional package.
// glibc 2.34 provides the closefrom file action needed by our child transport.
#if defined(MOZKEY_LINUX_MITSUME) && defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 34)
#define MOZKEY_LINUX_MITSUME_SUPPORTED
#endif
#endif

#ifdef MOZKEY_LINUX_MITSUME_SUPPORTED
#include <fcntl.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>

#include "base/system_util.h"
#endif

namespace mozc::mitsume {

#ifdef MOZKEY_LINUX_MITSUME_SUPPORTED
namespace {

// Equal consecutive regions of the exact expanded Nano / packed Medium
// files below. Generated offline only after checking the full SHA-256.
// The package audit always uses the original full-file digest.
// Both sizes use the same four-lane ceiling. On smaller systems the team
// shares these regions, with a full-file check on a single allowed CPU.
constexpr std::array<std::string_view, 4> kNanoRegions = {
    "13a87a4c843426227bea8454089758fdf879064ab91b208b09f64336e634ba45",
    "52f6c1a6987baf1df393a339a21c3cac8b1debcb296814a4de72a86125bcccbb",
    "d6b9f0ef9ab6736a599138b0e8b51498a3fb228e8453e7b2fc660f5b1171ef58",
    "ac0b8a77c0665536101a40057af658ace7ff7c0e2434788c7fb7cc45b85c6742"};
constexpr std::array<std::string_view, 4> kMediumRegions = {
    "323529de872d8673d0984230e13898e8f87eb69e72c643918c2adb9779de0c49",
    "747832e29a5ac5d943f4b4af9508e7224d498070dee2658c7e0a094a10ef8e04",
    "a56d59ffd67e6d8467c11a0414c94bd7146d718018b7f212a0eab4807d40a41f",
    "d267b2dbafd6ed8ddcdde68ba35811479bc0f57aa9bdd554f0476bc0b33c3e39"};

// Keep lengths and digests together. The settings dialog never hashes weights
// on the UI thread. The worker verifies the exact same variant before launch.
// Sources: tools/mitsume/build_worker.py and pack_medium.py.
struct Asset {
  off_t bytes;
  std::string_view sha256;
  std::span<const std::string_view> regions = {};
};
constexpr Asset kVocab = {
    51838, "14cc2904402d95ee037070133d0964663d34145d189dbc9997950d4d8c577bb7"};
constexpr Asset kNanoConfig = {
    5399, "4eb058ebef9c0089b3802c73b163e7cd06eeaf9b7590e7e19475766f7349f2ca"};
constexpr Asset kMediumConfig = {
    5219, "f01c1af6daf9289586228464d5ac788912e57901ae71af11856d1b3ec7d75aec"};
constexpr Asset kNano = {
    19763268, "1033a6026f485999dbfff62eac9aed7956bcdbcb2ab6f8a6eace09eb7d6f9a79"};
constexpr Asset kExpandedNano = {
    29514248, "e996838459e3dd1e3c9d242ba8ab214a9d75e7ab513d9dc7b375b09b76a70461",
    kNanoRegions};
constexpr Asset kMedium = {
    442977872, "672ab473614efece38238f03e98df313440d09c7c424b7c693aba9372316f85b"};
constexpr Asset kPackedMedium = {
    198550200, "6eec4f5748f1251a519785556c889349b736f7d3f68364624cdfbe2ef9f2b189",
    kMediumRegions};

// Caller validates every path component from the root down. Do not accept
// links, writable parent directories or privileged executables.
bool TrustedEntry(const std::string& path, const struct stat& info,
                  bool directory, bool executable = false) {
  if (info.st_uid != 0 ||
      (info.st_mode & (S_IWGRP | S_IWOTH)) != 0)
    return false;
  if (directory)
    return S_ISDIR(info.st_mode) && ::access(path.c_str(), X_OK) == 0;
  return S_ISREG(info.st_mode) && info.st_size > 0 &&
         !(info.st_mode & (S_ISUID | S_ISGID)) &&
         ::access(path.c_str(), R_OK | (executable ? X_OK : 0)) == 0;
}

bool Trusted(const std::string& path, bool directory, bool executable = false) {
  struct stat info;
  return ::lstat(path.c_str(), &info) == 0 &&
         TrustedEntry(path, info, directory, executable);
}

bool MatchesRegion(int fd, off_t offset, off_t length, std::string_view digest,
                   const std::function<bool()>& cancelled) {
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),
                                                              &EVP_MD_CTX_free);
  if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1)
    return false;
  std::array<unsigned char, 65536> data;
  while (length > 0) {
    if (cancelled && cancelled()) return false;
    const ssize_t n = ::pread(fd, data.data(),
                              std::min<off_t>(length, data.size()), offset);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0 || EVP_DigestUpdate(ctx.get(), data.data(), n) != 1)
      return false;
    length -= n;
    offset += n;
  }
  unsigned int size = 0;
  std::array<unsigned char, EVP_MAX_MD_SIZE> hash;
  if (EVP_DigestFinal_ex(ctx.get(), hash.data(), &size) != 1 || size != 32 ||
      digest.size() != size * 2)
    return false;
  constexpr std::string_view hex = "0123456789abcdef";
  for (unsigned i = 0; i < size; ++i) {
    if (digest[2 * i] != hex[hash[i] >> 4] ||
        digest[2 * i + 1] != hex[hash[i] & 15])
      return false;
  }
  return true;
}

// One short-lived team per load. Only the dispatcher may call cancelled.
// Every worker reads the same descriptor and writes no model or session data.
constexpr size_t kMaxLanes = 4;
class ModelCheck {
 public:
  ModelCheck(int fd, off_t bytes, std::span<const std::string_view> regions)
      : fd_(fd), width_(bytes / regions.size()), regions_(regions) {}

  bool Run(const std::function<bool()>& cancelled, size_t lanes) {
    std::array<pthread_t, kMaxLanes - 1> threads;
    size_t count = 0;
    for (; count + 1 < lanes; ++count) {
      // On resource exhaustion the existing readers claim all remaining work.
      if (pthread_create(&threads[count], nullptr, &ReadOnThread, this) != 0)
        break;
    }
    Read([&] { return abort_.load() || cancelled(); });
    {
      std::unique_lock lock(mu_);
      while (finished_ != count && !abort_.load()) {
        if (cancelled()) abort_ = true;
        if (!abort_.load()) wake_.wait_for(lock, std::chrono::milliseconds(5));
      }
    }
    for (size_t i = 0; i < count; ++i) pthread_join(threads[i], nullptr);
    return !abort_.load() && !cancelled();
  }

 private:
  static void* ReadOnThread(void* arg) {
    auto& check = *static_cast<ModelCheck*>(arg);
    check.Read([&] { return check.abort_.load(); });
    std::lock_guard lock(check.mu_);
    ++check.finished_;
    check.wake_.notify_one();
    return nullptr;
  }

  void Read(const std::function<bool()>& stop) {
    for (;;) {
      const size_t i = next_.fetch_add(1);
      if (i >= regions_.size()) return;
      if (!MatchesRegion(fd_, i * width_, width_, regions_[i], stop)) {
        abort_ = true;
        return;
      }
    }
  }

  const int fd_;
  const off_t width_;
  const std::span<const std::string_view> regions_;
  std::atomic<size_t> next_{0};
  std::atomic<bool> abort_{false};
  std::mutex mu_;
  std::condition_variable wake_;
  size_t finished_ = 0;
};

bool CheckContents(int fd, const Asset& asset,
                   const std::function<bool()>& cancelled) {
  const auto regions = asset.regions;
  if (cancelled && !regions.empty()) {
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof(allowed), &allowed) == 0) {
      const size_t lanes = std::min<size_t>(
          {static_cast<size_t>(CPU_COUNT(&allowed)), regions.size(), kMaxLanes});
      if (lanes > 1 && asset.bytes % regions.size() == 0)
        return ModelCheck(fd, asset.bytes, regions).Run(cancelled, lanes);
    }
  }
  return MatchesRegion(fd, 0, asset.bytes, asset.sha256, cancelled);
}

bool SameFile(const struct stat& a, const struct stat& b) {
  return S_ISREG(b.st_mode) && a.st_dev == b.st_dev && a.st_ino == b.st_ino &&
         a.st_size == b.st_size && a.st_ctim.tv_sec == b.st_ctim.tv_sec &&
         a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

enum class Check { kInstalled, kContents };

bool CheckAsset(const std::string& file, Check check, const Asset& asset,
                const std::function<bool()>& cancelled,
                const Asset* alternate = nullptr) {
  struct stat info;
  if (::lstat(file.c_str(), &info) || !S_ISREG(info.st_mode)) return false;
  const Asset* selected = info.st_size == asset.bytes ? &asset : alternate;
  if (!selected || info.st_size != selected->bytes) return false;
  if (check == Check::kInstalled) return TrustedEntry(file, info, false);
  if (cancelled && cancelled()) return false;
  const int fd = ::open(file.c_str(),
                        O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0) return false;
  struct stat opened;
  struct stat final;
  const bool verified =
      ::fstat(fd, &opened) == 0 && SameFile(info, opened) &&
      CheckContents(fd, *selected, cancelled) &&
      ::lstat(file.c_str(), &final) == 0 && SameFile(opened, final);
  ::close(fd);
  return verified && !(cancelled && cancelled());
}

bool CheckModel(const std::string& dir, bool medium, Check check,
                const std::function<bool()>& cancelled = {}) {
  return CheckAsset(dir + "/config.json", check,
                    medium ? kMediumConfig : kNanoConfig, cancelled) &&
         CheckAsset(dir + "/vocab.json", check, kVocab, cancelled) &&
         CheckAsset(dir + "/model.safetensors", check,
                    medium ? kMedium : kNano, cancelled,
                    medium ? &kPackedMedium : &kExpandedNano);
}

}  // namespace
#endif

bool LinuxRuntimeSupported() {
#ifdef MOZKEY_LINUX_MITSUME_SUPPORTED
  return true;
#else
  return false;
#endif
}

LinuxRuntime InstalledLinuxRuntime(bool medium) {
#ifdef MOZKEY_LINUX_MITSUME_SUPPORTED
  if (::getuid() == 0 || ::getuid() != ::geteuid() || ::getgid() != ::getegid())
    return {};
  const std::string dir = SystemUtil::GetServerDirectory();
  const std::string root = dir + "/mitsume";
  const std::string worker = root + "/mozkey_mitsume_worker";
  const std::string model = root + (medium ? "/medium" : "/nano");
  if (dir != "/usr/lib/mozkey" || !Trusted("/", true) ||
      !Trusted("/usr", true) || !Trusted("/usr/lib", true) ||
      !Trusted(dir, true) ||
      !Trusted(SystemUtil::GetServerPath(), false, true) ||
      !Trusted(root, true) || !Trusted(worker, false, true) ||
      !Trusted(model, true) || !CheckModel(model, medium, Check::kInstalled))
    return {};
  return {worker, model};
#else
  return {};
#endif
}

bool VerifyLinuxModel(const std::string& directory, bool medium,
                      const std::function<bool()>& cancelled) {
#ifdef MOZKEY_LINUX_MITSUME_SUPPORTED
  return CheckModel(directory, medium, Check::kContents, cancelled);
#else
  return false;
#endif
}

}  // namespace mozc::mitsume

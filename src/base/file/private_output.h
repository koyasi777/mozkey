// Copyright 2026 Mozkey contributors.
#ifndef MOZC_BASE_FILE_PRIVATE_OUTPUT_H_
#define MOZC_BASE_FILE_PRIVATE_OUTPUT_H_

#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstddef>
#include <cstdlib>
#include <string>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "base/file_util.h"

namespace mozc {

// For files in a private profile directory. The caller owns the mutation
// lock. The serializer borrows the open descriptor for the duration of the
// call and reports whether the complete payload was written. Never change
// the process umask or reopen the staging file by name. Success means an
// atomic replacement, not a guarantee of durability after power loss.
template <class Serialize>
absl::StatusOr<size_t> WritePrivateProfileFile(const std::string& path,
                                               Serialize serialize) {
  if (path.empty() || path.find('\0') != std::string::npos) {
    return absl::InvalidArgumentError("Invalid profile file path");
  }
  std::string stage = path + ".tmp.XXXXXX";
  int fd = ::mkostemp(stage.data(), O_CLOEXEC);
  if (fd < 0) {
    return absl::PermissionDeniedError("Cannot stage profile file");
  }
  absl::Cleanup cleanup = [&] {
    if (fd >= 0) ::close(fd);
    ::unlink(stage.c_str());
  };
  struct stat st;
  if (::fchmod(fd, 0600) != 0 || !serialize(fd) || ::fstat(fd, &st) != 0 ||
      ::close(std::exchange(fd, -1)) != 0) {
    return absl::PermissionDeniedError("Cannot write profile file");
  }
  if (absl::Status status = FileUtil::AtomicRename(stage, path); !status.ok()) {
    return status;
  }
  std::move(cleanup).Cancel();
  return static_cast<size_t>(st.st_size);
}

}  // namespace mozc
#endif  // Linux desktop
#endif  // MOZC_BASE_FILE_PRIVATE_OUTPUT_H_

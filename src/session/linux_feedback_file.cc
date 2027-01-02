#include "session/linux_feedback_file.h"

#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <string>

#include "base/system_util.h"

namespace mozc::session {
namespace {
constexpr char kDirectory[] = "ai-feedback";
constexpr char kSnapshot[] = "aggregates.tsv";
constexpr char kPending[] = "aggregates.new";
constexpr size_t kMaxBytes = 160 * 1024;
constexpr int kDirectoryFlags = O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW;

struct Descriptor {
  int fd;
  ~Descriptor() { if (fd >= 0) close(fd); }
};

bool SafeFile(const struct stat& st) {
  return S_ISREG(st.st_mode) && st.st_uid == geteuid() && st.st_nlink == 1 &&
         (st.st_mode & 07777) == 0600;
}

bool SafeOrMissing(int dir, const char* name) {
  struct stat st;
  if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) != 0) return errno == ENOENT;
  return SafeFile(st);
}

bool Remove(int dir, const char* name) {
  return SafeOrMissing(dir, name) &&
         (unlinkat(dir, name, 0) == 0 || errno == ENOENT);
}
}  // namespace

LinuxFeedbackFile::~LinuxFeedbackFile() {
  if (directory_ >= 0) close(directory_);
}

bool LinuxFeedbackFile::Open(Access access) {
  const bool create = access == Access::kCreate;
  const bool writable = access != Access::kInspect;
  if (directory_ >= 0) return false;
  const std::string path = SystemUtil::GetUserProfileDirectory();
  if (path.empty() || path.front() != '/') return false;
  Descriptor root{open(path.c_str(), kDirectoryFlags)};
  if (root.fd < 0) return !create && errno == ENOENT;
  struct stat st;
  if (fstat(root.fd, &st) != 0 || st.st_uid != geteuid() ||
      (st.st_mode & 0022) != 0) return false;
  if (create && mkdirat(root.fd, kDirectory, 0700) != 0 && errno != EEXIST) {
    return false;
  }
  Descriptor dir{openat(root.fd, kDirectory, kDirectoryFlags)};
  if (dir.fd < 0) return !create && errno == ENOENT;
  if (fstat(dir.fd, &st) != 0 || st.st_uid != geteuid() ||
      (st.st_mode & 07777) != 0700 ||
      flock(dir.fd, LOCK_EX | LOCK_NB) != 0 ||
      (writable && !Remove(dir.fd, kPending))) {
    return false;
  }
  writable_ = writable;
  directory_ = dir.fd;
  dir.fd = -1;
  return true;
}

bool LinuxFeedbackFile::Read(std::string* bytes) const {
  bytes->clear();
  if (directory_ < 0) return true;
  if (!SafeOrMissing(directory_, kSnapshot)) return false;
  Descriptor in{openat(directory_, kSnapshot,
                       O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW)};
  if (in.fd < 0) return errno == ENOENT;
  struct stat st;
  if (fstat(in.fd, &st) != 0 || !SafeFile(st) ||
      st.st_size <= 0 || st.st_size > static_cast<off_t>(kMaxBytes)) return false;
  bytes->resize(st.st_size);
  for (size_t n = 0; n < bytes->size();) {
    const ssize_t got = read(in.fd, bytes->data() + n, bytes->size() - n);
    if (got < 0 && errno == EINTR) continue;
    if (got <= 0) return false;
    n += got;
  }
  char extra;
  return read(in.fd, &extra, 1) == 0;
}

bool LinuxFeedbackFile::Replace(absl::string_view bytes) const {
  if (!writable_) return false;
  if (bytes.empty()) return Erase();
  if (directory_ < 0 || bytes.size() > kMaxBytes ||
      !SafeOrMissing(directory_, kSnapshot)) return false;
  const int fd = openat(directory_, kPending,
                        O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                        0600);
  if (fd < 0) return false;
  struct stat st;
  bool ok = fstat(fd, &st) == 0 && SafeFile(st);
  while (ok && !bytes.empty()) {
    const ssize_t wrote = write(fd, bytes.data(), bytes.size());
    if (wrote < 0 && errno == EINTR) continue;
    if (wrote <= 0) {
      ok = false;
      break;
    }
    bytes.remove_prefix(wrote);
  }
  // Commit on rename. No synchronous disk flush on the input path. A power
  // loss may discard recent observations, as with other best-effort learning.
  if (close(fd) != 0 || !ok ||
      renameat(directory_, kPending, directory_, kSnapshot) != 0) {
    Remove(directory_, kPending);
    return false;
  }
  return true;
}

bool LinuxFeedbackFile::Erase() const {
  // Clearing a profile that has never been created is a successful no-op.
  if (directory_ < 0) return true;
  return writable_ && Remove(directory_, kPending) &&
         Remove(directory_, kSnapshot);
}
}  // namespace mozc::session
#endif

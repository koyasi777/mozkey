// Copyright 2026 Mozkey contributors.
#include "dictionary/local_lexicon_file.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "config/local_lexicon_id.h"
#include "dictionary/lexicon_tsv.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winternl.h>
#include <bit>
#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif
#elif defined(__APPLE__)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <vector>
#elif defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
#include <fcntl.h>
#include <linux/magic.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace mozc::dictionary {
bool ValidLexiconId(std::string_view id) {
  return config::ValidLocalLexiconId(id);
}

namespace {
using File = LocalLexiconFile;

#ifdef _WIN32
class LexiconHandle final {
 public:
  LexiconHandle() = default;
  LexiconHandle(const LexiconHandle&) = delete;
  LexiconHandle& operator=(const LexiconHandle&) = delete;
  ~LexiconHandle() {
    if (handle_) ::CloseHandle(handle_);
  }

  bool Open(const std::string& profile, const std::string& leaf) {
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) {
      return false;
    }
    TOKEN_ELEVATION elevation{};
    DWORD length = 0;
    const BOOL verified = ::GetTokenInformation(
        token, TokenElevation, &elevation, sizeof(elevation), &length);
    ::CloseHandle(token);
    if (!verified || elevation.TokenIsElevated) return false;

    // Only a literal disk device. Reject redirects, SUBST, UNC, ADS and
    // device syntax before any attempt to resolve a filesystem path.
    if (profile.size() < 3 || profile[1] != ':' || profile[2] != '\\' ||
        !((profile[0] >= 'A' && profile[0] <= 'Z') ||
          (profile[0] >= 'a' && profile[0] <= 'z')) ||
        profile.find_first_of(":/", 2) != std::string::npos) return false;
    const wchar_t drive[] = {static_cast<wchar_t>(profile[0]), L':', 0};
    wchar_t target[512] = {};
    if (!::QueryDosDeviceW(drive, target, 512)) return false;
    std::wstring device(target);
    constexpr std::wstring_view prefix = L"\\Device\\HarddiskVolume";
    if (!device.starts_with(prefix) || device.size() <= prefix.size() ||
        device.find_first_not_of(L"0123456789", prefix.size()) !=
            std::wstring::npos) return false;
    std::string full = profile;
    if (full.back() != '\\') full += '\\';
    full += leaf;
    std::wstring path(full.size(), L'\0');
    const int n = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        full.data(), static_cast<int>(full.size()), path.data(),
        static_cast<int>(path.size()));
    if (n <= 3) return false;
    path.resize(n);
    if (!Child(device + L"\\", false)) return false;
    size_t start = 3;
    for (;;) {
      const size_t end = path.find(L'\\', start);
      const std::wstring part = path.substr(start, end - start);
      if (part.empty() || part.size() > 255 || part.back() == L'.' ||
          part.back() == L' ' ||
          !Child(part, end == path.npos)) return false;
      if (end == path.npos) return true;
      start = end + 1;
    }
  }

  bool Inspect(File::Stamp& stamp) const {
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    if (!::GetFileInformationByHandle(handle_, &info) ||
        !::GetFileInformationByHandleEx(handle_, FileBasicInfo, &basic,
                                         sizeof(basic)) ||
        info.nNumberOfLinks != 1 || !Safe(basic.FileAttributes, true)) {
      return false;
    }
    stamp = {(uint64_t{info.nFileSizeHigh} << 32) | info.nFileSizeLow,
             info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
             static_cast<uint64_t>(basic.LastWriteTime.QuadPart),
             static_cast<uint64_t>(basic.ChangeTime.QuadPart)};
    return true;
  }

  bool Read(std::string& data) const {
    DWORD count = 0;
    return data.empty() ||
           (::ReadFile(handle_, data.data(), static_cast<DWORD>(data.size()),
                       &count, nullptr) && count == data.size());
  }

 private:
  static bool Safe(DWORD attrs, bool file) {
    // RECALL_ON_OPEN, RECALL_ON_DATA_ACCESS and UNPINNED.
    constexpr DWORD reject = FILE_ATTRIBUTE_REPARSE_POINT |
        FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_DEVICE |
        0x00040000 | 0x00400000 | 0x00100000;
    return !(attrs & reject) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) == file;
  }
  bool Child(const std::wstring& name, bool file) {
    // Resolve exactly one component relative to the verified parent handle.
    // Use the existing system module only. No search for or loading of a DLL.
    static const auto create = std::bit_cast<decltype(&::NtCreateFile)>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtCreateFile"));
    if (!create) return false;
    UNICODE_STRING text{};
    text.Length = text.MaximumLength =
        static_cast<USHORT>(name.size() * sizeof(wchar_t));
    text.Buffer = const_cast<wchar_t*>(name.data());
    OBJECT_ATTRIBUTES attributes{};
    attributes.Length = sizeof(attributes);
    attributes.RootDirectory = handle_;
    attributes.ObjectName = &text;
    attributes.Attributes = 0x40;  // OBJ_CASE_INSENSITIVE
    IO_STATUS_BLOCK io{};
    HANDLE opened = nullptr;
    constexpr ULONG options = 0x00200000 | 0x00400000 | 0x20;
    // OPEN_REPARSE_POINT | OPEN_NO_RECALL | SYNCHRONOUS_IO_NONALERT.
    const ACCESS_MASK access = SYNCHRONIZE | FILE_READ_ATTRIBUTES |
                               (file ? FILE_READ_DATA : FILE_TRAVERSE);
    const ULONG sharing = FILE_SHARE_READ | FILE_SHARE_DELETE |
                          (file ? 0 : FILE_SHARE_WRITE);
    const NTSTATUS status = create(&opened, access, &attributes, &io, nullptr,
                                   0, sharing, 1 /* FILE_OPEN */, options,
                                   nullptr, 0);
    if (status < 0 || !opened) {
      // STATUS_SHARING_VIOLATION. Other failures revoke the reference.
      retry_ = file && static_cast<ULONG>(status) == 0xc0000043UL;
      return false;
    }
    if (handle_) ::CloseHandle(handle_);
    handle_ = opened;
    FILE_BASIC_INFO info{};
    return ::GetFileType(handle_) == FILE_TYPE_DISK &&
           ::GetFileInformationByHandleEx(handle_, FileBasicInfo, &info,
                                          sizeof(info)) &&
           Safe(info.FileAttributes, file);
  }
  HANDLE handle_ = nullptr;
  bool retry_ = false;
 public:
  bool retry() const { return retry_; }
};
#elif defined(__APPLE__)
bool LocalMounts(const std::string& path) {
  // Do not probe volumes via statfs(path) before excluding remote mounts.
  if (!path.starts_with("/Users/") && !path.starts_with("/private/")) {
    return false;
  }
  const int count = ::getfsstat(nullptr, 0, MNT_NOWAIT);
  if (count <= 0 || count > 4096) return false;
  std::vector<struct statfs> mounts(count + 8);
  const int n = ::getfsstat(mounts.data(),
      static_cast<int>(mounts.size() * sizeof(struct statfs)), MNT_NOWAIT);
  if (n <= 0 || static_cast<size_t>(n) >= mounts.size()) return false;
  for (int i = 0; i < n; ++i) {
    const auto& m = mounts[i];
    const std::string_view dir(m.f_mntonname);
    if (dir.empty() || !path.starts_with(dir) ||
        (dir.size() > 1 && dir.size() < path.size() && path[dir.size()] != '/')) {
      continue;
    }
    if (!(m.f_flags & MNT_LOCAL) || std::string_view(m.f_fstypename) != "apfs") {
      return false;
    }
  }
  return true;
}

class LexiconHandle final {
 public:
  LexiconHandle() = default;
  LexiconHandle(const LexiconHandle&) = delete;
  LexiconHandle& operator=(const LexiconHandle&) = delete;
  ~LexiconHandle() {
    if (fd_ >= 0) ::close(fd_);
  }
  bool Open(std::string profile, const std::string& leaf) {
    if (!profile.starts_with('/') || ::geteuid() != ::getuid()) return false;
#ifdef __APPLE__
    // The two system aliases are expanded as literals, never followed.
    if (profile.starts_with("/var/") || profile.starts_with("/tmp/")) {
      profile.insert(0, "/private");
    }
    if (::geteuid() == 0 || !LocalMounts(profile + "/" + leaf)) return false;
#endif
    constexpr int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK |
                          O_NOCTTY;
    fd_ = ::open("/", flags | O_DIRECTORY);
    if (fd_ < 0) return false;
    size_t start = 1;
    const std::string path = profile + "/" + leaf;
    for (;;) {
      const size_t end = path.find('/', start);
      const std::string part = path.substr(start, end - start);
      const bool file = end == path.npos;
      if (part.empty() || part == "." || part == "..") return false;
      struct stat before{};
      if (::fstatat(fd_, part.c_str(), &before, AT_SYMLINK_NOFOLLOW) != 0 ||
          (file ? !S_ISREG(before.st_mode) : !S_ISDIR(before.st_mode))) {
        return false;
      }
      const int child = ::openat(fd_, part.c_str(), flags | (file ? 0 : O_DIRECTORY));
      if (child < 0) return false;
      ::close(fd_);
      fd_ = child;
      struct stat actual{};
      if (::fstat(fd_, &actual) != 0 || actual.st_dev != before.st_dev ||
          actual.st_ino != before.st_ino) return false;
#ifdef __APPLE__
      struct statfs fs{};
      if (::fstatfs(fd_, &fs) != 0 || !(fs.f_flags & MNT_LOCAL) ||
          std::string_view(fs.f_fstypename) != "apfs") return false;
#ifdef SF_DATALESS
      if (actual.st_flags & SF_DATALESS) return false;
#endif
#endif
      if (end == path.npos) {
        return file || (actual.st_uid == ::geteuid() && !(actual.st_mode & 0022));
      }
      start = end + 1;
      if (start == profile.size() + 1 &&
          (actual.st_uid != ::geteuid() || (actual.st_mode & 0022))) {
        return false;
      }
    }
  }

  bool Inspect(File::Stamp& stamp) const {
    struct stat s{};
    if (::fstat(fd_, &s) != 0 || !S_ISREG(s.st_mode) || s.st_nlink != 1 ||
        s.st_uid != ::geteuid() || (s.st_mode & 0022) || s.st_size < 0) {
      return false;
    }
#ifdef __APPLE__
    const auto mt = s.st_mtimespec;
    const auto ct = s.st_ctimespec;
#else
    const auto mt = s.st_mtim;
    const auto ct = s.st_ctim;
#endif
    stamp = {static_cast<uint64_t>(s.st_size), static_cast<uint64_t>(s.st_dev),
             static_cast<uint64_t>(s.st_ino), static_cast<uint64_t>(mt.tv_sec),
             static_cast<uint64_t>(mt.tv_nsec),
             static_cast<uint64_t>(ct.tv_sec) * 1000000000 + ct.tv_nsec};
    return true;
  }
  bool Read(std::string& data) const {
    size_t done = 0;
    while (done < data.size()) {
      const auto n = ::read(fd_, data.data() + done, data.size() - done);
      if (n <= 0) return false;
      done += static_cast<size_t>(n);
    }
    return true;
  }
 private:
  int fd_ = -1;
 public:
  bool retry() const { return false; }
};
#elif defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
// Open exactly one component relative to its verified parent. An O_PATH
// descriptor does not activate a device or wait for a FIFO writer. Never
// issue a filesystem stat or descend on an unknown mount.
class LexiconFd final {
 public:
  explicit LexiconFd(int fd = -1) : fd_(fd) {}
  LexiconFd(const LexiconFd&) = delete;
  LexiconFd& operator=(const LexiconFd&) = delete;
  ~LexiconFd() { Reset(-1); }
  int get() const { return fd_; }
  void Reset(int fd) {
    if (fd_ >= 0) ::close(fd_);
    fd_ = fd;
  }
 private:
  int fd_;
};

ssize_t ReadChunk(int fd, char* data, size_t size) {
  ssize_t n;
  do {
    n = ::read(fd, data, size);
  } while (n < 0 && errno == EINTR);
  return n;
}

// Read mount IDs from the kernel's descriptor metadata. fstatfs on a
// network filesystem could itself issue a remote request. Look up only
// the type in this thread's mount namespace, while the mount is pinned.
// Unknown, detached, stacked and userspace filesystems fail closed.
bool LocalMount(int proc, int fd, std::string& parent_id) {
  constexpr int flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
  const std::string info_name = "fdinfo/" + std::to_string(fd);
  LexiconFd info(::openat(proc, info_name.c_str(), flags));
  if (info.get() < 0) return false;
  char block[4096];
  const ssize_t n = ReadChunk(info.get(), block, sizeof(block));
  if (n <= 0) return false;
  std::string_view fields(block, static_cast<size_t>(n));
  constexpr std::string_view tag = "\nmnt_id:\t";
  const size_t pos = fields.find(tag);
  if (pos == fields.npos) return false;
  fields.remove_prefix(pos + tag.size());
  const size_t end = fields.find('\n');
  if (end == fields.npos || !end || end > 20) return false;
  // Keep a copy before reusing block for mountinfo.
  const std::string id(fields.substr(0, end));
  if (id.find_first_not_of("0123456789") != id.npos) return false;
  if (id == parent_id) return true;

  LexiconFd mounts(::openat(proc, "mountinfo", flags));
  if (mounts.get() < 0) return false;
  std::string chunk;
  constexpr size_t kLimit = 4 * 1024 * 1024;
  for (size_t total = 0; total < kLimit;) {
    const ssize_t count = ReadChunk(mounts.get(), block, sizeof(block));
    if (count <= 0) return false;
    total += static_cast<size_t>(count);
    chunk.append(block, static_cast<size_t>(count));
    std::string_view rows(chunk);
    for (;;) {
      const size_t next = rows.find('\n');
      if (next == rows.npos) break;
      std::string_view row = rows.substr(0, next);
      rows.remove_prefix(next + 1);
      if (row.substr(0, row.find(' ')) != id) continue;
      const size_t separator = row.find(" - ");
      if (separator == row.npos) return false;
      row.remove_prefix(separator + 3);
      const std::string_view type = row.substr(0, row.find(' '));
      if (type != "ext4" && type != "ext3" && type != "ext2" &&
          type != "btrfs" && type != "xfs" && type != "f2fs" &&
          type != "tmpfs" && type != "ramfs" && type != "zfs" &&
          type != "bcachefs") return false;
      parent_id.assign(id);
      return true;
    }
    chunk.erase(0, chunk.size() - rows.size());
  }
  return false;
}

bool SafeLexiconDirectory(const struct stat& st, bool direct_parent) {
  if (!S_ISDIR(st.st_mode)) return false;
  if (direct_parent) {
    return st.st_uid == ::geteuid() && !(st.st_mode & 0022);
  }
  // A trusted sticky ancestor such as /tmp cannot have an existing
  // user-owned child exchanged by a different unprivileged user.
  return (st.st_uid == 0 || st.st_uid == ::geteuid()) &&
         (!(st.st_mode & 0022) || (st.st_mode & S_ISVTX));
}

bool SafeLexiconFile(const struct stat& st) {
  return S_ISREG(st.st_mode) && st.st_nlink == 1 &&
         st.st_uid == ::geteuid() && (st.st_mode & S_IRUSR) &&
         !(st.st_mode & (0022 | S_ISUID | S_ISGID)) && st.st_size >= 0;
}

class LexiconHandle final {
 public:
  bool Open(const std::string& profile, const std::string& leaf) {
    if (::geteuid() == 0 || ::getuid() != ::geteuid() ||
        ::getgid() != ::getegid() || ::getauxval(AT_SECURE) ||
        !profile.starts_with('/') || profile.size() + 1 + leaf.size() > 4096 ||
        std::any_of(profile.begin(), profile.end(), [](unsigned char c) {
          return c < 0x20 || c == 0x7f;
        })) return false;

    // The only kernel links followed are fixed /proc/thread-self and
    // fd/<our pinned descriptor>. No caller-controlled path is resolved
    // through procfs. No fallback to a pathname open.
    LexiconFd proc(::open("/proc/thread-self", O_PATH | O_CLOEXEC | O_DIRECTORY));
    struct statfs fs{};
    if (proc.get() < 0 || ::fstatfs(proc.get(), &fs) ||
        fs.f_type != PROC_SUPER_MAGIC) return false;
    constexpr int flags = O_PATH | O_CLOEXEC | O_NOFOLLOW;
    LexiconFd entry(::open("/", flags | O_DIRECTORY));
    std::string mount;
    struct stat st{};
    if (entry.get() < 0 || !LocalMount(proc.get(), entry.get(), mount) ||
        ::fstat(entry.get(), &st) || !SafeLexiconDirectory(st, false))
      return false;

    const std::string path = profile + "/" + leaf;
    size_t start = 1;
    for (;;) {
      const size_t end = path.find('/', start);
      const std::string component = path.substr(start, end - start);
      if (component.empty() || component == "." || component == "..")
        return false;
      entry.Reset(::openat(entry.get(), component.c_str(),
                           flags | (end == path.npos ? 0 : O_DIRECTORY)));
      if (entry.get() < 0 || !LocalMount(proc.get(), entry.get(), mount) ||
          ::fstat(entry.get(), &st)) return false;
      if (end == path.npos) break;
      if (!SafeLexiconDirectory(st, end == profile.size())) return false;
      start = end + 1;
    }
    if (!SafeLexiconFile(st)) return false;
    const std::string name = "fd/" + std::to_string(entry.get());
    file_.Reset(::openat(proc.get(), name.c_str(),
                         O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY));
    struct stat opened{};
    return file_.get() >= 0 && ::fstat(file_.get(), &opened) == 0 &&
           opened.st_dev == st.st_dev && opened.st_ino == st.st_ino &&
           SafeLexiconFile(opened);
  }

  bool Inspect(File::Stamp& stamp) const {
    struct stat st{};
    if (::fstat(file_.get(), &st) || !SafeLexiconFile(st)) return false;
    stamp = {static_cast<uint64_t>(st.st_size),
             static_cast<uint64_t>(st.st_dev),
             static_cast<uint64_t>(st.st_ino),
             static_cast<uint64_t>(st.st_mtim.tv_sec),
             static_cast<uint64_t>(st.st_mtim.tv_nsec),
             static_cast<uint64_t>(st.st_ctim.tv_sec) * 1000000000ULL +
                 static_cast<uint64_t>(st.st_ctim.tv_nsec)};
    return true;
  }

  bool Read(std::string& data) const {
    size_t done = 0;
    while (done < data.size()) {
      const ssize_t n = ReadChunk(file_.get(), data.data() + done, data.size() - done);
      if (n <= 0) return false;
      done += static_cast<size_t>(n);
    }
    char extra;
    return ReadChunk(file_.get(), &extra, 1) == 0;
  }

  bool retry() const { return false; }

 private:
  LexiconFd file_;
};
#endif
}  // namespace

static LocalLexiconFile ReadChecked(const std::string& profile,
                                     const std::string& leaf,
                                     const LocalLexiconFile::Stamp* previous,
                                     DictionaryFileUse use = DictionaryFileUse::kLink) {
#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
  const bool inspect_only = use == DictionaryFileUse::kCandidateProbe ||
                            use == DictionaryFileUse::kEnglishProbe;
  const bool english = use == DictionaryFileUse::kEnglishProbe ||
                       use == DictionaryFileUse::kEnglish;
  size_t max_bytes = LexiconTsv::kMaxBytes;
  if (use == DictionaryFileUse::kImport) max_bytes = kMaxRestoreBytes;
  if (use == DictionaryFileUse::kCandidate ||
      use == DictionaryFileUse::kCandidateProbe) max_bytes = kMaxCandidateBytes;
  if (english) max_bytes = kMaxEnglishFileBytes;
  if (profile.empty() || leaf.empty() || profile.size() > 4096 ||
      profile.find('\0') != profile.npos) return {};
#ifdef __APPLE__
  // Cover both opens and all early returns, including GUI preview reads.
  constexpr int type = IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES;
  const int prior = ::getiopolicy_np(type, IOPOL_SCOPE_THREAD);
  if (prior < 0) return {};
  const bool change = prior != IOPOL_MATERIALIZE_DATALESS_FILES_OFF;
  if (change && ::setiopolicy_np(type, IOPOL_SCOPE_THREAD,
                               IOPOL_MATERIALIZE_DATALESS_FILES_OFF) != 0) return {};
  struct RestorePolicy {
    int saved;
    ~RestorePolicy() {
      if (saved != IOPOL_MATERIALIZE_DATALESS_FILES_OFF)
        (void)::setiopolicy_np(IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES,
                              IOPOL_SCOPE_THREAD, saved);
    }
  } restore{prior};
#endif
  LexiconHandle file;
  File result;
  if (!file.Open(profile, leaf)) {
    if (file.retry()) result.state = File::kRetry;
    return result;
  }
  if (!file.Inspect(result.stamp)) return {};
  if (result.stamp[0] > max_bytes) {
    result.state = File::kTooLarge;
    return result;
  }
  if (inspect_only || (previous && result.stamp == *previous)) {
    result.state = File::kUnchanged;
    return result;
  }
  result.state = File::kRetry;
  std::string bytes(static_cast<size_t>(result.stamp[0]), '\0');
  File::Stamp after{};
  if (!file.Read(bytes)) return result;
  if (!file.Inspect(after)) return {};
  if (after != result.stamp) return result;
  LexiconHandle current;
  if (!current.Open(profile, leaf)) return current.retry() ? result : File{};
  if (!current.Inspect(after)) return {};
  if (after != result.stamp) return result;
  result.state = File::kRead;
  result.bytes = std::move(bytes);
  return result;
#else
  return {};
#endif
}

LocalLexiconFile ReadLocalLexicon(const std::string& profile,
                                   std::string_view id,
                                   const LocalLexiconFile::Stamp* previous) {
  if (!ValidLexiconId(id)) return {};
  return ReadChecked(profile, "lexicon-" + std::string(id) + ".tsv", previous);
}

LocalLexiconFile ReadDictionaryFile(const std::string& source,
                                    const LocalLexiconFile::Stamp* previous,
                                    DictionaryFileUse use) {
#ifdef _WIN32
  // Registrations made via Qt use forward slashes.
  const bool qt_path = use == DictionaryFileUse::kCandidateProbe ||
                       use == DictionaryFileUse::kCandidate ||
                       use == DictionaryFileUse::kEnglishProbe ||
                       use == DictionaryFileUse::kEnglish;
  std::string native;
  if (qt_path && source.size() <= 4096 &&
      source.find('/') != source.npos) {
    native = source;
    std::replace(native.begin(), native.end(), '/', '\\');
  }
  const auto& path = native.empty() ? source : native;
#else
  const auto& path = source;
#endif
  if (path.empty() || path.size() > 4096 || path.starts_with("//") ||
      std::any_of(path.begin(), path.end(), [](unsigned char c) {
        return c < 0x20 || c == 0x7f;
      })) return {};
#ifdef _WIN32
  const auto sep = path.rfind('\\');
  if (sep == path.npos || sep < 2 || path.find('/') != path.npos ||
      path.find(':', 2) != path.npos || path.find("\\\\") != path.npos) return {};
  const auto folder = path.substr(0, sep == 2 ? 3 : sep);
#else
  const auto sep = path.rfind('/');
  if (sep == path.npos || !path.starts_with('/') || sep == 0) return {};
  const auto folder = path.substr(0, sep);
#endif
  const auto name = path.substr(sep + 1);
  if (name.empty() || name == "." || name == ".." ||
      name.find_first_of("*?\"<>|") != name.npos) return {};
  return ReadChecked(folder, name, previous, use);
}

}  // namespace mozc::dictionary

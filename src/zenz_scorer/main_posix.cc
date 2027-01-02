#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#if defined(__APPLE__)
#include <limits.h>
#include <mach-o/dyld.h>
#elif defined(__linux__) && !defined(__ANDROID__)
#include <unistd.h>
#else
#error "Zenz POSIX scorer requires macOS or desktop Linux"
#endif

#include "zenz/zenz_unix_socket_path.h"
#include "zenz_scorer/posix_runtime.h"

namespace {

volatile std::sig_atomic_t g_shutdown_requested = 0;

void HandleSignal(int) { g_shutdown_requested = 1; }

std::string GetExecutablePath() {
#if defined(__APPLE__)
  uint32_t size = PATH_MAX;
  std::vector<char> buffer(size, '\0');
  if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
    buffer.assign(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
      return "";
    }
  }

  char resolved[PATH_MAX] = {};
  if (::realpath(buffer.data(), resolved) != nullptr) {
    return resolved;
  }
  return buffer.data();
#else
  // /proc/self/exe identifies the running binary, even if invoked via a
  // symlink. Grow the buffer rather than accepting a truncated result.
  for (size_t capacity = 256; capacity <= 65536; capacity *= 2) {
    std::vector<char> buffer(capacity);
    const ssize_t size = ::readlink("/proc/self/exe", buffer.data(),
                                    buffer.size());
    if (size <= 0) {
      return "";
    }
    if (static_cast<size_t>(size) < buffer.size()) {
      return std::string(buffer.data(), static_cast<size_t>(size));
    }
  }
  return "";
#endif
}

std::string DirectoryName(std::string_view path) {
  const size_t separator = path.find_last_of('/');
  if (separator == std::string_view::npos) {
    return ".";
  }
  if (separator == 0) {
    return "/";
  }
  return std::string(path.substr(0, separator));
}

}  // namespace

int main() {
  std::signal(SIGINT, HandleSignal);
  std::signal(SIGTERM, HandleSignal);

  const std::string executable_path = GetExecutablePath();
  if (executable_path.empty() || executable_path.front() != '/') {
    std::cerr << "[mozc-zenz-scorer] executable_path_unavailable\n";
    return 1;
  }
#if defined(MOZC_NAGAMOCHI_PROBE) || \
    (defined(__linux__) && defined(MOZC_TEST_NAGAMOCHI))
  // The harness copies this test-only scorer into a private temporary
  // directory. Linux v2 test builds must never use the normal v1 socket.
  if (std::getenv("MOZKEY_NG3_PROBE_ISOLATED_V1") == nullptr) {
    return 2;
  }
  const std::string socket_path = DirectoryName(executable_path) + "/ng3.sock";
#else
  const std::string socket_path = mozc::zenz::GetZenzUnixSocketPath();
#endif
  if (socket_path.empty()) {
    // Do not start the model or guard when the user runtime root is invalid.
    std::cerr << "[mozc-zenz-scorer] socket_path_unavailable\n";
    return 1;
  }

  mozc::zenz_scorer::PosixScorerRuntime runtime(
      mozc::zenz_scorer::BundledPosixRuntimeOptions(
          DirectoryName(executable_path), socket_path));
  std::string error;
  if (!runtime.Start(&error)) {
    std::cerr << "[mozc-zenz-scorer] start failed: " << error << '\n';
    return 1;
  }

  while (g_shutdown_requested == 0) {
    if (!runtime.ServeOne(250, &error)) {
      std::cerr << "[mozc-zenz-scorer] serve failed: " << error << '\n';
      return 1;
    }
  }

  runtime.Stop();
  return 0;
}

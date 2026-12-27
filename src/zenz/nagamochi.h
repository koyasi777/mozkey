// Copyright 2026. Licensed under the same terms as Mozc.
#ifndef MOZC_ZENZ_NAGAMOCHI_H_
#define MOZC_ZENZ_NAGAMOCHI_H_

#include <cstddef>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace mozc::nagamochi {

// The Linux package still uses its v1 scorer and Zenz model. The last
// switch is for exercising the desktop code with a test-only Linux build.
#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_OSX) || \
    defined(MOZC_TEST_NAGAMOCHI)
inline constexpr bool kDesktop = true;
#else
inline constexpr bool kDesktop = false;
#endif

// v2: NUL separates complete UTF-8 records in the size-delimited payload.
// Only the scorer may map a boundary to a numeric token. Never parse a
// token id, JSON or an arbitrary control sequence supplied by the user.
inline constexpr char kBoundary = '\0';
inline constexpr size_t kMaxRecordBytes = 288;  // including EOS
inline constexpr size_t kMaxRecords = 32;
inline constexpr size_t kMaxHistoryBytes = 384;
inline constexpr size_t kMaxInputBytes = 880;  // 1024 - generation and margin
inline constexpr int kEos = 3;

}  // namespace mozc::nagamochi
#endif  // MOZC_ZENZ_NAGAMOCHI_H_

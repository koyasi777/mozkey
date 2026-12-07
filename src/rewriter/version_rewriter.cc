// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "rewriter/version_rewriter.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/const.h"
#include "base/port.h"
#include "base/version.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "request/conversion_request.h"

namespace mozc {
namespace {

constexpr struct {
  absl::string_view key;
  absl::string_view base_candidate;
} kKeyCandList[] = {
    {
        "う゛ぁーじょん",
        "ヴァージョン",
    },
    {
        "ゔぁーじょん",
        "ヴァージョン",
    },
    {
        "ばーじょん",
        "バージョン",
    },
    {
        "Version",
        "Version",
    },
};

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
constexpr absl::string_view PlatformName() {
  if constexpr (port::IsWindows()) {
    return "Windows";
  }
  if constexpr (port::IsMacos()) {
    return "macOS";
  }
  if constexpr (port::IsLinux()) {
    return "Linux";
  }
  if constexpr (port::IsAndroid()) {
    return "Android";
  }
  if constexpr (port::IsIos()) {
    return "iOS";
  }
  if constexpr (port::IsChromeos()) {
    return "ChromeOS";
  }
  if constexpr (port::IsWasm()) {
    return "Wasm";
  }
  return "unknown";
}

// Identify the converter binary, not the host or build machine's CPU.
constexpr absl::string_view ArchitectureName() {
#if defined(_M_ARM64EC)
  return "ARM64EC";
#elif defined(__aarch64__) || defined(__arm64__) || defined(_M_ARM64)
  return "ARM64";
#elif defined(__x86_64__) || defined(_M_X64) || defined(_M_AMD64)
  return "x64";
#elif defined(__i386__) || defined(_M_IX86)
  return "x86";
#elif defined(__arm__) || defined(_M_ARM)
  return "ARM";
#elif defined(__wasm64__)
  return "wasm64";
#elif defined(__wasm32__)
  return "wasm32";
#elif defined(__riscv) && __riscv_xlen == 64
  return "riscv64";
#elif defined(__riscv) && __riscv_xlen == 32
  return "riscv32";
#elif defined(__powerpc64__)
  return "ppc64";
#elif defined(__s390x__)
  return "s390x";
#else
  return "unknown";
#endif
}
#endif  // !GOOGLE_JAPANESE_INPUT_BUILD

}  // namespace

VersionRewriter::VersionRewriter(absl::string_view data_version) {
  const std::string internal_version =
      absl::StrCat(kVersionRewriterVersionPrefix, Version::GetMozcVersion(),
                   "+", data_version);
#ifdef GOOGLE_JAPANESE_INPUT_BUILD
  const std::vector<std::string> outputs = {internal_version};
#else
  const std::string release_version =
      absl::StrCat("Mozkey ", Version::GetMozkeyReleaseVersion());
  const std::vector<std::string> outputs = {
      release_version,
      absl::StrCat(release_version, " (", PlatformName(), " ",
                   ArchitectureName(), "; ", internal_version, ")"),
  };
#endif  // GOOGLE_JAPANESE_INPUT_BUILD
  for (const auto& [key, base_candidate] : kKeyCandList) {
    entries_.emplace(
        key, VersionEntry{std::string(base_candidate), outputs, 9});
  }
}

bool VersionRewriter::Rewrite(const ConversionRequest& request,
                              Segments* segments) const {
  bool result = false;
  for (Segment& segment : segments->conversion_segments()) {
    const auto it = entries_.find(segment.key());
    if (it != entries_.end()) {
      for (size_t j = 0; j < segment.candidates_size(); ++j) {
        const VersionEntry& ent = it->second;
        const converter::Candidate& c = segment.candidate(static_cast<int>(j));
        if (c.value == ent.base_candidate) {
          const auto lid = c.lid;
          const auto rid = c.rid;
          const auto cost = c.cost;
          int rank = std::min<int>(segment.candidates_size(), ent.rank);
          for (const std::string& output : ent.outputs) {
            bool exists = false;
            for (size_t k = 0; k < segment.candidates_size(); ++k) {
              if (segment.candidate(static_cast<int>(k)).value == output) {
                exists = true;
                if (static_cast<int>(k) == rank) {
                  ++rank;
                }
                break;
              }
            }
            if (exists) {
              continue;
            }
            converter::Candidate* new_cand = segment.insert_candidate(rank);
            if (new_cand == nullptr) {
              continue;
            }
            new_cand->lid = lid;
            new_cand->rid = rid;
            new_cand->cost = cost;
            new_cand->value = output;
            new_cand->content_value = output;
            new_cand->key = segment.key();
            new_cand->content_key = segment.key();
            // Version candidates must not be learned.
            new_cand->attributes |= converter::Attribute::NO_LEARNING;
            ++rank;
            result = true;
          }
          break;
        }
      }
    }
  }
  return result;
}

}  // namespace mozc

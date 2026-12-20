// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_MITSUME_PROTOCOL_H_
#define MOZC_MITSUME_PROTOCOL_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "mitsume/evidence.h"
#include "mitsume/worker.h"

namespace mozc::mitsume {
inline constexpr size_t kMaxResponseBytes = 8192;

bool ParseReady(std::string_view frame);
std::string MakeRequest(uint32_t id, const Query& query);
std::shared_ptr<const Evidence> ParseEvidence(std::string_view frame,
                                              uint32_t id, const Query& query);
}  // namespace mozc::mitsume
#endif  // MOZC_MITSUME_PROTOCOL_H_

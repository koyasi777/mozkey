// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_MITSUME_PROTOCOL_H_
#define MOZC_MITSUME_PROTOCOL_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "mitsume/evidence.h"
#include "mitsume/worker.h"

namespace mozc::mitsume {
inline constexpr size_t kMaxResponseBytes = 8192;

bool ParseReady(std::string_view frame, Model model = Model::kNano);
std::string MakeRequest(uint32_t id, const Query& query);
std::shared_ptr<const Evidence> ParseEvidence(std::string_view frame,
                                              uint32_t id, const Query& query);

// Both transports use the same two-stage exchange. A null output denotes
// the one-way cancellation of a reverse pass. Bound the entire exchange
// by one absolute transport deadline.
using Exchange = std::function<bool(std::string&, std::string*)>;
std::shared_ptr<const Evidence> ScoreQuery(uint32_t id, const Query& query,
                                           const PublishForward& publish,
                                           const Exchange& exchange);
}  // namespace mozc::mitsume
#endif  // MOZC_MITSUME_PROTOCOL_H_

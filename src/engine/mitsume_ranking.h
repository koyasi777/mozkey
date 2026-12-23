// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_ENGINE_MITSUME_RANKING_H_
#define MOZC_ENGINE_MITSUME_RANKING_H_

#include <memory>
#include <string>
#include <vector>

#include "converter/converter_interface.h"
#include "converter/segments.h"
#include "mitsume/evidence.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"

namespace mozc::engine {

// One foreground-owned, speculative conversion. No Segment, Lattice or
// ConversionRequest is shared with the worker. Finish consumes it once,
// before the first candidate ID is assigned. On failure the caller runs
// ordinary conversion using the current state.
class MitsumeRanking {
 public:
  static std::shared_ptr<MitsumeRanking> Prepare(
      std::shared_ptr<const ConverterInterface> converter,
      const ConversionRequest& request, const Segments& original,
      std::unique_ptr<Segments> native,
      std::unique_ptr<ConversionAlternatives> alternatives);
  ~MitsumeRanking();

  const std::vector<std::string>& surfaces() const { return surfaces_; }
  bool matched_local() const { return matched_local_; }
  bool Current(const config::Config& config) const;
  bool Finish(const ConverterInterface& converter,
              const ConversionRequest& request, const mitsume::Evidence& scores,
              Segments& current);

 private:
  struct State;
  explicit MitsumeRanking(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
  std::shared_ptr<const LocalLexiconScope> scope_;
  bool matched_local_ = false;
  std::vector<std::string> surfaces_;
};
}  // namespace mozc::engine
#endif  // MOZC_ENGINE_MITSUME_RANKING_H_

// Copyright 2026 Mozkey contributors.
#include "converter/lexicon_conversion.h"

#include "config/local_lexicon_config.h"
#include "protocol/commands.pb.h"
#include "request/options.h"

namespace mozc {

bool LexiconConversion::Eligible(const ConversionRequest& request, bool predictive) {
  const auto& options = request.options();
  const auto& context = request.context();
  if (predictive) {
    if (!options.enable_user_history_for_conversion ||
        request.request().mixed_conversion() ||
        request.composer().GetCursor() != request.composer().GetLength() ||
        !LocalLexiconScope::AllowsPrediction(options.request_type, request.config())) {
      return false;
    }
  } else if (options.request_type != RequestType::CONVERSION ||
             options.composer_key_selection != CONVERSION_KEY ||
             options.use_actual_converter_for_realtime_conversion) {
    return false;
  }
  if (options.used_in_predictor_realtime_conversion ||
      options.use_already_typing_corrected_key ||
      options.create_partial_candidates ||
      options.skip_slow_rewriters || options.reversible_external_learning ||
      options.enable_verified_suggestion_segment_learning ||
      options.skip_pending_revert_for_suggestion_learning ||
      options.use_explicit_key_for_user_history_conversion ||
      request.incognito_mode() || context.is_private_input() ||
      context.input_field_type() != commands::Context::NORMAL ||
      !context.local_lexicon_normal_input() ||
      request.composer().GetInputFieldType() != commands::Context::NORMAL ||
      !request.composer().source_text().empty() ||
      options.max_conversion_candidates_size <= 0 ||
      options.max_conversion_candidates_size >
          static_cast<int>(kMaxConversionCandidatesSize) ||
      config::LocalLexiconsPaused(request.config()) || request.key().empty()) {
    return false;
  }
  return true;
}

std::optional<LexiconConversion> LexiconConversion::Acquire(
    const ConversionRequest& request, const User& user,
    const LexiconWatcher& watcher) {
  if (!Eligible(request)) return std::nullopt;
  LexiconConversion view{user.ContextLexicon(), watcher.Acquire(request.config())};
  if (!view.personal && !view.external.index) return std::nullopt;
  return view;
}

bool LexiconConversion::IsCurrent(const User& user,
                                  const LexiconWatcher& watcher) const {
  return !failed && personal == user.ContextLexicon() &&
         watcher.IsCurrent(external);
}
}  // namespace mozc

// Copyright 2026 Mozkey contributors.
#include "rewriter/external_dictionary_rewriter.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "dictionary/external_dictionary_manager.h"
#include "protocol/commands.pb.h"
#include "request/conversion_request.h"

namespace mozc {

int ExternalDictionaryRewriter::capability(
    const ConversionRequest& request) const {
  if (!manager_ || request.request_type() != ConversionRequest::CONVERSION ||
      request.incognito_mode() || request.context().is_private_input() ||
      request.context().input_field_type() == commands::Context::PASSWORD ||
      request.options().used_in_predictor_realtime_conversion) {
    return RewriterInterface::NOT_AVAILABLE;
  }
  return RewriterInterface::CONVERSION;
}

bool ExternalDictionaryRewriter::Rewrite(
    const ConversionRequest& request, Segments* segments) const {
  if (capability(request) == RewriterInterface::NOT_AVAILABLE ||
      segments == nullptr || segments->conversion_segments_size() == 0) {
    return false;
  }

  // A multi-segment candidate consumes whole existing segments without
  // rewriting any native boundary. Match the entire *typed* conversion reading
  // against an exact key or an opted-in longer key, never a sub-segment.
  constexpr size_t kMaxExternalSegmentSpan = 16;
  const size_t span = segments->conversion_segments_size();
  if (span > kMaxExternalSegmentSpan) return false;

  std::string full_key;
  std::string native_top_value;
  full_key.reserve(request.key().size());
  for (const Segment& part : segments->conversion_segments()) {
    if (part.key().empty() || part.candidates_size() == 0 ||
        part.candidate(0).effective_converted_segment_count() != 1 ||
        (part.candidate(0).attributes &
         converter::Attribute::COMMAND_CANDIDATE)) {
      return false;
    }
    full_key.append(part.key());
    native_top_value.append(part.candidate(0).value);
  }
  if (full_key.empty() || full_key != request.key()) return false;

  Segment* segment = segments->mutable_conversion_segment(0);
  const auto snapshot = manager_->GetSnapshot();
  if (snapshot->entries().empty()) return false;

  // Raw Roman input is an additional lookup key, never a segment key.
  // Only use it when the composer still describes this entire conversion.
  // In particular, do not borrow raw input for a partial or reverse conversion.
  std::string raw_key;
  const auto& composer = request.composer();
  if (request.options().input_mode ==
          ConversionRequest::Options::InputMode::ROMAN &&
      composer.source_text().empty() &&
      composer.GetHandwritingCompositions().empty()) {
    raw_key = composer.GetRawString();
    if (raw_key.empty() || raw_key == full_key || raw_key.size() > 256 ||
        !std::all_of(raw_key.begin(), raw_key.end(), [](unsigned char c) {
          return c >= 0x20 && c <= 0x7e;
        }) ||
        composer.GetQueryForConversion() != full_key) {
      raw_key.clear();
    }
  }
  const auto found = snapshot->entries().find(full_key);
  const auto raw_found = raw_key.empty() ? snapshot->entries().end()
                                        : snapshot->entries().find(raw_key);
  const auto prefix_values = snapshot->LookupPrefix(full_key, raw_key);
  if (found == snapshot->entries().end() && raw_found == snapshot->entries().end() &&
      prefix_values.empty()) {
    return false;
  }

  // Preserve Phase 1 placement for exact matches. Prefix matches follow exact
  // matches, never replacing the native top or an existing identical candidate.
  size_t insertion_index = 1;
  bool changed = false;
  const auto insert = [&](const std::string& value, bool prefix) {
    // The concatenation of existing top candidates is already selectable.
    // Avoid a duplicate full-reading surface across multiple segments.
    if (value == native_top_value) return;
    bool already_present = false;
    for (size_t i = 0; i < segment->candidates_size(); ++i) {
      const converter::Candidate& existing = segment->candidate(i);
      if (existing.value == value &&
          (span == 1 ||
           (existing.key == full_key &&
            existing.effective_converted_segment_count() == span))) {
        already_present = true;
        break;
      }
    }
    if (already_present) return;

    converter::Candidate* candidate =
        segment->insert_candidate(static_cast<int>(insertion_index));
    if (candidate == nullptr) return;
    ++insertion_index;
    const converter::Candidate& base = segment->candidate(0);
    candidate->key = full_key;
    candidate->content_key = full_key;
    candidate->value = value;
    candidate->content_value = value;
    // Selecting this candidate consumes exactly the original native segments.
    // EngineConverter already honors this span for display, focus and commit;
    // no ResizeSegments request or pre-selection Viterbi rerun is necessary.
    candidate->converted_segment_count = static_cast<uint32_t>(span);
    // These fields are presentation metadata copied from the existing
    // conversion, not a new Viterbi/POS analysis of the external word.
    candidate->lid = base.lid;
    candidate->rid = base.rid;
    candidate->cost = base.cost;
    candidate->wcost = base.wcost;
    candidate->structure_cost = base.structure_cost;
    candidate->description = prefix ? "外部辞書（前方一致）" : "外部辞書";
    candidate->attributes |= converter::Attribute::NO_LEARNING |
                             converter::Attribute::NO_VARIANTS_EXPANSION |
                             converter::Attribute::NO_MODIFICATION;
    candidate->ranking_constraints |= converter::RankingConstraint::NO_TOP;
    changed = true;
  };
  // Keep the existing 64-candidate exact-match ceiling across both keys.
  // Native-reading exact matches retain priority; raw exact matches precede
  // all prefix matches. The insertion helper deduplicates candidate surfaces.
  constexpr size_t kMaxExactCandidates = 64;
  const auto insert_exact = [&](const auto& matches) {
    if (matches == snapshot->entries().end()) return;
    for (const std::string& value : matches->second) {
      if (insertion_index - 1 == kMaxExactCandidates) return;
      insert(value, false);
    }
  };
  insert_exact(found);
  insert_exact(raw_found);
  for (const std::string& value : prefix_values) insert(value, true);
  return changed;
}

}  // namespace mozc

// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#include "engine/mitsume_ranking.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/japanese_util.h"
#include "base/number_util.h"
#include "base/util.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/converter_interface.h"
#include "converter/segments.h"
#include "engine/contextual_candidate_reranker.h"
#include "mitsume/evidence.h"
#include "request/conversion_request.h"

namespace mozc::engine {
namespace {
using converter::Attribute;
using converter::Candidate;
using converter::RankingConstraint;

bool Movable(const Segment& segment, const Candidate& c) {
  // Ordinary lexical candidates only. In particular, never undo a NO_TOP,
  // user choice, dictionary entry, command, partial or special conversion.
  // The legacy winner attribute does not say why the candidate moved.
  // Relax it only for a history preference without specific context.
  const bool general_history =
      c.ranking_constraints == RankingConstraint::GENERAL_HISTORY;
  uint32_t allowed = Attribute::BEST_CANDIDATE | Attribute::CONTEXT_SENSITIVE |
                     Attribute::NO_VARIANTS_EXPANSION |
                     Attribute::NO_EXTRA_DESCRIPTION |
                     Attribute::SUFFIX_DICTIONARY;
  if (general_history) allowed |= Attribute::USER_SEGMENT_HISTORY_REWRITER;
  return c.key == segment.key() && !c.value.empty() &&
         c.effective_converted_segment_count() == 1 &&
         c.category == Candidate::DEFAULT_CATEGORY &&
         c.command == Candidate::DEFAULT_COMMAND &&
         (c.ranking_constraints == RankingConstraint::NONE ||
          general_history) &&
         !(c.attributes & ~allowed) && c.user_dictionary_spans.empty() &&
         !Util::ContainsScriptType(c.value, Util::ALPHABET) &&
         !Util::ContainsScriptType(c.value, Util::NUMBER);
}

struct Piece {
  std::string key, text;
  bool operator==(const Piece&) const = default;
};
using Shape = std::vector<Piece>;
Shape ShapeOf(const Segments& s) {
  Shape out;
  for (const auto& seg : s.conversion_segments()) {
    if (!seg.candidates_size()) return {};
    out.push_back({std::string(seg.key()), seg.candidate(0).value});
  }
  return out;
}
std::string Join(const Shape& p, bool keys = false) {
  std::string x;
  for (const auto& a : p) x += keys ? a.key : a.text;
  return x;
}
bool SameBreaks(const Shape& a, const Shape& b) {
  return std::equal(
      a.begin(), a.end(), b.begin(), b.end(),
      [](const Piece& x, const Piece& y) { return x.key == y.key; });
}

// Even the local worker must not receive registered words or private
// prediction results. A general preference on a dictionary word is fine.
bool CanScore(const Candidate& c) {
  constexpr uint32_t private_sources =
      Attribute::USER_DICTIONARY | Attribute::USER_HISTORY_PREDICTION |
      Attribute::WEAK_USER_HISTORY_PREDICTION |
      Attribute::USER_HISTORY_EMPTY_INNER_SEGMENT_BOUNDARY |
      Attribute::COMMAND_CANDIDATE;
  return !(c.attributes & private_sources) && c.user_dictionary_spans.empty() &&
         c.command == Candidate::DEFAULT_COMMAND;
}

bool SameSegment(const Segment& a, const Segment& b) {
  return a.key() == b.key() && a.segment_type() == b.segment_type() &&
         a.meta_candidates() == b.meta_candidates() &&
         a.removed_candidates_for_debug_ == b.removed_candidates_for_debug_ &&
         std::equal(
             a.candidates().begin(), a.candidates().end(),
             b.candidates().begin(), b.candidates().end(),
             [](const Candidate* x, const Candidate* y) { return *x == *y; });
}

bool SameHistory(const Segments& a, const Segments& b) {
  return a.history_segments_size() == b.history_segments_size() &&
         std::equal(a.history_segments().begin(), a.history_segments().end(),
                    b.history_segments().begin(), SameSegment);
}

// The native display always occupies index zero. Cost only chooses the
// representation of duplicate text. Never blend Mozc and model scores.
struct Proposal {
  Shape shape;
  std::string text;
  int cost;
};

// Only compare paths in this edit's native partition. A matching substring
// is insufficient: a neighboring clause could absorb or duplicate a literal.
// The key is already checked as a whole. Offsets here are Unicode positions.
bool PreservesLiterals(const Shape& base, const Shape& path,
                       const mitsume::Literals& literals) {
  if (literals.empty()) return true;
  if (!SameBreaks(base, path)) return false;
  auto next = literals.begin();
  size_t offset = 0;
  for (size_t i = 0; i < path.size(); ++i) {
    const auto& piece = path[i];
    if (next != literals.end() && next->start == offset) {
      if (piece.key != next->key || piece.text != next->value) return false;
      ++next;
    } else if (piece.text != base[i].text &&
               mitsume::AsciiSpelling(piece.text) !=
                   mitsume::AsciiSpelling(base[i].text)) {
      return false;
    }
    offset += Util::CharsLen(piece.key);
    if (next != literals.end() && next->start < offset) return false;
  }
  return next == literals.end();
}

std::vector<Proposal> Collect(const Shape& base, const Segment& paths,
                              const mitsume::Literals& literals,
                              std::vector<Proposal>& different_breaks) {
  std::vector<Proposal> result{{base, Join(base), 0}};
  const std::string reading = Join(base, true);
  for (const Candidate* c : paths.candidates()) {
    if (!CanScore(*c) || c->key != reading || c->value.empty() ||
        c->value == result.front().text)
      continue;
    Shape shape;
    for (const auto& piece : c->inner_segments()) {
      shape.push_back(
          {std::string(piece.GetKey()), std::string(piece.GetValue())});
    }
    if (shape.empty() || Join(shape, true) != reading || Join(shape) != c->value)
      continue;
    if (!PreservesLiterals(base, shape, literals)) {
      // Keep only original, complete N-best strings. Never retry a spelling
      // rejected in the native partition, nor a suppressed or partial path.
      if (different_breaks.size() < mitsume::kMaxPaths &&
          !SameBreaks(base, shape) &&
          c->effective_converted_segment_count() == 1 &&
          c->ranking_constraints == RankingConstraint::NONE &&
          !(c->attributes & Attribute::PARTIALLY_KEY_CONSUMED)) {
        different_breaks.push_back({std::move(shape), c->value, c->cost});
      }
      continue;
    }
    auto found =
        std::find_if(result.begin(), result.end(),
                     [&](const Proposal& p) { return p.text == c->value; });
    if (found == result.end()) {
      if (result.size() < mitsume::kMaxPaths)
        result.push_back({std::move(shape), c->value, c->cost});
    } else {
      const bool same = SameBreaks(base, shape);
      const bool old = SameBreaks(base, found->shape);
      if ((same && !old) || (same == old && c->cost < found->cost)) {
        *found = {std::move(shape), c->value, c->cost};
      }
    }
  }
  return result;
}

std::string Number(const std::string& str) {
  std::string kanji, arabic;
  return NumberUtil::NormalizeNumbers(str, false, &kanji, &arabic) ? arabic
                                                                   : "";
}
bool Exclusive(const Candidate& c) {
  return (c.ranking_constraints & RankingConstraint::HISTORY_PLACEMENT) ||
         (c.attributes & Attribute::USER_DICTIONARY) ||
         !c.user_dictionary_spans.empty() ||
         c.effective_converted_segment_count() != 1;
}
// Check each alias. The first occurrence is the representative shown by Mozc.
bool FreeAt(const Segment& seg, size_t j) {
  const auto& item = seg.candidate(j);
  if (!Movable(seg, item)) return false;
  for (auto* c : seg.candidates())
    if (c->value == item.value && !Movable(seg, *c)) return false;
  return true;
}
bool ProtectedRange(const Segment& seg, bool original = true) {
  if (seg.segment_type() != Segment::FREE) return true;
  for (const auto* c : seg.candidates()) {
    if (Exclusive(*c)) return true;
  }
  // Keep existing numerals fixed, but allow a new split to expose a numeral.
  // Dictionary and contextual history constraints apply in both directions.
  if (!Number(seg.candidate(0).value).empty()) return original;
  return !FreeAt(seg, 0);
}
// A different partition may not split, fuse or recreate a protected range
// with changed choices. Byte offsets are measured in the identical UTF-8 key.
bool Anchored(const Segments& source, const Segments& other,
              bool original = true) {
  size_t j = 0, from = 0, to = 0;
  for (const auto& a : source.conversion_segments()) {
    if (ProtectedRange(a, original)) {
      while (to < from && j < other.conversion_segments_size())
        to += other.conversion_segment(j++).key().size();
      if (to != from || j == other.conversion_segments_size()) return false;
      const auto& b = other.conversion_segment(j);
      if (!SameSegment(a, b)) return false;
    }
    from += a.key().size();
  }
  return true;
}
// Map one proposal onto real candidates at precisely the same reading span.
// Keep the rendered numeral when it encodes the same value. If the top is
// nonnumeric, an alternate numeral has to be an eligible native candidate.
std::optional<size_t> Resolve(const Segment& seg, const std::string& text) {
  const auto& head = seg.candidate(0);
  if (text == head.value) return 0;
  if (seg.segment_type() != Segment::FREE) return std::nullopt;
  const auto native = Number(head.value);
  const auto proposed = Number(text);
  if (!native.empty()) {
    if (native == proposed) return 0;
    return std::nullopt;
  }
  if (Util::ContainsScriptType(head.value, Util::NUMBER) &&
      japanese_util::FullWidthAsciiToHalfWidthAscii(head.value) ==
          japanese_util::FullWidthAsciiToHalfWidthAscii(text))
    return 0;
  if (!FreeAt(seg, 0)) return std::nullopt;
  for (size_t i = 1; i < seg.candidates_size(); ++i) {
    const auto& candidate = seg.candidate(i);
    if ((candidate.value == text ||
         (!proposed.empty() && Number(candidate.value) == proposed)) &&
        FreeAt(seg, i))
      return i;
  }
  return std::nullopt;
}
struct Offer {
  std::string text;
  Shape shape;
  std::vector<size_t> ranks;
  std::shared_ptr<Segments> rebuilt;
};
using Offers = std::vector<Offer>;
std::optional<Offer> Project(const Segments& current, const Shape& path) {
  if (path.size() != current.conversion_segments_size()) return std::nullopt;
  Offer out;
  for (size_t i = 0; i < path.size(); ++i) {
    const auto& seg = current.conversion_segment(i);
    if (path[i].key != seg.key() || seg.candidates_size() == 0)
      return std::nullopt;
    auto index = Resolve(seg, path[i].text);
    if (!index) return std::nullopt;
    if (!CanScore(seg.candidate(*index))) return std::nullopt;
    const auto& value = seg.candidate(*index).value;
    out.shape.push_back({path[i].key, value});
    out.text += value;
    out.ranks.push_back(*index);
  }
  return out;
}
// Find a route for this exact surface with existing boundaries. Prefix
// offsets coalesce alternatives. No Cartesian product of clause candidates.
std::optional<Shape> Existing(const Segments& s, std::string_view text) {
  std::map<size_t, Shape> pos{{0, {}}};
  for (const auto& seg : s.conversion_segments()) {
    std::map<size_t, Shape> next;
    for (const auto& [p, shape] : pos)
      for (auto* c : seg.candidates()) {
        if (c->key != seg.key() || c->value.empty() ||
            c->effective_converted_segment_count() != 1 ||
            !text.substr(p).starts_with(c->value))
          continue;
        auto [it, added] = next.try_emplace(p + c->value.size(), shape);
        if (added) it->second.push_back({std::string(seg.key()), c->value});
      }
    if (next.empty()) return std::nullopt;
    pos = std::move(next);
  }
  auto it = pos.find(text.size());
  if (it == pos.end()) return std::nullopt;
  return std::move(it->second);
}
// N-best uses grammatical boundaries (e.g. "GPTで"). The native conversion
// has a hard edge after GPT. The literal must start at the very same reading
// AND display offset in both views. Allow only an unchanged kana suffix in
// the raw piece. Do not infer ownership by searching for an ASCII substring.
bool SameLiteralStarts(const Shape& raw, const Shape& mapped,
                       const mitsume::Literals& literals) {
  size_t i = 0, j = 0;
  size_t raw_pos = 0, mapped_pos = 0, raw_bytes = 0, mapped_bytes = 0;
  for (const auto& literal : literals) {
    while (i < raw.size() && raw_pos < literal.start) {
      raw_pos += Util::CharsLen(raw[i].key);
      raw_bytes += raw[i++].text.size();
    }
    while (j < mapped.size() && mapped_pos < literal.start) {
      mapped_pos += Util::CharsLen(mapped[j].key);
      mapped_bytes += mapped[j++].text.size();
    }
    if (i == raw.size() || j == mapped.size() || raw_pos != literal.start ||
        mapped_pos != literal.start || raw_bytes != mapped_bytes)
      return false;
    std::string_view key = raw[i].key;
    std::string_view value = raw[i].text;
    if (!key.starts_with(literal.key) || !value.starts_with(literal.value))
      return false;
    key.remove_prefix(literal.key.size());
    value.remove_prefix(literal.value.size());
    if (key != value ||
        (!key.empty() && Util::GetScriptType(key) != Util::HIRAGANA))
      return false;
  }
  return true;
}

// Rotate ONLY eligible positions. The user dictionary, history and NO_TOP
// entries (including their aliases) remain at exactly their original ranks.
// Finish consumes the prepared state exactly once. Mutate only the selected
// private layout, then publish it with a single deep copy after validation.
bool Install(Segments& input, const Offer& item, Segments& dst) {
  if (item.shape.size() != item.ranks.size() ||
      input.conversion_segments_size() != item.ranks.size())
    return false;
  for (size_t s = 0; s < item.ranks.size(); ++s) {
    const size_t j = item.ranks[s];
    const auto& seg = input.conversion_segment(s);
    if (seg.key() != item.shape[s].key || j >= seg.candidates_size() ||
        seg.candidate(j).value != item.shape[s].text)
      return false;
    if (!j) continue;
    if (seg.segment_type() != Segment::FREE || !FreeAt(seg, 0) ||
        !FreeAt(seg, j))
      return false;
    auto* out = input.mutable_conversion_segment(s);
    // Swap consecutive free ranks, leaving every intervening rank intact.
    size_t right = j;
    for (size_t k = j; k-- > 0;) {
      if (!FreeAt(seg, k)) continue;
      out->move_candidate(right, k);
      if (right > k + 1) out->move_candidate(k + 1, right);
      right = k;
    }
  }
  if (ShapeOf(input) != item.shape || Join(item.shape) != item.text)
    return false;
  dst = input;
  return true;
}
// If Resolve() accepts an exact piece, the only ways it can substitute
// another string are equality as numbers, or ASCII digit width folding.
// Check all proposals because different proposals can coalesce after
// projection.
bool Stable(const Shape& pieces) {
  for (const auto& p : pieces)
    if (p.text.empty() || Util::ContainsScriptType(p.text, Util::NUMBER) ||
        !Number(p.text).empty())
      return false;
  return !pieces.empty();
}
// Anchored requires an unchanged segment at the same input offsets.
// This necessary condition uses keys only. Matching keys never grant approval.
bool CutsAnchor(const Segments& original, const Shape& shape) {
  size_t from = 0, at = 0, j = 0;
  for (const auto& s : original.conversion_segments()) {
    if (ProtectedRange(s)) {
      while (at < from && j < shape.size()) at += shape[j++].key.size();
      if (at != from || j == shape.size() || s.key() != shape[j].key)
        return true;
    }
    from += s.key().size();
  }
  return false;
}
// A segment resize or a numeral projection can change the text to score.
// Resolve those cases eagerly. Never authorize a choice from a preview.
bool MayDefer(const ConversionRequest& request,
              const ConversionAlternatives& graph, const Shape& shape) {
  Segments preview;
  for (const auto& p : shape) {
    if (Util::GetScriptType(p.key) != Util::HIRAGANA) return false;
    auto* seg = preview.add_segment();
    seg->set_key(p.key);
    auto* c = seg->add_candidate();
    c->key = c->content_key = p.key;
    c->value = c->content_value = p.text;
  }
  return !graph.MayResize(request, preview);
}

using Boundary = std::vector<std::string>;
Boundary Keys(const Shape& shape) {
  Boundary result;
  for (const auto& p : shape) result.push_back(p.key);
  return result;
}

// Cache by reading boundaries. A null entry without deferral represents a
// layout already excluded from the menu, including protected ranges.
struct Layout {
  bool deferred = false;
  std::shared_ptr<Segments> segments;
};
using Layouts = std::map<Boundary, Layout>;

bool Restore(const ConversionRequest& request, ConversionAlternatives& graph,
             const Segments& native, const Shape& shape, Layout& layout) {
  auto fixed = std::make_shared<Segments>();
  fixed->set_revert_id(native.revert_id());
  fixed->set_max_history_segments_size(native.max_history_segments_size());
  for (const auto& seg : native.history_segments()) *fixed->add_segment() = seg;
  for (const auto& p : shape) {
    auto* seg = fixed->add_segment();
    seg->set_key(p.key);
    seg->set_segment_type(Segment::FIXED_BOUNDARY);
  }
  if (!graph.Restore(request, *fixed) || fixed->resized() ||
      !SameBreaks(ShapeOf(*fixed), shape) || !SameHistory(native, *fixed))
    return false;
  ContextualCandidateReranker().Rerank(fixed.get(),
                                       request.context().preceding_text());
  if (Anchored(native, *fixed) && Anchored(*fixed, native, false))
    layout.segments = std::move(fixed);
  return true;
}

Offers BuildMenu(const ConversionRequest& request,
                 ConversionAlternatives& graph, const Segments& native) {
  auto base = ShapeOf(native);
  if (native.resized() || base.empty() || Join(base, true) != request.key())
    return {};
  for (const auto& seg : native.conversion_segments()) {
    if (seg.segment_type() != Segment::FREE ||
        seg.candidate(0).effective_converted_segment_count() != 1)
      return {};
  }
  const auto& literals = request.shift_ascii_spans();
  if (!PreservesLiterals(base, base, literals)) return {};
  auto head = Project(native, base);
  if (!head) return {};
  Offers offers;
  offers.push_back(std::move(*head));
  Segment paths;
  graph.Enumerate(paths);
  std::vector<Proposal> different_breaks;
  auto proposals = Collect(base, paths, literals, different_breaks);
  const auto segments = native.conversion_segments();
  const bool guarded =
      std::any_of(segments.begin(), segments.end(),
                  [](const Segment& seg) { return ProtectedRange(seg); });
  const bool stable =
      !guarded &&
      std::all_of(proposals.begin() + 1, proposals.end(),
                  [](const Proposal& p) { return Stable(p.shape); });
  Layouts layouts;
  for (size_t i = 1; i < proposals.size(); ++i) {
    auto& p = proposals[i];
    auto shape = std::move(p.shape);
    std::shared_ptr<Segments> restored;
    if (!SameBreaks(base, shape)) {
      if (auto same = Existing(native, p.text)) {
        shape = std::move(*same);
      } else {
        auto [it, fresh] = layouts.try_emplace(Keys(shape));
        auto& slot = it->second;
        if (fresh) {
          if (guarded && CutsAnchor(native, shape)) continue;
          slot.deferred = stable && MayDefer(request, graph, shape);
          // Before scoring, an unavailable layout excludes only its own
          // surfaces. Other boundaries and native candidates remain valid.
          if (!slot.deferred && !Restore(request, graph, native, shape, slot)) {
            continue;
          }
        }
        if (slot.deferred) {
          offers.push_back({std::move(p.text), std::move(shape), {}, nullptr});
          continue;
        }
        restored = slot.segments;
        if (!restored) continue;
      }
    }
    auto offer = Project(restored ? *restored : native, shape);
    if (!offer || !PreservesLiterals(base, offer->shape, literals)) continue;
    // Numeric projection may turn a new surface into an existing one.
    if (restored && offer->text != p.text) {
      if (auto same = Existing(native, offer->text)) {
        offer = Project(native, *same);
        if (!offer) continue;
        restored.reset();
      }
    }
    auto existing = std::find_if(
        offers.begin(), offers.end(),
        [&](const Offer& entry) { return entry.text == offer->text; });
    if (existing != offers.end() && (!existing->rebuilt || restored)) continue;
    offer->rebuilt = std::move(restored);
    if (existing != offers.end())
      *existing = std::move(*offer);
    else
      offers.push_back(std::move(*offer));
  }
  // No second lattice, boundary restoration, or cross-product of clauses.
  // Preserve the exact V10 menu whenever it already has a competitor.
  if (offers.size() == 1 && !literals.empty()) {
    for (const auto& p : different_breaks) {
      if (offers.size() >= mitsume::kMaxPaths) break;
      if (p.text.size() > 4 * mitsume::kMaxReading ||
          !Util::IsValidUtf8(p.text) ||
          Util::CharsLen(p.text) > mitsume::kMaxReading ||
          p.text.find_first_of("\0\r\n", 0, 3) != std::string::npos ||
          std::any_of(offers.begin(), offers.end(),
                      [&](const Offer& o) { return o.text == p.text; }))
        continue;
      auto mapped = Existing(native, p.text);
      if (!mapped || !PreservesLiterals(base, *mapped, literals) ||
          !SameLiteralStarts(p.shape, *mapped, literals))
        continue;
      auto offer = Project(native, *mapped);
      if (!offer || offer->text != p.text || offer->shape != *mapped) continue;
      offers.push_back(std::move(*offer));
    }
  }
  return offers;
}

bool Pending(const Offer& offer) { return offer.ranks.empty(); }
}  // namespace

struct MitsumeRanking::State {
  // The converter outlives the request-owned graph it created. No views
  // into the original composer or ConversionRequest cross the async gap.
  std::shared_ptr<const ConverterInterface> converter;
  std::unique_ptr<ConversionAlternatives> graph;
  std::unique_ptr<Segments> native;
  Offers offers;
  std::string reading;
  mitsume::Literals literals;
  std::string preceding;
  ConversionRequest::Options options;
  // Compare like with like. Conversion and rewriting can normalize or
  // decorate reconstructed history even if the input never changed.
  std::vector<Segment> original_history;
  uint64_t revert_id;
};

MitsumeRanking::MitsumeRanking(std::unique_ptr<State> state)
    : state_(std::move(state)) {
  for (const auto& offer : state_->offers) surfaces_.push_back(offer.text);
}
MitsumeRanking::~MitsumeRanking() = default;

std::shared_ptr<MitsumeRanking> MitsumeRanking::Prepare(
    std::shared_ptr<const ConverterInterface> converter,
    const ConversionRequest& request, const Segments& original,
    std::unique_ptr<Segments> native,
    std::unique_ptr<ConversionAlternatives> alternatives) {
  if (!converter || !native || !alternatives ||
      !mitsume::ValidReading(request.key(), request.shift_ascii_spans()))
    return nullptr;
  auto offers = BuildMenu(request, *alternatives, *native);
  if (offers.size() < 2) return nullptr;
  const bool matched = alternatives->MatchedLocalLexicon();
  if (std::none_of(offers.begin(), offers.end(), Pending)) alternatives.reset();
  auto state = std::make_unique<State>(State{std::move(converter),
                                             std::move(alternatives),
                                             std::move(native),
                                             std::move(offers),
                                             std::string(request.key()),
                                             request.shift_ascii_spans(),
                                             request.context().preceding_text(),
                                             request.options(),
                                             {},
                                             original.revert_id()});
  state->original_history.reserve(original.history_segments_size());
  for (const auto& segment : original.history_segments()) {
    state->original_history.push_back(segment);
  }
  std::shared_ptr<MitsumeRanking> ranking(new MitsumeRanking(std::move(state)));
  ranking->scope_ = request.local_scope();
  ranking->matched_local_ = matched;
  if (!ranking->Current(request.config())) return nullptr;
  if (!mitsume::ValidSurfaces(ranking->surfaces_, request.shift_ascii_spans()))
    return nullptr;
  return ranking;
}

bool MitsumeRanking::Current(const config::Config& config) const {
  return state_ && (!scope_ || (config.use_mitsume_unified_ranking() &&
      state_->converter->LocalScopeCurrent(*scope_, config)));
}

bool MitsumeRanking::Finish(const ConverterInterface& converter,
                            const ConversionRequest& request,
                            const mitsume::Evidence& scores,
                            Segments& current) {
  if (!Current(request.config()) ||
      !LocalLexiconScope::Same(scope_, request.local_scope())) {
    state_.reset();
    return false;
  }
  auto work = std::move(state_);
  if (!work || work->converter.get() != &converter ||
      request.key() != work->reading || request.options() != work->options ||
      request.shift_ascii_spans() != work->literals ||
      work->preceding != request.context().preceding_text() ||
      work->revert_id != current.revert_id() ||
      !std::equal(work->original_history.begin(), work->original_history.end(),
                  current.history_segments().begin(),
                  current.history_segments().end(), SameSegment) ||
      !scores.Matches(work->reading, surfaces_))
    return false;
  const auto scope_is_current = [&] {
    return !scope_ || converter.LocalScopeCurrent(*scope_, request.config());
  };
  auto& native = *work->native;
  const auto& offers = work->offers;
  std::vector<size_t> order(offers.size());
  std::iota(order.begin(), order.end(), 0);
  auto point = [&](size_t i) { return scores.scores[i]; };
  std::sort(order.begin(), order.end(),
            [&](size_t a, size_t b) { return point(a) > point(b); });
  Layouts cache;
  for (size_t k = 0; k < order.size(); ++k) {
    const size_t index = order[k];
    if (!index || (k + 1 < order.size() && point(index) == point(order[k + 1])))
      break;
    const auto& offer = offers[index];
    if (!PreservesLiterals(offers.front().shape, offer.shape, work->literals))
      return false;
    if (!Pending(offer)) {
      return scope_is_current() &&
             Install(offer.rebuilt ? *offer.rebuilt : native, offer, current);
    }
    auto [it, inserted] = cache.try_emplace(Keys(offer.shape));
    auto& layout = it->second;
    // After scoring, a failed solve invalidates the selection. A valid
    // layout without an eligible candidate may still yield to the next one.
    if (inserted && (!work->graph ||
                  !Restore(request, *work->graph, native, offer.shape, layout)))
      return false;
    if (!layout.segments) continue;
    auto mapped = Project(*layout.segments, offer.shape);
    if (!mapped) continue;
    if (mapped->text != offer.text || mapped->shape != offer.shape)
      return false;
    return scope_is_current() && Install(*layout.segments, *mapped, current);
  }
  if (!scope_is_current()) return false;
  current = native;
  return true;
}
}  // namespace mozc::engine

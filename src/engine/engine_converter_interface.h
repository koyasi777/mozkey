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

// A class handling the converter on the session layer.

#ifndef MOZC_ENGINE_SESSION_CONVERTER_INTERFACE_H_
#define MOZC_ENGINE_SESSION_CONVERTER_INTERFACE_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "composer/composer.h"
#include "converter/converter_interface.h"
#include "converter/segments.h"
#include "mitsume/evidence.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/options.h"
#include "transliteration/transliteration.h"

namespace mozc {
namespace engine {

class MitsumeRanking;

// Evidence from the same selected, aligned conversion as the AI request.
struct SelectedHistoryReadings {
  std::vector<std::string> conjugating;
  std::vector<std::string> nouns;
};

struct ConversionPreferences {
  bool use_history;

  // This is a flag to check if the converter should return the suggestion
  // or not. Indeed, the design is actually twisted, because clients should
  // be able to avoid the invocation of EngineConverter::Suggest, if they'd
  // like. However, The current EngineConverter's architecture is too
  // complicated and has too many limitations to ensure the full state
  // transition. In order to support "skipping suggestion" for the performance
  // without current client's breakage in short period, this flag is
  // introduced.
  // TODO(hidehiko,komatsu): Remove this flag, when the full EngineConverter
  //   refactoring is done and gets safer for future development/extensions.
  bool request_suggestion;

  // Skip only Zenz feedback reuse on this conversion request. Ordinary
  // Mozc user history and user dictionary remain available.
  bool ignore_zenz_feedback = false;

  // Keep a postal-code numeric literal TOP1 during live conversion, as well
  // as explicit conversion in live mode; leave the ZIP dictionary enabled.
  bool prefer_zipcode_literal_top = false;

  // Live conversion must not select an exact CANDIDATE_ONLY English spelling.
  // Ordinary explicit conversion and suggestion do not set this option.
  bool prevent_candidate_only_english_auto_selection = false;

  // Session hands off the prepared conversion only once, before publishing
  // the first result. Never put it in persistent preferences or Undo state.
  std::shared_ptr<MitsumeRanking> mitsume_ranking;
  std::shared_ptr<const mitsume::Evidence> mitsume_evidence;

  // One validated foreground operation. Never persist this flag.
  bool local_lexicon = false;
  ConversionDeadline deadline;

  // Automatic live conversion and the baseline for manual AI correction.
  // Ordinary Space conversion still permits explicit spelling choices.
  bool protect_shift_ascii = false;
};

// Class handling ConverterInterface with a session state.  This class
// support stateful operations related with the converter.
class EngineConverterInterface {
 public:
  virtual ~EngineConverterInterface() = default;

  typedef int States;
  enum State {
    NO_STATE = 0,
    COMPOSITION = 1,
    SUGGESTION = 2,
    PREDICTION = 4,
    CONVERSION = 8,
  };

  // Check if the current state is in the state bitmap.
  virtual bool CheckState(States) const = 0;

  // True only if the current ordinary conversion can actually promote
  // the pin. Recheck at asynchronous boundaries, as another session may
  // change personal preferences while a correction is pending.
  virtual bool HasApplicablePin() const { return false; }
  virtual bool HasLocalPin(absl::string_view) const { return false; }
  virtual bool IsSuppressedPair(absl::string_view, absl::string_view) const {
    return false;
  }
  virtual bool HasLocalLexiconView() const { return false; }
  virtual bool LocalLexiconCurrent(
      const config::Config* event = nullptr) const {
    return true;
  }

  // Indicate if the conversion session is active or not.  In general,
  // Convert functions make it active and Cancel, Reset and Commit
  // functions make it deactive.
  virtual bool IsActive() const = 0;

  // Return the default conversion preferences to be used for custom
  // conversion.
  virtual const ConversionPreferences& conversion_preferences() const = 0;

  // Optional speculative conversion for direct scoring. Disabled by default.
  virtual std::shared_ptr<MitsumeRanking> PrepareMitsume(
      const composer::Composer& composer, const commands::Context& context) const {
    return nullptr;
  }

  // Sends a conversion request to the converter.
  virtual bool Convert(const composer::Composer& composer,
                       const commands::Context& context,
                       const ConversionPreferences& preferences) = 0;
  virtual bool Convert(const composer::Composer& composer,
                       const commands::Context& context) {
    return Convert(composer, context, conversion_preferences());
  }
  virtual bool Convert(const composer::Composer& composer,
                       const ConversionPreferences& preferences) {
    return Convert(composer, commands::Context::default_instance(),
                   preferences);
  }
  virtual bool Convert(const composer::Composer& composer) {
    return Convert(composer, commands::Context::default_instance(),
                   conversion_preferences());
  }

  // Mozkey compatibility wrapper for fork-specific callers.
  virtual bool ConvertWithPreferences(
      const composer::Composer& composer,
      const ConversionPreferences& preferences) {
    return Convert(composer, commands::Context::default_instance(),
                   preferences);
  }
  // Get reading text (e.g. from "猫" to "ねこ").
  virtual bool GetReadingText(absl::string_view str, std::string* reading,
                              ConversionDeadline deadline = {}) = 0;

  // Send a transliteration request to the converter.
  virtual bool ConvertToTransliteration(
      const composer::Composer& composer,
      transliteration::TransliterationType type) = 0;

  // Convert the current composition to half-width characters.
  // NOTE(komatsu): This function might be merged to ConvertToTransliteration.
  virtual bool ConvertToHalfWidth(const composer::Composer& composer) = 0;

  // Switch the composition to Hiragana, full-width Katakana or
  // half-width Katakana by rotation.
  virtual bool SwitchKanaType(const composer::Composer& composer) = 0;

  // Sends a suggestion request to the converter.
  virtual bool Suggest(const composer::Composer& composer,
                       const commands::Context& context,
                       const ConversionPreferences& preferences) = 0;
  virtual bool Suggest(const composer::Composer& composer,
                       const commands::Context& context) {
    return Suggest(composer, context, conversion_preferences());
  }
  virtual bool Suggest(const composer::Composer& composer,
                       const ConversionPreferences& preferences) {
    return Suggest(composer, commands::Context::default_instance(),
                   preferences);
  }
  virtual bool Suggest(const composer::Composer& composer) {
    return Suggest(composer, commands::Context::default_instance(),
                   conversion_preferences());
  }

  // Mozkey compatibility wrapper for fork-specific callers.
  virtual bool SuggestWithPreferences(
      const composer::Composer& composer, const commands::Context& context,
      const ConversionPreferences& preferences) {
    return Suggest(composer, context, preferences);
  }
  // Sends a prediction request to the converter.
  virtual bool Predict(const composer::Composer& composer,
                       const commands::Context& context,
                       const ConversionPreferences& preferences) = 0;
  virtual bool Predict(const composer::Composer& composer,
                       const commands::Context& context) {
    return Predict(composer, context, conversion_preferences());
  }
  virtual bool Predict(const composer::Composer& composer,
                       const ConversionPreferences& preferences) {
    return Predict(composer, commands::Context::default_instance(),
                   preferences);
  }
  virtual bool Predict(const composer::Composer& composer) {
    return Predict(composer, commands::Context::default_instance(),
                   conversion_preferences());
  }

  // Mozkey compatibility wrapper for fork-specific callers.
  virtual bool PredictWithPreferences(
      const composer::Composer& composer,
      const ConversionPreferences& preferences) {
    return Predict(composer, commands::Context::default_instance(),
                   preferences);
  }
  // Clear conversion segments, but keep the context.
  virtual void Cancel() = 0;

  // Clear conversion segments and the context.
  virtual void Reset() = 0;

  // Fix the conversion with the current status.
  virtual void Commit(const composer::Composer& composer,
                      const commands::Context& context) = 0;

  // Commit the current context and update the converter's state.
  // Used for synchronizing context updates with the converter whenever the user
  // performs an edit (e.g., via Backspace).
  virtual void CommitContext(const composer::Composer& composer,
                             const commands::Context& context) = 0;

  // Learns an externally committed full-sequence conversion result without
  // changing the current session-visible conversion state.  This is used for
  // delayed confirmation of Zenz accepted feedback and does not create
  // segment-local Zenz feedback records.
  [[nodiscard]]
  virtual bool LearnExternalConversionResult(
      absl::string_view key,
      absl::string_view value,
      const commands::Context& context) {
    return false;
  }

  // Learns an externally committed segmented conversion result without
  // changing the current session-visible conversion state.  This is used when
  // an accepted Zenz correction can be safely projected onto Mozc
  // live-conversion phrase boundaries.
  [[nodiscard]]
  virtual bool LearnExternalConversionSegments(
      absl::Span<const ExternalConversionSegment> segments,
      const commands::Context& context) {
    return false;
  }

  // Applies the same external learning as the APIs above while retaining an
  // opaque rollback handle. Zero means that no reversible learning was applied.
  [[nodiscard]]
  virtual uint64_t LearnExternalConversionResultReversibly(
      absl::string_view key,
      absl::string_view value,
      const commands::Context& context) {
    return 0;
  }

  [[nodiscard]]
  virtual uint64_t LearnExternalConversionSegmentsReversibly(
      absl::Span<const ExternalConversionSegment> segments,
      const commands::Context& context) {
    return 0;
  }

  // Rolls back or confirms one reversible external-learning operation.
  // Revert must be invoked in reverse application order when several handles
  // belong to one higher-level user transaction.
  virtual bool RevertExternalConversionLearning(uint64_t revert_id) {
    return false;
  }
  virtual bool ConfirmExternalConversionLearning(uint64_t revert_id) {
    return false;
  }

  // After a successfully completed detached re-conversion, move (never
  // copy) any pending rollback handles to its successor. On failure the
  // original converter must retain full ownership. Unsupported converter
  // implementations fail closed.
  [[nodiscard]]
  virtual bool TransferExternalConversionLearningOwnershipTo(
      EngineConverterInterface* successor) {
    (void)successor;
    return false;
  }

  // Internal half of the ownership handoff. Receivers must verify
  // identical backing ConverterInterface identity and reject nonempty
  // destination ownership before moving any handles.
  virtual bool ReceiveExternalConversionLearningOwnership(
      const ConverterInterface* source_backend,
      std::vector<Segments>* handles) {
    (void)source_backend;
    (void)handles;
    return false;
  }

  // Resolves an accepted external full-sequence result into Mozc-native
  // phrase boundaries without changing session-visible converter state or
  // writing history.  This is a conservative fallback for Zenz corrections
  // whose accepted surface cannot be projected onto the current live
  // conversion boundaries.
  [[nodiscard]]
  virtual bool ResolveExternalConversionSegments(
      absl::string_view key, absl::string_view value,
      const commands::Context& context,
      std::vector<ExternalConversionSegment>* segments) {
    if (segments != nullptr) {
      segments->clear();
    }
    return false;
  }

  // Evaluates an already-known segment sequence with those exact boundaries,
  // without mutating history. This is used for context-loss hardening when the
  // live full-context Mozc segmentation is already trustworthy.
  [[nodiscard]]
  virtual bool EvaluateExternalConversionSegments(
      absl::Span<const ExternalConversionSegment> segments,
      const commands::Context& context,
      std::vector<ExternalConversionSegment>* evaluated_segments) {
    if (evaluated_segments != nullptr) {
      evaluated_segments->clear();
    }
    return false;
  }

  // Fix the suggestion candidate.  True is returned if the selected
  // candidate is successfully committed.
  virtual bool CommitSuggestionByIndex(size_t index,
                                       const composer::Composer& composer,
                                       const commands::Context& context,
                                       size_t* committed_key_size) = 0;

  // Select a candidate and commit the selected candidate.  True is
  // returned if the selected candidate is successfully committed.
  virtual bool CommitSuggestionById(int id, const composer::Composer& composer,
                                    const commands::Context& context,
                                    size_t* committed_key_size) = 0;

  // Fix only the conversion of the first segment, and keep the rest.
  // The caller should delete characters from composer based on returned
  // |committed_key_size|.
  virtual void CommitFirstSegment(const composer::Composer& composer,
                                  const commands::Context& context,
                                  size_t* committed_key_size) = 0;

  // Fix only the [0, focused] conversion segments, and keep the rest.
  // The caller should delete characters from composer based on returned
  // |committed_key_size|.
  virtual void CommitHeadToFocusedSegments(const composer::Composer& composer,
                                           const commands::Context& context,
                                           size_t* committed_key_size) = 0;

  // Commit the preedit string represented by Composer.
  virtual void CommitPreedit(const composer::Composer& composer,
                             const commands::Context& context) = 0;

  // Commit the preedit string represented by Composer.
  // If |mark_preedit_as_reranked| is true, the committed raw preedit is
  // treated like an explicitly selected non-default candidate for user segment
  // history.  The default implementation preserves compatibility with
  // EngineConverterInterface implementations that do not need the extra signal.
  virtual void CommitPreedit(const composer::Composer& composer,
                             const commands::Context& context,
                             bool mark_preedit_as_reranked) {
    (void)mark_preedit_as_reranked;
    CommitPreedit(composer, context);
  }

  // Commit the preedit string represented by Composer, optionally preserving
  // conversion-time segment boundaries for user segment history.  The default
  // implementation ignores |segment_keys| to preserve compatibility with
  // lightweight implementations.
  virtual void CommitPreedit(const composer::Composer& composer,
                             const commands::Context& context,
                             bool mark_preedit_as_reranked,
                             const std::vector<std::string>& segment_keys) {
    (void)segment_keys;
    CommitPreedit(composer, context, mark_preedit_as_reranked);
  }

  // Returns the key boundaries of the currently visible conversion segments.
  // This is used only to preserve the user's explicit hiragana choice after
  // ConvertCancel.  Lightweight implementations can ignore it.
  virtual bool GetConversionSegmentKeys(
      std::vector<std::string>* segment_keys) const {
    if (segment_keys != nullptr) {
      segment_keys->clear();
    }
    return false;
  }

  // Only the visible selection contributes contextual learning constraints.
  virtual bool HasSelectedContextualHistory() const { return false; }

  virtual SelectedHistoryReadings GetSelectedHistoryReadings(
      absl::string_view /*reading*/) const {
    return {};
  }

  // A display-only query over the current viewport, even when the window
  // is hidden. Never changes the selection, ranking, or conversion state.
  virtual bool HasExactConversionAlternative(
      absl::string_view /*reading*/, absl::string_view /*value*/) const {
    return false;
  }

  // Called synchronously between ordinary Convert and the first output.
  // Prefer an existing lexical alternative only if the native selection is
  // still the verified baseline. Never synthesize, pin or mark a user choice.
  virtual bool PreferOrdinaryAlternative(absl::string_view /*reading*/,
                                         absl::string_view /*baseline*/,
                                         absl::string_view /*value*/) {
    return false;
  }

  // Check the exact visible regular candidate before persisting a pin. IDs
  // are ephemeral and may also refer to meta or command candidates.
  virtual bool CanPinCandidate(int candidate_id, absl::string_view reading,
                               absl::string_view value) const {
    (void)candidate_id;
    (void)reading;
    (void)value;
    return false;
  }

  // Reorder the verified candidate without re-running conversion or Zenz.
  // Lightweight engines may keep the default no-op behavior.
  virtual bool PromotePinnedCandidate(int candidate_id,
                                      absl::string_view reading,
                                      absl::string_view value) {
    (void)candidate_id;
    (void)reading;
    (void)value;
    return false;
  }

  // Build disposable editing units from the selected, visible conversion.
  // A false return leaves the caller on the ordinary deletion path.
  virtual bool BuildLiveBackspacePreedit(const commands::Preedit&,
                                          commands::Preedit*) const {
    return false;
  }

  // Retrieves proper-noun lexical spans of the currently selected normal
  // Mozc conversion, with absolute UTF-8 byte offsets in the full reading
  // and selected surface.  False means no trustworthy snapshot is available.
  virtual bool GetSelectedProperNounSpans(
      std::vector<converter::ProperNounSpan>* spans) const {
    if (spans != nullptr) {
      spans->clear();
    }
    return false;
  }

  // Returns positive user-dictionary path evidence for selected conversion
  // candidates. Offsets refer to the complete selected key and value.
  // False means no verified spans; it does not prove absence of user entries.
  virtual bool GetSelectedUserDictionarySpans(
      std::vector<converter::UserDictionarySpan>* spans) const {
    if (spans != nullptr) {
      spans->clear();
    }
    return false;
  }

  // Commit prefix of the preedit string represented by Composer.
  // The caller should delete characters from composer based on returned
  // |committed_size|.
  virtual void CommitHead(size_t count, const composer::Composer& composer,
                          size_t* committed_size) = 0;

  // Revert the last "Commit" operation
  virtual void Revert() = 0;

  // The complete commit was undone, or its learning explicitly canceled.
  // No subsequent application edit is needed to determine the retained text.
  virtual void RevertCommit() { Revert(); }

  // Keep learning from the last commit and consume its undo metadata only.
  // Converters without reversible learning have nothing to finalize.
  virtual void ConfirmLastCommitLearning() {}

  // Delete candidate from user input history.
  // Try to delete the current selected candidate if |id| is not specified.
  // Returns false if the candidate was not found or deletion failed.
  virtual bool DeleteCandidateFromHistory(std::optional<int> id) = 0;

  // The keymap action removes history for learned candidates and suppresses
  // other eligible candidates. Explicit suppression must never erase history.
  enum class CandidateRemoval { kFromKeymap, kSuppressOnly };
  virtual bool DeleteOrSuppressCandidate(
      std::optional<int> id,
      CandidateRemoval mode = CandidateRemoval::kFromKeymap) {
    (void)id;
    (void)mode;
    return false;
  }

  // Move the focus of segments.
  virtual void SegmentFocusRight() = 0;
  virtual void SegmentFocusLast() = 0;
  virtual void SegmentFocusLeft() = 0;
  virtual void SegmentFocusLeftEdge() = 0;

  // Resize the focused segment.
  // Explicit width keys carry a fresh eligibility decision from Session.
  // Unqualified, internal and legacy calls stay on the ordinary path.
  virtual void ResizeAtKey(const composer::Composer& composer, bool expand,
                           bool /*eligible*/) {
    if (expand) SegmentWidthExpand(composer);
    else SegmentWidthShrink(composer);
  }

  virtual void SegmentWidthExpand(const composer::Composer& composer) = 0;
  virtual void SegmentWidthShrink(const composer::Composer& composer) = 0;

  // Move the focus of candidates.
  virtual void CandidateNext(const composer::Composer& composer) = 0;
  // The event is borrowed for an optional new prediction only. Callers
  // without a current grant retain ordinary candidate navigation.
  virtual void CandidateNextAtKey(const composer::Composer& composer,
                                  const commands::Context* current) {
    CandidateNext(composer);
  }
  virtual void CandidateNextPage() = 0;
  virtual void CandidatePrev() = 0;
  virtual void CandidatePrevPage() = 0;

  // Promotes the currently displayed SUGGESTION list to PREDICTION and focuses
  // |id| without issuing a new prediction request.  This is used when the
  // session intentionally keeps an exact passive-suggestion snapshot visible.
  // Lightweight implementations that do not support this transition can keep
  // the default failure behavior.
  virtual bool FocusSuggestionCandidateWithoutPrediction(int id) {
    (void)id;
    return false;
  }

  // Move the focus to the candidate represented by the id.
  virtual void CandidateMoveToId(int id,
                                 const composer::Composer& composer) = 0;
  // Move the focus to the index from the beginning of the current page.
  virtual void CandidateMoveToPageIndex(size_t index) = 0;
  // Move the focus to the candidate represented by the shortcut.  If
  // the shortcut is not bound with any candidate, false is returned.
  // A nonzero app-owned page size refers to the flattened all_candidate_words
  // list, not to the engine-owned candidate window.
  virtual bool CandidateMoveToShortcut(char shortcut,
                                       size_t app_owned_page_size = 0) = 0;

  // Operation for the candidate list.
  virtual void SetCandidateListVisible(bool visible) = 0;

  // Fill protocol buffers and update internal status.
  virtual void PopOutput(const composer::Composer& composer,
                         commands::Output* output) = 0;

  // Fill preedit
  virtual void FillPreedit(const composer::Composer& composer,
                           commands::Preedit* preedit) const = 0;

  // Fill protocol buffers
  virtual void FillOutput(const composer::Composer& composer,
                          commands::Output* output) const = 0;

  // Set setting by the request.
  // Currently this is especially for EngineConverter.
  virtual void SetRequest(std::shared_ptr<const commands::Request> request) = 0;

  // Set setting by the config.
  // Currently this is especially for EngineConverter.
  virtual void SetConfig(std::shared_ptr<const config::Config> config) = 0;

  // Update the internal state by the context.
  virtual void OnStartComposition(const commands::Context& context) = 0;

  // Clone instance.
  // Callee object doesn't have the ownership of the cloned instance.
  virtual EngineConverterInterface* Clone() const = 0;

  virtual void set_selection_shortcut(
      config::Config::SelectionShortcut selection_shortcut) = 0;

  virtual void set_use_cascading_window(bool use_cascading_window) = 0;

  // A single-panel client shows either the parent or the active child list.
  // The default for converters without this presentation is a flat list.
  virtual void SetSinglePanelGroups(bool enabled) {
    set_use_cascading_window(false);
  }
  virtual bool ShowingChildPanel() const { return false; }

  // Looks up user-dictionary entries whose key is a prefix of |key|.
  virtual void LookupUserDictionaryPrefixEntries(
      absl::string_view key,
      std::vector<UserDictionaryLookupResult>* results) const {
    if (results != nullptr) {
      results->clear();
    }
  }

  // Return the assigned row even on a short page. A hidden list or an
  // unassigned key must be handled as ordinary text input.
  virtual std::optional<size_t> CandidateShortcutIndex(char shortcut) const {
    return std::nullopt;
  }
  // A group header and a command must never be submitted as text.
  virtual bool CanCommitShortcutSelection(size_t app_owned_page_size,
                                          bool from_child_panel) const {
    return false;
  }

  // A single unambiguous person in the actual commit, if identifiable.
  virtual std::string CommittedPersonalName(const commands::Result&) const {
    return {};
  }
};

}  // namespace engine
}  // namespace mozc

#endif  // MOZC_ENGINE_SESSION_CONVERTER_INTERFACE_H_

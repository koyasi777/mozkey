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

// A class handling the converter as an interface for the session layer.

#ifndef MOZC_ENGINE_ENGINE_CONVERTER_H_
#define MOZC_ENGINE_ENGINE_CONVERTER_H_

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "converter/candidate.h"
#include "converter/converter_interface.h"
#include "converter/segments.h"
#include "dictionary/pos_matcher.h"
#include "engine/candidate_list.h"
#include "engine/engine_converter_interface.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "transliteration/transliteration.h"

namespace mozc {
namespace engine {

// Class handling ConverterInterface with a session state.  This class
// support stateful operations related with the converter.
class EngineConverter : public EngineConverterInterface {
 public:
  EngineConverter(std::shared_ptr<const ConverterInterface> converter,
                  std::shared_ptr<const commands::Request> request,
                  std::shared_ptr<const config::Config> config);
  explicit EngineConverter(
      std::shared_ptr<const ConverterInterface> converter,
      std::optional<dictionary::PosMatcher> pos_matcher = std::nullopt);
  EngineConverter(const EngineConverter&) = delete;

  // Checks if the current state is in the state bitmap.
  bool CheckState(States) const override;

  // Indicates if the conversion session is active or not.  In general,
  // Convert functions make it active and Cancel, Reset and Commit
  // functions make it deactive.
  bool IsActive() const override;
  bool HasApplicablePin() const override;
  bool HasLocalPin(absl::string_view key) const override;
  bool IsSuppressedPair(absl::string_view key,
                        absl::string_view value) const override;
  bool HasLocalLexiconView() const override { return local_view_; }
  bool LocalLexiconCurrent(
      const config::Config* event = nullptr) const override {
    if (!local_view_) return true;
    if (!local_scope_ || request_->is_incognito_mode()) return false;
    // A prediction may still contain IDs from the original suggestion.
    if ((retained_local_suggestion_ || local_scope_->type == RequestType::SUGGESTION) &&
        (!config_->use_dictionary_suggest() ||
         (event && event->has_use_dictionary_suggest() &&
          !event->use_dictionary_suggest()))) {
      return false;
    }
    return converter_->LocalScopeCurrent(*local_scope_, *config_);
  }

  // Returns the default conversion preferences to be used for custom
  // conversion.
  const ConversionPreferences& conversion_preferences() const override;

  // Sends a conversion request to the converter.
  // Brings base class overloads into scope to avoid name hiding.
  std::shared_ptr<MitsumeRanking> PrepareMitsume(
      const composer::Composer& composer,
      const commands::Context& context) const override;
  using EngineConverterInterface::Convert;
  bool Convert(const composer::Composer& composer,
               const commands::Context& context,
               const ConversionPreferences& preferences) override;

  // Gets reading text (e.g. from "猫" to "ねこ").
  bool GetReadingText(absl::string_view source_text,
                      std::string* reading,
                      ConversionDeadline deadline = {}) override;

  // Sends a transliteration request to the converter.
  bool ConvertToTransliteration(
      const composer::Composer& composer,
      transliteration::TransliterationType type) override;

  // Converts the current composition to half-width characters.
  // NOTE(komatsu): This function might be merged to ConvertToTransliteration.
  bool ConvertToHalfWidth(const composer::Composer& composer) override;

  // Switches the composition to Hiragana, full-width Katakana or
  // half-width Katakana by rotation.
  bool SwitchKanaType(const composer::Composer& composer) override;

  // Sends a suggestion request to the converter.
  // Brings base class overloads into scope to avoid name hiding.
  using EngineConverterInterface::Suggest;
  bool Suggest(const composer::Composer& composer,
               const commands::Context& context,
               const ConversionPreferences& preferences) override;

  // Sends a prediction request to the converter.
  // Brings base class overloads into scope to avoid name hiding.
  using EngineConverterInterface::Predict;
  bool Predict(const composer::Composer& composer,
               const commands::Context& context,
               const ConversionPreferences& preferences) override;

  // Clears conversion segments, but keep the context.
  void Cancel() override;

  // Clears conversion segments and the context.
  void Reset() override;

  // Fixes the conversion with the current status.
  void Commit(const composer::Composer& composer,
              const commands::Context& context) override;

  // Syncs user-modified context.
  void CommitContext(const composer::Composer& composer,
                     const commands::Context& context) override;

  [[nodiscard]]
  bool LearnExternalConversionResult(
      absl::string_view key,
      absl::string_view value,
      const commands::Context& context) override;

  [[nodiscard]]
  bool LearnExternalConversionSegments(
      absl::Span<const ExternalConversionSegment> segments,
      const commands::Context& context) override;

  [[nodiscard]]
  uint64_t LearnExternalConversionResultReversibly(
      absl::string_view key,
      absl::string_view value,
      const commands::Context& context) override;

  [[nodiscard]]
  uint64_t LearnExternalConversionSegmentsReversibly(
      absl::Span<const ExternalConversionSegment> segments,
      const commands::Context& context) override;

  bool RevertExternalConversionLearning(uint64_t revert_id) override;
  bool ConfirmExternalConversionLearning(uint64_t revert_id) override;

  bool TransferExternalConversionLearningOwnershipTo(
      EngineConverterInterface* successor) override;
  bool ReceiveExternalConversionLearningOwnership(
      const ConverterInterface* source_backend,
      std::vector<Segments>* handles) override;

  [[nodiscard]]
  bool ResolveExternalConversionSegments(
      absl::string_view key, absl::string_view value,
      const commands::Context& context,
      std::vector<ExternalConversionSegment>* segments) override;

  [[nodiscard]]
  bool EvaluateExternalConversionSegments(
      absl::Span<const ExternalConversionSegment> segments,
      const commands::Context& context,
      std::vector<ExternalConversionSegment>* evaluated_segments) override;

  // Fixes the suggestion candidate. Stores the number of characters in the key
  // of the committed candidate to committed_key_size.
  // For example, assume that "日本語" was suggested as a candidate for "にほ".
  // The key of the candidate is "にほんご". Therefore, when the candidate is
  // committed by this function, consumed_key_size will be set to 4.
  // |consumed_key_size| can be very large value
  // (i.e. EngineConverter::kConsumedAllCharacters).
  // In this case all the composition characters are consumed.
  // Examples:
  // - {composition: "にほんご|", value: "日本語", consumed_key_size: 4}
  //   This is usual case of suggestion/composition.
  // - {composition: "にほんg|", value: "日本語",
  //    consumed_key_size: kConsumedAllCharacters}
  //   kConsumedAllCharacters can be very large value.
  // - {composition: "わた|しのなまえ", value: "綿",
  //    consumed_key_size: 2}
  //   (Non-Auto) Partial suggestion.
  //   New composition is "しのなまえ".
  // - {composition: "わたしのなまえ|", value: "私の",
  //    consumed_key_size: 4}
  //   Auto partial suggestion.
  //   Consumed the composition partially and "なまえ" becomes composition.
  // - {composition: "じゅえり", value: "クエリ",
  //    consumed_key_size: 4}
  //   Typing correction.
  //   The value クエリ corresponds to raw composition "じゅえり".
  // True is returned if the suggestion is successfully committed.
  bool CommitSuggestionByIndex(size_t index, const composer::Composer& composer,
                               const commands::Context& context,
                               size_t* consumed_key_size) override;

  // Selects a candidate and commit the selected candidate.  True is
  // returned if the suggestion is successfully committed.
  // c.f. CommitSuggestionInternal
  bool CommitSuggestionById(int id, const composer::Composer& composer,
                            const commands::Context& context,
                            size_t* consumed_key_size) override;

  // Fixes only the conversion of the first segment, and keep the rest.
  // The caller should delete characters from composer based on returned
  // |committed_key_size|.
  // If |consumed_key_size| is 0, this means that there is only a segment
  // so Commit() method is called instead. In this case, the caller
  // should not delete any characters.
  // c.f. CommitSuggestionInternal
  void CommitFirstSegment(const composer::Composer& composer,
                          const commands::Context& context,
                          size_t* consumed_key_size) override;

  // Does almost the same thing as CommitFirstSegment.
  // The only difference is to fix the segments from the head to the focused.
  void CommitHeadToFocusedSegments(const composer::Composer& composer,
                                   const commands::Context& context,
                                   size_t* consumed_key_size) override;

  // Commits the preedit string represented by Composer.
  void CommitPreedit(const composer::Composer& composer,
                     const commands::Context& context) override;
  void CommitPreedit(const composer::Composer& composer,
                     const commands::Context& context,
                     bool mark_preedit_as_reranked) override;
  void CommitPreedit(const composer::Composer& composer,
                     const commands::Context& context,
                     bool mark_preedit_as_reranked,
                     const std::vector<std::string>& segment_keys) override;
  bool GetConversionSegmentKeys(
      std::vector<std::string>* segment_keys) const override;
  bool HasSelectedContextualHistory() const override;
  std::string CommittedPersonalName(const commands::Result& result) const override;
  SelectedHistoryReadings GetSelectedHistoryReadings(
      absl::string_view reading) const override;
  bool HasExactConversionAlternative(absl::string_view reading,
                                     absl::string_view value) const override;
  bool PreferOrdinaryAlternative(absl::string_view reading,
                                 absl::string_view baseline,
                                 absl::string_view value) override;
  bool CanPinCandidate(int candidate_id, absl::string_view reading,
                       absl::string_view value) const override;
  bool PromotePinnedCandidate(int candidate_id, absl::string_view reading,
                              absl::string_view value) override;
  bool BuildLiveBackspacePreedit(const commands::Preedit& shown,
                                  commands::Preedit* out) const override;
  bool GetSelectedProperNounSpans(
      std::vector<converter::ProperNounSpan>* spans) const override;
  bool GetSelectedUserDictionarySpans(
      std::vector<converter::UserDictionarySpan>* spans) const override;

  // Commits the specified number of characters at the head of the preedit
  // string represented by Composer.
  // The caller should delete characters from composer based on returned
  // |consumed_key_size|.
  // c.f. CommitSuggestionInternal
  // TODO(yamaguchi): Enhance to support the conversion mode.
  void CommitHead(size_t count, const composer::Composer& composer,
                  size_t* consumed_key_size) override;

  // Reverts the last "Commit" operation
  void Revert() override;
  void RevertCommit() override;

  // Keeps the learned result while freeing the previous commit's undo state.
  void ConfirmLastCommitLearning() override;

  // Delete candidate from user input history.
  // Try to delete the current selected candidate if |id| is not specified.
  // Returns false if the candidate was not found or deletion failed.
  bool DeleteCandidateFromHistory(std::optional<int> id) override;

  bool DeleteOrSuppressCandidate(
      std::optional<int> id,
      CandidateRemoval mode = CandidateRemoval::kFromKeymap) override;

  // Moves the focus of segments.
  void SegmentFocusRight() override;
  void SegmentFocusLast() override;
  void SegmentFocusLeft() override;
  void SegmentFocusLeftEdge() override;

  // Resizes the focused segment.
  void ResizeAtKey(const composer::Composer& composer, bool expand,
                   bool eligible) override;
  void SegmentWidthExpand(const composer::Composer& composer) override;
  void SegmentWidthShrink(const composer::Composer& composer) override;

  // Moves the focus of candidates.
  void CandidateNext(const composer::Composer& composer) override;
  void CandidateNextAtKey(const composer::Composer& composer,
                          const commands::Context* current) override;
  void CandidateNextPage() override;
  void CandidatePrev() override;
  void CandidatePrevPage() override;

  bool FocusSuggestionCandidateWithoutPrediction(int id) override;

  // Moves the focus to the candidate represented by the id.
  void CandidateMoveToId(int id, const composer::Composer& composer) override;
  // Moves the focus to the index from the beginning of the current page.
  void CandidateMoveToPageIndex(size_t index) override;
  std::optional<size_t> CandidateShortcutIndex(char shortcut) const override;
  bool CanCommitShortcutSelection(size_t app_owned_page_size,
                                  bool from_child_panel) const override;
  bool ShowingChildPanel() const override;

  // Moves the focus to the candidate represented by the shortcut.  If
  // the shortcut is not bound with any candidate, false is returned.
  bool CandidateMoveToShortcut(char shortcut,
                               size_t app_owned_page_size = 0) override;

  // Operation for the candidate list.
  void SetCandidateListVisible(bool visible) override;

  // Fills protocol buffers and update the internal status.
  void PopOutput(const composer::Composer& composer,
                 commands::Output* output) override;

  // Fills preedit
  void FillPreedit(const composer::Composer& composer,
                   commands::Preedit* preedit) const override;

  // Fills protocol buffers
  void FillOutput(const composer::Composer& composer,
                  commands::Output* output) const override;

  // Sets setting by the request;
  void SetRequest(std::shared_ptr<const commands::Request> request) override;

  // Sets setting by the config;
  void SetConfig(std::shared_ptr<const config::Config> config) override;

  // Set setting by the context.
  void OnStartComposition(const commands::Context& context) override;

  // Copies EngineConverter
  EngineConverter* Clone() const override;

  void set_selection_shortcut(
      config::Config::SelectionShortcut selection_shortcut) override {
    selection_shortcut_ = selection_shortcut;
  }

  void set_use_cascading_window(bool use_cascading_window) override {
    panel_mode_ = use_cascading_window ? PanelMode::kCascade : PanelMode::kFlat;
  }

  void SetSinglePanelGroups(bool enabled) override {
    panel_mode_ = enabled ? PanelMode::kSingle : PanelMode::kFlat;
  }

  // Meaning that all the composition characters are consumed.
  // c.f. CommitSuggestionInternal
  static constexpr size_t kConsumedAllCharacters =
      std::numeric_limits<size_t>::max();

  void LookupUserDictionaryPrefixEntries(
      absl::string_view key,
      std::vector<UserDictionaryLookupResult>* results) const override;

 private:
  // Uses default copy operator to simply copy all members.
  EngineConverter& operator=(const EngineConverter&) = default;

  friend class EngineConverterTest;

  // Resets the result value stored at the previous command.
  void ResetResult();

  // Resets the session state variables.
  void ResetState();

  // Notifies the converter that the current segment is focused.
  void SegmentFocus();

  // Notifies the converter that the current segment is fixed.
  // Sets the segment type to FIXED_VALUE and moves the selected candidate to
  // candidate(0).
  void SegmentFix();

  // Fixes the conversion of the [0, segments_to_commit -1 ] segments,
  // and keep the rest.
  // Internal implementation for CommitFirstSegment and
  // CommitHeadToFocusedSegment.
  void CommitSegmentsInternal(const composer::Composer& composer,
                              const commands::Context& context,
                              size_t segments_to_commit,
                              size_t* consumed_key_size);

  // Gets preedit from segment(index) to segment(index + size).
  void GetPreedit(size_t index, size_t size, std::string* preedit) const;
  // Gets conversion from segment(index) to segment(index + size).
  void GetConversion(size_t index, size_t size, std::string* conversion) const;
  // Gets consumed size of the preedit characters.
  // c.f. CommitSuggestionInternal
  size_t GetConsumedPreeditSize(size_t index, size_t size) const;

  // Inspect [begin, end) without executing the selected command.
  std::optional<converter::Candidate::Command> FindCommandCandidate(
      size_t begin, size_t end) const;

  // Performs the command if the command candidate is selected.  True
  // is returned if a command is performed.
  bool MaybePerformCommandCandidate(size_t index, size_t size);

  // Updates internal states and fill result_.
  bool UpdateResult(size_t index, size_t size, size_t* consumed_key_size);

  // Updates ResultTokens of result_.
  void UpdateResultTokens(size_t index, size_t size);

  // Fills the candidate list with the focused segment's candidates.
  // This method does not clear the candidate list before processing.
  // Only the candidates of which id is not existent in the candidate list
  // are appended. Other candidates are ignored.
  void AppendCandidateList(bool restore_mode = false);
  // Clears the candidate list and fill it with the focused segment's
  // candidates.
  void UpdateCandidateList();

  // Returns the candidate index to be used by the converter.
  int GetCandidateIndexForConverter(size_t segment_index) const;

  // If focus_id is pointing to the last of suggestions,
  // call StartPrediction().
  void MaybeExpandPrediction(const composer::Composer& composer,
                             const commands::Context* current);

  // Returns the value of candidate to be used by the converter.
  std::string GetSelectedCandidateValue(size_t segment_index) const;

  // Returns the candidate to be used by the converter.
  const converter::Candidate& GetSelectedCandidate(size_t segment_index) const;

  // Returns the number of segments covered by candidate at segment_index,
  // clamped to avoid overlapping the focused segment.
  size_t GetSegmentSpan(size_t segment_index) const;

  // Returns true if the selected candidate on the first segment covers all
  // conversion segments.
  bool IsFullSentenceCandidateSelected() const;

  // Returns the length of committed candidate's key in characters.
  // True is returned if the selected candidate is successfully committed.
  bool CommitSuggestionInternal(const composer::Composer& composer,
                                const commands::Context& context,
                                size_t* consumed_key_size);

  void SegmentFocusInternal(size_t segment_index);
  void ResizeSegmentWidth(const composer::Composer& composer, int delta,
                          bool eligible = false);

  void FillConversion(commands::Preedit* preedit) const;
  void FillResult(commands::Result* result) const;
  void FillCandidateWindow(commands::CandidateWindow* candidate_window) const;

  // Fills protocol buffers with all flatten candidate words.
  void FillAllCandidateWords(commands::CandidateList* candidates) const;
  void FillIncognitoCandidateWords(commands::CandidateList* candidates) const;

  // Use the active engine state, not the request or session state: a focused
  // suggestion is PREDICTION even when the session itself is CONVERSION.
  bool AllowsLastCandidateSuppression() const {
    return CheckState(SUGGESTION | PREDICTION);
  }

  bool IsEmptySegment(const Segment& segment) const;

  // Handles selected_indices for usage stats.
  void InitializeSelectedCandidateIndices();
  void UpdateSelectedCandidateIndex();
  void UpdateCandidateStats(absl::string_view base_name, int32_t index);
  void CommitSegmentsSize(EngineConverterInterface::State commit_state,
                          const commands::Context& context);
  void CommitSegmentsSize(size_t commit_segments_size);

  // Sets request type and update the engine_converter's state
  void SetRequestType(ConversionRequest::RequestType request_type,
                      ConversionRequest::Options& options);

  // Keep exactly one reversible external FinishConversion open per session.
  // UserSegmentHistoryRewriter intentionally has a single pending-revert slot;
  // allowing several handles in one user rollback window would overwrite it.
  static constexpr size_t kMaxExternalLearningRevertEntries = 1;

  std::shared_ptr<const ConverterInterface> converter_;
  // Non-owning view of this converter's own data. Clones share converter_.
  std::optional<dictionary::PosMatcher> pos_matcher_;

  // Revert snapshots for external learning. These are deliberately separate
  // from |segments_| so external history learning never changes visible
  // conversion/session state.
  std::vector<Segments> external_learning_revert_segments_;

  // Conversion stats used by converter_.
  Segments segments_;

  // Segments for Text Conversion API to fill incognito_candidate_words
  // Note:
  // Text Conversion API is available in Android Gboard.
  // It provides the converted candidates from the composition texts.
  Segments incognito_segments_;
  size_t segment_index_;

  // Previous suggestions to be merged with the current predictions.
  Segment previous_suggestions_;

  // A part of Output protobuf to be returned to the client side.
  commands::Result result_;

  // Component of the candidate list converted from segments_to result_.
  CandidateList candidate_list_;

  std::shared_ptr<const commands::Request> request_;
  std::shared_ptr<const config::Config> config_;

  EngineConverterInterface::State state_;

  // Remembers request type to manage state.
  // TODO(team): Check whether we can switch behaviors using state_
  // instead of request_type_.
  ConversionRequest::RequestType request_type_;

  // True only for a candidate focused from the displayed suggestion list.
  // Do not confuse this with a normally generated prediction candidate.
  // Reset on new prediction/conversion, cancel, and commit.
  bool focused_suggestion_for_learning_ = false;
  std::shared_ptr<const LocalLexiconScope> local_scope_;
  // True if a merged list still includes dictionary suggestions.
  bool retained_local_suggestion_ = false;
  bool local_view_ = false;

  // Default conversion preferences.
  ConversionPreferences conversion_preferences_;

  config::Config::SelectionShortcut selection_shortcut_;

  // Selected index data of each segments for usage stats.
  std::vector<int> selected_candidate_indices_;

  // Indicates whether config_ will be updated by the command candidate.
  converter::Candidate::Command updated_command_;

  // Revision number of client context with which the converter determines when
  // the history segments should be invalidated. See the implementation of
  // OnStartComposition for details.
  int32_t client_revision_;

  bool candidate_list_visible_;

  // Mutable values of |config_|.  These values may be changed temporarily per
  // session.
  enum class PanelMode { kFlat, kCascade, kSingle };
  PanelMode panel_mode_ = PanelMode::kFlat;
  // Configuration changes take effect on the next list. Preserve the row
  // mapping of an existing list across a refresh, snapshot and Undo.
  PanelMode list_mode_ = PanelMode::kFlat;
};

}  // namespace engine
}  // namespace mozc

#endif  // MOZC_ENGINE_ENGINE_CONVERTER_H_

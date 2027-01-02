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

// Session class of Mozc server.

#ifndef MOZC_SESSION_SESSION_H_
#define MOZC_SESSION_SESSION_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "composer/composer.h"
#include "composer/table.h"
#include "engine/engine_converter_interface.h"
#include "engine/engine_interface.h"
#include "mitsume/worker.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "request/options.h"
#include "session/ime_context.h"
#include "session/keymap.h"
#include "session/nagamochi_history.h"
#include "session/zenz_adoption_policy.h"
#include "session/zenz_context_assembler.h"
#include "session/zenz_context_sanitizer.h"
#include "session/zenz_feedback_store.h"
#include "session/zenz_live_corrector.h"
#include "session/zenz_output_validator.h"
#include "session/zenz_segment_projection.h"
#include "transliteration/transliteration.h"

namespace mozc {
namespace session {

struct ZenzProjectedLearningSegment {
  std::string key;
  std::string value;
  bool is_reranked = false;

  // Sequence-level signal consumed by LearnExternalConversionSegments.
  bool boundary_resized = false;

  // True only for an aggregate projection whose internal live-Mozc boundary
  // was intentionally left unresolved. SetPendingZenzFeedbackAccepted tries
  // Mozc-native resegmentation for this unit without affecting neighboring
  // safe units.
  bool needs_native_resolution = false;

  // Original live-Mozc segment keys inside an unresolved aggregate. Used only
  // to decide whether a successfully resolved native sequence really changed
  // a boundary; never used to guess a boundary.
  std::vector<std::string> baseline_keys;
};

class Session {
 public:
  explicit Session(const EngineInterface& engine,
                   std::shared_ptr<mitsume::Worker> worker = nullptr);
  ~Session();
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  bool SendKey(mozc::commands::Command* command);
  void ClearNagamochiHistory();
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  void SetFeedbackProfile(ZenzFeedbackStore::Profile* profile) {
    feedback_profile_ = profile;
  }
  bool UsingProfileFeedback() const { return zenz_feedback_store_.UsingProfile(); }
  void ClearSessionFeedback();
  void ClearSessionObservations();
#endif

  // Check if the input key event will be consumed by the session.
  bool TestSendKey(mozc::commands::Command* command);

  // Perform the SEND_COMMAND command defined commands.proto.
  bool SendCommand(mozc::commands::Command* command);

  // Turn on IME. Do nothing (but the keyevent is consumed) when IME is already
  // turned on.
  bool IMEOn(mozc::commands::Command* command);

  // Turn off IME. Do nothing (but the keyevent is consumed) when IME is already
  // turned off.
  bool IMEOff(mozc::commands::Command* command);

  // Unlike IMEOn/IMEOff, these commands 1) can update composition mode, and
  // 2) are functional even when IME is already turned on/off.
  // TODO(team): Merge these into IMEOn/Off once b/10250883 is fixed.
  bool MakeSureIMEOn(mozc::commands::Command* command);
  bool MakeSureIMEOff(mozc::commands::Command* command);

  bool EchoBack(mozc::commands::Command* command);
  bool EchoBackAndClearUndoContext(mozc::commands::Command* command);
  bool DoNothing(mozc::commands::Command* command);

  // Tries deleting the specified candidate from the user prediction history.
  // The candidate is determined by command.input.command.id, or the current
  // focused candidate if that ....command.id is not specified. If
  // that candidate, as a key value pair, doesn't exist in the user history,
  // nothing happens. Regardless of the result of internal history deletion,
  // invoking this method has the same effect as ConvertCancel() from the
  // viewpoint of session, meaning that the session state gets back to
  // composition.
  bool DeleteCandidateFromHistory(mozc::commands::Command* command);

  // Handles the keymap-level DeleteSelectedCandidate action.
  bool DeleteSelectedCandidate(mozc::commands::Command* command);

  // Resets the composer and clear conversion segments.
  // History segments will not be cleared.
  // Therefore if a user commits "風"(かぜ) and Revert method is called,
  // preedit "ひいた"  will be converted into "邪引いた".
  bool Revert(mozc::commands::Command* command);
  // Explicit keymap action: roll back only the latest still-reversible
  // committed learning, without deleting or restoring application text.
  bool CancelLastLearning(mozc::commands::Command* command);
  // Reset the composer and clear all the segments (including history segments).
  // Therefore preedit "ひいた"  will *not* be converted into "邪引いた"
  // on the situation described above.
  bool ResetContext(mozc::commands::Command* command);

  // Returns the current status such as a composition string, input mode, etc.
  bool GetStatus(mozc::commands::Command* command);

  // Fills Output::Callback with the CONVERT_REVERSE SessionCommand to
  // ask the client to send back the SessionCommand to the server.
  // This function is called when the key event representing the
  // ConvertReverse keybinding is called.
  bool RequestConvertReverse(mozc::commands::Command* command);

  // Generates the normal InsertSpace fallback output and attaches a callback
  // asking the TSF client to reconvert selected application text, if any.
  bool RequestReconvertSelectionOrInsertSpace(
      mozc::commands::Command* command);

  // Begins reverse conversion for the given session.  This function
  // is called when the CONVERT_REVERSE SessionCommand is called.
  bool ConvertReverse(mozc::commands::Command* command);

  // Fills Output::Callback with the Undo SessionCommand to ask the
  // client to send back the SessionCommand to the server.
  // This function is called when the key event representing the
  // Undo keybinding is called.
  bool RequestUndo(mozc::commands::Command* command);

  // Undos the commitment.  This function is called when the
  // UNDO SessionCommand is called.
  bool Undo(mozc::commands::Command* command);

  bool InsertSpace(mozc::commands::Command* command);
  bool InsertSpaceToggled(mozc::commands::Command* command);
  bool InsertSpaceHalfWidth(mozc::commands::Command* command,
                            bool allow_pass_through = true);
  bool InsertSpaceFullWidth(mozc::commands::Command* command);
  bool InsertCharacter(mozc::commands::Command* command);
  void RefreshClientContextAfterCommitForNextInput(
      mozc::commands::Command& command);
  bool UpdateComposition(mozc::commands::Command* command);
  bool UpdateCompositionInternal(mozc::commands::Command* command);
  bool Delete(mozc::commands::Command* command);
  bool Backspace(mozc::commands::Command* command);
  bool EditCancel(mozc::commands::Command* command);
  bool EditCancelAndIMEOff(mozc::commands::Command* command);

  bool MoveCursorRight(mozc::commands::Command* command);
  bool MoveCursorLeft(mozc::commands::Command* command);
  bool MoveCursorToEnd(mozc::commands::Command* command);
  bool MoveCursorToBeginning(mozc::commands::Command* command);
  bool MoveCursorTo(mozc::commands::Command* command);
  bool Convert(mozc::commands::Command* command, bool explicit_key = false);
  // Starts conversion not using user history.  This is used for debugging.
  bool ConvertWithoutHistory(mozc::commands::Command* command);
  bool ConvertNext(mozc::commands::Command* command);
  bool ConvertPrev(mozc::commands::Command* command);
  // Shows the next page of candidates.
  bool ConvertNextPage(mozc::commands::Command* command);
  // Shows the previous page of candidates.
  bool ConvertPrevPage(mozc::commands::Command* command);
  bool ConvertCancel(mozc::commands::Command* command);
  bool PredictAndConvert(mozc::commands::Command* command);
  // Note: Commit() also triggers zero query suggestion.
  // TODO(team): Rename this method to CommitWithZeroQuerySuggest.
  bool Commit(mozc::commands::Command* command);
  bool CommitNotTriggeringZeroQuerySuggest(commands::Command* command);
  bool CommitFirstSuggestion(mozc::commands::Command* command);
  // Select a candidate located by input.command.id and commit.
  bool CommitCandidate(mozc::commands::Command* command);

  // Commits only the first segment.
  bool CommitSegment(mozc::commands::Command* command);
  // Commits some characters at the head of the preedit.
  bool CommitHead(size_t count, mozc::commands::Command* command);
  // Commits preedit if in password mode.
  bool CommitIfPassword(mozc::commands::Command* command);

  bool SegmentFocusRight(mozc::commands::Command* command);
  bool SegmentFocusLeft(mozc::commands::Command* command);
  bool SegmentFocusLast(mozc::commands::Command* command);
  bool SegmentFocusLeftEdge(mozc::commands::Command* command);
  bool SegmentWidthExpand(mozc::commands::Command* command);
  bool SegmentWidthShrink(mozc::commands::Command* command);

  // Selects the transliteration candidate.  If the current state is
  // composition, candidates will be generated with only translitaration
  // candidates.
  bool ConvertToHiragana(mozc::commands::Command* command);
  bool ConvertToFullKatakana(mozc::commands::Command* command);
  bool ConvertToHalfKatakana(mozc::commands::Command* command);
  bool ConvertToFullASCII(mozc::commands::Command* command);
  bool ConvertToHalfASCII(mozc::commands::Command* command);
  bool ConvertToHalfWidth(mozc::commands::Command* command);
  // Switch the composition to Hiragana, full-width Katakana or
  // half-width Katakana by rotation.
  bool SwitchKanaType(mozc::commands::Command* command);

  // Select the transliteration candidate if the current status is
  // conversion.  This is same with the above ConvertTo functions.  If
  // the current state is composition, the display mode is changed to the
  // transliteration and the composition state still remains.
  bool DisplayAsHiragana(mozc::commands::Command* command);
  bool DisplayAsFullKatakana(mozc::commands::Command* command);
  bool DisplayAsHalfKatakana(mozc::commands::Command* command);
  bool TranslateFullASCII(mozc::commands::Command* command);
  bool TranslateHalfASCII(mozc::commands::Command* command);
  bool TranslateHalfWidth(mozc::commands::Command* command);
  bool ToggleAlphanumericMode(mozc::commands::Command* command);

  // Switch the composition mode.
  bool CompositionModeHiragana(mozc::commands::Command* command);
  bool CompositionModeFullKatakana(mozc::commands::Command* command);
  bool CompositionModeHalfKatakana(mozc::commands::Command* command);
  bool CompositionModeFullASCII(mozc::commands::Command* command);
  bool CompositionModeHalfASCII(mozc::commands::Command* command);
  bool CompositionModeSwitchKanaType(mozc::commands::Command* command);

  // Specify the input field type.
  bool SwitchInputFieldType(mozc::commands::Command* command);

  // Let client launch config dialog
  bool LaunchConfigDialog(mozc::commands::Command* command);

  // Let client launch dictionary tool
  bool LaunchDictionaryTool(mozc::commands::Command* command);

  // Let client launch word register dialog
  bool LaunchWordRegisterDialog(mozc::commands::Command* command);

  // Undo if pre-composition is empty. Rewind KANA cycle otherwise.
  bool UndoOrRewind(mozc::commands::Command* command);

  // Stops key toggling in the composer.
  bool StopKeyToggling(mozc::commands::Command* command);

  // Special IME action key on mobile, such as Search, Send, Go, and Next
  // keys.
  bool ImeAction(mozc::commands::Command* command);

  bool ReportBug(mozc::commands::Command* command);

  void SetConfig(std::shared_ptr<const mozc::config::Config> config);
  // For published ConfigHandler snapshots (no mutable aliases).
  void SetConfigSnapshot(std::shared_ptr<const mozc::config::Config> config,
                         bool entering_incognito = false);

  // Only for immutable file generations over unchanged settings. A real
  // settings or privacy change must use SetConfigSnapshot immediately.
  void StageEnglishDictionary(std::shared_ptr<const config::Config> snapshot);
  // A private field vetoes externally published rules for the current
  // reading, including any pending generation and Undo snapshots.
  void WithholdEnglishDictionary(std::shared_ptr<const config::Config> saved);

  void SetKeyMapManager(
      std::shared_ptr<const mozc::keymap::KeyMapManager> key_map_manager);

  void SetRequest(std::shared_ptr<const mozc::commands::Request> request);

  void SetConfig(mozc::config::Config config) {
    SetConfig(std::make_shared<const config::Config>(std::move(config)));
  }

  void SetRequest(mozc::commands::Request request) {
    SetRequest(
        std::make_shared<const mozc::commands::Request>(std::move(request)));
  }

  void SetTable(std::shared_ptr<const mozc::composer::Table> table);

  // Set client capability for this session.  Used by unittest.
  void set_client_capability(mozc::commands::Capability capability);

  // Set application information for this session.
  void set_application_info(mozc::commands::ApplicationInfo application_info);

  // Get application information
  const mozc::commands::ApplicationInfo& application_info() const;

  // Return the time when this instance was created.
  absl::Time create_session_time() const;

  // return 0 (default value) if no command is executed in this session.
  absl::Time last_command_time() const;

  // TODO(komatsu): delete this function.
  // For unittest only
  mozc::composer::Composer* get_internal_composer_only_for_unittest();

  const ImeContext& context() const;

 private:
  friend class SessionTestPeer;

  bool ConvertReverseUntil(commands::Command* command,
                           ConversionDeadline deadline);
  friend class SessionHistoryTestPeer;

  bool RestrictComposition(commands::Command* command);
  bool ProtectReadingInput(commands::Input* input) const;
  // A key may finish a restricted conversion and begin a public reading.
  bool restore_public_key_ = false;

  void PrepareNagamochi(const commands::Input& input);
  void UpdateNagamochiPermissions(const commands::Input& input);
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  void PrepareSessionFeedback(const commands::Input& input);
  bool MaybePromoteSessionFeedback(
      const commands::Input& input,
      const engine::ConversionPreferences& preferences,
      const commands::Input* pending_key = nullptr);
  void ForgetPendingFeedbackObservation();
  ZenzFeedbackStore::Profile* feedback_profile_ = nullptr;  // SessionHandler
  std::optional<int32_t> feedback_revision_;
#endif
  void ObserveNagamochi(commands::Command* command);
  void RevertNagamochi(bool force = false);
  bool NagamochiContextAllowed(const commands::Input& input) const;
  bool MayUseNagamochi(const commands::Input& input) const;
  bool MayUseReferenceText(const commands::Input& input) const;
  bool MayUseZenzSurroundings(const commands::Input& input) const;
  bool PendingPersonalizationAllowed(const commands::Input& input) const;
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  void RevokeIncognitoContext();
#endif
  bool CanPersistZenzLearningFromInput() const;
  bool CanRecordZenzFeedback(absl::string_view context_class = {}) const;
  bool CanLearnZenzToMozcHistory() const;
  NagamochiHistory nagamochi_history_;
  // Negative permissions belong to the reading, including after Undo.
  // Never put prompts, history or a worker ticket into this snapshot.
  struct AiRestrictions {
    bool history = false;
    bool reference = false;
    bool surroundings = false;
    bool inference = false;  // Even a reading-only query is forbidden.
    bool learning = false;
    bool ranking = false;
    // A commit can invalidate the converter's prefix and revision without
    // ending the Linux input field. Keep its identity for revocation only.
    std::optional<int32_t> detached_focus;
    // Present only after an in-place privacy transition. The live hint
    // may be public even though the frozen reading is still private.
    std::optional<bool> field_private;

    void SuppressPersonalization() {
      history = true;
      reference = true;
      learning = true;
      ranking = true;
    }

    void Restore(const AiRestrictions& saved) {
      history |= saved.history;
      reference |= saved.reference;
      surroundings |= saved.surroundings;
      inference |= saved.inference;
      learning |= saved.learning;
      ranking |= saved.ranking;
      detached_focus = saved.detached_focus;
      field_private = saved.field_private;
    }
  };
  AiRestrictions ai_restrictions_;
  // Compare only an explicit rejection with a final, same-reading commit.
  std::string nagamochi_rejected_key_;
  std::string nagamochi_rejected_value_;
  uint64_t nagamochi_last_commit_ = 0;
  bool pushed_undo_this_event_ = false;

  void SetConfigInternal(std::shared_ptr<const mozc::config::Config> config,
                         bool immutable_snapshot);

  void AdoptEnglishDictionary(const commands::Command& command);
  // Not part of ImeContext. Undo restores its original dictionary, while
  // subsequent typing after commit/cancel uses the newest publication.
  std::shared_ptr<const config::Config> staged_english_dictionary_;
  std::shared_ptr<const config::Config> suppressed_english_dictionary_;

  struct PassiveSuggestionSnapshot {
    commands::CandidateWindow candidate_window;
    std::unique_ptr<ImeContext> context;
  };

  // One continuation per IME session. Invalidated on every physical key.
  // Never retain a pointer to a stack-allocated commands::Command.
  keymap::CommandSequence pending_command_sequence_;
  uint32_t command_sequence_generation_ = 0;
  bool command_sequence_waits_for_reconversion_ = false;
  std::string pending_command_sequence_key_;

  std::unique_ptr<ImeContext> context_;

  // Never cloned into an Undo context or a passive suggestion snapshot.
  struct PendingMitsume {
    mitsume::Worker::Ticket ticket;
    mitsume::Query query;
    std::shared_ptr<engine::MitsumeRanking> ranking;
    mitsume::Worker::Deadline live_limit{};
    bool edited = false;
    // Time spent preparing the protected menu counts towards the live delay.
    mitsume::Worker::Deadline mixed_start{};
  };
  std::shared_ptr<mitsume::Worker> mitsume_worker_;
  // Snapshot on configuration changes, never probe the filesystem per key.
  bool mitsume_model_available_ = false;
  std::optional<PendingMitsume> pending_mitsume_;
  bool preceding_includes_preedit_ = false;
  // Edits away from the end and explicit reading holds may only prepare
  // new paths at the next Space. No old ranking survives either edit.
  bool prepare_on_space_ = false;
  bool CanUseMitsume(const commands::Input& input) const;
  std::optional<mitsume::Query> MitsumeQuery(
      const commands::Input& input) const;
  bool MayUseZenzForConversion(const commands::Input& input,
                               bool forced = false) const;
  void InvalidateLocalWork();
  bool CurrentSuggestion(const ImeContext& source,
                         const commands::Input* event = nullptr) const;
  // Action guard. A permanently expired view is canceled on rejection.
  bool CheckPrediction(const commands::Input& input);
  bool AllowLocalSuggestion(const commands::Input& input) const;
  bool PredictWithLocalPermission(const commands::Input& input, bool live);
  void PrepareMitsume(const commands::Input& input, bool on_space = false);
  bool HasIncompleteMitsumeReading(const commands::Input& input,
                                   absl::string_view key) const;
  bool ScheduleEditedReading(commands::Command* command);
  bool DeferMitsumePreview(commands::Command* command);
  void ScheduleMitsumePreview(uint32_t delay_ms);
  uint32_t NextLiveDelay(uint32_t delay_ms) const;
  void UpdateMitsumePermissions(const commands::Input& input);
  void DiscardMitsume();
  bool KeepMixedMitsume(const commands::Input& input,
                        uint32_t previous_generation) const;
  void UpdateCompositionDirection(const commands::Context& context);
  void TakeMitsume(const commands::Input& input,
                   engine::ConversionPreferences* preferences,
                   mitsume::Worker::Deadline deadline = {});

  // Captured at session creation, independent of per-command capabilities
  // and ImeContext snapshots used by Undo.
  bool suppress_live_conversion_ = false;

  // True only while ordinary composition is displaying a passive suggestion
  // that was intentionally held across unresolved trailing Roman input.
  bool composition_holds_passive_suggestion_ = false;

  // True while the current CONVERSION state was started by live conversion.
  // In this mode, ordinary character input should keep editing the underlying
  // composition instead of committing the conversion.
  bool live_conversion_active_ = false;

  // Provenance of the active live conversion. A forced Zenz request sets
  // live_conversion_active_ even for ordinary conversion with live mode OFF
  // or ON.  That temporary state must not acquire LiveConversion bindings or
  // live-edit continuation unless conversion actually started from streaming
  // composition (including a pending live-conversion request).
  bool live_conversion_from_composition_ = false;

  // An explicit Zenz conversion is accepted when the next ordinary text key
  // starts a new composition. Automatic Zenz corrections keep live editing.
  // Keep this intent independent of pending asynchronous Zenz state: a failed
  // or delayed response still leaves an explicitly requested Mozc conversion.
  bool manual_zenz_commit_on_next_input_ = false;

  // A pending display can also be held without a timer after Backspace.
  bool live_conversion_pending_ = false;

  // Monotonically increasing generation used to ignore stale delayed callbacks.
  uint32_t live_conversion_generation_ = 0;
  uint32_t pending_live_conversion_generation_ = 0;

  // Reading at the time when the current delayed live conversion was scheduled.
  std::string pending_live_conversion_key_;

  // Original SEND_KEY input that scheduled the current delayed live conversion.
  // Delayed APPLY_LIVE_CONVERSION callbacks are SEND_COMMAND inputs, so this is
  // reused to keep passive suggestion generation consistent after the delay.
  commands::Input pending_live_conversion_input_;

  // Passive suggestion window generated for the current delayed live conversion.
  // It is reused if the delayed callback cannot regenerate suggestions, which
  // prevents the visible suggestion window from disappearing at materialization.
  commands::CandidateWindow pending_live_conversion_suggestion_candidate_window_;

  // Exact cloned context that owns candidate IDs in the pending window above.
  // Pending and active live-conversion suggestions are separate semantic
  // snapshots and must never share ownership implicitly.
  std::unique_ptr<ImeContext> pending_live_conversion_suggestion_context_;

  // True when the delayed live-conversion request was scheduled from a
  // physical lower-case Roman key whose unresolved suffix must keep the
  // previously visible passive suggestion instead of refreshing prediction.
  // Keep this explicit: Composer state alone cannot distinguish Roman keyboard
  // input from key_string/mobile input that may use pending_ internally.
  bool pending_live_conversion_holds_passive_suggestion_ = false;

  // Passive suggestion window currently associated with live conversion output.
  // Some delayed callbacks re-render live conversion without regenerating
  // suggestions; this cache keeps the passive suggestion window stable there.
  commands::CandidateWindow live_conversion_suggestion_candidate_window_;

  // Exact cloned context that produced the passive suggestion window above.
  // Candidate IDs in that window belong to this converter state, not to the
  // real live-conversion converter which intentionally remains in CONVERSION.
  std::unique_ptr<ImeContext> live_conversion_suggestion_context_;

  // True only when the active live-conversion passive suggestion is an exact
  // held snapshot from before the current unresolved Roman suffix.
  bool live_conversion_holds_passive_suggestion_ = false;

  // The reading used for the latest successful live conversion.
  std::string live_conversion_key_;

  // The raw preedit string at the time of the latest successful live
  // conversion. This is used to compute the pending raw suffix.
  std::string live_conversion_preedit_;

  // The visible converted preedit generated by the latest live conversion.
  // This is used as the stable converted prefix while a delayed live
  // conversion is pending.
  std::string live_conversion_value_;

  // The full preedit generated by the latest successful live conversion.
  // Pending live conversion reuses its segment structure and annotations
  // to avoid display-attribute flicker.
  commands::Preedit live_conversion_preedit_output_;

  // A presentation-only basis used while ordinary character input continues
  // from a visible Zenz/deferred result.  The live_conversion_* fields remain
  // the Mozc baseline for Zenz validation/fallback; this state exists only so
  // pending preedit output and pending direct commit extend what the user
  // actually saw rather than leaking the hidden Mozc surface.
  struct StablePresentationSpan {
    std::string key;
    std::string raw_preedit;
    std::string value;
    commands::Preedit::Segment preedit_segment;
  };

  struct LivePreeditPrefix {
    std::string key;
    std::string raw_preedit;
    std::string value;
  };

  struct PendingLiveConversionPresentation : LivePreeditPrefix {
    // One earlier, independently displayed boundary can survive inside
    // a merged clause. It does not change the presentation or segmentation.
    LivePreeditPrefix earlier;
    commands::Preedit preedit_output;

    // Leading reading/value spans whose correspondence was already proven by
    // the Mozc result that existed when this presentation was visible.  These
    // spans may survive a later converter re-segmentation as long as their
    // reading still matches the current composition at the same position.
    std::vector<StablePresentationSpan> stable_spans;

    // Absent for ordinary input. Zero holds the display until the next
    // operation. A positive delay resumes live conversion after an edit.
    std::optional<uint32_t> backspace_delay_msec;
  };
  std::optional<PendingLiveConversionPresentation>
      pending_live_conversion_presentation_;

  // User-dictionary surfaces selected by the latest normal live conversion.
  // Zenz live correction may improve the surrounding sentence, but these
  // surfaces must be preserved or safely repaired before adoption.
  std::vector<ProtectedConversionSpan> live_conversion_protected_spans_;

  // Presentation snapshot used when normal live conversion is computed as the
  // first stage for Zenz, but its result is intentionally kept hidden until
  // Zenz finishes. The previous visible basis is captured before Convert(), and
  // any previously proven reading/value spans are kept independent of the next
  // Mozc segmentation. The converter and live_conversion_* fields continue to
  // represent the newly computed Mozc result.
  struct DeferredZenzLivePresentation {
    std::string visible_key;
    std::string visible_value;
    std::string visible_raw_preedit;
    commands::Preedit visible_preedit;

    // Stable live-conversion state from before the hidden Mozc conversion.
    // Restore this state when the user edits the still-visible preedit so the
    // hidden Mozc result never leaks into the next pending display.
    std::string previous_live_key;
    std::string previous_live_preedit;
    std::string previous_live_value;
    commands::Preedit previous_live_preedit_output;
    commands::CandidateWindow previous_live_suggestion_candidate_window;

    // Exact cloned context that produced the previous passive suggestion
    // window. Candidate IDs are meaningful only together with this converter
    // state, so deferred presentation must preserve both as one snapshot.
    std::unique_ptr<ImeContext> previous_live_suggestion_context;

    // Stable presentation basis from before any transient unresolved-romaji
    // suffix.  Keep this basis across hidden Mozc/Zenz rounds so a sequence
    // such as "s" -> "su" can rewrite the suffix to "す" without exposing
    // the hidden Mozc surface.
    std::optional<PendingLiveConversionPresentation>
        continued_input_presentation;
  };

  std::optional<DeferredZenzLivePresentation>
      deferred_zenz_live_presentation_;

  // Set only after an explicit conversion Cancel command, such as Esc or Ctrl+Z
  // in the default keymap.  If the user commits the unchanged hiragana preedit
  // immediately after that cancel, the raw preedit should be learned like an
  // explicitly selected non-default candidate, matching F6 -> Enter behavior.
  bool pending_reranked_preedit_commit_after_convert_cancel_ = false;
  std::string pending_reranked_preedit_commit_key_;
  std::string pending_reranked_preedit_commit_value_;
  std::vector<std::string> pending_reranked_preedit_commit_segment_keys_;

  struct PendingZenzLiveCorrection {
    bool local_view = false;
    bool local_live = false;
    uint32_t generation = 0;
    std::string key;
    std::string left_context;
    std::string right_context;
    std::string context_class;
    std::string mozc_value;
    std::string symbol_style_source;
    std::string prompt;
    // Input actually sent to the model; original key remains unchanged.
    std::string prompt_reading;
    bool proper_name_proxy_active = false;
    std::vector<ProtectedConversionSpan> protected_spans;
    std::vector<ZenzBaselineSegment> baseline_segments;
    // Queueing a delayed start does not spend any inference/polling budget.
    std::chrono::steady_clock::time_point submitted_at{};
    // Set before even an immediate submission, while the visible preedit
    // snapshot is still being built. Zero means no hidden result.
    uint32_t presentation_timeout_msec = 0;
    bool pending = false;
    bool submitted = false;
    // Snapshot manual invocation policy for asynchronous responses.
    bool forced = false;
    bool allow_manual_alternatives = false;
    // A pending response cannot retroactively opt out of strict validation.
    bool require_strict_reading = false;
    bool uses_nagamochi_history = false;
    bool uses_reference_text = false;
    bool used_history_proxy = false;
    engine::SelectedHistoryReadings history_readings;
    bool bypass_automatic_feedback = false;
    uint32_t poll_count = 0;
  };

  uint32_t zenz_live_generation_ = 0;
  PendingZenzLiveCorrection pending_zenz_live_;

  enum class ZenzOverride { kConversion, kPrediction };

  struct PendingZenzFeedback {
    enum class Action {
      kNone,
      kAccepted,
      kCompareFinalCommit,
    };

    bool pending = false;
    Action action = Action::kNone;
    ZenzOverride origin = ZenzOverride::kConversion;
    std::string key;
    std::string context_class;
    std::string value;
    std::string reason;

    // Set when a Zenz candidate is compared with a later real commit. Visible
    // overrides and auto-blocked shadow candidates share this final-observation
    // path so one user decision contributes at most one accepted/rejected event.
    bool has_final_committed_value = false;
    std::string final_committed_value;

    // Auto-block shadow observations are speculative prefixes until the same
    // full reading is actually committed. Require an exact committed key match
    // for those observations so continued typing is never miscounted as a reject.
    bool require_final_committed_key_match = false;
    std::string final_committed_key;

    // Snapshot of reverse-projected segment-local learning pairs derived from
    // the Mozc live-conversion segments that were visible when the Zenz result
    // was accepted.  These pairs are learned only through Mozc history; they
    // are never written to ZenzFeedbackStore.
    std::vector<std::pair<std::string, std::string>> reverse_learning_segments;

    // Full projected Mozc live-conversion segment sequence after applying the
    // accepted Zenz result.  This is learned as one external multi-segment
    // conversion commit so Mozc history can observe phrase-boundary context.
    std::vector<ZenzProjectedLearningSegment>
        reverse_projected_learning_segments;

    // Only a successfully flushed accepted record requires Undo compensation.
    // Do not compensate earlier accepted records if this append failed.
    bool feedback_acceptance_write_succeeded = false;
    bool mozc_history_learning_requested = false;
    bool has_shift_literals = false;

    // Phase 2: generalized Mozc history may be applied at the same explicit
    // commit point as the Zenz acceptance. Each handle corresponds to one
    // reversible external FinishConversion operation and must be reverted in
    // reverse order if the commit is immediately undone.
    bool mozc_history_learning_applied = false;
    std::vector<uint64_t> mozc_history_revert_ids;
  };

  PendingZenzFeedback pending_zenz_feedback_;

  struct PendingDirectCommitLearning {
    bool pending = false;
    std::string key;
    std::string value;
    std::string reason;

    // Snapshot immediately after normal CommitInternal().
    // It preserves the converter's revert_id and committed Segments so that
    // delayed cancellation can revert the original rich Mozc learning even
    // after the current converter is reset by CommitStringDirectly().
    std::unique_ptr<ImeContext> revert_context;
  };

  PendingDirectCommitLearning pending_direct_commit_learning_;

  uint32_t zenz_live_visible_generation_ = 0;
  std::string zenz_live_key_;
  std::string zenz_live_display_key_;
  std::string zenz_live_value_;
  std::string zenz_live_mozc_value_;
  std::string zenz_live_context_class_;
  std::string zenz_live_left_context_;
  commands::Preedit zenz_live_preedit_output_;

  // Reading/value spans that were proven by an earlier Mozc presentation and
  // are still valid for the currently visible Zenz result.  Unlike the latest
  // Mozc segmentation, these spans are intentionally persistent: a later
  // conversion may merge or split segments without invalidating an unchanged
  // leading reading/value correspondence.
  std::vector<StablePresentationSpan> zenz_live_stable_spans_;
  // Previous visible basis, independent of the current segmentation.
  LivePreeditPrefix previous_live_prefix_;

  ZenzContextAssembler zenz_context_assembler_;
  ZenzContextSanitizer zenz_context_sanitizer_;
  ZenzOutputValidator zenz_output_validator_;
  ZenzAdoptionPolicy zenz_adoption_policy_;
  ZenzFeedbackStore zenz_feedback_store_;
  std::unique_ptr<ZenzLiveCorrector> zenz_live_corrector_;

  struct LiveConversionUndoState {
    // Store only the accepted, visible overlay. Never restore a worker ticket.
    std::string corrected_value;
    std::string corrected_context_class;
    std::string corrected_left_context;
    LivePreeditPrefix previous_prefix;
    std::string pending_key;
    commands::Input pending_input;
    std::optional<PendingLiveConversionPresentation> pending_presentation;
    bool hold_pending_suggestion = false;
    bool suppress_suggestions = false;
    commands::CandidateWindow pending_suggestion_candidate_window;
    std::unique_ptr<ImeContext> pending_suggestion_context;
    commands::CandidateWindow live_suggestion_candidate_window;
    std::unique_ptr<ImeContext> live_suggestion_context;
    std::string live_key;
    std::string live_preedit;
    std::string live_value;
    commands::Preedit live_preedit_output;
  };

  struct UndoEntry {
    uint64_t nagamochi_commit = 0;
    AiRestrictions ai_restrictions;
    std::unique_ptr<ImeContext> context;
    std::optional<LiveConversionUndoState> live_conversion;
    bool revert_converter_on_undo = true;
    bool candidate_writes_blocked = false;
  };

  // Undo stack. *begin is the oldest, and *back is the newest.
  std::deque<UndoEntry> undo_contexts_;

  std::unique_ptr<ImeContext> CreateContext(
      const EngineInterface& engine) const;

  void PushUndoContext();
  void OutputActiveLiveConversion(commands::Command* command);
  void PushUndoSnapshot(std::unique_ptr<ImeContext> snapshot);
  void PushDirectCommitUndoContext();
  void PopUndoContext();
  bool ShouldRevertConverterOnUndo() const;
  // Clear the undo context.
  // This should be called when the composer's preedit or cursor position
  // is updated by non-undo related operations. This achieves intuitive
  // behavior, which clears the undo context on the user's edit operation.
  void ClearUndoContext();
  bool HasUndoContext() const;

  // Returns true if |key| is assigned to Cancel in the current composition or
  // conversion keymap.
  bool IsCancelKeyForCompositionOrConversion(
      const mozc::commands::KeyEvent& key) const;

  // Set command.output.status.undo_available to true if HasUndoContext()==true.
  // Otherwise no-op.
  // Some code treats empty Status and default Status differently so
  // we don't want to create a new Status instance if not required.
  void MaybeSetUndoStatus(commands::Command* command) const;
  void SetTransliterationPresentationScope(commands::Command* command) const;

  // Return true if full width space is preferred in the given new input
  // state than half width space. When |input| does not have new input mode,
  // the current mode will be considered.
  bool IsFullWidthInsertSpace(const mozc::commands::Input& input) const;

  bool EditCancelOnPasswordField(mozc::commands::Command* command);

  void MaybeSetPendingRerankedPreeditCommitAfterConvertCancel();
  void ClearPendingRerankedPreeditCommitAfterConvertCancel();
  bool ShouldMarkPreeditCommitAsRerankedAfterConvertCancel() const;
  bool ShouldMarkPreeditCommitAsRerankedAfterConvertCancel(
      const composer::Composer& composer) const;
  bool CommitPendingRerankedPreeditAfterConvertCancelForDirectCommit(
      const composer::Composer& composer,
      const commands::Context& context,
      absl::string_view reason);

  bool IsLiveCompositionConversion() const;
  void OutputAfterModeChange(commands::Command* command);
  bool StaleShiftAsciiCallback(const commands::Input& input) const;
  bool PrepareLiveCompositionTransliteration();
  bool FinishTransliteration(mozc::commands::Command* command, bool converted,
                             bool from_live_composition);

  bool ConvertToTransliteration(
      mozc::commands::Command* command,
      mozc::transliteration::TransliterationType type);

  // Select a candidate located by input.command.id.  This command
  // would not be used from SendKey but used from SendCommand because
  // it requires the argument id.
  bool SelectCandidate(mozc::commands::Command* command);

  // Manual candidate changes outlive this composition. A restricted
  // event revokes write access until a fresh composition starts.
  void ObserveCandidatePrivacy(const commands::Input& input);
  bool CanEditCandidateData() const;
  bool candidate_writes_blocked_ = false;

  // IDs can be reused, including when returning to the same conversion.
  // This generation is session-local and never restored by undo.
  uint64_t candidate_page_generation_ = 0;
#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
  // Row IDs are converter-local. Keep only the IDs in the last published
  // suggestion, never the strings, a context clone or an Undo snapshot.
  std::vector<int32_t> displayed_suggestion_ids_;
  uint64_t NextCandidatePage();
  void PublishSuggestionPage(commands::Command* command);
  bool AcceptSuggestionClick(const commands::Input& input) const;
#endif
  bool MatchesCandidateAction(const mozc::commands::SessionCommand& action) const;
  bool UpdatePinnedCandidate(mozc::commands::Command* command, bool pin);

  // Calls EngineConverter::ConmmitHeadToFocusedSegments()
  // and deletes characters from the composer.
  void CommitHeadToFocusedSegmentsInternal(const commands::Context& context);

  // Commits without EngineConverter.
  void CommitCompositionDirectly(commands::Command* command);
  void CommitSourceTextDirectly(commands::Command* command);
  void CommitRawTextDirectly(commands::Command* command);
  void CommitStringDirectly(absl::string_view key, absl::string_view preedit,
                            commands::Command* command);
  bool CommitInternal(commands::Command* command,
                      bool trigger_zero_query_suggest);

  // Calls EngineConverter::Suggest if the condition is applicable to
  // call it.  True is returned when EngineConverter::Suggest is
  // called and results exist.  False is returned when
  // EngineConverter::Suggest is not called or no results exist.
  bool Suggest(const mozc::commands::Input& input);

  // Commands like EditCancel should restore the original string used for
  // the reverse conversion without any modification.
  // Returns true if the |source_text| is committed to cancel reconversion.
  // Returns false if this function has nothing to do.
  bool TryCancelConvertReverse(mozc::commands::Command* command);

  // Set the focus to the candidate located by input.command.id.  This
  // command would not be used from SendKey but used from SendCommand
  // because it requires the argument id.  The difference from
  // SelectCandidate is that HighlightCandidate does not close the
  // candidate window while SelectCandidate closes the candidate
  // window.
  bool HighlightCandidate(mozc::commands::Command* command);

  // The internal implementation of both SelectCandidate and HighlightCandidate.
  bool SelectCandidateInternal(mozc::commands::Command* command);

  // A handled shortcut writes its final output, including any commit.
  bool MaybeSelectCandidate(mozc::commands::Command* command,
                            bool allow_commit);
  bool FinishCandidateCommit(mozc::commands::Command* command);

  // Live conversion.
  bool MaybeStartLiveConversion(mozc::commands::Command* command);
  bool MaybeStartLiveConversionInternal(
      mozc::commands::Command* command, bool allow_zenz_live_correction,
      PassiveSuggestionSnapshot* held_suggestion);
  bool MaybeStartLiveConversionAfterEditing(
      mozc::commands::Command* command);
  bool MaybeScheduleLiveConversion(
      mozc::commands::Command* command,
      PassiveSuggestionSnapshot* held_suggestion = nullptr);
  bool ApplyDelayedLiveConversion(mozc::commands::Command* command);
  bool RedisplayLiveConversion(commands::Command* command, bool rearm);
  bool IgnoreStaleDelayedLiveConversion(mozc::commands::Command* command);
  bool IsLiveBackspacePending() const;
  void CancelLiveBackspace();
  std::optional<PendingLiveConversionPresentation> PrepareLiveBackspace(
      const commands::Context& input_context, std::string* expected_key,
      std::string* expected_raw);
  void CancelPendingLiveConversion();
  void ClearLiveConversionState();
  void CancelLiveConversionForEditing();
  // Starts prediction candidate selection from a live-conversion-backed
  // CONVERSION state.  Other conversion keys keep following their existing
  // keymap-defined conversion path, while Tab-style prediction keys focus
  // prediction candidates.
  bool PredictAndConvertFromLiveConversion(mozc::commands::Command* command);
  // Adds a non-focused suggestion candidate window to live-conversion output
  // without mutating the real converter state.  This keeps live conversion as a
  // CONVERSION state for normal conversion keys while still showing passive
  // suggestions.
  bool CaptureVisiblePassiveSuggestionSnapshot(
      PassiveSuggestionSnapshot* snapshot) const;
  bool AttachPassiveSuggestionSnapshot(
      const mozc::commands::Input& input,
      PassiveSuggestionSnapshot* snapshot,
      mozc::commands::Output* output);
  // Focus the actual displayed passive-suggestion list, held or freshly made.
  bool FocusDisplayedPassiveSuggestion(mozc::commands::Command* command);
  void ClearLiveSuggestions();
  void SuppressLiveSuggestions();
  const commands::CandidateWindow& LiveSuggestionWindow() const;
  const ImeContext* VerifiedLiveSuggestion(
      const commands::Input* event, std::optional<int> id = std::nullopt) const;
  void PushLiveSuggestionUndoContext(const commands::Input& input, bool by_id);
  bool AttachLiveConversionSuggestionCandidateWindow(
      const mozc::commands::Input& input,
      mozc::commands::Output* output);
  bool AttachCachedLiveConversionSuggestionCandidateWindow(
      mozc::commands::Output* output,
      const mozc::commands::Input* event = nullptr);
  // Build a punctuation result only after the real Roman rule has run.
  // The old body can survive even when the final Roman chunk was rewritten.
  struct PunctuationCommit {
    std::string key;
    std::string value;
    bool accepted_body = false;
  };
  PunctuationCommit BuildPunctuationCommit(
      const composer::Composer& before, absl::string_view visible,
      bool was_pending, std::optional<size_t> rewrite_from) const;
  std::pair<std::string, std::string>
  GetPendingLiveConversionDisplayCommitStrings() const;
  bool CommitPendingLiveConversionDisplayForSubmit(
      mozc::commands::Command* command);
  // Builds only the visible preedit, without changing any live or learning
  // state. Punctuation may need the composer from just before insertion.
  bool BuildPendingLivePreedit(
      const composer::Composer& composer,
      const PendingLiveConversionPresentation* presentation,
      commands::Preedit* preedit,
      PendingLiveConversionPresentation* stable_presentation) const;
  bool OutputPendingLiveConversion(mozc::commands::Command* command) const;
  bool OutputPendingLiveConversionWithPresentation(
      mozc::commands::Command* command,
      const PendingLiveConversionPresentation* presentation,
      PendingLiveConversionPresentation* stable_presentation) const;
  std::vector<StablePresentationSpan> BuildStablePresentationSpans(
      absl::string_view visible_value) const;
  std::vector<StablePresentationSpan> MergeStablePresentationSpans(
      absl::string_view visible_value,
      const std::vector<StablePresentationSpan>& previous_spans) const;
  std::optional<PendingLiveConversionPresentation>
  CapturePendingLiveConversionPresentationForContinuedInput() const;
  void AttachDelayedLiveConversionCallback(
      mozc::commands::Command* command) const;

  // Deferred Zenz presentation keeps the pre-Zenz display visible while the
  // normal Mozc result remains available internally as the Zenz baseline and
  // fallback.
  bool HasDeferredZenzLivePresentation() const;
  void ClearDeferredZenzLivePresentation();
  void OverrideOutputWithDeferredZenzLivePresentation(
      mozc::commands::Command* command) const;
  void RestoreDeferredZenzLivePresentationForEditing();
  void PrepareDeferredLiveUndo(const commands::Input& input);
  bool CommitDeferredZenzLivePresentationForSubmit(
      mozc::commands::Command* command);
  bool RevealDeferredZenzLiveConversion(
      mozc::commands::Command* command);

  // zenz live correction.
  bool MaybeApplyZenzFeedbackLiveCorrection(
      mozc::commands::Command* command);
  bool MaybeScheduleZenzLiveCorrection(
      mozc::commands::Command* command, bool forced = false,
      bool bypass_automatic_feedback = false,
      uint32_t presentation_timeout_msec = 0);
  bool ForceZenzLiveCorrection(
      mozc::commands::Command* command,
      bool bypass_automatic_feedback = false);
  bool ResumeCommandSequence(mozc::commands::Command* command);
  void AttachZenzLiveCorrectionStartCallback(
      mozc::commands::Command* command) const;
  void AttachZenzLiveCorrectionPollCallback(
      mozc::commands::Command* command) const;
  bool ApplyZenzLiveCorrection(mozc::commands::Command* command);
  bool AdvancePendingZenzLiveCorrection(
      mozc::commands::Command* command,
      bool refresh_output_on_submit);
  bool IsCurrentZenzLiveCorrectionCallback(
      const mozc::commands::Command& command) const;
  bool OutputCurrentLiveConversionWithZenzPending(
      mozc::commands::Command* command);
  bool OutputCurrentLiveConversionAfterZenzStop(
      mozc::commands::Command* command,
      absl::string_view debug);
  ZenzLiveCorrector* EnsureZenzLiveCorrector();
  bool ApplyZenzLiveCorrectionResult(
      const ZenzLiveResponse& response,
      mozc::commands::Command* command);
  bool OutputZenzLiveCorrection(
      absl::string_view value,
      mozc::commands::Command* command);
  bool AllowManualConversionAlternatives(const commands::Input& input) const;
  bool RevertZenzLiveCorrectionToNormalConversion(
      mozc::commands::Command* command, bool record_rejection = true);
  bool BlockVisibleZenzCorrection(mozc::commands::Command* command);
  enum class ZenzCommitOrigin { kSubmit, kBeforeInput };
  bool CommitZenzLiveCorrectionResult(mozc::commands::Command* command,
                                      ZenzCommitOrigin origin);

  std::string BuildZenzFeedbackContextClass(
      absl::string_view left_context) const;
  void RecordZenzLiveCorrectionAccepted(
      absl::string_view key,
      absl::string_view left_context,
      absl::string_view value);

  bool MaybeLearnZenzCandidateToMozcHistory(
      absl::string_view key,
      absl::string_view value,
      std::vector<uint64_t>* revert_ids = nullptr);
  int MaybeLearnZenzReverseSegmentsToMozcHistory(
      const std::vector<std::pair<std::string, std::string>>& segments,
      std::vector<uint64_t>* revert_ids = nullptr);
  int MaybeLearnZenzProjectedSegmentsToMozcHistory(
      const std::vector<ZenzProjectedLearningSegment>& segments,
      std::vector<uint64_t>* revert_ids = nullptr);

  bool SetPendingDirectCommitLearning(
      absl::string_view key,
      absl::string_view value,
      absl::string_view reason);
  bool SetPendingDirectCommitLearningFromCommittedResult(
      const mozc::commands::Command& command,
      absl::string_view reason);
  void ConfirmPendingDirectCommitLearning(absl::string_view reason);
  enum class DirectRollback { kApplicationEdit, kUndo, kCancelLearning };
  void DiscardPendingDirectCommitLearning(
      absl::string_view reason,
      DirectRollback mode = DirectRollback::kApplicationEdit);
  void HandlePendingDirectCommitLearningForKeyEvent(
      const mozc::commands::KeyEvent& key);
  void HandlePendingDirectCommitLearningForSessionCommand(
      mozc::commands::SessionCommand::CommandType type);

  bool HasVisibleZenzLiveCorrection() const;
  void SetPendingZenzFeedbackAccepted(
      absl::string_view key,
      absl::string_view context_class,
      absl::string_view value);
  void ApplyPendingZenzAcceptedMozcHistoryLearning();
  void SetPendingZenzFeedbackComparison(
      absl::string_view key,
      absl::string_view context_class,
      absl::string_view value,
      absl::string_view reason,
      bool require_final_committed_key_match,
      ZenzOverride origin = ZenzOverride::kConversion);
  void SetPendingZenzFeedbackRejected(
      absl::string_view reason,
      ZenzOverride origin = ZenzOverride::kConversion);
  void ObservePendingZenzFeedbackCommittedResult(
      const mozc::commands::Command& command,
      absl::string_view reason);
  void ConfirmPendingZenzFeedback();
  void DiscardPendingZenzFeedback(
      absl::string_view reason, bool force_rollback = false);
  void HandlePendingZenzFeedbackForKeyEvent(
      const mozc::commands::KeyEvent& key);
  void HandlePendingZenzFeedbackForSessionCommand(
      mozc::commands::SessionCommand::CommandType type);

  void CancelPendingZenzLiveCorrection(bool preserve_presentation = false);
  void ClearZenzLiveCorrectionState();

  // Fill command's output according to the current state.
  void OutputFromState(mozc::commands::Command* command);
  void Output(mozc::commands::Command* command);
  void MaybeUpdateCandidateActionFooter(mozc::commands::Output* output) const;
  void OutputMode(mozc::commands::Command* command) const;
  void OutputComposition(mozc::commands::Command* command) const;
  void OutputKey(mozc::commands::Command* command) const;

  bool ExecuteCommandSequence(
      const mozc::keymap::CommandSequence& command_sequence,
      mozc::commands::Command* command);

  bool ExecuteCommandSequenceWithInitialOutput(
      const mozc::keymap::CommandSequence& command_sequence,
      const mozc::commands::Output* initial_output,
      mozc::commands::Command* command);

  bool ExecuteDirectInputCommand(
      mozc::keymap::DirectInputState::Commands key_command,
      mozc::commands::Command* command);

  // An IME ON key can restore hiragana from temporary Shift ASCII without
  // committing composition. Keep other already-on input modes unchanged.
  bool IMEOnWhenAlreadyOn(mozc::commands::Command* command);

  bool ExecutePrecompositionCommand(
      mozc::keymap::PrecompositionState::Commands key_command,
      mozc::commands::Command* command);

  bool ExecuteCompositionCommand(
      mozc::keymap::CompositionState::Commands key_command,
      mozc::commands::Command* command);

  bool ExecuteConversionCommand(
      mozc::keymap::ConversionState::Commands key_command,
      mozc::commands::Command* command);

  bool ExecuteCommandName(const std::string& command_name,
                          mozc::commands::Command* command);

  bool SendKeyDirectInputState(mozc::commands::Command* command);
  bool SendKeyPrecompositionState(mozc::commands::Command* command);
  bool LookupComposition(const commands::KeyEvent& key,
                         keymap::CommandSequence* sequence) const;
  bool LookupConversion(const commands::KeyEvent& key, bool is_prediction,
                        bool live_keymap_active, bool zenz_visible,
                        bool* specialized, keymap::CommandSequence* sequence) const;
  bool CanHandleMacCommand(const commands::KeyEvent& key,
                           const commands::Context& context) const;
  void AttachMacCommandBindings(commands::Command* command) const;
  bool SendKeyCompositionState(mozc::commands::Command* command);
  bool SendKeyConversionState(mozc::commands::Command* command);

  bool MoveCursorToEndInternal(mozc::commands::Command* command,
                               bool clear_undo);

  // update last_command_time;
  void UpdateTime();

  // update preferences only affecting this session.
  void UpdatePreferences(const mozc::commands::Command* command);

  // Modify input of SendKey, TestSendKey, and SendCommand.
  void TransformInput(mozc::commands::Input* input);

  // ensure session status is not DIRECT.
  // if session status is DIRECT, set the status to PRECOMPOSITION.
  void EnsureIMEIsOn();

  // return true if |key_event| is a triggering key_event of
  // AutoIMEConversion.
  bool CanStartAutoConversion(const mozc::commands::KeyEvent& key_event) const;

  // Handles KeyEvent::activated to support indirect IME on/off.
  bool HandleIndirectImeOnOff(mozc::commands::Command* command);

  // Commits the raw text of the composition.
  bool CommitRawText(commands::Command* command);
};

}  // namespace session
}  // namespace mozc

#endif  // MOZC_SESSION_SESSION_H_

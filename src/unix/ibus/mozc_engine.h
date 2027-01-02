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

#ifndef MOZC_UNIX_IBUS_MOZC_ENGINE_H_
#define MOZC_UNIX_IBUS_MOZC_ENGINE_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "renderer/renderer_interface.h"
#include "unix/common/output_util.h"
#include "unix/common/surrounding_text.h"
#include "unix/ibus/candidate_window_handler.h"
#include "unix/ibus/delayed_command_scheduler.h"
#include "unix/ibus/engine_interface.h"
#include "unix/ibus/ibus_candidate_window_handler.h"
#include "unix/ibus/ibus_config.h"
#include "unix/ibus/ibus_wrapper.h"
#include "unix/ibus/preedit_handler.h"
#include "unix/ibus/property_handler.h"

namespace mozc {

namespace client {
class ClientInterface;
}

namespace ibus {

class CandidateWindowHandlerInterface;
class KeyEventHandler;
class LaunchToolTest;

// Implements EngineInterface and handles signals from IBus daemon.
// This class mainly does the two things:
// - Converting IBus key events to Mozc's key events and passes them to the
//   Mozc's session module and
// - Reflecting the output from the Mozc's session module in IBus UIs such as
//   the preedit, the candidate window and the result text.
class MozcEngine : public EngineInterface {
 public:
  MozcEngine();
  MozcEngine(const MozcEngine&) = delete;
  MozcEngine& operator=(const MozcEngine&) = delete;
  virtual ~MozcEngine();

  // EngineInterface functions
  void CandidateClicked(IbusEngineWrapper* engine, uint index, uint button,
                        uint state) override;
  void CursorDown(IbusEngineWrapper* engine) override;
  void CursorUp(IbusEngineWrapper* engine) override;
  void Disable(IbusEngineWrapper* engine) override;
  void Enable(IbusEngineWrapper* engine) override;
  void FocusIn(IbusEngineWrapper* engine, FocusKind kind) override;
  void FocusOut(IbusEngineWrapper* engine) override;
  void PageDown(IbusEngineWrapper* engine) override;
  void PageUp(IbusEngineWrapper* engine) override;
  bool ProcessKeyEvent(IbusEngineWrapper* engine, uint keyval, uint keycode,
                       uint state) override;
  void PropertyActivate(IbusEngineWrapper* engine, const char* property_name,
                        uint property_state) override;
  void PropertyHide(IbusEngineWrapper* engine,
                    const char* property_name) override;
  void PropertyShow(IbusEngineWrapper* engine,
                    const char* property_name) override;
  void Reset(IbusEngineWrapper* engine) override;
  void SetCapabilities(IbusEngineWrapper* engine, uint capabilities) override;
  void SetCursorLocation(IbusEngineWrapper* engine, int x, int y, int w,
                         int h) override;
  void SetSurroundingText(IbusEngineWrapper* engine, IBusText* text,
                          uint cursor, uint anchor) override;
  void SetContentType(IbusEngineWrapper* engine, uint purpose,
                      uint hints) override;

 private:
  MozcEngine(std::unique_ptr<client::ClientInterface> client,
             std::optional<std::string_view> config_data,
             std::unique_ptr<renderer::RendererInterface> candidate_renderer);

  bool IsActive(IbusEngineWrapper* engine);
  void Activate(IbusEngineWrapper* engine,
                FocusKind kind = FocusKind::kAnonymous);
  bool HasInputFocus() const;
  bool CanObserveSelection() const;
  bool SuppressSpaceFallback() const {
    return reconversion_only_ || has_selection_;
  }
  bool IsPrivateField() const;
  void RevokeEditAuthority();
  bool IsPrivate() const;
  bool RestrictComposition(IbusEngineWrapper* engine);
  void FinishRestriction(IbusEngineWrapper* engine);
  // An interruption in the same field can leave a confirmation pending
  // after all permission to read or edit the document has been revoked.
  enum class ResetKind { kExplicit, kInterruption };
  void InvalidateSession(IbusEngineWrapper* engine,
                         ResetKind kind = ResetKind::kInterruption);
  // False if a nested event took ownership. Transport failure of the
  // current reset is recorded independently in reset_pending_.
  bool SendControlCommand(const commands::SessionCommand& command,
                          commands::Output* output);
  bool ResetSession(IbusEngineWrapper* engine,
                    ResetKind kind = ResetKind::kExplicit);
  void RefusePanelReconversion(IbusEngineWrapper* engine);
  void ObserveConfirmationCaret(IbusEngineWrapper* engine, bool valid);
  bool IsExplicitPanelRequest(const commands::Output& output) const;
  bool CanUseSurroundingText() const;
  bool VerticalWriting() const;
  void RefreshWritingDirection(IbusEngineWrapper* engine);
  void ScheduleSurroundingRequest(IbusEngineWrapper* engine);
  void RequestSurroundingText(IbusEngineWrapper* engine);
  commands::Context MakeCommandContext() const;
  void RetireCandidatePage(IbusEngineWrapper* engine);
  void SendAndApply(IbusEngineWrapper* engine,
                    const commands::SessionCommand& command, EditTarget target,
                    std::optional<uint64_t> candidate_target = std::nullopt);
  struct ReplyScope {
    uint64_t generation;
    uint64_t notification;
    std::optional<uint64_t> confirmation = std::nullopt;
  };
  ReplyScope KeyReplyScope() const;
  bool CanApplyReply(IbusEngineWrapper* engine, ReplyScope scope,
                     EditTarget target,
                     const commands::Output& output);
  void RendererCandidateClicked(IbusEngineWrapper* engine, uint index);
  bool CanSubmitSuggestion(IbusEngineWrapper* engine);
  void SendCandidateCommand(IbusEngineWrapper* engine,
                            commands::SessionCommand::CommandType type,
                            std::optional<int32_t> id = std::nullopt);
  bool TryReconversion(IbusEngineWrapper* engine,
                       const commands::Output& output);

  // Updates the preedit text and the candidate window and inserts result
  // based on the content of |output|.
  bool UpdateAll(IbusEngineWrapper* engine, const commands::Output& output,
                 unix_frontend::EditOrigin origin =
                     unix_frontend::EditOrigin::kOrdinary,
                 std::optional<EditTarget> sequence_target = std::nullopt);
  // Routes candidate rows to the renderer or the IBus panel. The auxiliary
  // text is always owned by IBus, including when the renderer is in use.
  void UpdateCandidates(IbusEngineWrapper* engine,
                        const commands::Output& output);
  // Inserts a result text based on the content of |output|.
  bool UpdateResult(IbusEngineWrapper* engine, const commands::Output& output);
  // Updates |unique_candidate_ids_|.
  void UpdateCandidateIDMapping(const commands::Output& output);
  // Updates the deletion range message based on the content of |output|.
  bool UpdateDeletionRange(IbusEngineWrapper* engine,
                           const commands::Output& output);

  // Updates the callback message based on the content of |output|.
  bool ExecuteCallback(IbusEngineWrapper* engine,
                       const commands::Output& output, EditTarget target);

  // Launches Mozc tool with appropriate arguments.
  bool LaunchTool(const commands::Output& output) const;

  void RefreshConfig(IbusEngineWrapper* engine);
  void ShowMode(IbusEngineWrapper* engine);
  unix_frontend::ModeIndicator mode_indicator_;

  // Calls SyncData command. if |force| is false, SyncData is called
  // at an appropriate timing to reduce IPC calls. if |force| is true,
  // always calls SyncData.
  void SyncData(bool force);

  CandidateWindowHandlerInterface* GetCandidateWindowHandler(
      IbusEngineWrapper* engine);

  absl::Time last_sync_time_;
  std::unique_ptr<KeyEventHandler> key_event_handler_;
  std::unique_ptr<client::ClientInterface> client_;

  std::unique_ptr<PropertyHandler> property_handler_;
  std::unique_ptr<PreeditHandler> preedit_handler_;
  DelayedCommandScheduler delayed_commands_;

  // If true, uses Mozc candidate window instead of IBus default one.
  bool use_mozc_candidate_window_;
  // TODO(nona): Introduce CandidateWindowHandlerManager to avoid direct access.
  CandidateWindowHandler mozc_candidate_window_handler_;
  IBusCandidateWindowHandler ibus_candidate_window_handler_;
  bool japanese_layout_ = true;
  config::Config::YenSignCharacter yen_ = config::Config::YEN_SIGN;
  bool kana_by_position_ = false;
  bool show_reading_ = false;
  bool ruby_window_ = false;
  unix_frontend::CandidatePreview preview_;
  bool panel_reconversion_ = false;
  bool reconversion_only_ = false;
  unix_frontend::ReconversionNotice reconversion_notice_;
  // An explicit binding is known only when its first reply arrives. A
  // same-field interruption can preserve the right to show a refusal,
  // never the permission to apply that reply or edit a selection.
  uint64_t confirmation_scope_ = 0;
  config::Config::LinuxPreeditPlacement preedit_mode_ =
      config::Config::LINUX_PREEDIT_INLINE;
  // Ownership starts with the request, before reverse-conversion IPC.
  // Ordinary candidate keys do not change the origin of a panel reading.
  std::optional<unix_frontend::EditOrigin> panel_preedit_;
  bool japanese_labels_ = false;
  unix_frontend::ConversionIndicator indicator_;
  config::Config::LinuxCandidateMenuKey menu_key_ =
      config::Config::MENU_KEY_ONLY;
  // A missing profile cannot grant document access. Keep the toolkit
  // privacy state independent so capability transitions remain observable.
  bool profile_private_ = true;
  bool last_used_renderer_ = false;

  // Unique IDs of candidates that are currently shown.
  std::vector<std::optional<int32_t>> unique_candidate_ids_;
  std::optional<int32_t> next_id_;
  std::optional<int32_t> previous_id_;

  // IBus can reuse a single engine across multiple application fields.
  int32_t revision_ = 0;
  // Invalidate pending replies on reset or on a nested update. Unlike the
  // field revision, this also changes within one composition.
  uint64_t generation_ = 0;
  uint purpose_ = IBUS_INPUT_PURPOSE_FREE_FORM;
  uint hints_ = IBUS_INPUT_HINT_NONE;
  bool reset_pending_ = false;
  // A public hint cannot make a reading that crossed PRIVATE public again.
  bool restricted_composition_ = false;
  bool updating_ = false;
  // A subscription belongs to the input client, not to the engine or to a
  // conversion. It never constitutes a snapshot or grants text access.
  FocusKind focus_kind_ = FocusKind::kAnonymous;
  struct FocusRequest;
  std::shared_ptr<FocusRequest> focus_request_;
  bool subscription_due_ = false;
  std::optional<unix_frontend::SurroundingText> surrounding_;
  unix_frontend::CommitUndo undo_;
  // A reported selection can outlive the readable snapshot within a
  // field. On its own it can only prevent replacement.
  bool has_selection_ = false;
  // Counts actual notifications, including selection changes within one field.
  uint64_t surrounding_generation_ = 0;
  // Identical reports do not advance the edit target. The snapshot retains
  // the absolute start, cursor offset and reported size before clipping.
  EditTarget target_;
  // A new page retires in-flight activations, even at the same text cursor.
  uint64_t page_generation_ = 0;
  // Server page, bound to the current Qt ticket. The IBus native panel
  // cannot return the pressed page and never uses this for single-click.
  uint64_t suggestion_page_ = 0;
  IbusConfig ibus_config_;

  friend class MozcEngineTestPeer;
};

bool CanUseMozcCandidateWindow(
    const IbusConfig& ibus_config,
    const absl::flat_hash_map<std::string, std::string>& env);

}  // namespace ibus
}  // namespace mozc

#endif  // MOZC_UNIX_IBUS_MOZC_ENGINE_H_

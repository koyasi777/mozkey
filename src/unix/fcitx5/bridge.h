// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_FCITX5_BRIDGE_H_
#define MOZC_UNIX_FCITX5_BRIDGE_H_

#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/event.h>
#include <fcitx-utils/trackableobject.h>
#include <fcitx/candidatelist.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/text.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "client/client_interface.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "unix/common/output_util.h"
#include "unix/common/surrounding_text.h"
#include "unix/common/usage_pages.h"
#include "unix/ibus/key_event_handler.h"

namespace mozc::fcitx5 {

class SurroundingAccess;

// GET_CONFIG remains authoritative. A file change can only invalidate a
// previously confirmed visual preference, never opt the user in.
struct ProfileRevision {
  uint64_t device;
  uint64_t inode;
  int64_t seconds;
  int64_t nanoseconds;
  bool operator==(const ProfileRevision&) const = default;
  static std::optional<ProfileRevision> Read(const std::string& path);
};

// The panel can display a mode before an input session exists. A notice
// owns only an immutable mode label and a timer, never surrounding text.
class ModeNotice final {
 public:
  ModeNotice() = default;
  ModeNotice(const ModeNotice&) = delete;
  ModeNotice& operator=(const ModeNotice&) = delete;
  void ArmFocus();
  bool pending() const { return expires_ != 0; }
  void Observe(fcitx::InputContext& ic, fcitx::EventLoop& loop,
               commands::CompositionMode mode, const SurroundingAccess& access,
               bool opted_in);
  void Show(fcitx::InputContext& ic, fcitx::EventLoop& loop,
            commands::CompositionMode mode);
  void Dismiss();
  // Use when a new presentation is about to replace the entire panel.
  void Reset();

 private:
  uint64_t expires_ = 0;
  const char* label_ = nullptr;
  fcitx::TrackableObjectReference<fcitx::InputContext> target_;
  std::unique_ptr<fcitx::EventSourceTime> timeout_;
};

// A bridge lives for one focus interval. It owns a dedicated Mozkey client,
// including its replay buffer. Fcitx may retain the old candidate list.
class Bridge final : public std::enable_shared_from_this<Bridge> {
 public:
  class Actions;

  Bridge(fcitx::InputContext& ic, fcitx::EventLoop& loop,
         std::unique_ptr<client::ClientInterface> client, int32_t revision,
         bool japanese_layout,
         commands::CompositionMode mode = commands::HIRAGANA);
  // A retired panel may yield an unsent text key for this exact caret.
  // No sent request, including a failed one, can supply such a key.
  bool Key(fcitx::KeyEvent& event,
           std::optional<unsigned int>* fresh_caret = nullptr);
  void Close();
  commands::CompositionMode persistent_mode() const {
    return activated_ ? mode_ : commands::DIRECT;
  }
  bool announce_on_focus() const { return mode_indicator_.on_focus(); }
  void ObserveCommit();
  // False leaves the caller responsible for closing this focus session.
  bool RestrictComposition(fcitx::CapabilityFlags before);
  // A new session in the same focused field may inherit only the need to
  // dismiss an interrupted reconversion. It may not resume the edit.
  bool OwnsReconversionConfirmation() const;
  void RestoreReconversionNotice();
  bool restricted_composition() const { return restricted_composition_; }
  void GrantSurrounding();
  void ReceiveSurrounding(SurroundingAccess& access);
  void SetSurroundingAvailable(bool available);
  // Direction changes apply to the next request, including commands issued
  // during composition. Never reset or commit the current text to change it.
  void SetManualConversion(bool manual) { manual_conversion_ = manual; }
  void SetVerticalWriting(bool vertical) { vertical_writing_ = vertical; }
  void SwitchMode(commands::CompositionMode mode);
  void MoveCursor(int cursor);
  bool valid() const { return Current() != nullptr; }
  void ChooseCandidate(uint64_t generation,
                       const commands::SessionCommand& command);
  static bool Blocked(const fcitx::InputContext& ic);
  commands::CompositionMode mode() const {
    return activated_ ? display_mode_ : commands::DIRECT;
  }

 private:
  fcitx::InputContext* Current() const;
  bool CanOfferActions(const fcitx::InputContext& ic) const;
  commands::Context Context() const;
  struct TextPosition {
    uint64_t generation;
    unsigned int cursor = 0;
    unsigned int anchor = 0;
    bool valid = false;
    bool has_selection() const { return cursor != anchor; }
    bool operator==(const TextPosition&) const = default;
  };
  TextPosition CaptureTextPosition() const;
  bool ProtectSelection(const TextPosition& position) const;
  void ProtectSpaceFallback(const fcitx::InputContext& ic,
                            const TextPosition& position,
                            commands::Context& context) const;
  void ShowMode(fcitx::InputContext& ic);
  unix_frontend::ModeIndicator mode_indicator_;
  ModeNotice mode_notice_;
  // Bind edits and pages to the same bounded, authorized snapshot. Never
  // copy the entire document or pass this to an Fcitx candidate or action.
  struct BoundContext {
    unix_frontend::SurroundingText text;
    size_t bytes;
    bool operator==(const BoundContext& next) const;
  };
  std::optional<BoundContext> CaptureBoundContext() const;
  struct CandidateTarget {
    TextPosition position;
    std::optional<BoundContext> context;
    bool Matches(const CandidateTarget& next) const;
  };
  std::optional<CandidateTarget> CaptureCandidateTarget() const;
  void RetireCandidatePage();
  bool CheckCandidateTarget();
  void Choose(uint64_t generation, const commands::SessionCommand& command);
  // Compare selection endpoints and, only when authorized, bounded text.
  // A caret move invalidates Undo/reconversion. A selection change also
  // invalidates ordinary replacements, including a new inline preedit.
  struct EditTarget {
    unsigned int cursor;
    unsigned int anchor;
    bool valid;
    std::optional<BoundContext> selection;
    bool selected() const { return cursor != anchor; }
    bool operator==(const EditTarget&) const = default;
  };
  struct EditWatch {
    EditTarget target;
    bool moved = false;
    bool selection_changed = false;
    void Observe(const EditTarget& next, bool report = false);
  };
  EditTarget CaptureEditTarget() const;
  EditWatch EndRequest();
  std::optional<unix_frontend::SurroundingText> Surrounding() const;
  bool Send(const commands::SessionCommand& command, commands::Output* output);
  void Apply(const commands::Output& output, const TextPosition& position,
             std::optional<EditWatch> request = std::nullopt);
  void Present(
      const commands::Output& output,
      unix_frontend::EditOrigin origin = unix_frontend::EditOrigin::kOrdinary);
  void Schedule(const commands::Output::Callback& callback);
  void ScheduleUsagePreview(uint32_t delay_ms, fcitx::Text footer);
  void ClearPresentation(fcitx::InputContext* ic);
  void Fail();

  fcitx::TrackableObjectReference<fcitx::InputContext> ic_;
  fcitx::EventLoop& loop_;
  std::unique_ptr<client::ClientInterface> client_;
  const int32_t revision_;
  bool japanese_layout_;
  config::Config::YenSignCharacter yen_ = config::Config::YEN_SIGN;
  bool kana_by_position_ = false;
  bool private_;
  bool restricted_composition_ = false;
  bool has_preedit_ = false;
  // A known selection can veto a transfer. Never inspect the editor again
  // to establish eligibility after it has withdrawn surrounding access.
  bool has_selection_ = false;
  bool surrounding_;
  unix_frontend::CommitUndo undo_;
  bool expecting_commit_ = false;
  // Synchronous IPC can dispatch a nested request. Each watches its own
  // destination through the entire call, including move-and-return.
  std::vector<EditWatch> requests_;
  unsigned int commands_in_flight_ = 0;
  std::optional<EditWatch> resume_target_;
  // A usage can be a user-dictionary comment. Drop it with the authority
  // to operate on this page, even if Fcitx retains a list of old candidates.
  struct ActivePage {
    std::weak_ptr<fcitx::CandidateList> list;
    CandidateTarget target;
    // Only a server-issued, unfocused suggestion page at a known caret.
    uint64_t suggestion_page = 0;
    bool command_pending = false;
    unix_frontend::UsagePages usage;
    // Automatic dictionary display belongs to this candidate list, never
    // to the conversion or macro continuation scheduled by the server.
    std::unique_ptr<fcitx::EventSourceTime> usage_timer;
    fcitx::Text footer;
    std::vector<std::string> reading;
    bool reading_visible = false;
    // Keep the published runs so checking a native action never needs to
    // reconstruct dictionary text or flatten a styled auxiliary line.
    std::optional<fcitx::Text> overlay;
    int detail_index = -1;
    bool actions_retired = false;
    bool OwnsAux(const fcitx::Text& current) const;
    fcitx::Text DetailText() const;
  };
  std::optional<ActivePage> active_page_;
  uint32_t panel_key_ = 0;
  bool awaiting_edit_ = false;
  bool snapshot_available_ = false;
  bool quarantined_ = false;
  // Separate from the candidate/timer generation; text updates are not keys.
  uint64_t surrounding_generation_ = 0;
  config::Config::LinuxCandidateMenuKey menu_key_ =
      config::Config::MENU_KEY_ONLY;
  // A missing profile cannot grant document access. Keep the toolkit
  // privacy state independent so capability transitions remain observable.
  bool profile_private_ = true;
  bool presenting_ = false;
  bool show_reading_ = false;
  unix_frontend::CandidatePreview preview_;
  bool panel_reconversion_ = false;
  bool reconversion_only_ = false;
  unix_frontend::ReconversionNotice reconversion_notice_;
  config::Config::LinuxPreeditPlacement preedit_mode_ =
      config::Config::LINUX_PREEDIT_INLINE;
  // Both ordinary typing and retained reconversion can cover a selection.
  // Keep the origin with its binding across candidate and preedit updates.
  struct PanelTarget {
    CandidateTarget target;
    unix_frontend::EditOrigin origin;
  };
  std::optional<PanelTarget> panel_target_;
  bool PanelTargetCurrent() const;
  void RetireStalePanel();
  // The same focused field may recover a refusal, never the retired edit.
  bool interrupted_reconversion_ = false;
  bool mark_pending_ = false;
  bool vertical_writing_ = false;
  bool manual_conversion_ = false;
  unix_frontend::ConversionIndicator indicator_;
  bool cursor_addressable_ = false;
  bool activated_ = true;
  commands::CompositionMode mode_ = commands::HIRAGANA;
  commands::CompositionMode display_mode_ = commands::HIRAGANA;
  ibus::KeyEventHandler keys_;
  uint64_t generation_ = 0;
  std::unique_ptr<fcitx::EventSourceTime> timer_;
};

}  // namespace mozc::fcitx5

#endif  // MOZC_UNIX_FCITX5_BRIDGE_H_

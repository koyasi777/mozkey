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

#include "unix/ibus/mozc_engine.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/flags/flag.h"
#include "absl/log/log.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "base/clock.h"
#include "base/const.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "base/vlog.h"
#include "client/client.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "config/linux_kana_layout.h"
#include "config/linux_preedit.h"
#include "protocol/config.pb.h"
#include "renderer/renderer_client.h"
#include "unix/common/candidate_click.h"
#include "unix/common/output_util.h"
#include "unix/common/surrounding_text.h"
#include "unix/ibus/candidate_menu.h"
#include "unix/ibus/candidate_window_handler.h"
#include "unix/ibus/delayed_command_scheduler.h"
#include "unix/ibus/engine_registrar.h"
#include "unix/ibus/ibus_candidate_window_handler.h"
#include "unix/ibus/ibus_config.h"
#include "unix/ibus/ibus_wrapper.h"
#include "unix/ibus/key_event_handler.h"
#include "unix/ibus/message_translator.h"
#include "unix/ibus/path_util.h"
#include "unix/ibus/preedit_handler.h"
#include "unix/ibus/property_handler.h"

ABSL_FLAG(bool, use_mozc_renderer, true,
          "The engine tries to use mozc_renderer if available.");

namespace mozc {
namespace ibus {
namespace {

// Stable D-Bus hint bits. Recognize them also with older build headers.
#if IBUS_CHECK_VERSION(1, 5, 26)
constexpr uint kPrivate = IBUS_INPUT_HINT_PRIVATE;
#else
constexpr uint kPrivate = 1u << 11;
#endif
#if IBUS_CHECK_VERSION(1, 5, 11)
constexpr uint kVertical = IBUS_INPUT_HINT_VERTICAL_WRITING;
#else
constexpr uint kVertical = 1u << 8;
#endif

#if IBUS_CHECK_VERSION(1, 5, 24)
constexpr uint kEmojiHints = IBUS_INPUT_HINT_EMOJI | IBUS_INPUT_HINT_NO_EMOJI;
#else
constexpr uint kEmojiHints = (1u << 9) | (1u << 10);
#endif

// Only editing suggestions may accompany PRIVATE on the same field. In
// particular, preserve the reset on a change of writing direction or on an
// unknown hint. Keep the full hint set on the engine for subsequent keys.
constexpr uint kAdvisoryHints =
    IBUS_INPUT_HINT_SPELLCHECK | IBUS_INPUT_HINT_NO_SPELLCHECK |
    IBUS_INPUT_HINT_WORD_COMPLETION | IBUS_INPUT_HINT_LOWERCASE |
    IBUS_INPUT_HINT_UPPERCASE_CHARS | IBUS_INPUT_HINT_UPPERCASE_WORDS |
    IBUS_INPUT_HINT_UPPERCASE_SENTENCES | IBUS_INPUT_HINT_INHIBIT_OSK |
    kEmojiHints;

// Do not carry a reading across an unfinished server or editor operation.
class ScopedUpdate {
 public:
  explicit ScopedUpdate(bool& updating)
      : updating_(updating), saved_(std::exchange(updating, true)) {}
  ~ScopedUpdate() { updating_ = saved_; }

 private:
  bool& updating_;
  const bool saved_;
};

bool IsConfirmationKey(const commands::KeyEvent& key) {
  using Notice = unix_frontend::ReconversionNotice;
  const auto action = Notice::ClassifyKey(key);
  return action == Notice::Action::kDismiss || action == Notice::Action::kKeep;
}

// Default UI locale
constexpr char kMozcDefaultUILocale[] = "en_US.UTF-8";

// for every 5 minutes, call SyncData
const absl::Duration kSyncDataInterval = absl::Minutes(5);

const char* kUILocaleEnvNames[] = {
    "LC_ALL",
    "LC_MESSAGES",
    "LANG",
};

std::string GetEnv(const char* envname) {
  const char* result = ::getenv(envname);
  return result != nullptr ? std::string(result) : "";
}

std::string GetMessageLocale() {
  for (size_t i = 0; i < std::size(kUILocaleEnvNames); ++i) {
    const std::string result = GetEnv(kUILocaleEnvNames[i]);
    if (!result.empty()) {
      return result;
    }
  }
  return kMozcDefaultUILocale;
}

std::unique_ptr<client::ClientInterface> CreateAndConfigureClient() {
  std::unique_ptr<client::ClientInterface> client(
      client::ClientFactory::NewClient());
  // Currently client capability is fixed.
  commands::Capability capability;
  capability.set_text_deletion(commands::Capability::DELETE_PRECEDING_TEXT);
  client->set_client_capability(capability);
  return client;
}

std::optional<absl::string_view> GetMapValue(
    const absl::flat_hash_map<std::string, std::string>& map,
    absl::string_view key) {
  absl::flat_hash_map<std::string, std::string>::const_iterator it =
      map.find(key);
  if (it == map.end()) {
    return std::nullopt;
  }
  return absl::string_view(it->second);
}

bool IsWaylandSession(
    const absl::flat_hash_map<std::string, std::string>& env) {
  return env.contains("WAYLAND_DISPLAY");
}

std::vector<std::string> GetCurrentDesktops(
    const absl::flat_hash_map<std::string, std::string>& env) {
  const std::optional<absl::string_view> env_xdg_current_desktop =
      GetMapValue(env, "XDG_CURRENT_DESKTOP");
  if (!env_xdg_current_desktop.has_value()) {
    return {};
  }
  // $XDG_CURRENT_DESKTOP is a colon-separated list.
  // https://specifications.freedesktop.org/desktop-entry-spec/desktop-entry-spec-latest.html#recognized-keys
  return absl::StrSplit(env_xdg_current_desktop.value(), ':');
}

void UpdateEnvironMap(absl::flat_hash_map<std::string, std::string>& env,
                      const char* envname) {
  const char* result = ::getenv(envname);
  if (result == nullptr) {
    return;
  }
  env.insert_or_assign(envname, result);
}

bool UseMozcCandidateWindow(const IbusConfig& ibus_config) {
  if (!absl::GetFlag(FLAGS_use_mozc_renderer)) {
    return false;
  }

  const std::string renderer_path =
      FileUtil::JoinPath(SystemUtil::GetServerDirectory(), "mozc_renderer");
  if (absl::Status s = FileUtil::FileExists(renderer_path); !s.ok()) {
    LOG(ERROR) << s;
    return false;
  }

  absl::flat_hash_map<std::string, std::string> env;
  UpdateEnvironMap(env, "MOZC_IBUS_CANDIDATE_WINDOW");
  UpdateEnvironMap(env, "XDG_CURRENT_DESKTOP");
  UpdateEnvironMap(env, "WAYLAND_DISPLAY");

  return CanUseMozcCandidateWindow(ibus_config, env);
}

}  // namespace

MozcEngine::MozcEngine()
    : MozcEngine(CreateAndConfigureClient(), std::nullopt,
                 renderer::RendererClient::Create()) {}

MozcEngine::MozcEngine(
    std::unique_ptr<client::ClientInterface> client,
    std::optional<std::string_view> config_data,
    std::unique_ptr<renderer::RendererInterface> candidate_renderer)
    : last_sync_time_(Clock::GetAbslTime()),
      key_event_handler_(std::make_unique<KeyEventHandler>(ibus_keyval_to_unicode)),
      client_(std::move(client)),
      preedit_handler_(std::make_unique<PreeditHandler>()),
      delayed_commands_(
          [this](GObject* object, const commands::SessionCommand& command,
                 EditTarget target) {
            IbusEngineWrapper wrapper(IBUS_ENGINE(object));
            SendAndApply(&wrapper, command, target);
          }),
      use_mozc_candidate_window_(false),
      mozc_candidate_window_handler_(std::move(candidate_renderer)) {
  if (config_data.has_value()) {
    ibus_config_.LoadConfig(*config_data);
  } else {
    ibus_config_.Initialize();
  }
  // Client capability only. The profile must also opt into grouping.
  client_->EnableCascadingWindow(true);
  use_mozc_candidate_window_ = UseMozcCandidateWindow(ibus_config_);
  if (use_mozc_candidate_window_) {
    mozc_candidate_window_handler_.RegisterGSettingsObserver();
    mozc_candidate_window_handler_.RegisterClickHandler(
        [this](IbusEngineWrapper* engine, unix_frontend::CandidateGesture event) {
          if (!IsActive(engine) || !last_used_renderer_ || IsPrivate()) {
            return;
          }
          if (!event.step) {
            RendererCandidateClicked(engine, event.row);
            return;
          }
          using unix_frontend::PageStep;
          switch (*event.step) {
            case PageStep::kPrevious:
              return PageUp(engine);
            case PageStep::kNext:
              return PageDown(engine);
            case PageStep::kPreviousRow:
              return CursorUp(engine);
            case PageStep::kNextRow:
              return CursorDown(engine);
          }
        });
  }
  auto translator =
      std::make_unique<LocaleBasedMessageTranslator>(GetMessageLocale());
  japanese_labels_ = translator->IsJapanese();
  ibus_candidate_window_handler_.SetJapaneseLabels(japanese_labels_);
  mozc_candidate_window_handler_.SetJapaneseLabels(japanese_labels_);
  property_handler_ = std::make_unique<PropertyHandler>(
      std::move(translator), ibus_config_.IsActiveOnLaunch(), client_.get());

  // TODO(yusukes): write a unit test to check if the capability is set
  // as expected.
}

// IBus can move an enabled engine to a different input context. FocusIn is
// sent BEFORE capabilities and content type, and unchanged properties need
// not be sent at all. A constant Ping on that same connection gives the
// daemon a chance to finish the handoff. It carries no input or client ID.
// Its reply is neither a surrounding-text notification nor a permission.
//
// Everything here runs on the engine main context. Only the current focus
// owns a request. Neither the GObject nor its C++ owner is kept alive by D-Bus.
struct MozcEngine::FocusRequest {
  FocusRequest(MozcEngine* owner, IBusEngine* engine) : owner(owner) {
    g_weak_ref_init(&target, engine);
  }
  ~FocusRequest() {
    g_cancellable_cancel(cancel);
    g_object_unref(cancel);
    g_weak_ref_clear(&target);
  }

  static void Done(GObject* source, GAsyncResult* result, gpointer data) {
    std::unique_ptr<std::weak_ptr<FocusRequest>> token(
        static_cast<std::weak_ptr<FocusRequest>*>(data));
    GVariant* reply = g_dbus_connection_call_finish(
        G_DBUS_CONNECTION(source), result, nullptr);
    const bool success = reply != nullptr;
    if (reply) g_variant_unref(reply);
    const auto current = token->lock();
    if (!current) return;
    MozcEngine* owner = current->owner;
    owner->focus_request_.reset();
    if (!success || !owner->subscription_due_) return;
    auto* target = g_weak_ref_get(&current->target);
    if (!target) return;
    IbusEngineWrapper engine(IBUS_ENGINE(target));
    if (owner->IsActive(&engine)) {
      owner->RequestSurroundingText(&engine);
      if (current->announce_mode) owner->ShowMode(&engine);
    }
    g_object_unref(target);
  }

  // Belongs to the handoff, not the server session. Enable may reset
  // that session before the focus reply arrives.
  bool announce_mode = false;
  MozcEngine* const owner;
  GWeakRef target;
  GCancellable* const cancel = g_cancellable_new();
};

MozcEngine::~MozcEngine() {
  focus_request_.reset();
  SyncData(true);
}

bool MozcEngine::IsActive(IbusEngineWrapper* engine) {
  return delayed_commands_.IsActive(G_OBJECT(engine->GetEngine()));
}

void MozcEngine::Activate(IbusEngineWrapper* engine, FocusKind kind) {
  if (IsActive(engine)) {
    return;
  }
  // IBus can transfer an enabled engine between input contexts without a
  // second Enable. FocusIn itself may precede the new client's content type.
  focus_request_.reset();
  focus_kind_ = kind;
  subscription_due_ = true;
  has_selection_ = false;
  restricted_composition_ = false;
  preedit_handler_->BeginFocus();
  delayed_commands_.Activate(G_OBJECT(engine->GetEngine()));
  engine->GetContentType(&purpose_, &hints_);
  property_handler_->UpdateContentType(engine, purpose_);
  property_handler_->BeginFocus(CanUseSurroundingText());
  // Includes the implicit engine switch path, where IBus did not deliver a
  // matching FocusOut or Disable for the previous input client.
  ResetSession(engine);
}

bool MozcEngine::HasInputFocus() const {
  return focus_kind_ == FocusKind::kInput ||
         focus_kind_ == FocusKind::kSelectionOnly;
}

bool MozcEngine::IsPrivateField() const {
  return focus_kind_ == FocusKind::kSelectionOnly || (hints_ & kPrivate);
}

bool MozcEngine::IsPrivate() const {
  return restricted_composition_ || IsPrivateField();
}

bool MozcEngine::CanObserveSelection() const {
  return focus_kind_ != FocusKind::kBackground &&
         purpose_ == IBUS_INPUT_PURPOSE_FREE_FORM &&
         !restricted_composition_ && !(hints_ & kPrivate);
}

bool MozcEngine::CanUseSurroundingText() const {
  return CanObserveSelection() && focus_kind_ != FocusKind::kSelectionOnly;
}

void MozcEngine::ScheduleSurroundingRequest(IbusEngineWrapper* engine) {
  if (!HasInputFocus() || !subscription_due_ ||
      focus_request_) {
    return;
  }
  auto* object = engine->GetEngine();
  if (auto* bus = ibus_service_get_connection(IBUS_SERVICE(object))) {
    focus_request_ = std::make_shared<FocusRequest>(this, object);
    g_dbus_connection_call(
        bus, IBUS_SERVICE_IBUS, IBUS_PATH_IBUS, IBUS_INTERFACE_IBUS, "Ping",
        g_variant_new("(v)", g_variant_new_boolean(FALSE)),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 1000,
        focus_request_->cancel, &FocusRequest::Done,
        new std::weak_ptr<FocusRequest>(focus_request_));
  }
}

void MozcEngine::RequestSurroundingText(IbusEngineWrapper* engine) {
  // If capabilities arrive late, retry after the handoff or on the next
  // eligible key, whichever comes first. A request supplies no text.
  subscription_due_ =
      !CanObserveSelection() ||
      !engine->CheckCapabilities(IBUS_CAP_SURROUNDING_TEXT);
  if (!subscription_due_) {
    engine->EnableSurroundingText();
  }
}

bool MozcEngine::VerticalWriting() const {
  return (hints_ & kVertical) || property_handler_->ForceVertical();
}

void MozcEngine::RefreshWritingDirection(IbusEngineWrapper* engine) {
  if (last_used_renderer_ &&
      GetCandidateWindowHandler(engine) == &mozc_candidate_window_handler_) {
    mozc_candidate_window_handler_.SetVerticalWriting(VerticalWriting());
    mozc_candidate_window_handler_.UpdateCursorRect(engine);
  }
}

commands::Context MozcEngine::MakeCommandContext() const {
  commands::Context context;
  context.set_revision(revision_);
  // The server protects the retained reading independently. Report the
  // field policy so it can release the restriction for the next one.
  context.set_is_private_input(profile_private_ || IsPrivateField());
  context.set_vertical_writing(VerticalWriting());
  if (property_handler_->ManualConversion()) {
    context.set_linux_manual_conversion(true);
  }
  if (purpose_ == IBUS_INPUT_PURPOSE_PHONE) {
    context.set_input_field_type(commands::Context::TEL);
  } else if (purpose_ == IBUS_INPUT_PURPOSE_DIGITS ||
             purpose_ == IBUS_INPUT_PURPOSE_NUMBER) {
    context.set_input_field_type(commands::Context::NUMBER);
  }
  return context;
}

MozcEngine::ReplyScope MozcEngine::KeyReplyScope() const {
  ReplyScope scope{generation_, surrounding_generation_};
  if (panel_reconversion_ && HasInputFocus() &&
      purpose_ == IBUS_INPUT_PURPOSE_FREE_FORM && !restricted_composition_ &&
      !panel_preedit_ && !preedit_handler_->visible() &&
      !reconversion_notice_.visible()) {
    scope.confirmation = confirmation_scope_;
  }
  return scope;
}

bool MozcEngine::CanApplyReply(IbusEngineWrapper* engine, ReplyScope scope,
                               EditTarget target,
                               const commands::Output& output) {
  if (!IsActive(engine)) return false;
  // CommitText and even the first inline preedit can replace a range.
  const bool retargeted =
      target.selection != target_.selection &&
      (!output.result().value().empty() || output.preedit().segment_size() ||
       output.has_deletion_range());
  const bool changed = scope.notification != surrounding_generation_ ||
                       target.revision != target_.revision;
  if (scope.generation != generation_ || retargeted ||
      (changed && unix_frontend::IsReconversionRequest(output))) {
    // Retire an unseen composition only if it still belongs to this request.
    if (scope.generation == generation_) InvalidateSession(engine);
    // The server just identified the binding. Never issue the callback on
    // a new range or use a late result as fallback Space. The fixed notice
    // needs neither the old selection nor access to the current document.
    if (scope.confirmation == confirmation_scope_ && IsActive(engine) &&
        output.consumed() && !output.callback().delay_millisec() &&
        !output.has_deletion_range() && IsExplicitPanelRequest(output)) {
      RefusePanelReconversion(engine);
    }
    return false;
  }
  if (changed) undo_.RejectStaleRequest(output);
  return true;
}

void MozcEngine::RetireCandidatePage(IbusEngineWrapper* engine) {
  // A page, its actions and the renderer ticket describe the same document
  // position. Retire them together. Keep the composition and key state intact.
  if (!unique_candidate_ids_.empty() ||
      mozc_candidate_window_handler_.HasIndicator() ||
      mozc_candidate_window_handler_.HasReading()) {
    UpdateCandidates(engine, commands::Output());
  } else {
    property_handler_->SetCandidateActions(engine, {});
  }
}

void MozcEngine::SendAndApply(IbusEngineWrapper* engine,
                              const commands::SessionCommand& command,
                              EditTarget target,
                              std::optional<uint64_t> candidate_target) {
  ScopedUpdate update(updating_);
  // A stale live-conversion or correction timer can redisplay the server's
  // current reading. Sending it and rejecting that reply as a retargeted
  // edit would reset a newer composition. Check the selection epoch before
  // IPC for every continuation, including macros. CanApplyReply separately
  // handles changes that occur while the request is in flight.
  if (target.selection != target_.selection) return;
  if (candidate_target && *candidate_target != page_generation_) return;
  if (!IsActive(engine) || property_handler_->IsDisabled() || reset_pending_) {
    return;
  }
  ReplyScope scope{generation_, surrounding_generation_};
  auto context = MakeCommandContext();
  if (command.type() == commands::SessionCommand::RESUME_COMMAND_SEQUENCE) {
    // A continuation can resolve the same dual-purpose binding as a key.
    scope = KeyReplyScope();
    if (SuppressSpaceFallback()) {
      context.set_suppress_selection_space_fallback(true);
    }
  }
  commands::Output output;
  if (!client_->SendCommandWithContext(command, context, &output)) {
    if (IsActive(engine) && scope.generation == generation_) {
      InvalidateSession(engine);
    }
    LOG(ERROR) << "IBus session command failed";
    return;
  }
  if (CanApplyReply(engine, scope, target, output)) {
    // A candidate operation can synchronously re-enter the client. Once the
    // target has changed the server may already have consumed the selection.
    // Discard the whole reply (including callbacks), even on a round trip
    // back to the same position. A repeated identical snapshot is harmless.
    if (candidate_target && *candidate_target != page_generation_) {
      InvalidateSession(engine);
      return;
    }
    if (command.type() == commands::SessionCommand::SUBMIT_CANDIDATE) {
      if (!CanSubmitSuggestion(engine) ||
          command.candidate_page_generation() != suggestion_page_ ||
          !unix_frontend::IsSuggestionCommit(output)) {
        // A rejected page has no edit to apply. Never translate the rejection
        // into an empty preedit, follow a callback or retry against another row.
        if (output.has_result() || output.has_deletion_range() ||
            output.has_callback() || output.has_launch_tool_mode()) {
          InvalidateSession(engine);
        } else {
          RetireCandidatePage(engine);
        }
        return;
      }
      // A confirmed row ends the composition. Retire its callbacks before
      // CommitText can re-enter the engine and start another composition.
      delayed_commands_.Cancel();
    }
    UpdateAll(engine, output, unix_frontend::EditOrigin::kOrdinary, target);
  }
}

void MozcEngine::SendCandidateCommand(
    IbusEngineWrapper* engine, commands::SessionCommand::CommandType type,
    std::optional<int32_t> id) {
  if (unique_candidate_ids_.empty()) return;
  commands::SessionCommand command;
  command.set_type(type);
  if (id.has_value()) {
    command.set_id(*id);
  }
  SendAndApply(engine, command, target_, page_generation_);
}

bool MozcEngine::CanSubmitSuggestion(IbusEngineWrapper* engine) {
  return suggestion_page_ && last_used_renderer_ && IsActive(engine) &&
         focus_kind_ == FocusKind::kInput && !focus_request_ &&
         !profile_private_ && CanUseSurroundingText() && !has_selection_ &&
         surrounding_.has_value() && !panel_preedit_ &&
         engine->CheckCapabilities(IBUS_CAP_SURROUNDING_TEXT) &&
         engine->CheckCapabilities(IBUS_CAP_PREEDIT_TEXT);
}

void MozcEngine::RendererCandidateClicked(IbusEngineWrapper* engine,
                                          uint index) {
  // ClickReceiver consumed a single-use ticket for the page on which the
  // renderer observed both press and release. The renderer sends no command.
  if (!last_used_renderer_ || index >= unique_candidate_ids_.size() ||
      !unique_candidate_ids_[index]) {
    return;
  }
  if (!CanSubmitSuggestion(engine)) {
    // No proof of a safe insertion point. Preserve ordinary selection.
    CandidateClicked(engine, index, 1, 0);
    return;
  }
  commands::SessionCommand command;
  command.set_type(commands::SessionCommand::SUBMIT_CANDIDATE);
  command.set_candidate_page_generation(suggestion_page_);
  command.set_id(*unique_candidate_ids_[index]);
  SendAndApply(engine, command, target_, page_generation_);
}

void MozcEngine::CandidateClicked(IbusEngineWrapper* engine, uint index,
                                  uint button, uint state) {
  if (button != 1) return;
  if (index < unique_candidate_ids_.size() && unique_candidate_ids_[index]) {
    SendCandidateCommand(engine, commands::SessionCommand::SELECT_CANDIDATE,
                         unique_candidate_ids_[index]);
  }
}

void MozcEngine::CursorDown(IbusEngineWrapper* engine) {
  if (next_id_) {
    SendCandidateCommand(engine, commands::SessionCommand::HIGHLIGHT_CANDIDATE,
                         next_id_);
  }
}

void MozcEngine::CursorUp(IbusEngineWrapper* engine) {
  if (previous_id_) {
    SendCandidateCommand(engine, commands::SessionCommand::HIGHLIGHT_CANDIDATE,
                         previous_id_);
  }
}

void MozcEngine::Disable(IbusEngineWrapper* engine) {
  if (!IsActive(engine)) {
    return;
  }
  focus_request_.reset();
  delayed_commands_.Deactivate(G_OBJECT(engine->GetEngine()));
  ResetSession(engine);
}

namespace {
commands::CompositionMode ConvertCompositionMode(
    ibus::Engine::CompositionMode mode) {
  switch (mode) {
    case ibus::Engine::DIRECT:
      return commands::DIRECT;
    case ibus::Engine::HIRAGANA:
      return commands::HIRAGANA;
    case ibus::Engine::FULL_KATAKANA:
      return commands::FULL_KATAKANA;
    case ibus::Engine::HALF_ASCII:
      return commands::HALF_ASCII;
    case ibus::Engine::FULL_ASCII:
      return commands::FULL_ASCII;
    case ibus::Engine::HALF_KATAKANA:
      return commands::HALF_KATAKANA;
    default:
      return commands::NUM_OF_COMPOSITIONS;
  }
}
}  // namespace

void MozcEngine::Enable(IbusEngineWrapper* engine) {
  client_->EnsureConnection();
  if (IsActive(engine)) {
    // A hot-key re-enable may not have been preceded by Disable.
    if (!ResetSession(engine)) return;
  } else {
    Activate(engine);
  }
  RefreshConfig(engine);
  // Before an identified focus arrives even an enabled engine may be
  // parked. Anonymous clients can still subscribe on their first key.
  if (HasInputFocus() && !focus_request_ && subscription_due_) {
    RequestSurroundingText(engine);
  }
  if (reset_pending_) {
    return;
  }

  commands::CompositionMode mode = ConvertCompositionMode(
      ibus_config_.GetCompositionMode(engine->GetName()));

  if (mode == commands::NUM_OF_COMPOSITIONS) {
    // Do nothing.
  } else {
    commands::SessionCommand command;
    if (mode == commands::DIRECT) {
      command.set_type(commands::SessionCommand::TURN_OFF_IME);
    } else {
      command.set_type(commands::SessionCommand::TURN_ON_IME);
      command.set_composition_mode(mode);
    }
    commands::Output output;
    if (!SendControlCommand(command, &output)) {
      LOG(ERROR) << "SendCommand failed";
    }
    property_handler_->Update(engine, output);
  }
}

void MozcEngine::FocusIn(IbusEngineWrapper* engine, FocusKind kind) {
  // IBus suppresses repeat FocusInId for the same focused object path.
  // A new input focus may use the same engine and role without a FocusOut.
  // Retire the old page, preedit and context without retaining a client ID.
  if (IsActive(engine) && (focus_kind_ != kind || HasInputFocus())) {
    delayed_commands_.Deactivate(G_OBJECT(engine->GetEngine()));
  }
  Activate(engine, kind);
  ScheduleSurroundingRequest(engine);
  property_handler_->Register(engine);
  RefreshConfig(engine);
  // Wait for handoff. Do not rely on the content type inherited at FocusIn.
  if (focus_request_) {
    focus_request_->announce_mode =
        mode_indicator_.on_focus() && kind == FocusKind::kInput;
  }
}

void MozcEngine::ShowMode(IbusEngineWrapper* engine) {
  if (!mode_indicator_.enabled() || focus_kind_ != FocusKind::kInput ||
      !IsActive(engine) || !CanUseSurroundingText() || reset_pending_ ||
      property_handler_->IsDisabled() || has_selection_ || panel_preedit_ ||
      preedit_handler_->visible() || !unique_candidate_ids_.empty() ||
      reconversion_notice_.visible()) return;
  using unix_frontend::ModeIndicator;
  property_handler_->ShowMode(
      engine, ModeIndicator::Label(property_handler_->VisibleMode(), japanese_labels_),
      ModeIndicator::kDurationMs);
}

void MozcEngine::FocusOut(IbusEngineWrapper* engine) {
  if (!IsActive(engine)) {
    return;
  }
  focus_request_.reset();
  delayed_commands_.Deactivate(G_OBJECT(engine->GetEngine()));
  // IBus has already handled IBUS_ENGINE_PREEDIT_COMMIT. Never re-commit it.
  if (!ResetSession(engine)) return;
  property_handler_->ResetContentType(engine);
  SyncData(false);
}

void MozcEngine::PageDown(IbusEngineWrapper* engine) {
  SendCandidateCommand(engine, commands::SessionCommand::CONVERT_NEXT_PAGE);
}

void MozcEngine::PageUp(IbusEngineWrapper* engine) {
  SendCandidateCommand(engine, commands::SessionCommand::CONVERT_PREV_PAGE);
}

bool MozcEngine::ProcessKeyEvent(IbusEngineWrapper* engine, uint keyval,
                                 uint keycode, uint modifiers) {
  Activate(engine);
  if (focus_kind_ == FocusKind::kBackground || property_handler_->IsDisabled()) {
    return false;
  }
  if (focus_request_) focus_request_->announce_mode = false;
  // Recovery can transfer focus, even to a password field. Never forward
  // the old key to a newly active session or dispatch its candidate actions.
  const bool interrupted =
      reset_pending_ && !ResetSession(engine, ResetKind::kInterruption);
  const bool unavailable = interrupted || reset_pending_;
  if (unavailable && (!IsActive(engine) || property_handler_->IsDisabled() ||
                      focus_kind_ == FocusKind::kBackground ||
                      (!SuppressSpaceFallback() &&
                       !reconversion_notice_.visible()))) {
    return false;
  }

  // IBus owns keyboard actions for both displays. Qt's separate page
  // ticket authenticates mouse gestures only, never a keyboard choice.
  if (!(modifiers & IBUS_RELEASE_MASK) && !unavailable &&
      !unique_candidate_ids_.empty() && !profile_private_ &&
      CanUseSurroundingText() && property_handler_->IsActivated()) {
    const uint mods = modifiers & ~(IBUS_MOD2_MASK | IBUS_LOCK_MASK);
    const auto sym = unix_frontend::CandidatePanelKey(
        menu_key_, keyval, mods == 0, mods == IBUS_SHIFT_MASK);
    const auto generation = generation_;
    if (auto action = sym ? property_handler_->CandidateKey(engine, *sym)
                          : std::nullopt) {
      key_event_handler_->Clear();
      if (!action->empty()) {
        PropertyActivate(engine, action->c_str(), PROP_STATE_UNCHECKED);
      }
      return true;
    }
    if (generation != generation_ || !IsActive(engine)) return false;
  }

  if (key_event_handler_->HandleRomajiKey(
          keyval, modifiers, !unavailable && property_handler_->IsActivated() &&
              !preedit_handler_->visible() && !panel_preedit_ &&
              unique_candidate_ids_.empty() && !reconversion_notice_.visible(),
          keycode)) {
    return true;
  }
  commands::KeyEvent key;
  if (!key_event_handler_->GetKeyEvent(keyval, keycode, modifiers,
                                       key_event_handler_->method(),
                                       japanese_layout_, &key,
                                       kana_by_position_,
                                       property_handler_->IsActivated() ? yen_ : config::Config::YEN_SIGN)) {
    // Doesn't send a key event to mozc_server.
    return false;
  }

  // Closing a refusal requires no server or document access, including
  // when the recovery RPC itself has failed.
  if (reconversion_notice_.visible()) {
    using Action = unix_frontend::ReconversionNotice::Action;
    const auto action = reconversion_notice_.Key(key);
    if (action == Action::kKeep) return true;
    const auto generation = generation_;
    reconversion_notice_.Clear();
    property_handler_->UpdateAuxiliaryText(engine, {});
    if (action == Action::kDismiss) return true;
    if (!IsActive(engine) || generation != generation_) return false;
  }
  if (unavailable) {
    // Recovery failed or was superseded. Apply the same selection
    // protection as for a lost key reply.
    key_event_handler_->Clear();
    key.set_activated(property_handler_->IsActivated());
    key.set_mode(property_handler_->GetOriginalCompositionMode());
    return unix_frontend::ProtectSelectionOnKeyFailure(
        key, SuppressSpaceFallback());
  }
  if (!property_handler_->IsActivated() && !client_->IsDirectModeCommand(key)) {
    return false;
  }

  key.set_activated(property_handler_->IsActivated());
  key.set_mode(property_handler_->GetOriginalCompositionMode());

  ScopedUpdate update(updating_);
  commands::Context context = MakeCommandContext();
  context.set_mitsume_context_policy(commands::Context::MITSUME_BLOCKED);
  if (property_handler_->IsActivated() && CanObserveSelection() &&
      engine->CheckCapabilities(IBUS_CAP_SURROUNDING_TEXT)) {
    // Keep the veto across a reset when only the selection fact survived.
    // Recovery of text or permission to edit still needs a new notification.
    if (surrounding_) {
      context.set_local_lexicon_normal_input(!has_selection_);
      // Grant only on an observed ordinary document. Feedback consent
      // is independent of the dictionary and is checked by the session.
      context.set_linux_session_feedback_eligible(!has_selection_);
      unix_frontend::FillKeyContext(*surrounding_, &context);
    } else if (subscription_due_) {
      // If the first key races the reply or Ping fails, subscribe here.
      // Never block input or read IBusEngine's previous client's cached text.
      focus_request_.reset();
      RequestSurroundingText(engine);
    }
  }
  const auto scope = KeyReplyScope();
  const auto target = target_;
  // The veto is independent of read access. Only the server knows which
  // physical keys have the dual-purpose binding in the current keymap.
  const bool protect_space = SuppressSpaceFallback();
  if (key.activated() && protect_space) {
    context.set_suppress_selection_space_fallback(true);
  }
  const bool confirmation =
      panel_preedit_ == unix_frontend::EditOrigin::kReconversion &&
      IsConfirmationKey(key);
  commands::Output output;
  const bool sent = client_->SendKeyWithContext(key, context, &output);
  if (!sent || (confirmation && !output.consumed())) {
    // A live transport does not guarantee a live conversion. A server
    // without that composition can pass Enter through to the application.
    // A nested reset may own a newer session. Never reset it on this reply.
    const bool active = IsActive(engine);
    const bool protect = unix_frontend::ProtectSelectionOnKeyFailure(
        key, protect_space || (active && SuppressSpaceFallback()));
    if (active && scope.generation == generation_) InvalidateSession(engine);
    if (!sent) LOG(ERROR) << "SendKey failed";
    return protect || (confirmation && IsActive(engine) &&
                       reconversion_notice_.visible());
  }
  if (CanApplyReply(engine, scope, target, output)) {
    UpdateAll(engine, output, unix_frontend::EditOrigin::kOrdinary, target);
  }
  return output.consumed();
}

void MozcEngine::PropertyActivate(IbusEngineWrapper* engine,
                                  const char* property_name,
                                  uint property_state) {
  if (!IsActive(engine) || focus_kind_ == FocusKind::kBackground ||
      reset_pending_ || !property_name) {
    return;
  }
  const bool vertical = VerticalWriting();
  ScopedUpdate update(updating_);
  if (CanUseSurroundingText() &&
      property_handler_->SetFocusOption(engine, property_name, property_state)) {
    if (vertical != VerticalWriting()) RefreshWritingDirection(engine);
    return;
  }
  if (!profile_private_ && CanUseSurroundingText() &&
      !property_handler_->IsDisabled()) {
    if (property_handler_->ProcessDetailAction(engine, property_name)) return;
    const auto page = page_generation_;
    if (auto action =
            property_handler_->TakeCandidateAction(engine, property_name)) {
      delayed_commands_.Cancel();
      SendAndApply(engine, *action, target_, page);
      return;
    }
  }
  const ReplyScope scope{generation_, surrounding_generation_};
  const auto target = target_;
  commands::Output output;
  auto context = MakeCommandContext();
  // This path can open tools locally, without consulting the server.
  context.set_is_private_input(profile_private_ || IsPrivate());
  if (property_handler_->ProcessPropertyActivate(
          property_name, property_state, context, &output) &&
      CanApplyReply(engine, scope, target, output)) {
    delayed_commands_.Cancel();
    UpdateAll(engine, output, unix_frontend::EditOrigin::kOrdinary, target);
  }
}

void MozcEngine::PropertyHide(IbusEngineWrapper* engine,
                              const char* property_name) {
  // We can ignore the signal.
}

void MozcEngine::PropertyShow(IbusEngineWrapper* engine,
                              const char* property_name) {
  // We can ignore the signal.
}

void MozcEngine::Reset(IbusEngineWrapper* engine) {
  if (IsActive(engine)) {
    ResetSession(engine);
  }
}

void MozcEngine::SetCapabilities(IbusEngineWrapper* engine, uint capabilities) {
  if (!IsActive(engine)) return;
  if (capabilities & IBUS_CAP_SURROUNDING_TEXT) {
    ScheduleSurroundingRequest(engine);
  } else {
    focus_request_.reset();
    subscription_due_ = true;
    ++surrounding_generation_;
    target_.Advance(has_selection_);
    if (panel_preedit_ || reconversion_notice_.visible()) InvalidateSession(engine);
    RetireCandidatePage(engine);
    // Capability loss cannot confirm that the selection collapsed.
    // Keep the veto until a fresh caret report or a focus handoff.
    undo_ = {};
    surrounding_.reset();
  }
}

void MozcEngine::SetCursorLocation(IbusEngineWrapper* engine, int x, int y,
                                   int w, int h) {
  if (IsActive(engine) && last_used_renderer_ &&
      GetCandidateWindowHandler(engine) == &mozc_candidate_window_handler_) {
    mozc_candidate_window_handler_.UpdateCursorRect(engine);
  }
}

void MozcEngine::SetSurroundingText(IbusEngineWrapper* engine, IBusText* text,
                                    uint cursor, uint anchor) {
  if (!IsActive(engine) || !CanObserveSelection() ||
      !engine->CheckCapabilities(IBUS_CAP_SURROUNDING_TEXT)) {
    return;
  }
  const bool announce_mode = focus_request_ && focus_request_->announce_mode;
  focus_request_.reset();
  subscription_due_ = false;
  // Observe the actual notification, not IBusEngine's initial empty value
  // or its previous field's cache. Never retain the borrowed IBusText.
  ++surrounding_generation_;
  if (profile_private_ || focus_kind_ == FocusKind::kSelectionOnly) {
    // Cursor and anchor may veto Space. Do not dereference, retain or
    // forward the text, infer a deletion, or issue a reverse conversion.
    // Without a comparable snapshot every report retires the old target.
    target_.Advance(has_selection_ || cursor != anchor);
    has_selection_ = cursor != anchor || (!text && has_selection_);
    if (panel_preedit_) InvalidateSession(engine);
    RetireCandidatePage(engine);
    ObserveConfirmationCaret(engine, text != nullptr);
    return;
  }
  const char* value = text == nullptr ? nullptr : ibus_text_get_text(text);
  auto next = value ? unix_frontend::EditableSurroundingText(value, cursor, anchor)
                    : std::nullopt;
  // Retain page authority only for a proven echo. A reset can clear our
  // snapshot while the bus still suppresses duplicates. In that case even
  // the first unselected report may describe a different document.
  // Use the same bounded comparison as Fcitx. A discarded prefix or
  // suffix can change without changing the reported length or endpoints.
  const bool same_target = surrounding_ && next && *surrounding_ == *next;
  if (!same_target) {
    // An out-of-line reading belongs to the original selection. Never let
    // a delayed result replace a different selection or a moved caret.
    if (panel_preedit_) InvalidateSession(engine);
    // A delayed Undo needs its first post-commit cursor. It can establish
    // that cursor without conferring any authority on a prior candidate page.
    if (surrounding_ || !next || has_selection_ || cursor != anchor) {
      target_.Advance(has_selection_ || cursor != anchor);
    }
    RetireCandidatePage(engine);
  }
  undo_.Observe(next);
  // An invalid update can veto an edit, never confirm a collapsed selection.
  has_selection_ = cursor != anchor || (!next && has_selection_);
  surrounding_ = std::move(next);
  if (announce_mode && surrounding_) ShowMode(engine);
  ObserveConfirmationCaret(engine, surrounding_.has_value());
}

void MozcEngine::ObserveConfirmationCaret(IbusEngineWrapper* engine,
                                          bool valid) {
  if (valid && !has_selection_) ++confirmation_scope_;
  if (reconversion_notice_.ObserveCaret(valid, has_selection_)) {
    property_handler_->UpdateAuxiliaryText(engine, {});
  }
}

bool MozcEngine::RestrictComposition(IbusEngineWrapper* engine) {
  // Invalidate outstanding edits and the old display page without clearing
  // the application's preedit. The server alone owns the raw keystrokes.
  ScopedUpdate update(updating_);
  restricted_composition_ = true;
  RevokeEditAuthority();
  const auto generation = generation_;
  focus_request_.reset();
  subscription_due_ = true;
  ++surrounding_generation_;
  target_.Advance(has_selection_);
  property_handler_->BeginFocus(false);
  UpdateCandidates(engine, commands::Output());
  if (generation != generation_ || !IsActive(engine)) return true;

  commands::SessionCommand command;
  command.set_type(commands::SessionCommand::RESTRICT_COMPOSITION);
  commands::Context context;
  context.set_revision(revision_);
  context.set_input_field_type(commands::Context::NORMAL);
  context.set_is_private_input(profile_private_ || IsPrivateField());
  commands::Output reply;
  const bool sent = client_->SendCommandWithContext(command, context, &reply);
  // A nested reset or focus handoff owns the new state, including failure.
  if (generation != generation_ || !IsActive(engine)) return true;
  if (!sent || !unix_frontend::IsReadingOnly(reply)) return false;
  reset_pending_ = false;
  preedit_handler_->Update(engine, reply);
  if (generation == generation_ && IsActive(engine)) {
    property_handler_->Register(engine);
  }
  return true;
}

void MozcEngine::FinishRestriction(IbusEngineWrapper* engine) {
  if (!restricted_composition_) return;
  restricted_composition_ = false;
  if (IsActive(engine) && CanUseSurroundingText()) {
    property_handler_->BeginFocus(true);
    property_handler_->Register(engine);
    // Wait for a new notification. No previous snapshot survives this call.
    subscription_due_ = true;
  }
}

void MozcEngine::SetContentType(IbusEngineWrapper* engine, uint purpose,
                                uint hints) {
  if (!IsActive(engine)) {
    return;
  }
  const bool vertical = VerticalWriting();
  const bool changed = purpose_ != purpose || ((hints_ ^ hints) & kPrivate);
  // A selection observed before PRIVATE still vetoes fallback Space, but
  // cannot describe a reading started later under the restriction.
  const bool selected_reading = has_selection_ && !IsPrivate();
  const bool same_reading =
      focus_kind_ == FocusKind::kInput &&
      purpose == IBUS_INPUT_PURPOSE_FREE_FORM && purpose_ == purpose &&
      ((hints_ ^ hints) & ~kAdvisoryHints) == kPrivate && !selected_reading &&
      !reset_pending_ && !updating_ && property_handler_->IsActivated() &&
      preedit_handler_->visible();
  purpose_ = purpose;
  hints_ = hints;
  property_handler_->UpdateContentType(engine, purpose_);
  if (changed) {
    if (same_reading && RestrictComposition(engine)) return;
    restricted_composition_ = false;
    property_handler_->BeginFocus(CanUseSurroundingText());
    if (!ResetSession(engine, ResetKind::kInterruption)) return;
    property_handler_->Register(engine);
    subscription_due_ = true;
    if (HasInputFocus() && !focus_request_) {
      RequestSurroundingText(engine);
    }
  } else if (vertical != VerticalWriting()) {
    RefreshWritingDirection(engine);
  }
}

bool MozcEngine::UpdateAll(IbusEngineWrapper* engine,
                           const commands::Output& output,
                           unix_frontend::EditOrigin origin,
                           std::optional<EditTarget> sequence_target) {
  ScopedUpdate update(updating_);
  const auto generation = ++generation_;
  ++confirmation_scope_;
  if (focus_request_) focus_request_->announce_mode = false;
  // A selected-text callback may carry a fallback Space result. Resolve
  // selection first, before that result could overwrite application text.
  if (TryReconversion(engine, output)) {
    return true;
  }
  if (output.has_deletion_range() &&
      (origin != unix_frontend::EditOrigin::kUndo ||
       !UpdateDeletionRange(engine, output))) {
    // The server has restored its composition, but the application still
    // contains the committed text. Do not insert a duplicate on top of it.
    ResetSession(engine);
    return false;
  }
  UpdateResult(engine, output);
  if (generation != generation_) return false;
  // Starting inline preedit can remove the selection from the document
  // before any commit. The panel owns this reading only. Never migrate an
  // existing inline edit, send an empty start or reconstruct selected text.
  // After Reset, the selection veto may outlive the readable snapshot. It
  // can still suppress inline delivery, never grant a surrounding edit.
  const auto& segments = output.preedit().segment();
  const bool use_panel =
      ((origin == unix_frontend::EditOrigin::kOrdinary &&
        (panel_preedit_ || config::PreferPanel(preedit_mode_, has_selection_))) ||
       (origin == unix_frontend::EditOrigin::kReconversion &&
        panel_reconversion_ && has_selection_ && surrounding_)) &&
      CanUseSurroundingText() &&
      !output.has_result() &&
      !preedit_handler_->visible() &&
      std::any_of(segments.begin(), segments.end(),
                  [](const auto& segment) { return !segment.value().empty(); });
  if (use_panel) {
    if (!panel_preedit_) panel_preedit_ = origin;
  } else {
    panel_preedit_.reset();
    preedit_handler_->Update(engine, output);
  }
  if (generation != generation_) return false;
  UpdateCandidates(engine, output);

  const auto previous_mode = property_handler_->VisibleMode();
  property_handler_->Update(engine, output);
  if (generation == generation_ && previous_mode != property_handler_->VisibleMode() &&
      !output.has_callback() && !output.has_candidate_window()) {
    ShowMode(engine);
  }

  if (!IsPrivate()) {
    LaunchTool(output);
  }
  if (generation != generation_) return false;
  ExecuteCallback(engine, output, sequence_target.value_or(target_));
  // A rejected key or a pending callback does not end a reading.
  if (generation == generation_ && output.consumed() &&
      !output.has_preedit() && !output.has_callback()) {
    FinishRestriction(engine);
  }
  return true;
}

void MozcEngine::UpdateCandidates(IbusEngineWrapper* engine,
                                  const commands::Output& received) {
  // A malformed page cannot be clicked or navigated. Retire the whole page
  // (including any previous renderer state), without clearing the preedit.
  const auto& rows = received.candidate_window();
  const commands::Output& output =
      rows.candidate_size() == 0 || unix_frontend::HasCoherentRows(rows)
          ? received
          : commands::Output::default_instance();
  ++page_generation_;
  auto* handler = GetCandidateWindowHandler(engine);
  const bool renderer = handler == &mozc_candidate_window_handler_;
  if (renderer != last_used_renderer_) {
    // Clear the old owner, including any cached output for later cursor moves.
    if (last_used_renderer_) {
      mozc_candidate_window_handler_.Update(engine, commands::Output());
    } else if (!unique_candidate_ids_.empty()) {
      ibus_candidate_window_handler_.Hide(engine);
    }
    last_used_renderer_ = renderer;
  }
  if (renderer) {
    mozc_candidate_window_handler_.SetVerticalWriting(VerticalWriting());
  }
  const bool allow_details = !profile_private_ && CanUseSurroundingText() &&
                             !property_handler_->IsDisabled();
  bool graphical_status = false;
  if (renderer) {
    mozc_candidate_window_handler_.SetUsageVisible(allow_details &&
                                                   preview_.usage);
    // When composition belongs to the panel, keep the status beside it.
    graphical_status = mozc_candidate_window_handler_.UpdateWithIndicator(
        engine, output, allow_details && !panel_preedit_ && indicator_.enabled(),
        allow_details && !panel_preedit_ && !has_selection_ &&
            focus_kind_ == FocusKind::kInput && show_reading_ && ruby_window_);
  } else {
    handler->Update(engine, output);
  }
  UpdateCandidateIDMapping(output);
  const auto& window = output.candidate_window();
  suggestion_page_ = renderer && allow_details
                         ? unix_frontend::PassiveSuggestionPage(window)
                         : 0;
  std::vector<commands::SessionCommand> actions;
  if (allow_details && window.has_focused_index() &&
      window.focused_index() < window.size()) {
    for (const auto& item : window.candidate()) {
      if (item.index() != window.focused_index()) continue;
      actions = unix_frontend::CandidateActions(window, item);
      break;
    }
  }
  // Without IBUS_CAP_AUXILIARY_TEXT the bus forwards this to its own panel.
  // Do not hide the reading just because the application has no inline UI.
  std::string auxiliary;
  if (panel_preedit_ && CanUseSurroundingText()) {
    for (const auto& segment : received.preedit().segment()) {
      auxiliary += segment.value();
    }
  }
  std::vector<std::string> focused;
  if (allow_details) focused = unix_frontend::FocusedReadingPages(output);
  if (!IsPrivate() && !property_handler_->IsDisabled()) {
    std::string reading;
    // The renderer acknowledges submission, not placement. Keep the
    // auxiliary reading available even if the extra window cannot fit.
    if (show_reading_) reading = unix_frontend::LiveReading(output);
    if (reading.empty() && preview_.reading && !focused.empty()) {
      reading = focused.front();
      if (focused.size() > 1) reading += "…";
    }
    // IBus has one auxiliary line. When the panel also owns composition,
    // keep the surface first and show a distinct reading beside it. This
    // never creates a client preedit or changes the commit payload.
    if (!reading.empty() && reading != auxiliary) {
      if (!auxiliary.empty()) auxiliary += "  ";
      auxiliary += reading;
    }
  }
  // Both displays offer the same focused, validated usage pages on demand.
  // Only the native table needs a footer preview. Qt draws its own.
  unix_frontend::UsagePages usage;
  std::string footer;
  if (!renderer || (allow_details && window.has_usages())) {
    footer = unix_frontend::CandidateFooter(window, allow_details, &usage,
                                            preview_.usage);
  }
  // Keep the native presentation if the renderer submission failed.
  if (!graphical_status && CanUseSurroundingText() &&
      !property_handler_->IsDisabled()) {
    const std::string status = indicator_.Label(output, japanese_labels_);
    if (!auxiliary.empty() && !status.empty()) auxiliary += "  ";
    auxiliary += status;
  }
  std::string delayed_preview;
  if (!renderer) {
    const auto append_footer = [&](std::string& line, std::string label) {
      if (!line.empty() && !label.empty()) line += "  ";
      line += unix_frontend::LocalizeFooter(window, std::move(label),
                                             japanese_labels_);
    };
    // Delay only the validated automatic gloss. Composition, reading,
    // actions and page navigation remain available from the first frame.
    if (preview_.usage && !usage.text.empty() && window.usages().delay()) {
      delayed_preview = auxiliary;
      append_footer(delayed_preview, std::move(footer));
      footer = unix_frontend::CandidateFooter(window);
    }
    append_footer(auxiliary, std::move(footer));
  }
  property_handler_->SetCandidateActions(
      engine, std::move(actions), std::move(usage), auxiliary,
      std::move(focused));
  property_handler_->UpdateAuxiliaryText(
      engine, auxiliary, std::move(delayed_preview), window.usages().delay());
}

bool MozcEngine::UpdateDeletionRange(IbusEngineWrapper* engine,
                                     const commands::Output& output) {
  const auto& range = output.deletion_range();
  // IBus commits at the end. Only a preceding deletion is safe.
  if (!CanUseSurroundingText() || !surrounding_ ||
      !engine->CheckCapabilities(IBUS_CAP_SURROUNDING_TEXT) ||
      !undo_.CanApply(*surrounding_, range) ||
      range.offset() != -range.length()) {
    return false;
  }
  surrounding_.reset();
  has_selection_ = false;
  undo_ = {};
  engine->DeleteSurroundingText(range.offset(), range.length());
  return true;
}

bool MozcEngine::UpdateResult(IbusEngineWrapper* engine,
                              const commands::Output& output) {
  if (output.result().type() != commands::Result::STRING ||
      output.result().value().empty()) {
    return true;
  }

  // CommitText is a request. A filter may refuse it and keep exactly the
  // same selection, whose duplicate report can be elided by the bus.
  // Discard the text, but only a new snapshot can clear the selection veto.
  if (CanUseSurroundingText() &&
      engine->CheckCapabilities(IBUS_CAP_SURROUNDING_TEXT)) {
    undo_.Record(output.result(), /*supports_cursor=*/false, surrounding_);
  } else {
    undo_.MarkUnverified();
  }
  panel_preedit_.reset();
  surrounding_.reset();
  engine->CommitText(output.result().value());
  return true;
}

void MozcEngine::UpdateCandidateIDMapping(const commands::Output& output) {
  unique_candidate_ids_.clear();
  next_id_.reset();
  previous_id_.reset();
  const auto& window = output.candidate_window();
  if (window.candidate_size() == 0) {
    return;
  }
  // Negative IDs, including -1, are valid transliteration candidates.
  for (const auto& candidate : window.candidate()) {
    unique_candidate_ids_.push_back(
        candidate.has_id() ? std::optional(candidate.id()) : std::nullopt);
  }
  const auto neighbors = unix_frontend::Neighbors(output);
  next_id_ = neighbors.next;
  previous_id_ = neighbors.previous;
}

void MozcEngine::RefreshConfig(IbusEngineWrapper* engine) {
  config::Config config;
  if (!client_->GetConfig(&config)) {
    profile_private_ = true;
    key_event_handler_->ConfigureInputMethod(config::Config());
    yen_ = config::Config::YEN_SIGN;
    preedit_handler_->SetColors(config::Config());
    preedit_mode_ = config::Config::LINUX_PREEDIT_INLINE;
    // Keep an existing selection veto if the profile reload failed.
    // The private policy above denies reconversion in either case.
    show_reading_ = false;
    ruby_window_ = false;
    preview_ = {};
    mode_indicator_ = {};
    indicator_ = {};
    LOG(ERROR) << "GetConfig failed";
    return;
  }
  // Take the input method and kana table from the same focus snapshot.
  yen_ = config.yen_sign_character();
  kana_by_position_ = config::UseKanaPositions(config.linux_kana_layout());
  japanese_layout_ = config::UseJapaneseKanaLayout(
      config.linux_kana_layout(), config::IsJapaneseKanaLayout(
          ibus_config_.GetLayout(engine->GetName())));
  menu_key_ = config.linux_candidate_menu_key();
  profile_private_ = config.incognito_mode();
  preedit_handler_->SetColors(config);
  preedit_mode_ = config::LinuxPreeditMode(config);
  panel_reconversion_ = config.linux_panel_reconversion();
  reconversion_only_ = config::LinuxReconversionOnly(config);
  show_reading_ = config.show_live_conversion_ruby_window();
  ruby_window_ = config.linux_ibus_ruby_window();
  preview_ = unix_frontend::CandidatePreview(config);
  mode_indicator_ = unix_frontend::ModeIndicator(config);
  indicator_ = unix_frontend::ConversionIndicator(config);
  key_event_handler_->ConfigureInputMethod(config);
}

void MozcEngine::SyncData(bool force) {
  if (client_ == nullptr) {
    return;
  }

  const absl::Time current_time = Clock::GetAbslTime();
  if (force || (current_time >= last_sync_time_ &&
                current_time - last_sync_time_ >= kSyncDataInterval)) {
    MOZC_VLOG(1) << "Syncing data";
    client_->SyncData();
    last_sync_time_ = current_time;
  }
}

bool MozcEngine::LaunchTool(const commands::Output& output) const {
  if (!client_->LaunchToolWithProtoBuf(output)) {
    MOZC_VLOG(2) << "LaunchTool did not launch a tool";
    return false;
  }

  return true;
}

void MozcEngine::RevokeEditAuthority() {
  reconversion_notice_.Clear();
  ++generation_;
  // The previous RPC may have been processed even if its reply was lost.
  // Do not replay a key or accept callbacks against that ambiguous state.
  reset_pending_ = true;
  panel_preedit_.reset();
  delayed_commands_.Cancel();
  key_event_handler_->Clear();
  undo_ = {};
  surrounding_.reset();
}

void MozcEngine::InvalidateSession(IbusEngineWrapper* engine, ResetKind kind) {
  // PRIVATE, lost capabilities or a failed RPC revoke the reading, not
  // the user's intention to confirm it. Never carry this across focus,
  // an explicit reset, a disallowed purpose or an ordinary typing panel.
  const bool same_field =
      kind == ResetKind::kInterruption && IsActive(engine) && HasInputFocus() &&
      purpose_ == IBUS_INPUT_PURPOSE_FREE_FORM;
  if (!same_field) ++confirmation_scope_;
  const bool confirm =
      same_field &&
      (panel_preedit_ == unix_frontend::EditOrigin::kReconversion ||
       reconversion_notice_.visible());
  RevokeEditAuthority();
  const auto generation = generation_;
  // Neither reset nor loss of read access establishes a caret. A public
  // selection can survive a PRIVATE transition in the same field. Retain
  // just its veto; private reports cannot clear it or authorize edits.
  if (!IsActive(engine)) has_selection_ = false;
  revision_ =
      revision_ == std::numeric_limits<int32_t>::max() ? 1 : revision_ + 1;
  commands::Output empty;
  preedit_handler_->Update(engine, empty);
  UpdateCandidates(engine, empty);
  FinishRestriction(engine);
  if (confirm && generation == generation_ && IsActive(engine)) {
    RefusePanelReconversion(engine);
  }
}

bool MozcEngine::SendControlCommand(const commands::SessionCommand& command,
                                    commands::Output* output) {
  // Focus and protection changes can require a fresh session before any
  // key arrives. These control messages need no document data, but must
  // not initiate model preparation for a known restricted field.
  if (profile_private_ || IsPrivate() || property_handler_->IsDisabled()) {
    commands::Context veto;
    veto.set_is_private_input(true);
    return client_->SendCommandWithContext(command, veto, output);
  }
  return client_->SendCommand(command, output);
}

bool MozcEngine::ResetSession(IbusEngineWrapper* engine, ResetKind kind) {
  InvalidateSession(engine, kind);
  // REVERT in PRECOMPOSITION can roll back learning for a completed commit.
  // RESET_CONTEXT ends a field instead. In DIRECT it would also turn on IME.
  commands::SessionCommand command;
  command.set_type(property_handler_->IsActivated()
                       ? commands::SessionCommand::RESET_CONTEXT
                       : commands::SessionCommand::REVERT);
  commands::Output output;
  const auto generation = generation_;
  const bool sent = SendControlCommand(command, &output);
  // A nested reset, including a failed one on the new focus, owns both
  // recovery and mode. A late reply must not unlock that session.
  if (generation != generation_) return false;
  reset_pending_ = !sent;
  if (sent) property_handler_->Update(engine, output);
  return generation == generation_;
}

void MozcEngine::RefusePanelReconversion(IbusEngineWrapper* engine) {
  panel_preedit_.reset();
  property_handler_->UpdateAuxiliaryText(
      engine, reconversion_notice_.Show(japanese_labels_, panel_reconversion_));
}

bool MozcEngine::IsExplicitPanelRequest(const commands::Output& output) const {
  const auto& command = output.callback().session_command();
  return panel_reconversion_ && !output.has_result() && !output.has_preedit() &&
         command.has_type() &&
         command.type() == commands::SessionCommand::CONVERT_REVERSE;
}

bool MozcEngine::TryReconversion(IbusEngineWrapper* engine,
                                 const commands::Output& output) {
  const auto& callback = output.callback();
  if (!unix_frontend::IsReconversionRequest(output)) return false;
  // An explicit panel request never means "insert a space". Even when
  // selection reporting is unavailable, announce refusal and keep the
  // next confirmation in the panel. Leave a preceding macro's result and
  // an ordinary dual-purpose Space with no known selection alone.
  if (!SuppressSpaceFallback() && !IsExplicitPanelRequest(output)) return false;
  // If a selection exists, consume the callback even on failure. Falling
  // through to InsertSpace would replace the selection irreversibly.
  if (panel_preedit_ || callback.delay_millisec() != 0 || !HasInputFocus() ||
      purpose_ != IBUS_INPUT_PURPOSE_FREE_FORM || restricted_composition_) {
    return true;
  }
  // The application cannot acknowledge a delete followed by a preedit
  // as an atomic replacement. Only a retained-source panel may start a
  // conversion. Refuse before copying or sending any selected text.
  if (preedit_handler_->visible()) return true;
  if (!CanUseSurroundingText() || !has_selection_ ||
      !surrounding_ || !engine->CheckCapabilities(IBUS_CAP_SURROUNDING_TEXT)) {
    if (panel_reconversion_) RefusePanelReconversion(engine);
    return true;
  }
  if (!panel_reconversion_) {
    RefusePanelReconversion(engine);
    return true;
  }
  commands::SessionCommand command;
  command.set_type(commands::SessionCommand::CONVERT_REVERSE);
  command.set_text(surrounding_->selection_text);
  command.set_reconversion_source_retained(true);
  // A policy change or focus handoff can re-enter before the server
  // returns its first reading. Give that transition the same owner.
  panel_preedit_ = unix_frontend::EditOrigin::kReconversion;
  const auto before = generation_;
  const auto generation = surrounding_generation_;
  const auto selection = *surrounding_;
  commands::Output converted;
  const bool success = client_->SendCommandWithContext(
      command, MakeCommandContext(), &converted);
  if (!IsActive(engine) || before != generation_) {
    return true;
  }
  if (!success || generation != surrounding_generation_ || !surrounding_ ||
      surrounding_->selection_text != selection.selection_text ||
      surrounding_->deletion_offset != selection.deletion_offset ||
      surrounding_->preceding_text != selection.preceding_text ||
      surrounding_->following_text != selection.following_text) {
    InvalidateSession(engine);
    return true;
  }
  using Reply = unix_frontend::ReconversionReply;
  switch (unix_frontend::ClassifyReconversionReply(converted)) {
    case Reply::kRefused:
      // A consumed refusal starts no composition. Keep its confirmation
      // keys in the panel instead of forwarding Enter to the selection.
      RefusePanelReconversion(engine);
      return true;
    case Reply::kInvalid:
      InvalidateSession(engine);
      return true;
    case Reply::kReplace:
      break;
  }
  undo_ = {};
  if (!UpdateAll(engine, converted,
                 unix_frontend::EditOrigin::kReconversion)) {
    return true;
  }
  if (converted.has_command_sequence_resume_generation()) {
    commands::SessionCommand resume;
    resume.set_type(commands::SessionCommand::RESUME_COMMAND_SEQUENCE);
    resume.set_command_sequence_generation(
        converted.command_sequence_resume_generation());
    delayed_commands_.Schedule(G_OBJECT(engine->GetEngine()), resume, 1, target_);
  }
  return true;
}

bool MozcEngine::ExecuteCallback(IbusEngineWrapper* engine,
                                 const commands::Output& output, EditTarget target) {
  if (!output.has_callback()) {
    return false;
  }

  if (!output.callback().has_session_command()) {
    LOG(ERROR) << "callback does not have session_command";
    return false;
  }

  const commands::SessionCommand& callback_command =
      output.callback().session_command();

  if (!callback_command.has_type()) {
    LOG(ERROR) << "callback_command has no type";
    return false;
  }

  if (unix_frontend::IsDelayedCommand(callback_command)) {
    // Even zero-delay continuations must not re-enter the key handler.
    return delayed_commands_.Schedule(
        G_OBJECT(engine->GetEngine()), callback_command,
        std::max<uint32_t>(1, output.callback().delay_millisec()), target);
  }

  if (output.callback().delay_millisec() ||
      callback_command.type() != commands::SessionCommand::UNDO ||
      !CanUseSurroundingText() || !surrounding_ || has_selection_ ||
      !undo_.CanRequest(*surrounding_, output.has_preedit()) ||
      !engine->CheckCapabilities(IBUS_CAP_SURROUNDING_TEXT)) {
    return false;
  }
  const auto before = generation_;
  const auto generation = surrounding_generation_;
  commands::Output undo;
  const bool success = client_->SendCommandWithContext(
      callback_command, MakeCommandContext(), &undo);
  if (!IsActive(engine) || before != generation_) return false;
  if (!success ||
      (undo.has_deletion_range() && generation != surrounding_generation_) ||
      (undo.has_callback() &&
       !unix_frontend::IsDelayedCommand(undo.callback().session_command()))) {
    InvalidateSession(engine);
    return false;
  }
  // Preedit-only Undo has no deletion range. Its restored reading can
  // still replace a selection that appeared while the RPC was pending.
  if (!CanApplyReply(engine, {before, generation}, target, undo)) return false;
  return UpdateAll(engine, undo, unix_frontend::EditOrigin::kUndo);
}

CandidateWindowHandlerInterface* MozcEngine::GetCandidateWindowHandler(
    IbusEngineWrapper* engine) {
  // Keep private input out of the optional external renderer process.
  if (use_mozc_candidate_window_ && !profile_private_ && !IsPrivate() &&
      !property_handler_->IsDisabled() &&
      engine->CheckCapabilities(IBUS_CAP_PREEDIT_TEXT)) {
    return &mozc_candidate_window_handler_;
  }
  return &ibus_candidate_window_handler_;
}

bool CanUseMozcCandidateWindow(
    const IbusConfig& ibus_config,
    const absl::flat_hash_map<std::string, std::string>& env) {
  if (!ibus_config.IsMozcRendererEnabled()) {
    return false;
  }

  const std::optional<absl::string_view> env_candidate_window =
      GetMapValue(env, "MOZC_IBUS_CANDIDATE_WINDOW");
  if (env_candidate_window.has_value() &&
      env_candidate_window.value() == "ibus") {
    return false;
  }

  if (!IsWaylandSession(env)) {
    return true;
  }

  const std::vector<std::string> current_desktops = GetCurrentDesktops(env);
  if (current_desktops.empty()) {
    return false;
  }
  for (const std::string& compatible_desktop :
       ibus_config.GetMozcRendererCompatibleWaylandDesktopNames()) {
    if (std::find(current_desktops.begin(), current_desktops.end(),
                  compatible_desktop) != current_desktops.end()) {
      return true;
    }
  }
  return false;
}

}  // namespace ibus
}  // namespace mozc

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

#include "win32/tip/tip_edit_session.h"

#include <msctf.h>
#include <wil/com.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "base/win32/com.h"
#include "base/win32/wide_char.h"
#include "client/client_interface.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "renderer/pin_callback_token.h"
#include "win32/base/conversion_mode_util.h"
#include "win32/base/deleter.h"
#include "win32/base/input_state.h"
#include "win32/tip/tip_composition_util.h"
#include "win32/tip/tip_dll_module.h"
#include "win32/tip/tip_edit_session_impl.h"
#include "win32/tip/tip_input_mode_manager.h"
#include "win32/tip/tip_private_context.h"
#include "win32/tip/tip_range_util.h"
#include "win32/tip/tip_status.h"
#include "win32/tip/tip_surrounding_text.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_thread_context.h"
#include "win32/tip/tip_ui_handler.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

using ::mozc::commands::CandidateWindow;
using ::mozc::commands::DeletionRange;
using ::mozc::commands::Output;
using ::mozc::commands::SessionCommand;
using Candidate = ::mozc::commands::CandidateWindow_Candidate;
using CompositionMode = ::mozc::commands::CompositionMode;
using SpecialKey = ::mozc::commands::KeyEvent_SpecialKey;
using CommandType = ::mozc::commands::SessionCommand::CommandType;

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class AsyncLayoutChangeEditSessionImpl final
    : public TipComImplements<ITfEditSession> {
 public:
  AsyncLayoutChangeEditSessionImpl(
      wil::com_ptr_nothrow<TipTextService> text_service,
      wil::com_ptr_nothrow<ITfContext> context)
      : text_service_(std::move(text_service)), context_(std::move(context)) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie read_cookie) override {
    // Ignore the returned code as TipUiHandler::UpdateUI will be called
    // anyway.
    text_service_->GetThreadContext()
        ->GetInputModeManager()
        ->OnMoveFocusedWindow();

    TipEditSessionImpl::UpdateUI(text_service_.get(), context_.get(),
                                 read_cookie);
    return S_OK;
  }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfContext> context_;
};

bool OnLayoutChangedAsyncImpl(TipTextService* text_service,
                              ITfContext* context) {
  if (!text_service || !context) {
    return false;
  }

  auto edit_session =
      MakeComPtr<AsyncLayoutChangeEditSessionImpl>(text_service, context);

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = context->RequestEditSession(
      text_service->GetClientID(), edit_session.get(),
      TF_ES_ASYNCDONTCARE | TF_ES_READ, &edit_session_result);
  return SUCCEEDED(hr) && SUCCEEDED(edit_session_result);
}

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class AsyncSetFocusEditSessionImpl final
    : public TipComImplements<ITfEditSession> {
 public:
  AsyncSetFocusEditSessionImpl(
      wil::com_ptr_nothrow<TipTextService> text_service,
      wil::com_ptr_nothrow<ITfContext> context, const int32_t focus_revision,
      bool refresh_display_compatibility)
      : text_service_(std::move(text_service)),
        context_(std::move(context)),
        focus_revision_(focus_revision),
        refresh_display_compatibility_(refresh_display_compatibility) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie read_cookie) override {
    TipThreadContext* thread_context = text_service_->GetThreadContext();
    if (thread_context == nullptr ||
        thread_context->GetFocusRevision() != focus_revision_) {
      // RequestEditSession(TF_ES_ASYNCDONTCARE) may be granted after focus has
      // already moved elsewhere. Never let a stale callback update display
      // sampling or input-mode state for a newer focus generation.
      return S_OK;
    }

    std::vector<InputScope> input_scopes;
    wil::com_ptr_nothrow<ITfRange> selection_range;
    TfActiveSelEnd active_sel_end = TF_AE_NONE;
    if (SUCCEEDED(TipRangeUtil::GetDefaultSelection(
            context_.get(), read_cookie, &selection_range, &active_sel_end))) {
      TipRangeUtil::GetInputScopes(selection_range.get(), read_cookie,
                                   &input_scopes);
      if (refresh_display_compatibility_) {
        TipEditSessionImpl::PrewarmGeckoDisplayCompatibility(
            text_service_.get(), context_.get(), selection_range.get(),
            read_cookie);
      }
    }
    ITfThreadMgr* thread_manager = text_service_->GetThreadManager();
    DWORD system_input_mode = 0;
    if (!TipStatus::GetInputModeConversion(
            thread_manager, text_service_->GetClientID(), &system_input_mode)) {
      return E_FAIL;
    }
    auto* input_mode_manager = thread_context->GetInputModeManager();
    const auto action = input_mode_manager->OnSetFocus(
        TipStatus::IsOpen(thread_manager), system_input_mode, input_scopes);
    input_mode_manager->MarkFocusIndicatorReady();
    if (action == TipInputModeManager::kUpdateUI ||
        input_mode_manager->HasReadyFocusIndicatorRequest(::GetTickCount64())) {
      TipEditSessionImpl::UpdateUI(text_service_.get(), context_.get(),
                                   read_cookie);
    }
    return S_OK;
  }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfContext> context_;
  const int32_t focus_revision_;
  const bool refresh_display_compatibility_;
};

bool OnUpdateOnOffModeAsync(TipTextService* text_service, ITfContext* context,
                            bool open) {
  const auto action = text_service->GetThreadContext()
                          ->GetInputModeManager()
                          ->OnChangeOpenClose(open);
  if (action == TipInputModeManager::kUpdateUI) {
    return OnLayoutChangedAsyncImpl(text_service, context);
  }
  return true;
}

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class AsyncSwitchInputModeEditSessionImpl final
    : public TipComImplements<ITfEditSession> {
 public:
  AsyncSwitchInputModeEditSessionImpl(
      wil::com_ptr_nothrow<TipTextService> text_service,
      wil::com_ptr_nothrow<ITfContext> context, bool open, uint32_t native_mode)
      : text_service_(std::move(text_service)),
        context_(std::move(context)),
        open_(open),
        native_mode_(native_mode) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie write_cookie) override {
    TipPrivateContext* private_context =
        text_service_->GetPrivateContext(context_.get());
    if (!private_context) {
      // This is an unmanaged context. It's OK. Nothing to do.
      return S_OK;
    }

    const TipInputModeManager* input_mode_manager =
        text_service_->GetThreadContext()->GetInputModeManager();

    CompositionMode mozc_mode = commands::HIRAGANA;
    if (!ConversionModeUtil::ToMozcMode(native_mode_, &mozc_mode)) {
      return E_FAIL;
    }
    Output output;
    if (!open_) {
      // The next on/off mode is OFF. Send TURN_OFF_IME to update the converter
      // state.
      SessionCommand command;
      command.set_type(commands::SessionCommand::TURN_OFF_IME);
      command.set_composition_mode(mozc_mode);
      if (!private_context->GetClient()->SendCommand(command, &output)) {
        return E_FAIL;
      }
    } else if (!input_mode_manager->GetEffectiveOpenClose()) {
      // The next on/off mode is ON but the state of input mode manager is
      // OFF. Send TURN_ON_IME to update the converter state.
      SessionCommand command;
      command.set_type(commands::SessionCommand::TURN_ON_IME);
      command.set_composition_mode(mozc_mode);
      if (!private_context->GetClient()->SendCommand(command, &output)) {
        return E_FAIL;
      }
    } else {
      // The next on/off mode and the state of input mode manager is
      // consistent. Send SWITCH_COMPOSITION_MODE to update the converter state.
      SessionCommand command;
      command.set_type(SessionCommand::SWITCH_COMPOSITION_MODE);
      command.set_composition_mode(mozc_mode);
      if (!private_context->GetClient()->SendCommand(command, &output)) {
        return E_FAIL;
      }
    }
    return TipEditSessionImpl::UpdateContext(
        text_service_.get(), context_.get(), write_cookie, output);
  }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfContext> context_;
  bool open_;
  uint32_t native_mode_;
};

bool OnSwitchInputModeAsync(TipTextService* text_service, ITfContext* context,
                            bool open, uint32_t native_mode) {
  auto edit_session = MakeComPtr<AsyncSwitchInputModeEditSessionImpl>(
      text_service, context, open, native_mode);

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = context->RequestEditSession(
      text_service->GetClientID(), edit_session.get(),
      TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &edit_session_result);
  return SUCCEEDED(hr) && SUCCEEDED(edit_session_result);
}

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class AsyncSessionCommandEditSessionImpl final
    : public TipComImplements<ITfEditSession> {
 public:
  AsyncSessionCommandEditSessionImpl(
      wil::com_ptr_nothrow<TipTextService> text_service,
      wil::com_ptr_nothrow<ITfContext> context,
      const SessionCommand& session_command)
      : text_service_(std::move(text_service)),
        context_(std::move(context)),
        session_command_(session_command) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie write_cookie) override {
    Output output;
    TipPrivateContext* private_context =
        text_service_->GetPrivateContext(context_.get());
    if (private_context == nullptr) {
      return E_FAIL;
    }
    // The timer can fire after focus changed. Give the server a fresh
    // revision and privacy veto without acquiring any more document text.
    commands::Context callback_context;
    if (session_command_.type() == SessionCommand::APPLY_LIVE_CONVERSION ||
        session_command_.type() == SessionCommand::APPLY_ZENZ_LIVE_CORRECTION) {
      if (auto* thread = text_service_->GetThreadContext()) {
        callback_context.set_revision(thread->GetFocusRevision());
        if (thread->GetInputModeManager()->IsPrivateInput()) {
          callback_context.set_is_private_input(true);
        }
      }
    }
    if (!private_context->GetClient()->SendCommandWithContext(
            session_command_,
            callback_context.has_revision()
                ? callback_context
                : commands::Context::default_instance(),
            &output)) {
      return E_FAIL;
    }

    // A delayed session command may produce another delayed callback.
    // Example:
    //   APPLY_LIVE_CONVERSION -> output callback APPLY_ZENZ_LIVE_CORRECTION
    //
    // The normal key-event path handles this in OnOutputReceivedImpl(), but
    // this edit session is used by timer-fired callbacks and bypasses that
    // function.  Therefore delayed callback chaining must be handled here too.
    if (output.has_callback() &&
        output.callback().has_session_command() &&
        output.callback().session_command().has_type()) {
      const Output::Callback& callback = output.callback();
      if (callback.has_delay_millisec() && callback.delay_millisec() > 0) {
        text_service_->PostDelayedSessionCommand(
            context_.get(),
            callback.session_command(),
            callback.delay_millisec());

        // Apply the current output immediately.  Only the callback is delayed.
        output.clear_callback();
      }
    }

    return TipEditSessionImpl::UpdateContext(
        text_service_.get(), context_.get(), write_cookie, output);
  }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfContext> context_;
  SessionCommand session_command_;
};

bool OnSessionCommandAsync(TipTextService* text_service, ITfContext* context,
                           const SessionCommand& session_command) {
  auto edit_session = MakeComPtr<AsyncSessionCommandEditSessionImpl>(
      text_service, context, session_command);

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = context->RequestEditSession(
      text_service->GetClientID(), edit_session.get(),
      TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &edit_session_result);
  return SUCCEEDED(hr) && SUCCEEDED(edit_session_result);
}

bool TurnOnImeForReconversionFallback(TipTextService* text_service,
                                      ITfContext* context) {
  if (context == nullptr) {
    return false;
  }

  const bool open = text_service->GetThreadContext()
                        ->GetInputModeManager()
                        ->GetEffectiveOpenClose();
  if (open) {
    return true;
  }

  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (!private_context) {
    // This is an unmanaged context. Keep the historical local/UI update
    // behavior, because there is no Mozc session to synchronize.
    return OnUpdateOnOffModeAsync(text_service, context, true);
  }

  Output output;
  SessionCommand command;
  command.set_type(SessionCommand::TURN_ON_IME);
  if (!private_context->GetClient()->SendCommand(command, &output)) {
    return false;
  }
  return TipEditSession::OnOutputReceivedSync(text_service, context,
                                              std::move(output));
}

bool TurnOnImeAndTryToReconvertFromIme(TipTextService* text_service,
                                       ITfContext* context) {
  if (context == nullptr) {
    return false;
  }

  TipSurroundingTextInfo info;
  bool need_async_edit_session = false;
  if (!TipSurroundingText::PrepareForReconversionFromIme(
          text_service, context, &info, &need_async_edit_session)) {
    // Some TSF clients do not expose enough surrounding text for reconversion.
    // In direct mode, Henkan should still behave as an IME-on key rather than
    // doing nothing.
    return TurnOnImeForReconversionFallback(text_service, context);
  }

  // Currently this is not supported.
  if (info.in_composition) {
    return false;
  }

  std::string text_utf8 = WideToUtf8(info.selected_text);
  if (text_utf8.empty()) {
    // When reconversion is requested without selected text in direct mode,
    // behave as an IME-on key. This must go through the normal session path so
    // the Mozc server state and TSF open/close compartment stay synchronized.
    return TurnOnImeForReconversionFallback(text_service, context);
  }

  // Match the normal TSF reconversion path: embedded objects cannot be
  // restored safely after reverse conversion.
  if (TipSurroundingTextUtil::ContainsEmbeddedObject(info.selected_text)) {
    return false;
  }

  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (!private_context) {
    // This is an unmanaged context. It's OK. Nothing to do.
    return true;
  }

  Output output;
  {
    SessionCommand command;
    command.set_type(SessionCommand::CONVERT_REVERSE);
    command.set_text(text_utf8);
    if (!private_context->GetClient()->SendCommand(command, &output)) {
      return false;
    }
  }

  if (output.has_callback() && output.callback().has_session_command() &&
      output.callback().session_command().has_type()) {
    // do not allow recursive call.
    return false;
  }

  if (need_async_edit_session) {
    return TipEditSession::OnOutputReceivedAsync(text_service, context,
                                                 std::move(output));
  } else {
    return TipEditSession::OnOutputReceivedSync(text_service, context,
                                                std::move(output));
  }
}

enum class ReconvertSelectionResult {
  kUseFallback,
  kHandledSuccessfully,
  kHandledWithError,
};

ReconvertSelectionResult ReconvertSelectionOrKeepFallbackOutput(
    TipTextService* text_service, ITfContext* context,
    Output* fallback_output) {
  if (context == nullptr || fallback_output == nullptr) {
    return ReconvertSelectionResult::kHandledWithError;
  }

  TipSurroundingTextInfo info;
  if (!TipSurroundingText::PrepareForExplicitSelectionReconversionFromIme(
          text_service, context, &info)) {
    // Space must not confuse a legacy IMM32 reconversion target with a
    // verified selection. Full TSF is unavailable: insert Space instead.
    // In that case, reconversion is unavailable, so keep the server-generated
    // fallback InsertSpace output instead of consuming Space and doing nothing.
    fallback_output->clear_callback();
    return ReconvertSelectionResult::kUseFallback;
  }

  if (info.in_composition) {
    // This command is only intended for the precomposition state.  Be
    // conservative if a composition is unexpectedly found.
    return ReconvertSelectionResult::kHandledSuccessfully;
  }

  const std::string text_utf8 = WideToUtf8(info.selected_text);
  if (!TipSurroundingTextUtil::HasExplicitlySelectedTextForReconversion(info)) {
    // No verified selected application text. Keep the fallback InsertSpace
    // output that the server already generated.
    fallback_output->clear_callback();
    return ReconvertSelectionResult::kUseFallback;
  }

  if (TipSurroundingTextUtil::ContainsEmbeddedObject(info.selected_text)) {
    // A selection exists, so do not fall back to Space.  Embedded objects are
    // intentionally not reconverted because they cannot be restored safely.
    return ReconvertSelectionResult::kHandledSuccessfully;
  }

  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (!private_context) {
    // This is an unmanaged context.  Consume the key rather than applying the
    // fallback and potentially replacing selected application text.
    return ReconvertSelectionResult::kHandledSuccessfully;
  }

  Output output;
  {
    SessionCommand command;
    command.set_type(SessionCommand::CONVERT_REVERSE);
    command.set_text(text_utf8);
    if (!private_context->GetClient()->SendCommand(command, &output)) {
      return ReconvertSelectionResult::kHandledWithError;
    }
  }

  if (output.has_callback() && output.callback().has_session_command() &&
      output.callback().session_command().has_type()) {
    // Do not allow recursive callbacks.
    return ReconvertSelectionResult::kHandledWithError;
  }

  // The Output carries a continuation token only when the server has a
  // suspended keymap macro. SyncEditSessionImpl posts its acknowledgement
  // after applying that Output. The explicit-selection path is TSF-only.
  const bool applied = TipEditSession::OnOutputReceivedSync(
      text_service, context, std::move(output));
  return applied ? ReconvertSelectionResult::kHandledSuccessfully
                 : ReconvertSelectionResult::kHandledWithError;
}

bool UndoCommint(TipTextService* text_service, ITfContext* context) {
  if (context == nullptr) {
    return false;
  }

  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (!private_context) {
    // This is an unmanaged context. It's OK. Nothing to do.
    return true;
  }

  Output output;
  {
    SessionCommand command;
    command.set_type(SessionCommand::UNDO);
    if (!private_context->GetClient()->SendCommand(command, &output)) {
      return false;
    }
  }

  if (!output.has_deletion_range()) {
    return false;
  }

  const DeletionRange& deletion_range = output.deletion_range();
  if (deletion_range.offset() > 0 ||
      -deletion_range.offset() != deletion_range.length()) {
    return false;
  }
  const size_t num_characters_to_be_deleted_codepoint =
      -deletion_range.offset();
  if (!TipSurroundingText::DeletePrecedingText(
          text_service, context, num_characters_to_be_deleted_codepoint)) {
    // If TSF-based delete-preceding-text fails, use backspace forwarding as
    // a fall back.

    // Make sure the pending output does not have |deletion_range|.
    // Otherwise, an infinite loop will be created.
    Output pending_output = output;
    pending_output.clear_deletion_range();

    // actually |next_state| will be ignored in TSF Mozc.
    // So it is OK to pass the default value.
    InputState next_state;
    private_context->GetDeleter()->BeginDeletion(deletion_range.length(),
                                                 pending_output, next_state);
    return true;
  }

  if (output.has_callback() && output.callback().has_session_command() &&
      output.callback().session_command().has_type()) {
    // do not allow recursive call.
    return false;
  }

  // Undo commit should be called from and only from the key event handler.
  return TipEditSession::OnOutputReceivedSync(text_service, context,
                                              std::move(output));
}

bool IsCandidateFocused(const Output& output, uint32_t candidate_id) {
  if (!output.has_candidate_window()) {
    return false;
  }
  const CandidateWindow& candidate_window = output.candidate_window();

  if (!candidate_window.has_focused_index()) {
    return false;
  }
  const uint32_t focused_index = candidate_window.focused_index();
  for (size_t i = 0; i < candidate_window.candidate_size(); ++i) {
    const Candidate& candidate = candidate_window.candidate(i);
    if (candidate.index() != focused_index) {
      continue;
    }
    if (candidate.id() == candidate_id) {
      return true;
    }
  }
  return false;
}

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class SyncEditSessionImpl final : public TipComImplements<ITfEditSession> {
 public:
  SyncEditSessionImpl(wil::com_ptr_nothrow<TipTextService> text_service,
                      wil::com_ptr_nothrow<ITfContext> context, Output output)
      : text_service_(std::move(text_service)),
        context_(std::move(context)),
        output_(std::move(output)) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie write_cookie) override {
    const HRESULT result = TipEditSessionImpl::UpdateContext(
        text_service_.get(), context_.get(), write_cookie, output_);
    if (SUCCEEDED(result) &&
        output_.has_command_sequence_resume_generation()) {
      // TSF has actually applied the reconverted preedit. Queue the resume
      // for the next message-loop turn, outside this edit session lock.
      SessionCommand resume;
      resume.set_type(SessionCommand::RESUME_COMMAND_SEQUENCE);
      resume.set_command_sequence_generation(
          output_.command_sequence_resume_generation());
      text_service_->PostDelayedSessionCommand(context_.get(), resume, 1);
    }
    return result;
  }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfContext> context_;
  Output output_;
};

enum EditSessionMode {
  kDontCare = 0,
  kAsync,
  kSync,
};

bool OnOutputReceivedImpl(TipTextService* text_service,
                          ITfContext* context,
                          Output new_output,
                          EditSessionMode mode,
                          bool* should_consume_key_event) {
  if (should_consume_key_event != nullptr) {
    *should_consume_key_event = false;
  }
  if (new_output.has_callback() &&
      new_output.callback().has_session_command() &&
      new_output.callback().session_command().has_type()) {
    const Output::Callback& callback = new_output.callback();
    const SessionCommand& session_command = callback.session_command();
    const SessionCommand::CommandType type = session_command.type();

    if (callback.has_delay_millisec() && callback.delay_millisec() > 0) {
      text_service->PostDelayedSessionCommand(
        context, session_command, callback.delay_millisec());

      // The current output itself must still be applied immediately.
      // Only the callback is delayed.
      new_output.clear_callback();
    } else {
      switch (type) {
        case SessionCommand::CONVERT_REVERSE:
          return TurnOnImeAndTryToReconvertFromIme(text_service, context);
        case SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE: {
          const ReconvertSelectionResult result =
              ReconvertSelectionOrKeepFallbackOutput(text_service, context,
                                                      &new_output);
          if (result == ReconvertSelectionResult::kUseFallback) {
            break;
          }
          if (should_consume_key_event != nullptr) {
            *should_consume_key_event = true;
          }
          return result == ReconvertSelectionResult::kHandledSuccessfully;
        }
        case SessionCommand::UNDO:
          return UndoCommint(text_service, context);
        default:
          break;
      }
    }
  }

  auto edit_session =
      MakeComPtr<SyncEditSessionImpl>(
          text_service, context, std::move(new_output));

  TipThreadContext* thread_context = text_service->GetThreadContext();

  if (mode == kSync && thread_context->use_async_lock_in_key_handler()) {
    // A workaround for MS Word's failure mode.
    // See https://github.com/google/mozc/issues/819 for details.
    // TODO(https://github.com/google/mozc/issues/821): Remove this workaround.
    mode = kAsync;
  }

  DWORD edit_session_flag = TF_ES_READWRITE;
  switch (mode) {
    case kAsync:
      edit_session_flag |= TF_ES_ASYNC;
      break;
    case kSync:
      edit_session_flag |= TF_ES_SYNC;
      break;
    case kDontCare:
      edit_session_flag |= TF_ES_ASYNCDONTCARE;
      break;
    default:
      DCHECK(false) << "unknown mode: " << mode;
      break;
  }

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = context->RequestEditSession(
      text_service->GetClientID(), edit_session.get(), edit_session_flag,
      &edit_session_result);

  if (mode == kSync && edit_session_result == TF_E_SYNCHRONOUS) {
    // A workaround for MS Word's failure mode.
    // See https://github.com/google/mozc/issues/819 for details.
    // TODO(https://github.com/google/mozc/issues/821): Remove this workaround.
    thread_context->set_use_async_lock_in_key_handler(true);
  }

  return SUCCEEDED(hr) && SUCCEEDED(edit_session_result);
}

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class SyncGetTextEditSessionImpl final
    : public TipComImplements<ITfEditSession> {
 public:
  SyncGetTextEditSessionImpl(wil::com_ptr_nothrow<TipTextService> text_service,
                             wil::com_ptr_nothrow<ITfRange> range,
                             bool check_composition)
      : text_service_(std::move(text_service)),
        range_(std::move(range)),
        check_composition_(check_composition) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie read_cookie) override {
    HRESULT result = TipRangeUtil::GetText(range_.get(), read_cookie, &text_);
    if (FAILED(result)) {
      return result;
    }
    if (check_composition_) {
      wil::com_ptr_nothrow<ITfCompositionView> composition_view =
          TipCompositionUtil::GetCompositionViewFromRange(range_.get(),
                                                          read_cookie);
      is_composing_ = !!composition_view;
    }
    return S_OK;
  }

  const std::wstring& text() const { return text_; }
  bool is_composing() const { return is_composing_; }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfRange> range_;
  bool check_composition_ = false;
  std::wstring text_;
  bool is_composing_ = false;
};

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class AsyncSetTextEditSessionImpl final
    : public TipComImplements<ITfEditSession> {
 public:
  AsyncSetTextEditSessionImpl(wil::com_ptr_nothrow<TipTextService> text_service,
                              const std::wstring_view text,
                              wil::com_ptr_nothrow<ITfRange> range)
      : text_service_(std::move(text_service)),
        text_(text),
        range_(std::move(range)) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie write_cookie) override {
    range_->SetText(write_cookie, 0, text_.data(), text_.size());
    return S_OK;
  }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  const std::wstring text_;
  wil::com_ptr_nothrow<ITfRange> range_;
};

}  // namespace

bool TipEditSession::OnOutputReceivedSync(
    TipTextService* text_service, ITfContext* context, Output new_output,
    bool* should_consume_key_event) {
  return OnOutputReceivedImpl(text_service, context, std::move(new_output),
                              kSync, should_consume_key_event);
}

bool TipEditSession::OnOutputReceivedAsync(TipTextService* text_service,
                                           ITfContext* context,
                                           Output new_output) {
  return OnOutputReceivedImpl(text_service, context, std::move(new_output),
                              kAsync, nullptr);
}

bool TipEditSession::OnLayoutChangedAsync(TipTextService* text_service,
                                          ITfContext* context) {
  return OnLayoutChangedAsyncImpl(text_service, context);
}

bool TipEditSession::OnSetFocusAsync(TipTextService* text_service,
                                     ITfDocumentMgr* document_manager,
                                     bool refresh_display_compatibility) {
  // This does not touch TSF text and can run before the asynchronous read edit
  // session. It prevents a previous context's dynamic display background from
  // remaining active during the focus handoff.
  if (refresh_display_compatibility) {
    TipEditSessionImpl::ResetGeckoDisplayCompatibility();
  }

  if (text_service == nullptr) {
    return false;
  }
  if (document_manager == nullptr) {
    TipUiHandler::OnFocusChange(text_service, nullptr);
    return true;
  }

  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(document_manager->GetBase(&context))) {
    return false;
  }

  // The per-context sample belongs to a focus generation. Clear it
  // synchronously, before the asynchronous edit session can race with the
  // first real composition. The later prewarm callback may only populate an
  // empty/retryable cache; it must never clear a sample created by typing.
  if (refresh_display_compatibility) {
    if (TipPrivateContext* private_context =
            text_service->GetPrivateContext(context.get());
        private_context != nullptr) {
      private_context->ClearPendingRomanDisplayColors();
    }
  }

  TipThreadContext* thread_context = text_service->GetThreadContext();
  if (thread_context == nullptr) {
    return false;
  }
  const int32_t focus_revision = thread_context->GetFocusRevision();

  // When RequestEditSession fails, it does not maintain the reference count.
  // So we need to ensure that AddRef/Release should be called at least once
  // per object.
  auto edit_session = MakeComPtr<AsyncSetFocusEditSessionImpl>(
      text_service, context, focus_revision, refresh_display_compatibility);

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = context->RequestEditSession(
      text_service->GetClientID(), edit_session.get(),
      TF_ES_ASYNCDONTCARE | TF_ES_READ, &edit_session_result);
  return SUCCEEDED(hr) && SUCCEEDED(edit_session_result);
}

bool TipEditSession::OnModeChangedAsync(TipTextService* text_service) {
  ITfThreadMgr* thread_mgr = text_service->GetThreadManager();
  if (thread_mgr == nullptr) {
    return false;
  }

  wil::com_ptr_nothrow<ITfDocumentMgr> document_manager;
  if (FAILED(thread_mgr->GetFocus(&document_manager))) {
    return false;
  }
  if (document_manager == nullptr) {
    // This is an unmanaged context. It's OK. Nothing to do.
    return true;
  }

  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(document_manager->GetBase(&context))) {
    return false;
  }
  DWORD native_mode = false;
  if (!TipStatus::GetInputModeConversion(text_service->GetThreadManager(),
                                         text_service->GetClientID(),
                                         &native_mode)) {
    return false;
  }
  const auto action = text_service->GetThreadContext()
                          ->GetInputModeManager()
                          ->OnChangeConversionMode(native_mode);
  if (action == TipInputModeManager::kUpdateUI) {
    return OnLayoutChangedAsyncImpl(text_service, context.get());
  }
  return true;
}

bool TipEditSession::OnOpenCloseChangedAsync(TipTextService* text_service) {
  wil::com_ptr_nothrow<ITfDocumentMgr> document_manager;
  if (FAILED(text_service->GetThreadManager()->GetFocus(&document_manager))) {
    return false;
  }
  if (document_manager == nullptr) {
    // This is an unmanaged context. It's OK. Nothing to do.
    return true;
  }

  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(document_manager->GetBase(&context))) {
    return false;
  }
  return OnUpdateOnOffModeAsync(
      text_service, context.get(),
      TipStatus::IsOpen(text_service->GetThreadManager()));
}

bool TipEditSession::OnRendererCallbackAsync(TipTextService* text_service,
                                             ITfContext* context, WPARAM wparam,
                                             LPARAM lparam) {
  // The low byte holds the command type for both legacy callbacks and the
  // fingerprint-bearing pin callbacks. WPARAM/LPARAM are 32-bit in x86 TIPs.
  const CommandType type = static_cast<CommandType>(
      static_cast<uint32_t>(wparam) & 0xFFU);
  switch (type) {
    case SessionCommand::PIN_CANDIDATE:
    case SessionCommand::UNPIN_CANDIDATE: {
      const TipPrivateContext* private_context =
          text_service->GetPrivateContext(context);
      if (private_context == nullptr) {
        return false;
      }
      // Never use an ID alone to identify a pin. The renderer's 56-bit
      // fingerprint must match one unique candidate in this text context's
      // latest visible conversion snapshot. Then Session independently
      // validates the exact reading, ID, value and current conversion state.
      const Output& snapshot = private_context->last_output();
      if (!snapshot.has_candidate_window()) {
        return false;
      }
      const CandidateWindow& window = snapshot.candidate_window();
      if (window.category() != commands::CONVERSION ||
          !window.has_pin_reading() || window.pin_reading().empty()) {
        return false;
      }
      const renderer::PinCallbackMessage payload = {
          static_cast<uint32_t>(wparam),
          static_cast<uint32_t>(lparam),
      };
      const Candidate* matched = nullptr;
      for (const auto& candidate : window.candidate()) {
        if (!candidate.has_id() || candidate.value().empty() ||
            candidate.pinned() !=
                (type == SessionCommand::UNPIN_CANDIDATE)) {
          continue;
        }
        if (!renderer::MatchesPinCallback(
                payload, static_cast<uint32_t>(type), candidate.id(),
                window.pin_reading(), candidate.value())) {
          continue;
        }
        if (matched != nullptr) {
          // Ambiguous identity; do not pin an arbitrary candidate.
          return false;
        }
        matched = &candidate;
      }
      if (matched == nullptr) {
        return false;
      }
      SessionCommand action;
      action.set_type(type);
      action.set_id(matched->id());
      action.set_pin_reading(window.pin_reading());
      action.set_text(matched->value());
      return OnSessionCommandAsync(text_service, context, action);
    }
    case SessionCommand::HIGHLIGHT_CANDIDATE:
    case SessionCommand::SELECT_CANDIDATE:
    case SessionCommand::SUBMIT_CANDIDATE: {
      const int32_t candidate_id = static_cast<int32_t>(lparam);
      TipPrivateContext* private_context =
          text_service->GetPrivateContext(context);
      if (private_context == nullptr) {
        return false;
      }
      if ((type == SessionCommand::HIGHLIGHT_CANDIDATE) &&
          IsCandidateFocused(private_context->last_output(), candidate_id)) {
        // Already focused. Nothing to do.
        return true;
      }

      SessionCommand command;
      command.set_type(type);
      command.set_id(candidate_id);
      return OnSessionCommandAsync(text_service, context, command);
    }
    default:
      return false;
  }
}

bool TipEditSession::SendSessionCommandAsync(
    TipTextService* text_service,
    ITfContext* context,
    const commands::SessionCommand& session_command) {
  return OnSessionCommandAsync(text_service, context, session_command);
}

bool TipEditSession::SubmitAsync(TipTextService* text_service,
                                 ITfContext* context) {
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (!private_context) {
    // This is an unmanaged context.
    return false;
  }

  SessionCommand session_command;
  session_command.set_type(SessionCommand::SUBMIT);
  return OnSessionCommandAsync(text_service, context, session_command);
}

bool TipEditSession::CancelCompositionAsync(TipTextService* text_service,
                                            ITfContext* context) {
  SessionCommand command;
  command.set_type(SessionCommand::REVERT);
  return OnSessionCommandAsync(text_service, context, command);
}

bool TipEditSession::HilightCandidateAsync(TipTextService* text_service,
                                           ITfContext* context,
                                           int candidate_id) {
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (!private_context) {
    // This is an unmanaged context.
    return false;
  }

  SessionCommand session_command;
  session_command.set_type(SessionCommand::HIGHLIGHT_CANDIDATE);
  session_command.set_id(candidate_id);
  return OnSessionCommandAsync(text_service, context, session_command);
}

bool TipEditSession::SelectCandidateAsync(TipTextService* text_service,
                                          ITfContext* context,
                                          int candidate_id) {
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (!private_context) {
    // This is an unmanaged context.
    return false;
  }

  SessionCommand session_command;
  session_command.set_type(SessionCommand::SELECT_CANDIDATE);
  session_command.set_id(candidate_id);
  return OnSessionCommandAsync(text_service, context, session_command);
}

bool TipEditSession::ReconvertFromApplicationSync(TipTextService* text_service,
                                                  ITfRange* range) {
  if (range == nullptr) {
    return false;
  }
  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(range->GetContext(&context))) {
    return false;
  }
  TipPrivateContext* private_context =
      text_service->GetPrivateContext(context.get());
  if (!private_context) {
    // This is an unmanaged context.
    return false;
  }

  std::wstring selected_text;
  bool is_composing = false;
  if (!GetTextSync(text_service, range, &selected_text, &is_composing)) {
    return false;
  }

  if (selected_text.empty()) {
    // Selected text is empty. Nothing to do.
    return false;
  }

  if (is_composing) {
    // on-going composition is found.
    return false;
  }

  // Stop reconversion when any embedded object is found because we cannot
  // easily restore it. See b/3406434
  if (selected_text.find(static_cast<wchar_t>(TS_CHAR_EMBEDDED)) !=
      std::wstring::npos) {
    // embedded object is found.
    return false;
  }

  SessionCommand command;
  command.set_type(SessionCommand::CONVERT_REVERSE);
  command.set_text(WideToUtf8(selected_text));
  Output output;
  if (!private_context->GetClient()->SendCommand(command, &output)) {
    return false;
  }
  return OnOutputReceivedSync(text_service, context.get(), std::move(output));
}

bool TipEditSession::SwitchInputModeAsync(TipTextService* text_service,
                                          uint32_t mozc_mode) {
  commands::CompositionMode mode =
      static_cast<commands::CompositionMode>(mozc_mode);

  if (text_service == nullptr) {
    return false;
  }
  ITfThreadMgr* thread_mgr = text_service->GetThreadManager();
  if (thread_mgr == nullptr) {
    return false;
  }

  wil::com_ptr_nothrow<ITfDocumentMgr> document;
  if (FAILED(thread_mgr->GetFocus(&document))) {
    return false;
  }
  if (document == nullptr) {
    // This is an unmanaged context. It's OK. Nothing to do.
    return true;
  }

  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(document->GetBase(&context))) {
    return false;
  }

  Output output;
  if (mode == commands::DIRECT) {
    DWORD native_mode = 0;
    if (!TipStatus::GetInputModeConversion(text_service->GetThreadManager(),
                                           text_service->GetClientID(),
                                           &native_mode)) {
      return false;
    }
    return OnSwitchInputModeAsync(text_service, context.get(), false,
                                  native_mode);
  }
  TipPrivateContext* private_context =
      text_service->GetOrCreatePrivateContext(context.get());
  if (!private_context) {
    // This is an unmanaged context.
    return false;
  }

  uint32_t native_mode = 0;
  if (!ConversionModeUtil::ToNativeMode(
          mode, private_context->input_behavior().prefer_kana_input,
          &native_mode)) {
    return false;
  }

  return OnSwitchInputModeAsync(text_service, context.get(), true, native_mode);
}

bool TipEditSession::GetTextSync(TipTextService* text_service, ITfRange* range,
                                 std::wstring* text, bool* is_composing) {
  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(range->GetContext(&context))) {
    return false;
  }
  const bool check_composition = (is_composing != nullptr);
  auto get_text = MakeComPtr<SyncGetTextEditSessionImpl>(text_service, range,
                                                         check_composition);

  HRESULT hr = S_OK;
  HRESULT hr_session = S_OK;
  hr = context->RequestEditSession(text_service->GetClientID(), get_text.get(),
                                   TF_ES_SYNC | TF_ES_READ, &hr_session);
  if (FAILED(hr)) {
    return false;
  }
  *text = get_text->text();
  if (check_composition) {
    *is_composing = get_text->is_composing();
  }
  return true;
}

// static
bool TipEditSession::SetTextAsync(TipTextService* text_service,
                                  const std::wstring_view text,
                                  ITfRange* range) {
  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(range->GetContext(&context))) {
    return false;
  }
  auto set_text =
      MakeComPtr<AsyncSetTextEditSessionImpl>(text_service, text, range);

  HRESULT hr = S_OK;
  HRESULT hr_session = S_OK;
  hr = context->RequestEditSession(text_service->GetClientID(), set_text.get(),
                                   TF_ES_ASYNCDONTCARE | TF_ES_READWRITE,
                                   &hr_session);
  return SUCCEEDED(hr);
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc

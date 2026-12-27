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

#include "win32/tip/tip_surrounding_text.h"

#include <msctf.h>
#include <wil/com.h>
#include <windows.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/win32/com.h"
#include "base/win32/wide_char.h"
#include "win32/base/imm_reconvert_string.h"
#include "win32/tip/tip_composition_util.h"
#include "win32/tip/tip_dll_module.h"
#include "win32/tip/tip_range_util.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_transitory_extension.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

constexpr int kDefaultMaxSurroundingLength = 20;
constexpr int kMaxCharacterLength = 1024 * 1024;

bool HasSensitiveOrUnsupportedScope(
    const std::vector<InputScope>& input_scopes) {
  for (const InputScope scope : input_scopes) {
    if (scope < IS_DEFAULT || scope > IS_CHAT_WITHOUT_EMOJI ||
        scope == IS_PASSWORD || scope == IS_PRIVATE ||
        scope == IS_NUMERIC_PASSWORD || scope == IS_NUMERIC_PIN ||
        scope == IS_ALPHANUMERIC_PIN || scope == IS_ALPHANUMERIC_PIN_SET) {
      return true;
    }
  }
  return false;
}

class SurroudingTextUpdater final : public TipComImplements<ITfEditSession> {
 public:
  SurroudingTextUpdater(wil::com_ptr_nothrow<ITfContext> context,
                        bool move_anchor, bool retrieve_selected_text,
                        int max_preceding_length, int max_following_length)
      : context_(std::move(context)),
        move_anchor_(move_anchor),
        retrieve_selected_text_(retrieve_selected_text),
        max_preceding_length_(max_preceding_length),
        max_following_length_(max_following_length) {}

  const TipSurroundingTextInfo& result() const { return result_; }

 private:
  STDMETHODIMP DoEditSession(TfEditCookie edit_cookie) override {
    HRESULT result = S_OK;
    {
      wil::com_ptr_nothrow<ITfCompositionView> composition_view =
          TipCompositionUtil::GetCompositionView(context_.get(), edit_cookie);
      result_.in_composition = !!composition_view;
    }

    wil::com_ptr_nothrow<ITfRange> selected_range;
    {
      result = TipRangeUtil::GetDefaultSelection(context_.get(), edit_cookie,
                                                 &selected_range, nullptr);
      if (FAILED(result)) {
        return result;
      }

      // Inspect the current selection's InputScope in this same synchronous
      // read edit session, before retrieving any selected/preceding/following
      // text. This avoids relying on the asynchronous focus-scope cache.
      std::vector<InputScope> input_scopes;
      if (SUCCEEDED(TipRangeUtil::GetInputScopes(
              selected_range.get(), edit_cookie, &input_scopes,
              &result_.scope_value_read_failed))) {
        result_.SetInputScopes(input_scopes);
        if (result_.is_password_input_scope) {
          return S_OK;
        }
      }

      if (retrieve_selected_text_) {
        result = TipRangeUtil::GetText(selected_range.get(), edit_cookie,
                                       &result_.selected_text);
        result_.has_selected_text = SUCCEEDED(result);
      }

      // For reconversion, the active selection end should be moved to the
      // front character.  Do not call SetSelection for an empty selection.
      // Some TSF hosts (notably Gecko) treat even a no-op SetSelection during
      // key handling as evidence that the IME processed the physical key.
      // Avoid a no-op selection update: some hosts treat it as handling the
      // physical key even when there is no selection to reconvert.
      const bool should_move_anchor =
          TipSurroundingTextUtil::ShouldMoveAnchorForReconversion(
              move_anchor_, retrieve_selected_text_, result_);
      if (should_move_anchor) {
        result = TipRangeUtil::SetSelection(context_.get(), edit_cookie,
                                            selected_range.get(), TF_AE_START);
        if (FAILED(result)) {
          return result;
        }
      }
    }

    const TF_HALTCOND halt_cond = {nullptr, TF_ANCHOR_START, TF_HF_OBJECT};

    if (max_preceding_length_ > 0) {
      wil::com_ptr_nothrow<ITfRange> preceding_range;
      LONG preceding_range_shifted = 0;
      if (SUCCEEDED(selected_range->Clone(&preceding_range)) &&
          SUCCEEDED(preceding_range->Collapse(edit_cookie, TF_ANCHOR_START)) &&
          SUCCEEDED(preceding_range->ShiftStart(
              edit_cookie, -max_preceding_length_, &preceding_range_shifted,
              &halt_cond))) {
        HRESULT result = TipRangeUtil::GetText(
            preceding_range.get(), edit_cookie, &result_.preceding_text);
        result_.has_preceding_text = SUCCEEDED(result);
      }
    }

    if (max_following_length_ > 0) {
      wil::com_ptr_nothrow<ITfRange> following_range;
      LONG following_range_shifted = 0;
      if (SUCCEEDED(selected_range->Clone(&following_range)) &&
          SUCCEEDED(following_range->Collapse(edit_cookie, TF_ANCHOR_END)) &&
          SUCCEEDED(following_range->ShiftEnd(
              edit_cookie, max_following_length_, &following_range_shifted,
              &halt_cond))) {
        HRESULT result = TipRangeUtil::GetText(
            following_range.get(), edit_cookie, &result_.following_text);
        result_.has_following_text = SUCCEEDED(result);
      }
    }

    return S_OK;
  }

  wil::com_ptr_nothrow<ITfContext> context_;
  TipSurroundingTextInfo result_;
  bool move_anchor_;
  bool retrieve_selected_text_;
  int max_preceding_length_;
  int max_following_length_;
};

class PrecedingTextDeleter final : public TipComImplements<ITfEditSession> {
 public:
  PrecedingTextDeleter(wil::com_ptr_nothrow<ITfContext> context,
                       size_t num_characters_in_codepoint)
      : context_(std::move(context)),
        num_characters_in_codepoint_(num_characters_in_codepoint) {}

 private:
  STDMETHODIMP DoEditSession(TfEditCookie edit_cookie) override {
    HRESULT result = S_OK;

    wil::com_ptr_nothrow<ITfRange> selected_range;
    result = TipRangeUtil::GetDefaultSelection(context_.get(), edit_cookie,
                                               &selected_range, nullptr);
    if (FAILED(result)) {
      return result;
    }

    const TF_HALTCOND halt_cond = {nullptr, TF_ANCHOR_START, 0};

    wil::com_ptr_nothrow<ITfRange> preceding_range;
    if (FAILED(selected_range->Clone(&preceding_range))) {
      return E_FAIL;
    }
    if (FAILED(preceding_range->Collapse(edit_cookie, TF_ANCHOR_START))) {
      return E_FAIL;
    }

    // If all the characters are surrogate-pair, |num_characters_in_codepoint_|
    // * 2 is required.
    if (num_characters_in_codepoint_ >= kMaxCharacterLength) {
      return E_UNEXPECTED;
    }
    const LONG initial_offset_utf16 =
        -static_cast<LONG>(num_characters_in_codepoint_) * 2;
    LONG preceding_range_shifted = 0;
    if (FAILED(preceding_range->ShiftStart(edit_cookie, initial_offset_utf16,
                                           &preceding_range_shifted,
                                           &halt_cond))) {
      return E_FAIL;
    }
    std::wstring total_string;
    if (FAILED(TipRangeUtil::GetText(preceding_range.get(), edit_cookie,
                                     &total_string))) {
      return E_FAIL;
    }
    if (total_string.empty()) {
      return E_FAIL;
    }

    size_t len_in_utf16 = 0;
    if (!TipSurroundingTextUtil::MeasureCharactersBackward(
            total_string, num_characters_in_codepoint_, &len_in_utf16)) {
      return E_FAIL;
    }

    const LONG final_offset = total_string.size() - len_in_utf16;
    if (FAILED(preceding_range->ShiftStart(
            edit_cookie, final_offset, &preceding_range_shifted, &halt_cond))) {
      return E_FAIL;
    }
    if (final_offset != preceding_range_shifted) {
      return E_FAIL;
    }
    if (FAILED(preceding_range->SetText(edit_cookie, 0, L"", 0))) {
      return E_FAIL;
    }

    return S_OK;
  }

  wil::com_ptr_nothrow<ITfContext> context_;
  size_t num_characters_in_codepoint_;
};

bool GetSurroundingTextImm32(ITfContext* context,
                             ReconvertString::RequestType request_type,
                             TipSurroundingTextInfo* info) {
  wil::com_ptr_nothrow<ITfContextView> context_view;
  if (FAILED(context->GetActiveView(&context_view))) {
    return false;
  }
  if (context_view == nullptr) {
    return false;
  }
  HWND attached_window = nullptr;
  if (FAILED(context_view->GetWnd(&attached_window))) {
    return false;
  }

  UniqueReconvertString reconvert_string =
      ReconvertString::Request(attached_window, request_type);
  if (!reconvert_string) {
    return false;
  }

  std::optional<ReconvertString::Strings> ss = reconvert_string->Decompose();
  if (!ss.has_value()) {
    return false;
  }
  info->in_composition = false;
  info->used_legacy_imm32_fallback = true;
  info->has_preceding_text = true;
  info->preceding_text.assign(ss->preceding_text.begin(),
                              ss->preceding_text.end());
  info->has_selected_text = true;
  info->selected_text =
      StrCatW(ss->preceding_composition, ss->target, ss->following_composition);
  info->has_following_text = true;
  info->following_text.assign(ss->following_text.begin(),
                              ss->following_text.end());

  return true;
}

}  // namespace

bool TipSurroundingText::Get(TipTextService* text_service, ITfContext* context,
                             TipSurroundingTextInfo* info) {
  if (info == nullptr) {
    return false;
  }
  *info = TipSurroundingTextInfo();

  // Surrounding text retrieval through TSF APIs should be performed only with
  // the full context.
  wil::com_ptr_nothrow<ITfContext> full_context(
      TipTransitoryExtension::AsFullContext(context));
  if (full_context == nullptr) {
    // Legacy IMM32-based editors fall into this category.
    // Try to retrieve surrounding text through IMR_DOCUMENTFEED as a fallback.
    return GetSurroundingTextImm32(
        context, ReconvertString::RequestType::kDocumentFeed, info);
  }

  auto updater = MakeComPtr<SurroudingTextUpdater>(
      full_context, false, true, kDefaultMaxSurroundingLength,
      kDefaultMaxSurroundingLength);

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = full_context->RequestEditSession(
      text_service->GetClientID(), updater.get(), TF_ES_SYNC | TF_ES_READ,
      &edit_session_result);
  if (FAILED(hr) || FAILED(edit_session_result)) {
    return false;
  }

  *info = updater->result();
  return true;
}

bool TipSurroundingText::GetForZenzContext(
    TipTextService* text_service, ITfContext* context,
    size_t max_preceding_length, size_t max_following_length,
    TipSurroundingTextInfo* info) {
  if (info == nullptr) {
    return false;
  }
  *info = TipSurroundingTextInfo();

  wil::com_ptr_nothrow<ITfContext> full_context(
      TipTransitoryExtension::AsFullContext(context));
  if (full_context == nullptr) {
    // Zenz deliberately does not use the legacy IMM32 document-feed path.
    return false;
  }

  const int preceding_limit =
      max_preceding_length > static_cast<size_t>(kMaxCharacterLength)
          ? kMaxCharacterLength
          : static_cast<int>(max_preceding_length);
  const int following_limit =
      max_following_length > static_cast<size_t>(kMaxCharacterLength)
          ? kMaxCharacterLength
          : static_cast<int>(max_following_length);
  auto updater = MakeComPtr<SurroudingTextUpdater>(
      full_context, false, false, preceding_limit, following_limit);

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = full_context->RequestEditSession(
      text_service->GetClientID(), updater.get(), TF_ES_SYNC | TF_ES_READ,
      &edit_session_result);
  if (FAILED(hr) || FAILED(edit_session_result)) {
    return false;
  }

  *info = updater->result();
  return true;
}

bool PrepareForReconversionTSF(TipTextService* text_service,
                               ITfContext* context,
                               TipSurroundingTextInfo* info) {
  // Reconversion through TSF APIs should be performed only with the full
  // context.
  wil::com_ptr_nothrow<ITfContext> full_context(
      TipTransitoryExtension::AsFullContext(context));
  if (full_context == nullptr) {
    return false;
  }

  // When RequestEditSession fails, it does not maintain the reference count.
  // So we need to ensure that AddRef/Release should be called at least once
  // per object.
  auto updater = MakeComPtr<SurroudingTextUpdater>(
      full_context, true, true, kDefaultMaxSurroundingLength,
      kDefaultMaxSurroundingLength);

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = full_context->RequestEditSession(
      text_service->GetClientID(), updater.get(), TF_ES_SYNC | TF_ES_READWRITE,
      &edit_session_result);
  if (FAILED(hr)) {
    return false;
  }
  if (FAILED(edit_session_result)) {
    return false;
  }

  *info = updater->result();
  return true;
}

bool TipSurroundingText::PrepareForExplicitSelectionReconversionFromIme(
    TipTextService* text_service, ITfContext* context,
    TipSurroundingTextInfo* info) {
  if (info == nullptr) {
    return false;
  }
  *info = TipSurroundingTextInfo();
  // IMR_RECONVERTSTRING can return text near the caret without a selection.
  // Only a successful full-TSF range read can authorize Space reconversion.
  return PrepareForReconversionTSF(text_service, context, info);
}

bool TipSurroundingText::PrepareForReconversionFromIme(
    TipTextService* text_service, ITfContext* context,
    TipSurroundingTextInfo* info, bool* need_async_reconversion) {
  if (info == nullptr) {
    return false;
  }
  if (need_async_reconversion == nullptr) {
    return false;
  }
  *info = TipSurroundingTextInfo();
  *need_async_reconversion = false;
  if (PrepareForReconversionTSF(text_service, context, info)) {
    return true;
  }
  if (!GetSurroundingTextImm32(
          context, ReconvertString::RequestType::kReconvertString, info)) {
    // Certain apps such as Excel do start reconversions by using
    // ITfFnReconversion protocol upon receiving IMR_RECONVERTSTRING message,
    // even though they return 0 (== failure) to the message.
    // See https://github.com/google/mozc/issues/1384 for details.
    // In this sense, seeing failure here is still a necessary step to support
    // reconversions in such apps. We just need to wait for the app to call into
    // TipReconvertFunction::Reconvert later.
    return false;
  }
  // IMM32-like reconversion requires async edit session.
  *need_async_reconversion = true;
  return true;
}

bool TipSurroundingText::DeletePrecedingText(
    TipTextService* text_service, ITfContext* context,
    size_t num_characters_to_be_deleted_in_codepoint) {
  // Surrounding text deletion through TSF APIs should be performed only with
  // the full context.
  wil::com_ptr_nothrow<ITfContext> full_context(
      TipTransitoryExtension::AsFullContext(context));
  if (full_context == nullptr) {
    return false;
  }

  // When RequestEditSession fails, it does not maintain the reference count.
  // So we need to ensure that AddRef/Release should be called at least once
  // per object.
  auto edit_session = MakeComPtr<PrecedingTextDeleter>(
      full_context, num_characters_to_be_deleted_in_codepoint);

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = full_context->RequestEditSession(
      text_service->GetClientID(), edit_session.get(),
      TF_ES_SYNC | TF_ES_READWRITE, &edit_session_result);
  if (FAILED(hr)) {
    return false;
  }
  if (FAILED(edit_session_result)) {
    return false;
  }
  return true;
}

void TipSurroundingTextInfo::SetInputScopes(
    const std::vector<InputScope>& input_scopes) {
  const bool sensitive = HasSensitiveOrUnsupportedScope(input_scopes);
  if (sensitive) {
    scope_status = ScopeStatus::kRestricted;
  } else {
    scope_status = input_scopes.empty() ? ScopeStatus::kUnspecified
                                        : ScopeStatus::kOrdinary;
  }
  typing_sound_scope_blocked = sensitive;
  allows_empty_context = !input_scopes.empty() && !sensitive;
  // Missing or ambiguous scopes cannot authorize local dictionary access.
  local_lexicon_normal_input =
      !sensitive && input_scopes.size() == 1 &&
      (input_scopes.front() == IS_DEFAULT || input_scopes.front() == IS_TEXT ||
       input_scopes.front() == IS_CHAT);
  is_private_input_scope =
      TipSurroundingTextUtil::ContainsPrivateInputScope(input_scopes);
  is_password_input_scope =
      TipSurroundingTextUtil::ContainsPasswordInputScope(input_scopes);
}

bool TipSurroundingTextInfo::CanCheckMitsumePreedit(
    const std::vector<InputScope>& cached_scopes) const {
  if (!scope_value_read_failed || scope_status != ScopeStatus::kUnavailable ||
      used_legacy_imm32_fallback || is_password_input_scope ||
      is_private_input_scope || HasSensitiveOrUnsupportedScope(cached_scopes) ||
      !has_selected_text || !selected_text.empty() || !has_following_text ||
      !following_text.empty() || !has_preceding_text) {
    return false;
  }
  // Require an empty start. During our own composition Session must match
  // the whole preceding string against the previous visible preedit.
  return in_composition ? !preceding_text.empty() : preceding_text.empty();
}

bool TipSurroundingTextInfo::AllowsMitsume() const {
  if (used_legacy_imm32_fallback || !has_preceding_text ||
      is_private_input_scope || is_password_input_scope ||
      scope_status == ScopeStatus::kUnavailable ||
      scope_status == ScopeStatus::kRestricted) {
    return false;
  }
  // During composition the selection can include our own preedit. The
  // server must already have an eligible start and match the displayed text.
  if (in_composition) return true;
  const bool no_selection = has_selected_text && selected_text.empty();
  if (scope_status == ScopeStatus::kUnspecified && !no_selection) return false;
  if (!preceding_text.empty()) return true;
  // A blank start requires a successful generic read, including the empty
  // selection. No separate AI read or explicit InputScope is necessary.
  return has_following_text && (!following_text.empty() || no_selection);
}

bool TipSurroundingTextUtil::VerifiedEmptySurroundings(
    const TipSurroundingTextInfo& generic,
    const TipSurroundingTextInfo& extended) {
  const auto empty = [](const TipSurroundingTextInfo& info) {
    return info.allows_empty_context && !info.used_legacy_imm32_fallback &&
           !info.in_composition && !info.is_private_input_scope &&
           !info.is_password_input_scope && info.has_preceding_text &&
           info.preceding_text.empty() && info.has_following_text &&
           info.following_text.empty();
  };
  return generic.has_selected_text && generic.selected_text.empty() &&
         empty(generic) && empty(extended);
}

bool TipSurroundingTextUtil::ContainsEmbeddedObject(
    const std::wstring_view text) {
  return text.find(static_cast<wchar_t>(TS_CHAR_EMBEDDED)) !=
         std::wstring_view::npos;
}

bool TipSurroundingTextUtil::HasExplicitlySelectedTextForReconversion(
    const TipSurroundingTextInfo& info) {
  return info.has_selected_text && !info.selected_text.empty() &&
         !info.used_legacy_imm32_fallback;
}

bool TipSurroundingTextUtil::ShouldMoveAnchorForReconversion(
    const bool move_anchor, const bool retrieve_selected_text,
    const TipSurroundingTextInfo& info) {
  if (!move_anchor) {
    return false;
  }
  if (!retrieve_selected_text) {
    return true;
  }
  return info.has_selected_text && !info.selected_text.empty() &&
         !ContainsEmbeddedObject(info.selected_text);
}

bool TipSurroundingTextUtil::BlocksTypingSound(
    const std::vector<InputScope>& input_scopes) {
  // Preserve the previous veto for every explicit disallowed scope. An
  // unavailable or empty scope list is no longer a reason to suppress audio.
  return HasSensitiveOrUnsupportedScope(input_scopes);
}

bool TipSurroundingTextUtil::ContainsPasswordInputScope(
    const std::vector<InputScope>& input_scopes) {
  for (const InputScope input_scope : input_scopes) {
    if (input_scope == IS_PASSWORD) {
      return true;
    }
  }
  return false;
}

bool TipSurroundingTextUtil::ContainsPrivateInputScope(
    const std::vector<InputScope>& input_scopes) {
  for (const InputScope input_scope : input_scopes) {
    if (input_scope == IS_PRIVATE) {
      return true;
    }
  }
  return false;
}

bool TipSurroundingTextUtil::MeasureCharactersBackward(
    const std::wstring_view text, const size_t characters_in_codepoint,
    size_t* characters_in_utf16) {
  if (characters_in_utf16 == nullptr) {
    return false;
  }
  *characters_in_utf16 = 0;

  // Count characters from the end of |text| with taking surrogate pair into
  // consideration. Finally, we will find that |num_char_in_codepoint|
  // characters consist of |checked_len_in_utf16| UTF16 elements.
  size_t checked_len_in_utf16 = 0;
  size_t num_char_in_codepoint = 0;
  while (true) {
    if (num_char_in_codepoint >= characters_in_codepoint) {
      break;
    }
    if (checked_len_in_utf16 + 1 > text.size()) {
      break;
    }
    ++checked_len_in_utf16;
    const size_t index_low = text.size() - checked_len_in_utf16;
    if (IS_LOW_SURROGATE(text[index_low])) {
      if (checked_len_in_utf16 + 1 <= text.size()) {
        const size_t index_high = text.size() - checked_len_in_utf16 - 1;
        if (IS_HIGH_SURROGATE(text[index_high])) {
          ++checked_len_in_utf16;
        }
      }
    }
    ++num_char_in_codepoint;
  }

  if (num_char_in_codepoint != characters_in_codepoint) {
    return false;
  }
  *characters_in_utf16 = checked_len_in_utf16;
  return true;
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc

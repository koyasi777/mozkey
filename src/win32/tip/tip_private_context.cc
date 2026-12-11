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

#include "win32/tip/tip_private_context.h"

#include <msctf.h>

#include <memory>

#include "client/client.h"
#include "client/client_interface.h"
#include "protocol/commands.pb.h"
#include "win32/base/config_snapshot.h"
#include "win32/base/deleter.h"
#include "win32/base/input_state.h"
#include "win32/base/keyboard.h"
#include "win32/base/surrogate_pair_observer.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_ui_element_manager.h"

namespace mozc {
namespace win32 {
namespace tsf {

using ::mozc::client::ClientFactory;
using ::mozc::client::ClientInterface;
using ::mozc::commands::Capability;
using ::mozc::commands::Output;

class TipPrivateContext::InternalState {
 public:
  InternalState() : client_(ClientFactory::NewClient()) {}
  std::unique_ptr<client::ClientInterface> client_;
  SurrogatePairObserver surrogate_pair_observer_;
  commands::Output last_output_;
  TipZenzContextRequestState zenz_context_request_state_;
  WritingDirection composition_writing_direction_ =
      WritingDirection::kUnknown;
  bool pending_roman_display_sample_attempted_ = false;
  bool pending_roman_display_surface_uniform_ = false;
  bool pending_roman_display_retry_allowed_ = false;
  COLORREF pending_roman_text_color_ = RGB(0, 0, 0);
  COLORREF pending_roman_background_color_ = RGB(0, 0, 0);
  VirtualKey last_down_key_;
  bool has_pending_mode_indicator_key_ = false;
  KeyInformation pending_mode_indicator_key_ = 0;
  bool pending_mode_indicator_shown_on_test_key_ = false;
  InputBehavior input_behavior_;
  TipUiElementManager ui_element_manager_;
  VKBackBasedDeleter deleter_;
};

TipPrivateContext::TipPrivateContext()
    : state_(std::make_unique<InternalState>()) {
  EnsureInitialized();
}

TipPrivateContext::~TipPrivateContext() = default;

ClientInterface* TipPrivateContext::GetClient() {
  return state_->client_.get();
}

void TipPrivateContext::EnsureInitialized() {
  if (!state_->input_behavior_.initialized) {
    state_->client_->Reset();

    Capability capability;
    capability.set_text_deletion(Capability::DELETE_PRECEDING_TEXT);
    state_->client_->set_client_capability(capability);
  }

  // Try to reflect the current config to the IME behavior.
  ConfigSnapshot::Info snapshot;
  if (ConfigSnapshot::Get(&snapshot)) {
    auto* behavior = &state_->input_behavior_;
    behavior->prefer_kana_input = snapshot.use_kana_input;
    behavior->use_romaji_key_to_toggle_input_style =
        snapshot.use_keyboard_to_change_preedit_method;
    behavior->use_mode_indicator = snapshot.use_mode_indicator;
    behavior->use_mode_indicator_on_focus = snapshot.use_mode_indicator_on_focus;
    behavior->direct_mode_keys = snapshot.direct_mode_keys;
    behavior->direct_mode_ime_off_keys = snapshot.direct_mode_ime_off_keys;
    behavior->active_mode_ime_on_keys = snapshot.active_mode_ime_on_keys;
    behavior->initialized = true;
  }
}

SurrogatePairObserver* TipPrivateContext::GetSurrogatePairObserver() {
  return &state_->surrogate_pair_observer_;
}

TipUiElementManager* TipPrivateContext::GetUiElementManager() {
  return &state_->ui_element_manager_;
}

VKBackBasedDeleter* TipPrivateContext::GetDeleter() {
  return &state_->deleter_;
}

const Output& TipPrivateContext::last_output() const {
  return state_->last_output_;
}

Output* TipPrivateContext::mutable_last_output() {
  return &state_->last_output_;
}

TipZenzContextRequestState*
TipPrivateContext::mutable_zenz_context_request_state() {
  return &state_->zenz_context_request_state_;
}

const VirtualKey& TipPrivateContext::last_down_key() const {
  return state_->last_down_key_;
}

VirtualKey* TipPrivateContext::mutable_last_down_key() {
  return &state_->last_down_key_;
}

void TipPrivateContext::SetPendingModeIndicatorKey(KeyInformation key) {
  state_->has_pending_mode_indicator_key_ = true;
  state_->pending_mode_indicator_key_ = key;
  state_->pending_mode_indicator_shown_on_test_key_ = false;
}

void TipPrivateContext::ClearPendingModeIndicatorKey() {
  state_->has_pending_mode_indicator_key_ = false;
  state_->pending_mode_indicator_key_ = 0;
  state_->pending_mode_indicator_shown_on_test_key_ = false;
}

bool TipPrivateContext::IsPendingModeIndicatorKey(KeyInformation key) const {
  return state_->has_pending_mode_indicator_key_ &&
         state_->pending_mode_indicator_key_ == key;
}

void TipPrivateContext::MarkPendingModeIndicatorShownOnTestKey() {
  if (state_->has_pending_mode_indicator_key_) {
    state_->pending_mode_indicator_shown_on_test_key_ = true;
  }
}

bool TipPrivateContext::IsPendingModeIndicatorShownOnTestKey() const {
  return state_->has_pending_mode_indicator_key_ &&
         state_->pending_mode_indicator_shown_on_test_key_;
}

const InputBehavior& TipPrivateContext::input_behavior() const {
  return state_->input_behavior_;
}

InputBehavior* TipPrivateContext::mutable_input_behavior() {
  return &state_->input_behavior_;
}

WritingDirection TipPrivateContext::composition_writing_direction() const {
  return state_->composition_writing_direction_;
}

void TipPrivateContext::SetCompositionWritingDirection(
    WritingDirection direction) {
  state_->composition_writing_direction_ = direction;
}

void TipPrivateContext::ClearCompositionWritingDirection() {
  state_->composition_writing_direction_ = WritingDirection::kUnknown;
}

void TipPrivateContext::SetPendingRomanDisplayColors(
    const COLORREF text_color, const COLORREF background_color,
    const bool surface_uniform, const bool retry_allowed) {
  state_->pending_roman_text_color_ = text_color;
  state_->pending_roman_background_color_ = background_color;
  state_->pending_roman_display_surface_uniform_ = surface_uniform;
  state_->pending_roman_display_retry_allowed_ = retry_allowed;
  state_->pending_roman_display_sample_attempted_ = true;
}

void TipPrivateContext::SetPendingRomanDisplayColorsUnavailable(
    const bool retry_allowed) {
  state_->pending_roman_display_surface_uniform_ = false;
  state_->pending_roman_display_retry_allowed_ = retry_allowed;
  state_->pending_roman_display_sample_attempted_ = true;
}

bool TipPrivateContext::GetPendingRomanDisplayColors(
    COLORREF* text_color, COLORREF* background_color,
    bool* surface_uniform, bool* retry_allowed) const {
  if (!state_->pending_roman_display_sample_attempted_ ||
      text_color == nullptr || background_color == nullptr ||
      surface_uniform == nullptr || retry_allowed == nullptr) {
    return false;
  }
  *text_color = state_->pending_roman_text_color_;
  *background_color = state_->pending_roman_background_color_;
  *surface_uniform = state_->pending_roman_display_surface_uniform_;
  *retry_allowed = state_->pending_roman_display_retry_allowed_;
  return true;
}

void TipPrivateContext::ClearPendingRomanDisplayColors() {
  state_->pending_roman_display_sample_attempted_ = false;
  state_->pending_roman_display_surface_uniform_ = false;
  state_->pending_roman_display_retry_allowed_ = false;
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc

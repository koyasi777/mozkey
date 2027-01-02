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

#ifndef MOZC_UNIX_IBUS_PROPERTY_HANDLER_H_
#define MOZC_UNIX_IBUS_PROPERTY_HANDLER_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "client/client.h"
#include "protocol/commands.pb.h"
#include "unix/common/usage_pages.h"
#include "unix/ibus/ibus_header.h"
#include "unix/ibus/ibus_wrapper.h"
#include "unix/ibus/message_translator.h"

namespace mozc {
namespace ibus {

class PropertyHandler {
 public:
  // This class takes the ownership of translator, but not client.
  PropertyHandler(std::unique_ptr<MessageTranslatorInterface> translator,
                  bool is_active_on_launch, client::ClientInterface* client);
  ~PropertyHandler();

  // The override only adds a missing vertical hint. A new input focus must
  // neither inherit the setting nor accept its predecessor's menu events.
  void BeginFocus(bool allow_override);
  bool ForceVertical() const { return force_vertical_; }
  bool ManualConversion() const { return manual_conversion_; }
  bool SetFocusOption(IbusEngineWrapper* engine, const char* name, uint state);

  // Registers current properties into engine.
  void Register(IbusEngineWrapper* engine);

  // Property keys are single-use handles, never command data.
  void SetCandidateActions(IbusEngineWrapper* engine,
                           std::vector<commands::SessionCommand> commands,
                           unix_frontend::UsagePages usage = {},
                           std::string preview = {},
                           std::vector<std::string> reading = {});
  // The reading, menu and usage pages share a single IBus auxiliary line.
  // An empty preview restores the hidden state, including in renderer mode.
  void UpdateAuxiliaryText(IbusEngineWrapper* engine, const std::string& text,
                           std::string delayed_preview = {}, guint delay = 0);
  // No result passes the key through. An empty handle consumes a local UI
  // operation. Other handles go through the native property dispatcher.
  std::optional<std::string> CandidateKey(IbusEngineWrapper* engine, uint sym);
  bool ProcessDetailAction(IbusEngineWrapper* engine, const char* key);
  std::optional<commands::SessionCommand> TakeCandidateAction(
      IbusEngineWrapper* engine, const char* key);

  void ResetContentType(IbusEngineWrapper* engine);
  void UpdateContentType(IbusEngineWrapper* engine, uint purpose);

  // Update properties.
  void Update(IbusEngineWrapper* engine, const commands::Output& output);

  // Returns true only for a successful mode change. The caller must
  // apply its full result (including any commit) through the normal UI path.
  bool ProcessPropertyActivate(const char* property_name, uint property_state,
                               const commands::Context& context,
                               commands::Output* output);

  // Following two methods represent two aspects of an IME state.
  // * (activated, disabled) == (false, false)
  //     This is the state so-called "IME is off". However, an IME is expected
  //     to monitor keyevents that are assigned to DirectMode. A user should be
  //     able to turn on the IME by using shortcut or GUI menu.
  // * (activated, disabled) == (false, true)
  //     This is a state where an IME is expected to do nothing. A user should
  //     be unable to turn on the IME by using shortcut nor GUI menu. This state
  //     is used mainly on the password field. IME becomes to be "turned-off"
  //     once |disabled| state is flipped to false.
  // * (activated, disabled) == (true, false)
  //     This is the state so-called "IME is on". A user should be able to turn
  //     off the IME by using shortcut or GUI menu.
  // * (activated, disabled) == (true, true)
  //     This is the state where an IME is expected to do nothing. A user should
  //     be unable to turn on the IME by using shortcut nor GUI menu. This state
  //     is used mainly on the password field. IME becomes to be "turned-on"
  //     once |disabled| state is flipped to false.
  bool IsActivated() const;
  commands::CompositionMode VisibleMode() const {
    return is_activated_ ? visible_mode_ : commands::DIRECT;
  }
  void ShowMode(IbusEngineWrapper* engine, const char* label, guint duration);
  bool IsDisabled() const;

  // Returns original composition mode before.
  commands::CompositionMode GetOriginalCompositionMode() const;

 private:
  void UpdateContentTypeImpl(IbusEngineWrapper* engine, bool disabled);
  // Appends composition properties into panel
  void AppendCompositionPropertyToPanel();
  // Appends tool properties into panel
  void AppendToolPropertyToPanel();
  // Appends switch properties into panel
  void UpdateCompositionModeIcon(
      IbusEngineWrapper* engine,
      commands::CompositionMode new_composition_mode);

  struct MenuAction {
    std::string key;
    commands::SessionCommand command;
  };
  struct DetailAction {
    std::string key;
    int page;  // Dictionary page, reading, or the original auxiliary text.
  };
  bool RegisterCandidateMenu(IbusEngineWrapper* engine, int page);
  std::vector<MenuAction> actions_;
  std::vector<DetailAction> detail_actions_;
  unix_frontend::UsagePages usage_;
  std::string preview_;
  std::vector<std::string> reading_;
  bool auxiliary_visible_ = false;
  // Exactly one timer owns the line. A delayed preview is part of the
  // candidate page. A mode notification instead expires to a hidden line.
  void ScheduleAuxiliary(IbusEngineWrapper* engine, guint duration);
  void CancelAuxiliaryTimer();
  void DisplayAuxiliaryText(IbusEngineWrapper* engine, const std::string& text);
  guint auxiliary_timeout_ = 0;
  std::string pending_preview_;
  bool keyboard_menu_ = false;
  int detail_page_ = -1;
  void RegisterProperties(IbusEngineWrapper* engine,
                          IbusPropertyWrapper* candidate_menu = nullptr);
  IbusPropertyWrapper WritingProperty() const;
  IbusPropertyWrapper ManualProperty() const;
  std::string writing_key_;
  std::string manual_key_;
  bool manual_conversion_ = false;
  bool force_vertical_ = false;
  IbusPropertyWrapper prop_composition_mode_;
  IbusPropertyWrapper prop_mozc_tool_;
  client::ClientInterface* client_;
  std::unique_ptr<MessageTranslatorInterface> translator_;
  // Shift-ASCII may temporarily change the panel mode while the logical
  // keyboard mode remains Japanese (Status::comeback_mode).
  commands::CompositionMode original_composition_mode_;
  commands::CompositionMode visible_mode_ = commands::HIRAGANA;
  bool is_activated_;
  bool is_disabled_;
};

}  // namespace ibus
}  // namespace mozc
#endif  // MOZC_UNIX_IBUS_PROPERTY_HANDLER_H_

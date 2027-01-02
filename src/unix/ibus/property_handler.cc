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

#include "unix/ibus/property_handler.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/escaping.h"
#include "base/const.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "client/client.h"  // For client interface
#include "protocol/commands.pb.h"
#include "unix/common/candidate_click.h"
#include "unix/ibus/candidate_menu.h"
#include "unix/ibus/ibus_header.h"
#include "unix/ibus/ibus_wrapper.h"
#include "unix/ibus/message_translator.h"
#include "unix/ibus/path_util.h"

namespace mozc {
namespace ibus {

namespace {

const char* CandidateLabel(const commands::SessionCommand& command) {
  using Cmd = commands::SessionCommand;
  switch (command.type()) {
    case Cmd::PIN_CANDIDATE:
      return "Pin candidate";
    case Cmd::UNPIN_CANDIDATE:
      return "Unpin candidate";
    case Cmd::DELETE_CANDIDATE_FROM_HISTORY:
      return "Remove from history";
    case Cmd::SUPPRESS_CANDIDATE:
      return "Hide this candidate";
    default:
      return nullptr;
  }
}

// A key for MozcEngineProperty used by g_object_data.
constexpr char kMozcEnginePropertyKey[] = "ibus-mozc-aux-data";

// Icon path for MozcTool
constexpr char kMozcToolIconPath[] = "tool.png";

struct MozcEngineProperty {
  commands::CompositionMode composition_mode;
  const char* key;    // IBus property key for the mode.
  const char* label;  // text for the radio menu (ibus-anthy compatible).
  const char* label_for_panel;  // text for the language panel.
  const char* icon;
};

// The list of properties used in ibus-mozc.
constexpr MozcEngineProperty kMozcEngineProperties[] = {
    {
        commands::DIRECT,
        "InputMode.Direct",
        "Direct input",
        "A",
        "direct.png",
    },
    {
        commands::HIRAGANA,
        "InputMode.Hiragana",
        "Hiragana",
        "あ",
        "hiragana.png",
    },
    {
        commands::FULL_KATAKANA,
        "InputMode.Katakana",
        "Katakana",
        "ア",
        "katakana_full.png",
    },
    {
        commands::HALF_ASCII,
        "InputMode.Latin",
        "Latin",
        "_A",
        "alpha_half.png",
    },
    {
        commands::FULL_ASCII,
        "InputMode.WideLatin",
        "Wide Latin",
        "Ａ",
        "alpha_full.png",
    },
    {
        commands::HALF_KATAKANA,
        "InputMode.HalfWidthKatakana",
        "Half width katakana",
        "_ｱ",
        "katakana_half.png",
    },
};

struct MozcEngineToolProperty {
  const char* key;    // IBus property key for the MozcTool.
  const char* mode;   // command line passed as --mode=
  const char* label;  // text for the menu.
  const char* icon;   // icon
};

constexpr MozcEngineToolProperty kMozcEngineToolProperties[] = {
    {
        "Tool.ConfigDialog",
        "config_dialog",
        "Properties",
        "properties.png",
    },
    {
        "Tool.DictionaryTool",
        "dictionary_tool",
        "Dictionary Tool",
        "dictionary.png",
    },
    {
        "Tool.WordRegisterDialog",
        "word_register_dialog",
        "Add Word",
        "word_register.png",
    },
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
    {
        "Tool.DictionaryCostInspector",
        "dictionary_cost_inspector",
        "Dictionary Cost Inspector",
        "dictionary.png",
    },
    {
        "Tool.EnglishSpellingDictionary",
        "english_spelling_dictionary",
        "English Spelling Dictionary",
        "dictionary.png",
    },
#endif
    {
        "Tool.AboutDialog",
        "about_dialog",
#ifdef GOOGLE_JAPANESE_INPUT_BUILD
        "About Mozc",
#else   // GOOGLE_JAPANESE_INPUT_BUILD
        "About Mozkey",
#endif  // GOOGLE_JAPANESE_INPUT_BUILD
        nullptr,
    },
};

constexpr commands::CompositionMode kImeOffCompositionMode = commands::DIRECT;

// Returns true if mozc_tool is installed.
bool IsMozcToolAvailable() {
  if (absl::Status s = FileUtil::FileExists(SystemUtil::GetToolPath());
      !s.ok()) {
    LOG(ERROR) << s;
    return false;
  }
  return true;
}

}  // namespace

PropertyHandler::PropertyHandler(
    std::unique_ptr<MessageTranslatorInterface> translator,
    bool is_active_on_launch, client::ClientInterface* client)
    : prop_composition_mode_(nullptr),
      prop_mozc_tool_(nullptr),
      client_(client),
      translator_(std::move(translator)),
      original_composition_mode_(commands::HIRAGANA),
      is_activated_(is_active_on_launch),
      is_disabled_(false) {
  commands::SessionCommand command;
  if (is_activated_) {
    command.set_type(commands::SessionCommand::TURN_ON_IME);
  } else {
    command.set_type(commands::SessionCommand::TURN_OFF_IME);
  }
  command.set_composition_mode(original_composition_mode_);
  commands::Output output;
  if (!client->SendCommand(command, &output)) {
    LOG(ERROR) << "SendCommand failed";
  }

  AppendCompositionPropertyToPanel();
  AppendToolPropertyToPanel();
}

PropertyHandler::~PropertyHandler() {
  CancelAuxiliaryTimer();
  prop_composition_mode_.Unref();
  prop_mozc_tool_.Unref();
}

void PropertyHandler::BeginFocus(bool allow_override) {
  force_vertical_ = false;
  writing_key_.clear();
  manual_key_.clear();
  manual_conversion_ = false;
  if (!allow_override) return;
  const auto ticket = unix_frontend::NewPageTicket();
  if (!ticket.empty()) {
    const auto id = absl::BytesToHexString(ticket);
    writing_key_ = "MozkeyVertical." + id;
    manual_key_ = "MozkeyManual." + id;
  }
}

IbusPropertyWrapper PropertyHandler::WritingProperty() const {
  return IbusPropertyWrapper(
      writing_key_, PROP_TYPE_TOGGLE,
      translator_->MaybeTranslate("Force vertical writing"), "",
      force_vertical_ ? PROP_STATE_CHECKED : PROP_STATE_UNCHECKED, nullptr);
}

IbusPropertyWrapper PropertyHandler::ManualProperty() const {
  return IbusPropertyWrapper(
      manual_key_, PROP_TYPE_TOGGLE,
      translator_->MaybeTranslate("Pause live conversion for new readings"), "",
      manual_conversion_ ? PROP_STATE_CHECKED : PROP_STATE_UNCHECKED, nullptr);
}

bool PropertyHandler::SetFocusOption(IbusEngineWrapper* engine,
                                     const char* name, uint state) {
  if (writing_key_.empty() || name == nullptr || IsDisabled() ||
      (state != PROP_STATE_CHECKED && state != PROP_STATE_UNCHECKED)) {
    return false;
  }
  if (manual_key_ == name) {
    manual_conversion_ = state == PROP_STATE_CHECKED;
    auto property = ManualProperty();
    engine->UpdateProperty(&property);
    return true;
  }
  if (writing_key_ != name) return false;
  force_vertical_ = state == PROP_STATE_CHECKED;
  auto property = WritingProperty();
  engine->UpdateProperty(&property);
  return true;
}

void PropertyHandler::RegisterProperties(IbusEngineWrapper* engine,
                                         IbusPropertyWrapper* candidate_menu) {
  // RegisterProperties consumes the floating list (and its temporary items).
  // Mode and tool are independently sunk because they also receive updates.
  IbusPropListWrapper root;
  root.Append(&prop_composition_mode_);
  if (!writing_key_.empty()) {
    auto property = WritingProperty();
    root.Append(&property);
    auto manual = ManualProperty();
    root.Append(&manual);
  }
  if (prop_mozc_tool_.IsInitialized()) root.Append(&prop_mozc_tool_);
  if (candidate_menu) root.Append(candidate_menu);
  engine->RegisterProperties(&root);
}

void PropertyHandler::Register(IbusEngineWrapper* engine) {
  if (!pending_preview_.empty()) CancelAuxiliaryTimer();
  actions_.clear();
  detail_actions_.clear();
  usage_ = {};
  preview_.clear();
  reading_.clear();
  keyboard_menu_ = false;
  detail_page_ = -1;
  RegisterProperties(engine);
}

void PropertyHandler::SetCandidateActions(
    IbusEngineWrapper* engine, std::vector<commands::SessionCommand> commands,
    unix_frontend::UsagePages usage, std::string preview,
    std::vector<std::string> reading) {
  if (!pending_preview_.empty()) CancelAuxiliaryTimer();
  if (commands.empty() && usage.text.empty() && reading.empty()) {
    if (!actions_.empty() || !usage_.text.empty() || !reading_.empty()) {
      Register(engine);
    }
    return;
  }
  actions_.clear();
  for (auto& command : commands) {
    actions_.push_back({{}, std::move(command)});
  }
  usage_ = std::move(usage);
  preview_ = std::move(preview);
  reading_ = std::move(reading);
  if (!RegisterCandidateMenu(engine, -1)) Register(engine);
}

bool PropertyHandler::RegisterCandidateMenu(IbusEngineWrapper* engine,
                                            int page) {
  keyboard_menu_ = false;
  detail_page_ = page;
  // Issue new handles for every action, even when only the usage page
  // changes. Neither property names nor labels contain dictionary text.
  IbusPropListWrapper entries;
  const auto append = [&](const char* label, std::string& key, int number = 0) {
    auto ticket = unix_frontend::NewPageTicket();
    if (ticket.empty()) return false;
    key = "MozkeyCandidate." + absl::BytesToHexString(ticket);
    std::string title = translator_->MaybeTranslate(label);
    if (number) title += " " + std::to_string(number);
    IbusPropertyWrapper item(key, PROP_TYPE_NORMAL, title, "",
                             PROP_STATE_UNCHECKED, nullptr);
    entries.Append(&item);
    return true;
  };
  for (auto& action : actions_) {
    const auto* label = CandidateLabel(action.command);
    if (!label || !append(label, action.key)) return false;
  }
  detail_actions_.clear();
  const auto add_detail = [&](const char* label, int target, int number = 0) {
    detail_actions_.push_back({{}, target});
    return append(label, detail_actions_.back().key, number);
  };
  // Home and End use the same current-page ticket as an adjacent endpoint.
  const auto navigation = [&](int offset, int last, auto destination,
                              const char* previous, const char* next,
                              const char* begin, const char* end) {
    return (offset == 0 || add_detail(previous, destination(offset - 1))) &&
           (offset == last || add_detail(next, destination(offset + 1))) &&
           (offset <= 1 || add_detail(begin, destination(0))) &&
           (offset + 1 >= last || add_detail(end, destination(last)));
  };
  const unix_frontend::SenseIndex index(usage_);
  if (page <= unix_frontend::kReadingView) {
    if (!navigation(unix_frontend::kReadingView - page,
                    static_cast<int>(reading_.size()) - 1,
                    unix_frontend::ReadingView, "Previous reading page",
                    "Next reading page", "First reading page",
                    "Last reading page")) {
      return false;
    }
    if (!add_detail("Close reading", unix_frontend::kPreviewView)) return false;
  } else if (index.Contains(page)) {
    if (!navigation(page - index.first, index.last - index.first,
                    [&](int i) { return index.first + i; },
                    "Previous sense numbers", "Next sense numbers",
                    "First page of sense numbers", "Last page of sense numbers")) {
      return false;
    }
    for (int i = index.Begin(page); i < index.End(page); ++i) {
      if (!add_detail("Sense", usage_.headings[i], i + 1)) return false;
    }
    if (!add_detail("Close sense numbers", unix_frontend::kPreviewView)) {
      return false;
    }
  } else if (!usage_.text.empty()) {
    if (page < 0) {
      if (!add_detail("Show usage", 0)) return false;
      if (index.count && !add_detail("Go to sense", index.first)) return false;
    } else {
      if (!navigation(page, index.first - 1, [](int i) { return i; },
                      "Previous usage page", "Next usage page",
                      "First usage page", "Last usage page")) {
        return false;
      }
      const auto headings = unix_frontend::AdjacentHeadings(page, usage_.headings);
      if (headings.previous &&
          !add_detail("Previous sense heading (↑)", *headings.previous)) {
        return false;
      }
      if (headings.next &&
          !add_detail("Next sense heading (↓)", *headings.next)) {
        return false;
      }
      if (!add_detail("Close usage", -1)) return false;
    }
  }
  if (page == unix_frontend::kPreviewView && !reading_.empty() &&
      !add_detail("Show reading", unix_frontend::kReadingView)) {
    return false;
  }
  IbusPropertyWrapper menu("MozkeyCandidate", PROP_TYPE_MENU,
                           translator_->MaybeTranslate("Selected candidate"),
                           "", PROP_STATE_UNCHECKED, entries.GetPropList());
  RegisterProperties(engine, &menu);
  return true;
}

void PropertyHandler::ShowMode(IbusEngineWrapper* engine, const char* label,
                               guint duration) {
  if (!*label || !pending_preview_.empty() ||
      (auxiliary_visible_ && !auxiliary_timeout_)) return;
  // The auxiliary line has one owner. Replacing it cancels our timeout
  // synchronously, even if the next message happens to have the same text.
  UpdateAuxiliaryText(engine, label);
  ScheduleAuxiliary(engine, duration);
}

void PropertyHandler::CancelAuxiliaryTimer() {
  if (auxiliary_timeout_) g_source_remove(std::exchange(auxiliary_timeout_, 0));
  pending_preview_.clear();
}

void PropertyHandler::ScheduleAuxiliary(IbusEngineWrapper* engine,
                                        guint duration) {
  struct Notice {
    PropertyHandler* handler;
    GWeakRef target;
  };
  auto* notice = new Notice{this, {}};
  g_weak_ref_init(&notice->target, engine->GetEngine());
  auxiliary_timeout_ = g_timeout_add_full(
      G_PRIORITY_DEFAULT, duration,
      [](gpointer data) -> gboolean {
        auto* notice = static_cast<Notice*>(data);
        auto* handler = notice->handler;
        handler->auxiliary_timeout_ = 0;
        auto preview = std::exchange(handler->pending_preview_, {});
        if (auto* object = g_weak_ref_get(&notice->target)) {
          IbusEngineWrapper engine(IBUS_ENGINE(object));
          if (preview.empty()) {
            handler->DisplayAuxiliaryText(&engine, {});
          } else {
            // Explicit menus and details take precedence. Closing one
            // restores the preview appropriate at that instant.
            handler->preview_ = std::move(preview);
            if (!handler->keyboard_menu_ &&
                handler->detail_page_ == unix_frontend::kPreviewView) {
              handler->DisplayAuxiliaryText(&engine, handler->preview_);
            }
          }
          g_object_unref(object);
        } else {
          handler->auxiliary_visible_ = false;
        }
        return G_SOURCE_REMOVE;
      },
      notice, [](gpointer data) {
        auto* notice = static_cast<Notice*>(data);
        g_weak_ref_clear(&notice->target);
        delete notice;
      });
}

void PropertyHandler::UpdateAuxiliaryText(IbusEngineWrapper* engine,
                                          const std::string& text,
                                          std::string delayed_preview,
                                          guint delay) {
  CancelAuxiliaryTimer();
  DisplayAuxiliaryText(engine, text);
  if (delay && !delayed_preview.empty() && !usage_.text.empty()) {
    pending_preview_ = std::move(delayed_preview);
    ScheduleAuxiliary(engine, delay);
  }
}

// In-page navigation changes only the visible line, never the page timer.
void PropertyHandler::DisplayAuxiliaryText(IbusEngineWrapper* engine,
                                           const std::string& text) {
  if (!text.empty()) {
    engine->UpdateAuxiliaryText(text);
  } else if (auxiliary_visible_) {
    engine->HideAuxiliaryText();
  }
  auxiliary_visible_ = !text.empty();
}

std::optional<std::string> PropertyHandler::CandidateKey(
    IbusEngineWrapper* engine, uint sym) {
  const unix_frontend::SenseIndex index(usage_);
  if (detail_page_ != unix_frontend::kPreviewView) {
    const auto page = index.Destination(sym, detail_page_, reading_.size());
    if (!page) return std::nullopt;
    for (const auto& action : detail_actions_) {
      if (action.page == *page) return action.key;
    }
    return std::string();  // Already at the edge.
  }
  if (!keyboard_menu_ && sym != IBUS_KEY_Menu) return std::nullopt;
  unix_frontend::CandidateMenu<std::string> menu;
  for (const auto& action : detail_actions_) {
    if (action.page == 0) {
      const char* label =
          usage_.headings.empty() ? "Show usage" : "Show usage (↑↓ for senses)";
      menu.usage.emplace(action.key, translator_->MaybeTranslate(label));
    } else if (index.Contains(action.page)) {
      menu.senses.emplace(action.key, translator_->MaybeTranslate("Go to sense"));
    } else if (action.page == unix_frontend::kReadingView) {
      menu.reading.emplace(action.key,
                           translator_->MaybeTranslate("Show reading"));
    }
  }
  for (const auto& action : actions_) {
    const auto* label = CandidateLabel(action.command);
    if (!label) continue;
    menu.AddCommand(action.command.type(), action.key,
                    translator_->MaybeTranslate(label));
  }
  if (keyboard_menu_) {
    keyboard_menu_ = false;
    if (const auto* choice = menu.Match(sym)) return choice->handle;
    DisplayAuxiliaryText(engine, preview_);
    if (sym == IBUS_KEY_Menu || sym == IBUS_KEY_Escape) return std::string();
    return std::nullopt;
  }
  const std::string prompt = menu.Prompt();
  if (prompt.empty()) return std::nullopt;
  keyboard_menu_ = true;
  DisplayAuxiliaryText(engine, prompt);
  return std::string();
}

bool PropertyHandler::ProcessDetailAction(IbusEngineWrapper* engine,
                                         const char* key) {
  for (const auto& action : detail_actions_) {
    if (action.key != key) continue;
    const int page = action.page;
    const unix_frontend::SenseIndex index(usage_);
    if (!RegisterCandidateMenu(engine, page)) {
      DisplayAuxiliaryText(engine, preview_);
      Register(engine);
    } else if (page <= unix_frontend::kReadingView) {
      const int offset = unix_frontend::kReadingView - page;
      std::string label = translator_->MaybeTranslate("Reading");
      if (reading_.size() > 1) {
        label += " " + std::to_string(offset + 1) + "/" +
                 std::to_string(reading_.size());
      }
      DisplayAuxiliaryText(engine, label + "  " + reading_[offset]);
    } else if (page < 0) {
      DisplayAuxiliaryText(engine, preview_);
    } else {
      const std::string sense = translator_->MaybeTranslate("Sense");
      if (index.Contains(page)) {
        DisplayAuxiliaryText(engine, sense + index.Arrows(page) + index.Slots(page));
        return true;
      }
      const std::string label =
          index.Prefix(page, sense) + translator_->MaybeTranslate("Usage");
      DisplayAuxiliaryText(engine, label + " " + std::to_string(page + 1) +
                                     "/" + std::to_string(usage_.text.size()) +
                                     "  " + usage_.text[page]);
    }
    return true;
  }
  return false;
}

std::optional<commands::SessionCommand> PropertyHandler::TakeCandidateAction(
    IbusEngineWrapper* engine, const char* key) {
  for (const auto& action : actions_) {
    if (action.key != key) continue;
    auto command = action.command;
    Register(engine);
    return command;
  }
  return std::nullopt;
}

// TODO(nona): do not use kMozcEngine*** directory.
void PropertyHandler::AppendCompositionPropertyToPanel() {
  // |sub_prop_list| is a radio menu which is shown when a button in the
  // language panel (i.e. |prop_composition_mode_| below) is clicked.
  IbusPropListWrapper sub_prop_list;

  // Create items for the radio menu.
  const commands::CompositionMode initial_mode =
      is_activated_ ? original_composition_mode_ : kImeOffCompositionMode;

  std::string icon_path_for_panel;
  const char* mode_symbol = nullptr;
  for (const MozcEngineProperty& entry : kMozcEngineProperties) {
    const std::string label = translator_->MaybeTranslate(entry.label);
    IBusPropState state = PROP_STATE_UNCHECKED;
    if (entry.composition_mode == initial_mode) {
      state = PROP_STATE_CHECKED;
      icon_path_for_panel = GetIconPath(entry.icon);
      mode_symbol = entry.label_for_panel;
    }
    IbusPropertyWrapper item(entry.key, PROP_TYPE_RADIO, label, "" /* icon */,
                             state, nullptr /* sub props */);
    item.SetData(kMozcEnginePropertyKey, entry);
    // |sub_prop_list| owns |item|.
    sub_prop_list.Append(&item);
  }
  DCHECK(!icon_path_for_panel.empty());
  DCHECK(mode_symbol != nullptr);

  const std::string mode_label =
      translator_->MaybeTranslate("Input Mode") + " (" + mode_symbol + ")";

  // The label of |prop_composition_mode_| is shown in the language panel.
  // Note that the property name "InputMode" is hard-coded in the Gnome shell.
  // Do not change the name. Otherwise the Gnome shell fails to recognize that
  // this property indicates Mozc's input mode.
  // See /usr/share/gnome-shell/js/ui/status/keyboard.js for details.
  prop_composition_mode_.Initialize("InputMode", PROP_TYPE_MENU, mode_label,
                                    icon_path_for_panel, PROP_STATE_UNCHECKED,
                                    sub_prop_list.GetPropList());

  // Gnome shell uses symbol property for the mode indicator text icon iff the
  // property name is "InputMode".
  prop_composition_mode_.SetSymbol(mode_symbol);

  // Likewise, |prop_composition_mode_| owns |sub_prop_list|. We have to sink
  // |prop_composition_mode_| here so ibus_engine_update_property() call in
  // PropertyActivate() does not destruct the object.
  prop_composition_mode_.RefSink();
}

void PropertyHandler::UpdateContentTypeImpl(IbusEngineWrapper* engine,
                                            bool disabled) {
  const bool prev_is_disabled = is_disabled_;
  is_disabled_ = disabled;
  if (prev_is_disabled == is_disabled_) {
    return;
  }
  const auto visible_mode = (prev_is_disabled && !is_disabled_ && IsActivated())
                                ? visible_mode_
                                : kImeOffCompositionMode;
  UpdateCompositionModeIcon(engine, visible_mode);
}

void PropertyHandler::ResetContentType(IbusEngineWrapper* engine) {
  UpdateContentTypeImpl(engine, false);
}

void PropertyHandler::UpdateContentType(IbusEngineWrapper* engine,
                                        uint purpose) {
  UpdateContentTypeImpl(engine, purpose == IBUS_INPUT_PURPOSE_PASSWORD ||
                                    purpose == IBUS_INPUT_PURPOSE_PIN);
}

// TODO(nona): do not use kMozcEngine*** directory.
void PropertyHandler::AppendToolPropertyToPanel() {
  if (!IsMozcToolAvailable()) {
    return;
  }

  // |sub_prop_list| is a radio menu which is shown when a button in the
  // language panel (i.e. |prop_composition_mode_| below) is clicked.
  IbusPropListWrapper sub_prop_list;

  for (const MozcEngineToolProperty& entry : kMozcEngineToolProperties) {
    const std::string label = translator_->MaybeTranslate(entry.label);
    // TODO(yusukes): It would be better to use entry.icon here?
    IbusPropertyWrapper item(entry.mode, PROP_TYPE_NORMAL, label, "" /* icon */,
                             PROP_STATE_UNCHECKED, nullptr);
    item.SetData(kMozcEnginePropertyKey, entry);
    sub_prop_list.Append(&item);
  }

  const std::string tool_label = translator_->MaybeTranslate("Tools");
  const std::string icon_path = GetIconPath(kMozcToolIconPath);
  prop_mozc_tool_.Initialize("MozcTool", PROP_TYPE_MENU, tool_label, icon_path,
                             PROP_STATE_UNCHECKED, sub_prop_list.GetPropList());

  // Likewise, |prop_mozc_tool_| owns |sub_prop_list|. We have to sink
  // |prop_mozc_tool_| here so ibus_engine_update_property() call in
  // PropertyActivate() does not destruct the object.
  prop_mozc_tool_.RefSink();
}

void PropertyHandler::Update(IbusEngineWrapper* engine,
                             const commands::Output& output) {
  const commands::Status& status = output.status();
  const auto valid = [](commands::CompositionMode mode) {
    return mode > commands::DIRECT && mode < commands::NUM_OF_COMPOSITIONS;
  };
  const bool old_activation = is_activated_;
  const auto previous = visible_mode_;
  if (status.has_activated()) {
    is_activated_ = status.activated();
  }
  if (valid(status.mode())) {
    visible_mode_ = status.mode();
    original_composition_mode_ =
        valid(status.comeback_mode()) ? status.comeback_mode() : visible_mode_;
  }
  if (!IsDisabled() &&
      (old_activation != is_activated_ || previous != visible_mode_)) {
    UpdateCompositionModeIcon(
        engine, is_activated_ ? visible_mode_ : kImeOffCompositionMode);
  }
}

void PropertyHandler::UpdateCompositionModeIcon(
    IbusEngineWrapper* engine, commands::CompositionMode new_composition_mode) {
  if (!prop_composition_mode_.IsInitialized()) {
    return;
  }

  const MozcEngineProperty* entry = nullptr;
  for (const MozcEngineProperty& property : kMozcEngineProperties) {
    if (property.composition_mode == new_composition_mode) {
      entry = &property;
      break;
    }
  }
  DCHECK(entry);

  for (uint prop_index = 0;; ++prop_index) {
    IbusPropertyWrapper prop = prop_composition_mode_.GetSubProp(prop_index);
    if (!prop.IsInitialized()) {
      break;
    }
    if (entry->key == prop.GetKey()) {
      // Update the language panel.
      prop_composition_mode_.SetIcon(GetIconPath(entry->icon));
      // Update the radio menu item.
      prop.SetState(PROP_STATE_CHECKED);
    } else {
      prop.SetState(PROP_STATE_UNCHECKED);
    }
    engine->UpdateProperty(&prop);
    // No need to call unref since GetSubProp (ibus_prop_list_get) does not add
    // ref.
  }

  const char* mode_symbol = entry->label_for_panel;
  // Update the text icon for Gnome shell.
  prop_composition_mode_.SetSymbol(mode_symbol);

  const std::string mode_label =
      translator_->MaybeTranslate("Input Mode") + " (" + mode_symbol + ")";
  prop_composition_mode_.SetLabel(mode_label);

  engine->UpdateProperty(&prop_composition_mode_);
}

bool PropertyHandler::ProcessPropertyActivate(const char* property_name,
                                              uint property_state,
                                              const commands::Context& context,
                                              commands::Output* output) {
  if (IsDisabled()) {
    return false;
  }

  if (prop_mozc_tool_.IsInitialized()) {
    for (uint prop_index = 0;; ++prop_index) {
      IbusPropertyWrapper prop = prop_mozc_tool_.GetSubProp(prop_index);
      if (!prop.IsInitialized()) {
        break;
      }
      if (prop.GetKey() != property_name) {
        continue;
      }

      const MozcEngineToolProperty* entry =
          prop.GetData<MozcEngineToolProperty>(kMozcEnginePropertyKey);
      if (!entry || !entry->mode) {
        continue;
      }
      if (context.is_private_input()) return false;
      if (!client_->LaunchTool(entry->mode, "")) {
        LOG(ERROR) << "cannot launch: " << entry->mode;
      }
      return false;
    }
  }

  if (property_state != PROP_STATE_CHECKED) {
    return false;
  }

  if (prop_composition_mode_.IsInitialized()) {
    for (uint prop_index = 0;; ++prop_index) {
      IbusPropertyWrapper prop = prop_composition_mode_.GetSubProp(prop_index);
      if (!prop.IsInitialized()) {
        break;
      }
      if (prop.GetKey() != property_name) {
        continue;
      }

      const MozcEngineProperty* entry =
          prop.GetData<MozcEngineProperty>(kMozcEnginePropertyKey);
      if (!entry) {
        continue;
      }
      const auto mode = entry->composition_mode;
      if ((!is_activated_ && mode == kImeOffCompositionMode) ||
          (is_activated_ && mode == original_composition_mode_ &&
           mode == visible_mode_)) {
        return false;
      }
      commands::SessionCommand command;
      if (mode == kImeOffCompositionMode) {
        command.set_type(commands::SessionCommand::TURN_OFF_IME);
        command.set_composition_mode(original_composition_mode_);
      } else {
        command.set_type(is_activated_
                             ? commands::SessionCommand::SWITCH_COMPOSITION_MODE
                             : commands::SessionCommand::TURN_ON_IME);
        command.set_composition_mode(mode);
      }
      return client_->SendCommandWithContext(command, context, output);
    }
  }
  return false;
}

bool PropertyHandler::IsActivated() const { return is_activated_; }

bool PropertyHandler::IsDisabled() const { return is_disabled_; }

commands::CompositionMode PropertyHandler::GetOriginalCompositionMode() const {
  return original_composition_mode_;
}

}  // namespace ibus
}  // namespace mozc

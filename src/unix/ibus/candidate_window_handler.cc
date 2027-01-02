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

#include "unix/ibus/candidate_window_handler.h"

#include <gio/gio.h>
#include <glib-unix.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <string>
#include <variant>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "base/system_util.h"
#include "protocol/candidate_window.pb.h"
#include "unix/common/candidate_click.h"
#include "renderer/conversion_status_indicator.h"
#include "unix/common/output_util.h"
#include "protocol/commands.pb.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/renderer_interface.h"
#include "unix/ibus/ibus_wrapper.h"

namespace mozc {
namespace ibus {

namespace {

constexpr char kDefaultFont[] = "SansSerif 11";
constexpr char kIBusPanelSchema[] = "org.freedesktop.ibus.panel";
constexpr char kIBusPanelUseCustomFont[] = "use-custom-font";
constexpr char kIBusPanelCustomFont[] = "custom-font";

// GTK may report the same thin insertion caret in both writing modes.
// A vertical client may also report a horizontal line. Reject empty and
// invalid dimensions on both the initial update and later cursor movement.
bool HasDecorationAnchor(const IbusEngineWrapper::Rectangle& caret,
                         bool vertical) {
  return caret.width >= 0 && caret.height >= 0 &&
         (caret.height > 0 || (vertical && caret.width > 0));
}

}  // namespace

// Dispatch on the same GLib main context as key events. Never keep an
// engine alive for a renderer. One nonblocking read per iteration prevents
// a busy sender from monopolizing ordinary keyboard processing.
class ClickReceiver {
 public:
  using Handler = std::function<void(IbusEngineWrapper*, unix_frontend::CandidateGesture)>;
  explicit ClickReceiver(Handler handler) : handler_(std::move(handler)) {
    g_weak_ref_init(&engine_, nullptr);
    if (fd_ >= 0) {
      source_ = g_unix_fd_add_full(G_PRIORITY_DEFAULT_IDLE, fd_, G_IO_IN,
                                   OnReady, this, nullptr);
    }
  }
  ~ClickReceiver() {
    if (source_) g_source_remove(source_);
    if (fd_ >= 0) close(fd_);
    g_weak_ref_clear(&engine_);
  }
  void Reset() {
    ticket_.clear();
    g_weak_ref_set(&engine_, nullptr);
  }
  void SetPage(IbusEngineWrapper* engine, bool visible,
               commands::RendererCommand::ApplicationInfo* info) {
    if (!visible || !source_) return Reset();
    if (ticket_.empty()) {
      ticket_ = unix_frontend::NewPageTicket();
      if (ticket_.empty()) return;
      g_weak_ref_set(&engine_, G_OBJECT(engine->GetEngine()));
    }
    info->set_linux_candidate_page(ticket_);
  }
 private:
  static gboolean OnReady(gint fd, GIOCondition condition, gpointer user_data) {
    auto* self = static_cast<ClickReceiver*>(user_data);
    if (condition & (G_IO_NVAL | G_IO_ERR | G_IO_HUP)) {
      self->source_ = 0;
      self->Reset();
      return G_SOURCE_REMOVE;
    }
    const auto gesture = unix_frontend::ReceiveGesture(
        fd, self->ticket_, SystemUtil::GetRendererPath());
    if (!gesture) return G_SOURCE_CONTINUE;
    auto* engine = static_cast<IBusEngine*>(g_weak_ref_get(&self->engine_));
    if (!engine) return G_SOURCE_CONTINUE;
    self->Reset();
    IbusEngineWrapper wrapper(engine);
    self->handler_(&wrapper, *gesture);
    g_object_unref(engine);
    return G_SOURCE_CONTINUE;
  }
  const int fd_ = unix_frontend::OpenClickReceiver();
  Handler handler_;
  GWeakRef engine_;
  guint source_ = 0;
  std::string ticket_;
};

void CandidateWindowHandler::RegisterClickHandler(ClickReceiver::Handler on_click) {
  clicks_ = std::make_unique<ClickReceiver>(std::move(on_click));
}

class GsettingsObserver {
 public:
  explicit GsettingsObserver(CandidateWindowHandler* handler)
      : settings_(GsettingsWrapper(kIBusPanelSchema)),
        settings_observer_id_(0) {
    if (!settings_.IsInitialized()) {
      return;
    }
    settings_observer_id_ =
        settings_.SignalConnect("changed", OnChanged, handler);

    // Emulate state changes to set the initial values to the renderer.
    handler->OnSettingsUpdated(kIBusPanelUseCustomFont,
                               settings_.GetVariant(kIBusPanelUseCustomFont));
    handler->OnSettingsUpdated(kIBusPanelCustomFont,
                               settings_.GetVariant(kIBusPanelCustomFont));
  }

  ~GsettingsObserver() {
    if (!settings_.IsInitialized()) {
      return;
    }
    if (settings_observer_id_ != 0) {
      settings_.SignalHandlerDisconnect(settings_observer_id_);
    }
    settings_.Unref();
  }

 private:
  // The callback function to the "changed" signal to GSettings object.
  static void OnChanged(GSettings* settings, const char* key, void* user_data) {
    CandidateWindowHandler* handler =
        reinterpret_cast<CandidateWindowHandler*>(user_data);
    handler->OnSettingsUpdated(key, GsettingsWrapper(settings).GetVariant(key));
  }

  GsettingsWrapper settings_;
  gulong settings_observer_id_;
};

CandidateWindowHandler::CandidateWindowHandler(
    std::unique_ptr<renderer::RendererInterface> renderer)
    : renderer_(std::move(renderer)),
      last_update_output_(std::make_unique<commands::Output>()),
      use_custom_font_description_(false) {}

CandidateWindowHandler::~CandidateWindowHandler() {}

bool CandidateWindowHandler::SendUpdateCommand(IbusEngineWrapper* engine,
                                               const commands::Output& output,
                                               bool visibility) {
  using commands::RendererCommand;
  RendererCommand command;

  // Qt gets the list and separately authorized decorations. Never forward commit
  // results, preedit content or continuation payloads to the renderer.
  const bool page = visibility && output.candidate_window().candidate_size() > 0;
  if (page) {
    *command.mutable_output()->mutable_candidate_window() =
        output.candidate_window();
  }
  command.set_type(RendererCommand::UPDATE);
  command.set_visible(visibility);
  RendererCommand::ApplicationInfo* appinfo =
      command.mutable_application_info();

  if (vertical_) {
    appinfo->mutable_composition_target()->set_vertical_writing(true);
  }

  auto* rect = command.mutable_preedit_rectangle();
  const auto cursor = engine->GetCursorArea();
  // A client supplies signed coordinates and dimensions. Keep the endpoint
  // arithmetic defined even for an invalid rectangle at an extreme position.
  const auto end = [](int origin, int extent) {
    return std::min<int64_t>(INT32_MAX, static_cast<int64_t>(origin) +
                                            std::max(0, extent));
  };
  rect->set_left(cursor.x);
  rect->set_top(cursor.y);
  rect->set_right(end(cursor.x, cursor.width));
  rect->set_bottom(end(cursor.y, cursor.height));

  // The client reports the caret, not the whole composition. Only join
  // samples from one line (horizontal) or column (vertical). Restart on a
  // wrap or backwards move, without inheriting the previous field's origin.
  if (!has_preedit_) {
    preedit_begin_.reset();
  } else if (vertical_ && preedit_begin_ &&
             preedit_begin_->left() == rect->left() &&
             preedit_begin_->right() == rect->right() &&
             preedit_begin_->top() <= rect->top()) {
    rect->set_top(preedit_begin_->top());
  } else if (!vertical_ && preedit_begin_ &&
             preedit_begin_->top() == rect->top() &&
             preedit_begin_->bottom() == rect->bottom() &&
             preedit_begin_->left() <= rect->left()) {
    rect->set_left(preedit_begin_->left());
  } else {
    preedit_begin_ = *rect;
  }

  // Set pid
  static_assert(sizeof(::getpid()) <= sizeof(appinfo->process_id()),
                "|appinfo->process_id()| must have sufficient room.");
  appinfo->set_process_id(::getpid());

  // Do not set thread_id returned from ::pthread_self() because:
  // 1. the returned value is valid only in the caller process.
  // 2. the returned value may exceed uint32_t.
  // TODO(team): Consider to use ::gettid()

  // Set InputFramework type
  appinfo->set_input_framework(RendererCommand::ApplicationInfo::IBus);
  appinfo->set_pango_font_description(GetFontDescription());
  if (visibility && badge_ != AppInfo::BADGE_HIDDEN) {
    appinfo->set_linux_conversion_status(badge_);
    command.mutable_output();  // Visible UPDATE on older renderers.
  }
  if (visibility && HasReading()) {
    appinfo->set_linux_live_reading(reading_);
    command.mutable_output();
  }
  if (clicks_) clicks_->SetPage(engine, page, appinfo);

  if (renderer_->ExecCommand(command)) return true;
  reading_.clear();
  badge_ = AppInfo::BADGE_HIDDEN;
  return false;
}

void CandidateWindowHandler::SetVerticalWriting(bool vertical) {
  if (vertical_ != vertical) {
    vertical_ = vertical;
    preedit_begin_.reset();
  }
}

void CandidateWindowHandler::Update(IbusEngineWrapper* engine,
                                    const commands::Output& output) {
  UpdateWithIndicator(engine, output, false);
}

bool CandidateWindowHandler::UpdateWithIndicator(
    IbusEngineWrapper* engine, const commands::Output& output, bool authorized,
    bool allow_reading) {
  if (clicks_) clicks_->Reset();
  last_update_output_->Clear();
  badge_ = AppInfo::BADGE_HIDDEN;
  const bool page = output.candidate_window().candidate_size() > 0;
  const auto caret = engine->GetCursorArea();
  const bool anchor = HasDecorationAnchor(caret, vertical_);
  const bool decorate =
      anchor && !renderer::ShouldHideConversionStatusForCandidate(output, page);
  reading_.clear();
  if (allow_reading && decorate && !output.has_result() &&
      !output.has_deletion_range() && !output.candidate_window().has_focused_index()) {
    reading_ = unix_frontend::LiveReading(output);
  }
  if (authorized && decorate) {
    using Status = renderer::ConversionDisplayStatus;
    switch (renderer::ResolveConversionDisplayStatus(output)) {
      case Status::kReading:
        badge_ = japanese_labels_ ? AppInfo::BADGE_READING_JA
                                  : AppInfo::BADGE_READING;
        break;
      case Status::kMozc: badge_ = AppInfo::BADGE_MOZC; break;
      case Status::kZenzPending: badge_ = AppInfo::BADGE_AI_PENDING; break;
      case Status::kZenz: badge_ = AppInfo::BADGE_AI; break;
      case Status::kHidden: break;
    }
  }
  has_preedit_ = output.preedit().segment_size() != 0;
  if (output.has_candidate_window()) {
    *last_update_output_->mutable_candidate_window() =
        unix_frontend::RendererWindow(output, japanese_labels_, show_usage_);
  }

  const bool badge = badge_ != AppInfo::BADGE_HIDDEN;
  const bool sent = SendUpdateCommand(engine, *last_update_output_,
                                      page || badge || HasReading());
  return sent && badge;
}

void CandidateWindowHandler::UpdateCursorRect(IbusEngineWrapper* engine) {
  const bool has_candidates =
      last_update_output_->has_candidate_window() &&
      last_update_output_->candidate_window().candidate_size() > 0;
  const auto caret = engine->GetCursorArea();
  if (!HasDecorationAnchor(caret, vertical_)) {
    reading_.clear();
    badge_ = AppInfo::BADGE_HIDDEN;
  }
  SendUpdateCommand(engine, *last_update_output_,
                    has_candidates || HasIndicator() || HasReading());
}

void CandidateWindowHandler::Hide(IbusEngineWrapper* engine) {
  reading_.clear();
  badge_ = AppInfo::BADGE_HIDDEN;
  SendUpdateCommand(engine, *last_update_output_, false);
}

void CandidateWindowHandler::Show(IbusEngineWrapper* engine) {
  SendUpdateCommand(engine, *last_update_output_, true);
}

void CandidateWindowHandler::OnIBusCustomFontDescriptionChanged(
    const std::string& custom_font_description) {
  custom_font_description_.assign(custom_font_description);
}

void CandidateWindowHandler::OnIBusUseCustomFontDescriptionChanged(
    bool use_custom_font_description) {
  use_custom_font_description_ = use_custom_font_description;
}

void CandidateWindowHandler::RegisterGSettingsObserver() {
  settings_observer_ = std::make_unique<GsettingsObserver>(this);
}

std::string CandidateWindowHandler::GetFontDescription() const {
  if (!use_custom_font_description_) {
    // TODO(nona): Load application default font settings.
    return kDefaultFont;
  }
  DCHECK(!custom_font_description_.empty());
  return custom_font_description_;
}

void CandidateWindowHandler::OnSettingsUpdated(
    absl::string_view key, const GsettingsWrapper::Variant& value) {
  if (key == kIBusPanelUseCustomFont) {
    if (std::holds_alternative<bool>(value)) {
      bool use_custom_font = std::get<bool>(value);
      OnIBusUseCustomFontDescriptionChanged(use_custom_font);
    } else {
      LOG(ERROR) << "Cannot get panel:use_custom_font configuration.";
    }
    return;
  }

  if (key == kIBusPanelCustomFont) {
    if (std::holds_alternative<std::string>(value)) {
      std::string font_description = std::get<std::string>(value);
      OnIBusCustomFontDescriptionChanged(font_description);
    } else {
      LOG(ERROR) << "Cannot get panel:custom_font configuration.";
    }
  }
}

}  // namespace ibus
}  // namespace mozc

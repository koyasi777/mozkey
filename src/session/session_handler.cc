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

// Session Handler of Mozc server.
// Migrated from ipc/interpreter and session/session_manager

#include "session/session_handler.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/flags/flag.h"
#include "absl/log/log.h"
#include "absl/random/random.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "absl/types/span.h"
#include "base/clock.h"
#include "base/port.h"
#include "base/stopwatch.h"
#include "base/version.h"
#include "base/vlog.h"
#include "base/util.h"
#include "composer/table.h"
#include "config/character_form_manager.h"
#include "config/config_handler.h"
#include "engine/engine.h"
#include "engine/engine_interface.h"
#include "protocol/commands.pb.h"
#include "protocol/dictionary_cost_limits.h"
#include "protocol/config.pb.h"
#include "protocol/engine_builder.pb.h"
#include "protocol/user_dictionary_storage.pb.h"
#include "session/common.h"
#include "session/keymap.h"
#include "session/session.h"
#include "session/zenz_context_request.h"

#ifdef _WIN32
#include "mitsume/nano_win.h"
#elif defined(__APPLE__) && TARGET_OS_OSX
#include "mitsume/nano_mac.h"
#elif defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
#include "mitsume/nano_linux.h"
#endif

#ifndef MOZC_DISABLE_SESSION_WATCHDOG
#include "base/process.h"
#include "session/session_watch_dog.h"
#endif  // MOZC_DISABLE_SESSION_WATCHDOG

// TODO(b/275437228): Convert this to use `absl::Duration`. Note that existing
// clients assume a negative value means we do not timeout at all.
ABSL_FLAG(int32_t, timeout, -1,
          "server timeout. "
          "if sessions get empty for \"timeout\", "
          "shutdown message is automatically emitted");

ABSL_FLAG(int32_t, max_session_size, 64,
          "maximum sessions size. "
          "if size of sessions reaches to \"max_session_size\", "
          "oldest session is removed");

// TODO(b/275437228): Convert this to `absl::Duration`.
ABSL_FLAG(int32_t, create_session_min_interval, 0,
          "minimum interval (sec) for create session");

// TODO(b/275437228): Convert this to `absl::Duration`.
ABSL_FLAG(int32_t, watch_dog_interval, 180, "watch dog timer intaval (sec)");

// TODO(b/275437228): Convert this to `absl::Duration`.
ABSL_FLAG(int32_t, last_command_timeout, 3600,
          "remove session if it is not accessed for "
          "\"last_command_timeout\" sec");

// TODO(b/275437228): Convert this to `absl::Duration`.
ABSL_FLAG(int32_t, last_create_session_timeout, 300,
          "remove session if it is not accessed for "
          "\"last_create_session_timeout\" sec "
          "after create session command");

ABSL_FLAG(bool, restricted, false, "Launch server with restricted setting");

namespace mozc {
namespace {

bool IsApplicationAlive(const session::Session* session) {
#ifndef MOZC_DISABLE_SESSION_WATCHDOG
  const commands::ApplicationInfo& info = session->application_info();
  // When the thread/process's current status is unknown, i.e.,
  // if IsThreadAlive/IsProcessAlive functions failed to know the
  // status of the thread/process, return true just in case.
  // Here, we want to kill the session only when the target thread/process
  // are terminated with 100% probability. Otherwise, it's better to do
  // nothing to prevent any side effects.
#ifdef _WIN32
  if (info.has_thread_id()) {
    return Process::IsThreadAlive(static_cast<size_t>(info.thread_id()), true);
  }
#else   // _WIN32
  if (info.has_process_id()) {
    return Process::IsProcessAlive(static_cast<size_t>(info.process_id()),
                                   true);
  }
#endif  // _WIN32
#endif  // MOZC_DISABLE_SESSION_WATCHDOG
  return true;
}

// EngineConverter::MaybeFillConfig starts with the session snapshot for
// command candidates (e.g. incognito). Its rows can be merged and its links
// can predate a removal. Keep the command change without exporting either.
void RestoreEnglishSettings(const config::Config& saved, commands::Output* out) {
  if (!out->has_config() ||
      (saved.english_dictionary_sources().empty() &&
       out->config().english_dictionary_sources().empty())) {
    return;
  }
  auto* pending = out->mutable_config();
  pending->mutable_english_input_exceptions()->CopyFrom(
      saved.english_input_exceptions());
  pending->mutable_english_dictionary_sources()->CopyFrom(
      saved.english_dictionary_sources());
}

// The dedicated socket accepts only the two explicitly populated fields in
// DictionaryCostLookupRequest, enclosed in a dictionary-cost Input. Rebuild
// the allowlisted message rather than forwarding any client-supplied fields.
bool ParseDictionaryCostRequest(absl::string_view serialized,
                                commands::Command* command) {
  constexpr size_t kMaxRequestBytes = 4096;
  if (serialized.empty() || serialized.size() > kMaxRequestBytes) {
    return false;
  }
  commands::Input input;
  if (!input.ParsePartialFromArray(serialized.data(),
                                   static_cast<int>(serialized.size())) ||
      !input.IsInitialized() ||
      input.type() != commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES ||
      !input.has_dictionary_cost_lookup_request()) {
    return false;
  }
  const auto& request = input.dictionary_cost_lookup_request();
  if (!request.has_reading() || !request.has_max_entries_per_source() ||
      request.reading().empty() ||
      request.reading().size() > commands::kDictionaryCostMaxReadingBytes ||
      request.reading().find('\0') != std::string::npos ||
      !Util::IsValidUtf8(request.reading()) ||
      request.max_entries_per_source() == 0 ||
      request.max_entries_per_source() >
          commands::kDictionaryCostMaxEntriesPerSource) {
    return false;
  }
  auto* allowed = command->mutable_input();
  allowed->set_type(commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES);
  auto* allowed_request = allowed->mutable_dictionary_cost_lookup_request();
  allowed_request->set_reading(request.reading());
  allowed_request->set_max_entries_per_source(request.max_entries_per_source());
  // Compare parsed messages, not the original wire field ordering. Unknown
  // fields and all other populated fields must not cross this boundary.
  return input.SerializeAsString() == allowed->SerializeAsString();
}
bool AllowsModelStartup(const commands::Input& input) {
  return !input.request().is_incognito_mode() &&
         !input.context().is_private_input() &&
         input.context().input_field_type() == commands::Context::NORMAL;
}

mitsume::Model ConfiguredModel(const config::Config& cfg) {
  return cfg.mitsume_model() == config::Config::MITSUME_MEDIUM
             ? mitsume::Model::kMedium
             : mitsume::Model::kNano;
}

bool AllowMitsumePreparation(const config::Config& cfg,
                              const commands::Request& request) {
  return !request.is_incognito_mode() && cfg.use_mitsume_unified_ranking() &&
         !cfg.use_auto_conversion() && !cfg.incognito_mode() &&
         !cfg.presentation_mode() &&
         cfg.history_learning_level() == config::Config::DEFAULT_HISTORY;
}
}  // namespace

SessionHandler::SessionHandler(std::unique_ptr<EngineInterface> engine)
    : engine_(std::move(engine)) {
  is_available_ = false;
  max_session_size_ = 0;
  last_session_empty_time_ = Clock::GetAbslTime();
  last_cleanup_time_ = absl::InfinitePast();
  last_create_session_time_ = absl::InfinitePast();
  table_manager_ = std::make_unique<composer::TableManager>();
  request_ = std::make_shared<commands::Request>();
  config_ = config::ConfigHandler::GetSharedConfig();
  english_dictionary_manager_.SetConfig(config_);
  key_map_manager_ = std::make_shared<keymap::KeyMapManager>(*config_);
  // Match upstream policy: desktop reload paths are denied by default.
  if constexpr (port::IsAndroid() || port::IsIos()) {
    SetAllowedEngineReloadPaths({kAllowAllEngineReloadPaths});
  }

  if (absl::GetFlag(FLAGS_restricted)) {
    MOZC_VLOG(1) << "Server starts with restricted mode";
    // --restricted is almost always specified when mozc_client is inside Job.
    // The typical case is Startup processes on Vista.
    // On Vista, StartUp processes are in Job for 60 seconds. In order
    // to launch new mozc_server inside sandbox, we set the timeout
    // to be 60sec. Client application hopefully relaunch mozc_server.
    absl::SetFlag(&FLAGS_timeout, 60);
    absl::SetFlag(&FLAGS_max_session_size, 8);
    absl::SetFlag(&FLAGS_watch_dog_interval, 15);
    absl::SetFlag(&FLAGS_last_create_session_timeout, 60);
    absl::SetFlag(&FLAGS_last_command_timeout, 60);
  }

  // Allow [2..128] sessions.
  max_session_size_ = std::clamp(absl::GetFlag(FLAGS_max_session_size), 2, 128);
  session_map_ = std::make_unique<SessionMap>(max_session_size_);
#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_OSX) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
  mitsume_worker_ = mitsume::MakeMitsumeWorker();
#endif

  if (!engine_) {
    return;
  }

  // Everything is OK.
  is_available_ = true;
}

bool SessionHandler::IsAvailable() const { return is_available_; }

void SessionHandler::StartWatchDog() {
#ifndef MOZC_DISABLE_SESSION_WATCHDOG
  if (!session_watch_dog_.has_value()) {
    session_watch_dog_.emplace(
        absl::Seconds(absl::GetFlag(FLAGS_watch_dog_interval)));
  }
#endif  // MOZC_DISABLE_SESSION_WATCHDOG
}

void SessionHandler::SetAllowedEngineReloadPaths(
    absl::Span<const absl::string_view> paths) {
  allowed_engine_reload_paths_.clear();
  for (const absl::string_view path : paths) {
    allowed_engine_reload_paths_.emplace(path);
  }
}

std::shared_ptr<const config::Config>
SessionHandler::EnglishDictionarySnapshot() const {
  if (request_->is_incognito_mode()) return config_;
  return english_dictionary_manager_.GetSnapshot();
}

void SessionHandler::PrepareEnglishDictionary(
    session::Session& session, const commands::Input& input) const {
  // On Linux field hints are delivered per event, independently of the
  // shared Request. Never publish a private client's rules to other clients.
  const auto& field = input.context();
  if (port::IsLinux() &&
      (field.is_private_input() ||
       (input.type() == commands::Input::SEND_COMMAND &&
        input.command().type() == commands::SessionCommand::RESTRICT_COMPOSITION) ||
       field.input_field_type() != commands::Context::NORMAL ||
       input.config().incognito_mode() || input.config().presentation_mode())) {
    session.WithholdEnglishDictionary(config_);
    return;
  }
  if (!config_->english_dictionary_sources().empty()) {
    session.StageEnglishDictionary(EnglishDictionarySnapshot());
  }
}

void SessionHandler::UpdateSessions(
    std::unique_ptr<const commands::Request> request, SessionUpdate update,
    session::Session* created, bool private_request) {
  std::shared_ptr<const config::Config> current_config =
      config::ConfigHandler::GetSharedConfig();

  const bool is_config_updated = current_config != config_;
  if (!is_config_updated && !request && update == SessionUpdate::kIfChanged) {
    return;
  }
  // Link edits (including removing the final file) use the same composition
  // boundary as a file notification. Never defer a concurrent policy change.
  bool links_only = false;
  const bool linked = !config_->english_dictionary_sources().empty() ||
                      !current_config->english_dictionary_sources().empty();
  if (is_config_updated && linked) {
    config::Config projected = *config_;
    projected.mutable_english_dictionary_sources()->CopyFrom(
        current_config->english_dictionary_sources());
    links_only = !config::ConfigHandler::RequiresDisplayRefresh(
        projected, *current_config);
  }
  // Preserve the original creation path for profiles without links. A
  // composition may still be using a file removed since its first key.
  bool pinned = linked;
  if (created && !pinned) {
    for (const auto& element : *session_map_) {
      if (element.value &&
          element.value->context().GetConfig().english_dictionary_sources_size() > 0) {
        pinned = true;
        break;
      }
    }
  }
  const bool refresh_all = (is_config_updated && !links_only) || request ||
                           update == SessionUpdate::kReload ||
                           (created && !pinned);
  // A Linux client reconnects on field resets, then resends its Request.
  // Invalidate outstanding tickets through the session setters below, but
  // keep the model process warm across an unchanged client initialization.
  // A private setup veto can be carried solely by Context, outside the
  // serialized Request. Always revoke the previous preparation in that case.
  // A normal setup after a Context-only veto is not a warm reconnect.
  // Remember just that preparation was revoked, never the field attributes.
  // Consume the transition once, even when the new config forbids startup.
  bool resume_preparation = false;
  if (port::IsLinux() && request && mitsume_worker_) {
    resume_preparation = mitsume_setup_revoked_ && !private_request;
    mitsume_setup_revoked_ = private_request;
  }
  if (mitsume_worker_ && refresh_all &&
      (!port::IsLinux() || private_request || resume_preparation ||
       is_config_updated ||
       update == SessionUpdate::kReload ||
       (request && request->SerializeAsString() != request_->SerializeAsString()))) {
    // Linux clients send their rendering capabilities before composing.
    // On that reset or an explicit model change, overlap model startup with
    // the time before the first keystroke. Never infer or inspect input here.
    // An unchanged reconnect must not keep the process alive indefinitely.
    const auto& cfg = *current_config;
    const bool selected = !config_->use_mitsume_unified_ranking() ||
                          cfg.mitsume_model() != config_->mitsume_model();
    const auto model = ConfiguredModel(cfg);
    if (port::IsLinux() && !private_request && session_map_->Size() > 0 &&
        (request || (is_config_updated && selected)) &&
        AllowMitsumePreparation(cfg, request ? *request : *request_) &&
        mitsume_worker_->IsModelAvailable(model)) {
      mitsume_worker_->ResetAndPrepare(model);
    } else {
      mitsume_worker_->Reset();
    }
  }
  const bool is_key_manager_updated =
      is_config_updated &&
      !keymap::KeyMapManager::IsSameKeyMapManagerApplicable(*config_,
                                                            *current_config);

  if (is_config_updated) {
    engine_->ApplyConfig(*config_, *current_config);
    config_ = current_config;
    english_dictionary_manager_.SetConfig(config_);
  }

  const bool entering_incognito = request && request->is_incognito_mode() &&
                                  !request_->is_incognito_mode();
  if (request) {
    request_ = std::move(request);
  }

  if (is_key_manager_updated) {
    key_map_manager_ = std::make_shared<keymap::KeyMapManager>(*config_);
  }

  std::shared_ptr<const composer::Table> table =
      table_manager_->GetTable(*request_, *config_);

  const auto snapshot = EnglishDictionarySnapshot();
  for (SessionElement& element : *session_map_) {
    std::unique_ptr<session::Session>& session = element.value;
    if (!session) {
      continue;
    }
    // A newly created client must not repin another client's preedit or
    // destroy its undo stack. Requests/reloads still refresh key bindings.
    if (!refresh_all && session.get() != created) {
      if (links_only) session->StageEnglishDictionary(snapshot);
      continue;
    }
    const auto& context = session->context();
    // A policy reload can replace the config in the middle of a private
    // reading, even after the live field became public again. Apply saved
    // preferences immediately but publish merged rows only at the next
    // composition boundary. The frozen context also covers Undo.
    if (port::IsLinux() && context.client_context().is_private_input() &&
        (context.state() == session::ImeContext::COMPOSITION ||
         context.state() == session::ImeContext::CONVERSION) &&
        (!context.GetConfig().english_dictionary_sources().empty() ||
         !config_->english_dictionary_sources().empty())) {
      session->SetConfigSnapshot(config_, /*entering_incognito=*/true);
      session->StageEnglishDictionary(snapshot);
    } else if (!entering_incognito && session.get() != created &&
        (links_only || !is_config_updated) &&
        (!session->context().GetConfig().english_dictionary_sources().empty() ||
         !config_->english_dictionary_sources().empty())) {
      session->StageEnglishDictionary(snapshot);
    } else {
      session->SetConfigSnapshot(snapshot, entering_incognito);
    }
    session->SetKeyMapManager(key_map_manager_);
    session->SetRequest(request_);
    session->SetTable(table);
  }

  if (is_config_updated) {
    config::CharacterFormManager::GetCharacterFormManager()->ReloadConfig(
        *config_);
  }
}

bool SessionHandler::SyncData(commands::Command* command) {
  MOZC_VLOG(1) << "Syncing user data";
  engine_->Sync();
  engine_->Wait();
  return true;
}

bool SessionHandler::Shutdown(commands::Command* command) {
  MOZC_VLOG(1) << "Shutdown server";
  SyncData(command);
  is_available_ = false;
  return true;
}

bool SessionHandler::Reload(commands::Command* command) {
  MOZC_VLOG(1) << "Reloading server";
  UpdateSessions(nullptr, SessionUpdate::kReload);
  engine_->Reload();
  return true;
}

bool SessionHandler::ReloadAndWait(commands::Command* command) {
  MOZC_VLOG(1) << "Reloading server and wait for reloader";
  UpdateSessions(nullptr, SessionUpdate::kReload);
  engine_->ReloadAndWait();
  return true;
}

void SessionHandler::ClearNagamochiHistory() {
  for (SessionElement& element : *session_map_) {
    if (element.value) element.value->ClearNagamochiHistory();
  }
}

void SessionHandler::ClearZenzSessionFeedback() {
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  for (SessionElement& element : *session_map_) {
    if (element.value) element.value->ClearSessionFeedback();
  }
#endif
}

bool SessionHandler::ClearUserHistory(commands::Command* command) {
  ClearNagamochiHistory();
  ClearZenzSessionFeedback();
  if (mitsume_worker_) mitsume_worker_->Reset();
  MOZC_VLOG(1) << "Clearing user history";
  engine_->ClearUserHistory();
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  return feedback_profile_.Clear(/*keep_manual_blocks=*/true);
#else
  return true;
#endif
}

bool SessionHandler::ClearUserPrediction(commands::Command* command) {
  ClearNagamochiHistory();
  ClearZenzSessionFeedback();
  if (mitsume_worker_) mitsume_worker_->Reset();
  MOZC_VLOG(1) << "Clearing user prediction";
  engine_->ClearUserPrediction();
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  return feedback_profile_.Clear(/*keep_manual_blocks=*/true);
#else
  return true;
#endif
}

bool SessionHandler::ClearUnusedUserPrediction(commands::Command* command) {
  if (mitsume_worker_) mitsume_worker_->Reset();
  MOZC_VLOG(1) << "Clearing unused user prediction";
  engine_->ClearUnusedUserPrediction();
  return true;
}

bool SessionHandler::AddUserHistory(commands::Command* command) {
  if (config_->incognito_mode() ||
      config_->history_learning_level() != config::Config::DEFAULT_HISTORY ||
      !config_->use_history_suggest()) {
    return false;
  }
  const auto& user_history_data = command->input().user_history_data();
  return engine_->AddUserHistory(user_history_data.key(),
                                 user_history_data.value());
}

bool SessionHandler::LookupDictionaryCostEntries(
    commands::Command* command) const {
  if (!command->input().has_dictionary_cost_lookup_request()) {
    return false;
  }
  const auto& request = command->input().dictionary_cost_lookup_request();
  // Bound IPC data and avoid expensive unbounded dictionary traversals.
  if (request.reading().empty() ||
      request.reading().size() > commands::kDictionaryCostMaxReadingBytes ||
      !Util::IsValidUtf8(request.reading()) ||
      request.max_entries_per_source() == 0) {
    return false;
  }
  // The administrative query is deliberately not part of EngineInterface's
  // vtable.  Alternative engines decline the optional operation.
  const auto* concrete_engine = dynamic_cast<const Engine*>(engine_.get());
  if (concrete_engine == nullptr) {
    return false;
  }
  const uint32_t max_entries = std::min(
      request.max_entries_per_source(),
      commands::kDictionaryCostMaxEntriesPerSource);
  return concrete_engine->LookupDictionaryCostEntries(
      request.reading(), max_entries,
      command->mutable_output()->mutable_dictionary_cost_lookup_result());
}

bool SessionHandler::ProcessDictionaryCostRequest(
    absl::string_view request, std::string* response) const {
  if (response == nullptr) {
    return false;
  }
  commands::Command command;
  if (is_available_ && ParseDictionaryCostRequest(request, &command) &&
      LookupDictionaryCostEntries(&command) &&
      command.output().has_dictionary_cost_lookup_result() &&
      command.output().dictionary_cost_lookup_result().ByteSizeLong() <=
          commands::kDictionaryCostMaxResponseBytes) {
    command.mutable_output()->set_error_code(commands::Output::SESSION_SUCCESS);
  } else {
    // An unsuccessful query never exposes partial results or unrelated state.
    command.mutable_output()->Clear();
    command.mutable_output()->set_error_code(commands::Output::SESSION_FAILURE);
  }
  return command.output().SerializeToString(response);
}

bool SessionHandler::GetConfig(commands::Command* command) {
  MOZC_VLOG(1) << "Getting config";
  // The config may have changed through another local path. Synchronize only
  // when necessary. Always return the persisted rows, never the overlay.
  UpdateSessions();
  auto* output = command->mutable_output();
  *output->mutable_config() = *config_;
  output->clear_local_lexicon_report();
  if (command->input().request_local_lexicon_report() && engine_) {
    *output->mutable_local_lexicon_report() =
        engine_->GetLocalLexiconReport(*config_);
    english_dictionary_manager_.GetStatus(output);
  }
  return true;
}

bool SessionHandler::SetConfig(commands::Command* command) {
  MOZC_VLOG(1) << "Setting user config";
  if (!command->input().has_config()) {
    LOG(WARNING) << "config is empty";
    return false;
  }

  *command->mutable_output()->mutable_config() = command->input().config();
  MaybeUpdateConfig(command);

  return true;
}

bool SessionHandler::CompareAndSetConfig(commands::Command* command) {
  if (!command->input().has_config() ||
      !command->input().has_expected_config()) {
    return false;
  }
  using UpdateResult = config::ConfigHandler::UpdateResult;
  config::Config committed;
  const UpdateResult result = config::ConfigHandler::CompareAndSetConfig(
      command->input().expected_config(), command->input().config(),
      &committed);
  auto* output = command->mutable_output();
  switch (result) {
    case UpdateResult::kSuccess:
      *output->mutable_config() = std::move(committed);
      output->set_config_update_result(commands::Output::CONFIG_UPDATE_SUCCESS);
      UpdateSessions();
      return true;
    case UpdateResult::kConflict:
      output->set_config_update_result(commands::Output::CONFIG_UPDATE_CONFLICT);
      return true;
    case UpdateResult::kFailure:
      output->set_config_update_result(commands::Output::CONFIG_UPDATE_FAILED);
      return true;
  }
  return false;
}

bool SessionHandler::SetRequest(commands::Command* command) {
  MOZC_VLOG(1) << "Setting client's request";
  if (!command->input().has_request()) {
    LOG(WARNING) << "request is empty";
    return false;
  }
  auto request =
      std::make_unique<const commands::Request>(command->input().request());
  // The setup veto belongs only to this connection. Do not copy it into
  // the shared Request or change other sessions' privacy settings.
  UpdateSessions(std::move(request), SessionUpdate::kIfChanged, nullptr,
                 !AllowsModelStartup(command->input()));
  return true;
}

bool SessionHandler::EvalCommand(commands::Command* command) {
  if (engine_) {
    engine_->ClearOldSupplementalModels();
  }
  if (!is_available_) {
    LOG(ERROR) << "SessionHandler is not available.";
    return false;
  }

  bool eval_succeeded = false;
  Stopwatch stopwatch;
  stopwatch.Start();

  switch (command->input().type()) {
    case commands::Input::CREATE_SESSION:
      eval_succeeded = CreateSession(command);
      break;
    case commands::Input::DELETE_SESSION:
      eval_succeeded = DeleteSession(command);
      break;
    case commands::Input::SEND_KEY:
      eval_succeeded = SendKey(command);
      break;
    case commands::Input::TEST_SEND_KEY:
      eval_succeeded = TestSendKey(command);
      break;
    case commands::Input::SEND_COMMAND:
      eval_succeeded = SendCommand(command);
      break;
    case commands::Input::SYNC_DATA:
      eval_succeeded = SyncData(command);
      break;
    case commands::Input::CLEAR_NAGAMOCHI_HISTORY:
      ClearNagamochiHistory();
      command->mutable_output()->set_error_code(
          commands::Output::SESSION_SUCCESS);
      eval_succeeded = true;
      break;
#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
    case commands::Input::CLEAR_ZENZ_SESSION_OBSERVATIONS:
      for (SessionElement& element : *session_map_) {
        if (element.value) element.value->ClearSessionObservations();
      }
      command->mutable_output()->set_zenz_session_observations_cleared(true);
      command->mutable_output()->set_error_code(
          commands::Output::SESSION_SUCCESS);
      eval_succeeded = true;
      break;
    case commands::Input::GET_LINUX_PROFILE_FEEDBACK_STATUS: {
      session::ZenzFeedbackStore::Profile::Usage usage;
      eval_succeeded = feedback_profile_.Inspect(usage);
      if (eval_succeeded) {
        auto* out = command->mutable_output();
        auto* status = out->mutable_linux_profile_feedback_status();
        status->set_used(usage.used);
        status->set_capacity(usage.capacity);
        status->set_manual_blocks(usage.manual_blocks);
        out->set_error_code(commands::Output::SESSION_SUCCESS);
      }
      break;
    }
    case commands::Input::CLEAR_LINUX_PROFILE_OBSERVATIONS:
    case commands::Input::CLEAR_LINUX_PROFILE_FEEDBACK: {
      const bool preserve = command->input().type() ==
                            commands::Input::CLEAR_LINUX_PROFILE_OBSERVATIONS;
      eval_succeeded = feedback_profile_.Clear(preserve);
      if (preserve) {
        command->mutable_output()->set_linux_profile_observations_cleared(
            eval_succeeded);
      } else {
        command->mutable_output()->set_linux_profile_feedback_cleared(
            eval_succeeded);
      }
      if (eval_succeeded) {
        // Revoke pending comparisons and rollback handles before another
        // session can record a new observation for the same pair.
        for (SessionElement& element : *session_map_) {
          if (element.value && element.value->UsingProfileFeedback()) {
            element.value->ClearSessionFeedback();
          }
        }
        command->mutable_output()->set_error_code(commands::Output::SESSION_SUCCESS);
      }
      break;
    }
    case commands::Input::CLEAR_ZENZ_SESSION_FEEDBACK:
      for (SessionElement& element : *session_map_) {
        if (element.value && !element.value->UsingProfileFeedback()) {
          element.value->ClearSessionFeedback();
        }
      }
      command->mutable_output()->set_zenz_session_feedback_cleared(true);
      command->mutable_output()->set_error_code(
          commands::Output::SESSION_SUCCESS);
      eval_succeeded = true;
      break;
#endif
    case commands::Input::CLEAR_USER_HISTORY:
      eval_succeeded = ClearUserHistory(command);
      break;
    case commands::Input::CLEAR_USER_PREDICTION:
      eval_succeeded = ClearUserPrediction(command);
      break;
    case commands::Input::CLEAR_UNUSED_USER_PREDICTION:
      eval_succeeded = ClearUnusedUserPrediction(command);
      break;
    case commands::Input::GET_CONFIG:
      eval_succeeded = GetConfig(command);
      break;
    case commands::Input::SET_CONFIG:
      eval_succeeded = SetConfig(command);
      break;
    case commands::Input::COMPARE_AND_SET_CONFIG:
      eval_succeeded = CompareAndSetConfig(command);
      break;
    case commands::Input::SET_REQUEST:
      eval_succeeded = SetRequest(command);
      break;
    case commands::Input::SHUTDOWN:
      eval_succeeded = Shutdown(command);
      break;
    case commands::Input::RELOAD:
      eval_succeeded = Reload(command);
      break;
    case commands::Input::RELOAD_AND_WAIT:
      eval_succeeded = ReloadAndWait(command);
      break;
    case commands::Input::CLEANUP:
      eval_succeeded = Cleanup(command);
      break;
    case commands::Input::IMPORT_USER_DICTIONARY:
      eval_succeeded = ImportUserDictionary(command);
      break;
    case commands::Input::ADD_USER_HISTORY:
      eval_succeeded = AddUserHistory(command);
      break;
    case commands::Input::SEND_ENGINE_RELOAD_REQUEST:
      eval_succeeded = SendEngineReloadRequest(command);
      break;
    case commands::Input::NO_OPERATION:
      eval_succeeded = NoOperation(command);
      break;
    case commands::Input::RELOAD_SUPPLEMENTAL_MODEL:
      eval_succeeded = ReloadSupplementalModel(command);
      break;
    case commands::Input::GET_SERVER_VERSION:
      eval_succeeded = GetServerVersion(command);
      break;
    case commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES:
      eval_succeeded = LookupDictionaryCostEntries(command);
      break;
    default:
      eval_succeeded = false;
  }

  if (eval_succeeded) {
    if (command->input().type() != commands::Input::CREATE_SESSION) {
      // Fill a session ID even if command->input() doesn't have a id to ensure
      // that response size should not be 0, which causes disconnection of IPC.
      command->mutable_output()->set_id(command->input().id());
    }
  } else {
    command->mutable_output()->set_id(0);
    command->mutable_output()->set_error_code(
        commands::Output::SESSION_FAILURE);
  }

  stopwatch.Stop();

  return is_available_;
}

std::unique_ptr<session::Session> SessionHandler::NewSession() {
  // Session doesn't take the ownership of engine.
  return std::make_unique<session::Session>(*engine_, mitsume_worker_);
}

void SessionHandler::MaybeUpdateConfig(commands::Command* command) {
  if (!command->output().has_config()) {
    return;
  }

  if (command->input().type() != commands::Input::SET_CONFIG) {
    RestoreEnglishSettings(*config_, command->mutable_output());
  }
  const bool persisted =
      config::ConfigHandler::SetConfig(command->output().config());
  // Setting config is not a request to reload mutable dictionary/history data.
  UpdateSessions();
  auto* output = command->mutable_output();
  *output->mutable_config() = *config_;
  output->set_config_update_result(
      persisted ? commands::Output::CONFIG_UPDATE_SUCCESS
                : commands::Output::CONFIG_UPDATE_FAILED);
  // A persistence failure is not a session failure; the key is not replayed.
}

bool SessionHandler::SendKey(commands::Command* command) {
  const SessionID id = command->input().id();
  std::unique_ptr<session::Session>* session = session_map_->MutableLookup(id);
  if (session == nullptr || !*session) {
    LOG(WARNING) << "SessionID " << id << " is not available";
    return false;
  }
  PrepareEnglishDictionary(**session, command->input());
  (*session)->SendKey(command);
  MaybeUpdateConfig(command);
  return true;
}

bool SessionHandler::TestSendKey(commands::Command* command) {
  const SessionID id = command->input().id();
  std::unique_ptr<session::Session>* session = session_map_->MutableLookup(id);
  if (session == nullptr || !*session) {
    LOG(WARNING) << "SessionID " << id << " is not available";
    return false;
  }
  (*session)->TestSendKey(command);
  // TEST_SEND_KEY is a probe. Do not adopt a new dictionary or expose
  // transient merged rules through FillOutput's command-candidate path.
  RestoreEnglishSettings(*config_, command->mutable_output());

  // Windows TSF calls TEST_SEND_KEY before the matching SEND_KEY.  Expose the
  // bounded acquisition budget in this response so the platform can acquire
  // extended Zenz context during the same physical key event without another
  // config/server round trip.
  //
  // Client surrounding text is snapshotted only when entering composition.
  // Avoid requesting extended platform reads while an existing composition or
  // conversion is already using its frozen snapshot. DIRECT is included to
  // cover an indirect IME-on key that can enter precomposition on SEND_KEY.
  const session::ImeContext::State state = (*session)->context().state();
  const bool may_snapshot_client_context =
      state == session::ImeContext::DIRECT ||
      state == session::ImeContext::PRECOMPOSITION;

  const session::ZenzContextRequest request = session::GetZenzContextRequest(
      (*session)->context().GetConfig(),
      (*session)->context().composer().GetInputFieldType(),
      may_snapshot_client_context);
  session::AttachZenzContextRequest(request, command->mutable_output());

  return true;
}

bool SessionHandler::SendCommand(commands::Command* command) {
  const SessionID id = command->input().id();
  std::unique_ptr<session::Session>* session = session_map_->MutableLookup(id);
  if (session == nullptr || !*session) {
    LOG(WARNING) << "SessionID " << id << " is not available";
    return false;
  }
  PrepareEnglishDictionary(**session, command->input());
  (*session)->SendCommand(command);
  MaybeUpdateConfig(command);
  return true;
}

void SessionHandler::MaybeReloadEngine(commands::Command* command) {
  if (session_map_->Size() > 0) {
    // Some sessions still use the current engine_.
    return;
  }

  EngineReloadResponse engine_reload_response;
  if (!engine_->MaybeReloadEngine(&engine_reload_response)) {
    // Engine is not reloaded. output.engine_reload_response must be empty.
    return;
  }

  LOG(INFO) << "Engine reloaded";
  *command->mutable_output()->mutable_engine_reload_response() =
      engine_reload_response;
  table_manager_->ClearCaches();
}

bool SessionHandler::GetServerVersion(mozc::commands::Command* command) const {
  commands::Output::VersionInfo* version_info =
      command->mutable_output()->mutable_server_version();
  version_info->set_mozc_version(Version::GetMozcVersion());
  version_info->set_data_version(engine_->GetDataVersion());
  return true;
}

bool SessionHandler::CreateSession(commands::Command* command) {
  // prevent DOS attack
  // don't allow CreateSession in very short period.
  const absl::Duration create_session_minimum_interval = std::max(
      absl::ZeroDuration(),
      std::min(absl::Seconds(absl::GetFlag(FLAGS_create_session_min_interval)),
               absl::Seconds(10)));

  const absl::Time current_time = Clock::GetAbslTime();
  const absl::Duration create_session_interval =
      current_time - last_create_session_time_;
  // `create_session_interval` can be negative if a user modifies their system
  // clock.
  if (create_session_interval >= absl::Duration() &&
      create_session_interval < create_session_minimum_interval) {
    return false;
  }

  last_create_session_time_ = current_time;

  // if session map is FULL, remove the oldest item from the LRU
  if (session_map_->Size() >= max_session_size_) {
    SessionElement* oldest_element = session_map_->MutableTail();
    if (oldest_element == nullptr) {
      LOG(ERROR) << "oldest SessionElement is NULL";
      return false;
    }

    oldest_element->value.reset();
    session_map_->Erase(oldest_element->key);
    MOZC_VLOG(1) << "Session is FULL, oldest SessionID " << oldest_element->key
                 << " is removed";
  }

  // Overlap integrity checks and loading of the selected model with the
  // first client's tables and keymaps. No key, text or inference permission
  // is passed. Explicit restrictions still tear down this untouched load.
  const auto& input = command->input();
  if (port::IsLinux() && mitsume_worker_ && session_map_->Size() == 0 &&
      input.has_capability() && !input.has_config() &&
      AllowsModelStartup(input) &&
      config_ == config::ConfigHandler::GetSharedConfig() &&
      AllowMitsumePreparation(*config_, *request_)) {
    const auto model = ConfiguredModel(*config_);
    if (mitsume_worker_->IsModelAvailable(model)) {
      mitsume_worker_->PrepareFirstClient(model);
    }
  }

  // CreateSession is called on a relatively safer timing to reload engine_.
  MaybeReloadEngine(command);

  std::unique_ptr<session::Session> session = NewSession();
  if (!session) {
    LOG(ERROR) << "Cannot allocate new Session";
    return false;
  }

  if (command->input().has_capability()) {
    session->set_client_capability(command->input().capability());
  }

  if (command->input().has_application_info()) {
    session->set_application_info(command->input().application_info());
  }

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
  session->SetFeedbackProfile(&feedback_profile_);
#endif
  const SessionID new_id = CreateNewSessionID();
  SessionElement* element = session_map_->Insert(new_id);
  element->value = std::move(session);
  command->mutable_output()->set_id(new_id);

  // The created session has not been fully initialized yet.
  // Even with unchanged config and request, the new session needs all of its
  // settings, keymap and table to be initialized.
  UpdateSessions(nullptr, SessionUpdate::kInitialize, element->value.get());

  // session is not empty.
  last_session_empty_time_ = absl::InfinitePast();

  return true;
}

bool SessionHandler::DeleteSession(commands::Command* command) {
  DeleteSessionID(command->input().id());
  engine_->Sync();
  return true;
}

// Scan all sessions and find and delete session which is either
// (a) The session is not activated for 60min
// (b) The session is created but not accessed for 5min
// (c) application is already terminated.
// Also, if timeout is enabled, shutdown server if there is
// no active session and client doesn't send any conversion
// request to the server for FLAGS_timeout sec.
bool SessionHandler::Cleanup(commands::Command* command) {
  const absl::Time current_time = Clock::GetAbslTime();

  // suspend/hibernation may happen
  absl::Duration suspend_time = absl::ZeroDuration();
#ifndef MOZC_DISABLE_SESSION_WATCHDOG
  if (last_cleanup_time_ != absl::InfinitePast() &&
      session_watch_dog_.has_value() &&
      (current_time - last_cleanup_time_) >
          2 * session_watch_dog_->interval()) {
    suspend_time =
        current_time - last_cleanup_time_ - session_watch_dog_->interval();
    LOG(WARNING) << "server went to suspend mode for " << suspend_time;
  }
#endif  // MOZC_DISABLE_SESSION_WATCHDOG

  // allow [1..600] sec. default: 300
  const absl::Duration create_session_timeout =
      suspend_time + std::max(absl::Seconds(1),
                              std::min(absl::Seconds(absl::GetFlag(
                                           FLAGS_last_create_session_timeout)),
                                       absl::Seconds(600)));

  // allow [10..7200] sec. default 3600
  const absl::Duration last_command_timeout =
      suspend_time +
      std::max(
          absl::Seconds(10),
          std::min(absl::Seconds(absl::GetFlag(FLAGS_last_command_timeout)),
                   absl::Seconds(7200)));

  std::vector<SessionID> remove_ids;
  for (const SessionElement& element : *session_map_) {
    const session::Session* session = element.value.get();
    if (!IsApplicationAlive(session)) {
      MOZC_VLOG(2) << "Application is not alive. Removing: " << element.key;
      remove_ids.push_back(element.key);
    } else if (session->last_command_time() == absl::InfinitePast()) {
      // no command is executed
      if ((current_time - session->create_session_time()) >=
          create_session_timeout) {
        remove_ids.push_back(element.key);
      }
    } else {  // some commands are executed already
      if ((current_time - session->last_command_time()) >=
          last_command_timeout) {
        remove_ids.push_back(element.key);
      }
    }
  }

  for (size_t i = 0; i < remove_ids.size(); ++i) {
    DeleteSessionID(remove_ids[i]);
    MOZC_VLOG(1) << "Session ID " << remove_ids[i] << " is removed by server";
  }

  // Sync all data. This is a regression bug fix http://b/3033708
  engine_->Sync();

  // timeout is enabled.
  if (absl::GetFlag(FLAGS_timeout) > 0 &&
      (current_time - last_session_empty_time_) >=
          suspend_time + absl::Seconds(absl::GetFlag(FLAGS_timeout))) {
    Shutdown(command);
  }

  last_cleanup_time_ = current_time;

  return true;
}

bool SessionHandler::ImportUserDictionary(commands::Command* command) {
  if (!command->input().has_user_dictionary_import_data()) {
    return false;
  }

  auto* user_dictionary_import_data =
      command->mutable_input()->mutable_user_dictionary_import_data();

  if (!user_dictionary_import_data ||
      !user_dictionary_import_data->has_dictionary_name() ||
      !user_dictionary_import_data->has_data()) {
    return false;
  }

  // ImportUserDictionary is async. It returns immediately.
  engine_->ImportUserDictionary(
      std::move(*user_dictionary_import_data->mutable_dictionary_name()),
      std::move(*user_dictionary_import_data->mutable_data()));

  // Since `data` is moved, clear the proto for safety.
  command->mutable_input()->clear_user_dictionary_import_data();

  return true;
}

bool SessionHandler::IsEngineReloadPathAllowed(absl::string_view path) const {
  return allowed_engine_reload_paths_.contains(kAllowAllEngineReloadPaths) ||
         allowed_engine_reload_paths_.contains(path);
}

bool SessionHandler::SendEngineReloadRequest(commands::Command* command) {
  if (!command->input().has_engine_reload_request()) {
    return false;
  }
  const EngineReloadRequest& request = command->input().engine_reload_request();
  if (!IsEngineReloadPathAllowed(request.file_path())) {
    DLOG(WARNING) << "SEND_ENGINE_RELOAD_REQUEST is rejected for path: "
                  << request.file_path();
    return NoOperation(command);
  }
  if (!engine_->SendEngineReloadRequest(request)) {
    return false;
  }
  command->mutable_output()->mutable_engine_reload_response()->set_status(
      EngineReloadResponse::ACCEPTED);
  return true;
}

bool SessionHandler::NoOperation(commands::Command* command) { return true; }

bool SessionHandler::ReloadSupplementalModel(commands::Command* command) {
  if (!command->input().has_engine_reload_request()) {
    return false;
  }
  const EngineReloadRequest& request = command->input().engine_reload_request();
  if (!IsEngineReloadPathAllowed(request.file_path())) {
    DLOG(WARNING) << "RELOAD_SUPPLEMENTAL_MODEL is rejected for path: "
                  << request.file_path();
    return NoOperation(command);
  }
  if (!engine_->SendSupplementalModelReloadRequest(request)) {
    return false;
  }
  command->mutable_output()->mutable_engine_reload_response()->set_status(
      EngineReloadResponse::ACCEPTED);
  return true;
}

// Create Random Session ID in order to make the session id unpredictable
SessionID SessionHandler::CreateNewSessionID() {
  while (true) {
    // don't allow id == 0, as it is reserved for "invalid id"
    const SessionID id =
        absl::Uniform<SessionID>(absl::IntervalClosed, bitgen_, 1,
                                 std::numeric_limits<SessionID>::max());
    if (!session_map_->HasKey(id)) {
      return id;
    }

    LOG(WARNING) << "Session ID " << id << " is already used. retry";
  }
}

bool SessionHandler::DeleteSessionID(SessionID id) {
  std::unique_ptr<session::Session>* session = session_map_->MutableLookup(id);
  if (session == nullptr || !*session) {
    LOG_IF(WARNING, id != 0) << "cannot find SessionID " << id;
    return false;
  }
  session->reset();

  session_map_->Erase(id);  // remove from LRU

  // if session gets empty, save the timestamp
  if (last_session_empty_time_ == absl::InfinitePast() &&
      session_map_->Size() == 0) {
    last_session_empty_time_ = Clock::GetAbslTime();
  }

  return true;
}
}  // namespace mozc

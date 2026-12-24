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

#include "engine/engine.h"

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "base/util.h"
#include "converter/converter.h"
#include "converter/converter_interface.h"
#include "converter/immutable_converter.h"
#include "converter/immutable_converter_interface.h"
#include "config/config_handler.h"
#include "config/local_lexicon_config.h"
#include "config/external_dictionary_config.h"
#include "data_manager/data_manager.h"
#include "dictionary/dictionary_impl.h"
#include "dictionary/external_dictionary_manager.h"
#include "dictionary/user_dictionary.h"
#include "engine/data_loader.h"
#include "engine/dictionary_cost_response.h"
#include "engine/minimal_converter.h"
#include "engine/modules.h"
#include "engine/pinned_candidate_store.h"
#include "engine/supplemental_model_interface.h"
#include "prediction/predictor.h"
#include "protocol/dictionary_cost_limits.h"
#include "protocol/engine_builder.pb.h"
#include "rewriter/rewriter.h"
#include "rewriter/rewriter_interface.h"

namespace mozc {
namespace {

using ExternalSource = dictionary::ExternalDictionaryManager::SourceSpec;

// Reconcile path order, matching mode and decoder together.
std::vector<ExternalSource> GetActiveExternalSources(
    const config::Config& config) {
  std::vector<ExternalSource> sources;
  if (config.enable_external_dictionary()) {
    using SourceOptions = config::ExternalDictionarySourceOptions;
    for (const auto& source : config::GetExternalDictionarySources(config)) {
      sources.push_back({source.path(),
                         source.match_mode() == SourceOptions::EXACT_AND_PREFIX,
                         source.charset()});
    }
  }
  return sources;
}

// Cold start and explicit reload reconcile the manager with the current config.
void ConfigureExternalDictionary(const engine::Modules& modules) {
  const auto manager = modules.GetExternalDictionaryManager();
  if (!manager) return;
  manager->SetSources(
      GetActiveExternalSources(*config::ConfigHandler::GetSharedConfig()));
}

}  // namespace

absl::StatusOr<std::unique_ptr<Engine>> Engine::CreateEngine(
    std::unique_ptr<const DataManager> data_manager) {
  absl::StatusOr<std::unique_ptr<engine::Modules>> modules_status =
      engine::Modules::Create(std::move(data_manager));
  if (!modules_status.ok()) {
    return modules_status.status();
  }
  return CreateEngine(std::move(modules_status.value()));
}

absl::StatusOr<std::unique_ptr<Engine>> Engine::CreateEngine(
    std::unique_ptr<engine::Modules> modules) {
  auto engine = std::make_unique<Engine>();
  absl::Status engine_status = engine->Init(std::move(modules));
  if (!engine_status.ok()) {
    return engine_status;
  }
  return engine;
}

std::unique_ptr<Engine> Engine::CreateEngine() {
  return std::make_unique<Engine>();
}

Engine::Engine() : minimal_converter_(CreateMinimalConverter()) {}

absl::Status Engine::ReloadModules(std::unique_ptr<engine::Modules> modules) {
  absl::Status status = Init(std::move(modules));
  if (!status.ok()) {
    return status;
  }
  // Reloads the new converter after `Init()` destroys the old converter (which
  // flushes any pending user history to disk) so the new converter picks up the
  // latest on-disk state.
  ReloadAndWait();
  return absl::OkStatus();
}

absl::Status Engine::Init(std::unique_ptr<engine::Modules> modules) {
  // Configure newly constructed modules as well as module replacements;
  // otherwise cold start would require a manual RELOAD command.
  ConfigureExternalDictionary(*modules);
  auto immutable_converter_factory = [](const engine::Modules& modules) {
    return std::make_unique<ImmutableConverter>(modules);
  };

  auto predictor_factory =
      [](const engine::Modules& modules, const ConverterInterface& converter,
         const ImmutableConverterInterface& immutable_converter) {
        return std::make_unique<prediction::Predictor>(modules, converter,
                                                       immutable_converter);
      };

  auto rewriter_factory = [](const engine::Modules& modules) {
    return std::make_unique<Rewriter>(modules);
  };

  async_user_dictionary_importer_ =
      std::make_unique<user_dictionary::AsyncUserDictionaryImporter>(
          modules->GetUserDictionary());

  auto converter = std::make_shared<converter::Converter>(
      std::move(modules), immutable_converter_factory, predictor_factory,
      rewriter_factory);

  if (!converter) {
    return absl::ResourceExhaustedError("engine.cc: converter_ is null");
  }

  converter_ = std::move(converter);
  converter_->ConfigureLocalLexicons(
      *config::ConfigHandler::GetSharedConfig());
  if (pending_supplemental_model_request_.has_value()) {
    converter_->modules().GetSupplementalModel().LoadAsync(
        *pending_supplemental_model_request_);
    pending_supplemental_model_request_.reset();
  }

  return absl::OkStatus();
}

commands::LocalLexiconReport Engine::GetLocalLexiconReport(
    const config::Config& cfg) const {
  commands::LocalLexiconReport report;
  if (!converter_ || !config::ValidLocalLexicons(cfg)) return report;
  if (config::LocalLexiconsPaused(cfg)) {
    for (int i = 0; i < cfg.local_lexicon_ids_size(); ++i) {
      report.add_entries()->set_state(commands::LocalLexiconReport::PAUSED_BY_CONFIG);
    }
  } else {
    report = converter_->LocalLexiconReport(cfg);
  }
  if (cfg.enable_external_dictionary() && !config::LocalLexiconsPaused(cfg)) {
    using Issue = dictionary::ExternalDictionaryManager::Problem;
    using Row = commands::LocalLexiconReport::CandidateSource;
    if (auto manager = converter_->modules().GetExternalDictionaryManager()) {
      for (const auto& info : manager->GetSourceReports(GetActiveExternalSources(cfg))) {
        auto* row = report.add_candidate_sources();
        switch (info.problem) {
          case Issue::kNone: break;
          case Issue::kFile: row->set_problem(Row::FILE_ERROR); break;
          case Issue::kChanged: row->set_problem(Row::READING_CHANGED_FILE); break;
          case Issue::kEncoding: row->set_problem(Row::INVALID_ENCODING); break;
          case Issue::kFormat: row->set_problem(Row::INVALID_TSV); break;
          case Issue::kLimit: row->set_problem(Row::LIMIT_EXCEEDED); break;
        }
        row->set_line(static_cast<uint32_t>(info.line));
        row->set_loaded(info.loaded);
        if (info.loaded) {
          row->set_entry_count(static_cast<uint32_t>(info.count));
          row->set_resolved_charset(info.charset);
        }
      }
    }
  }
  if (converter_->modules().GetUserDictionary().ContextEntriesSkipped()) {
    report.set_context_entries_skipped(true);
  }
  return report;
}

void Engine::ApplyConfig(const config::Config& previous,
                         const config::Config& current) {
  if (!converter_) return;
  if (previous.local_lexicon_ids_size() || current.local_lexicon_ids_size()) {
    converter_->ConfigureLocalLexicons(current);
  }
  const auto manager = converter_->modules().GetExternalDictionaryManager();
  if (!manager) return;
  const auto old_sources = GetActiveExternalSources(previous);
  auto sources = GetActiveExternalSources(current);
  if (old_sources == sources) {
    return;
  }
  // Avoid entering the manager's lock at all for unrelated config changes.
  manager->SetSources(std::move(sources));
}

bool Engine::Reload() {
  engine::PinnedCandidateStore::Instance().Invalidate();
  if (!converter_) return false;
  converter_->ConfigureLocalLexicons(
      *config::ConfigHandler::GetSharedConfig(), /*refresh=*/true);
  ConfigureExternalDictionary(converter_->modules());
  return converter_->Reload();
}

bool Engine::Sync() { return converter_ && converter_->Sync(); }

bool Engine::Wait() { return converter_ && converter_->Wait(); }

bool Engine::ReloadAndWait() { return Reload() && Wait(); }

bool Engine::LookupDictionaryCostEntries(
    absl::string_view reading, uint32_t max_entries_per_source,
    commands::DictionaryCostLookupResult* result) const {
  if (result == nullptr) {
    return false;
  }
  result->Clear();
  if (!converter_ || reading.empty() ||
      reading.size() > commands::kDictionaryCostMaxReadingBytes ||
      !Util::IsValidUtf8(reading) || max_entries_per_source == 0) {
    return false;
  }
  // Decline for alternative or mock dictionaries without the concrete API.
  const auto* dictionary_impl = dynamic_cast<const dictionary::DictionaryImpl*>(
      &converter_->modules().GetDictionary());
  if (dictionary_impl == nullptr) {
    return false;
  }
  const dictionary::DictionaryCostLookupResult raw =
      dictionary_impl->LookupExactCostEntries(
          reading, std::min(max_entries_per_source,
                            commands::kDictionaryCostMaxEntriesPerSource));
  engine::internal::BuildBoundedDictionaryCostResponse(raw, result);
  return true;
}

bool Engine::ClearUserHistory() {
  if (converter_) {
    converter_->rewriter().Clear();
  }
  return true;
}

bool Engine::ClearUserPrediction() {
  return converter_ && converter_->predictor().ClearAllHistory();
}

bool Engine::ClearUnusedUserPrediction() {
  return converter_ && converter_->predictor().ClearUnusedHistory();
}

bool Engine::AddUserHistory(absl::string_view key, absl::string_view value) {
  return converter_ && converter_->AddUserHistory(key, value);
}

bool Engine::MaybeReloadEngine(EngineReloadResponse* response) {
  if (!converter_ || always_wait_for_testing_) {
    loader_.Wait();
  }

  if (loader_.IsRunning() || !loader_response_) {
    return false;
  }

  *response = std::move(loader_response_->response);

  const absl::Status reload_status =
      ReloadModules(std::move(loader_response_->modules));
  if (reload_status.ok()) {
    response->set_status(EngineReloadResponse::RELOADED);
  }
  loader_response_.reset();

  return reload_status.ok();
}

bool Engine::SendEngineReloadRequest(const EngineReloadRequest& request) {
  return loader_.StartNewDataBuildTask(
      request, [this](std::unique_ptr<DataLoader::Response> response) {
        loader_response_ = std::move(response);
        return absl::OkStatus();
      });
}

bool Engine::SendSupplementalModelReloadRequest(
    const EngineReloadRequest& request) {
  if (converter_) {
    converter_->modules().GetSupplementalModel().LoadAsync(request);
  } else {
    pending_supplemental_model_request_ = request;
  }
  return true;
}

void Engine::ClearOldSupplementalModels() {
  if (converter_) {
    converter_->modules().GetSupplementalModel().ClearOldModels();
  }
}

void Engine::ImportUserDictionary(std::string name, std::string tsv) {
  if (async_user_dictionary_importer_) {
    async_user_dictionary_importer_->Import(std::move(name), std::move(tsv));
  }
}

}  // namespace mozc

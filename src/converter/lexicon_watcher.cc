// Copyright 2026 Mozkey contributors.
#include "converter/lexicon_watcher.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "base/container/tuple.h"
#include "base/system_util.h"
#include "config/local_lexicon_config.h"
#include "config/local_lexicon_id.h"
#include "converter/lexicon_reload.h"
#include "data_manager/data_manager.h"
#include "dictionary/local_lexicon_file.h"
#include "dictionary/user_pos.h"

namespace mozc {
namespace {
using ReportData = commands::LocalLexiconReport;
using File = dictionary::LocalLexiconFile;
using Clock = std::chrono::steady_clock;
template <class Sources>
bool SameRegistrations(const config::Config& cfg, const Sources& sources) {
  if (static_cast<size_t>(cfg.local_lexicon_ids_size()) != sources.size())
    return false;
  for (const auto& id : cfg.local_lexicon_ids()) {
    auto it = sources.find(id);
    if (it == sources.end() || !it->second.Matches(config::LexiconRule(cfg, id)))
      return false;
  }
  return true;
}
struct Probe {
  ReportData::Entry status;
  File::Stamp stamp = {};
  Clock::time_point refresh{};
};
}  // namespace

LexiconWatcher::~LexiconWatcher() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
  }
  wake_.notify_one();
  if (worker_.joinable()) worker_.join();
}

void LexiconWatcher::Configure(const config::Config& cfg, bool refresh) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::map<std::string, Source> next;
  if (!config::LocalLexiconsPaused(cfg) && config::ValidLocalLexicons(cfg)) {
    for (const auto& name : cfg.local_lexicon_ids()) {
      const auto* rule = config::LexiconRule(cfg, name);
      const auto it = sources_.find(name);
      // A changed default is a fresh registration, even for identical bytes.
      // A bad file cannot keep a pin from a withdrawn default.
      const auto id = it != sources_.end() && it->second.Matches(rule)
                          ? it->second.id : ++next_id_;
      next.emplace(name, rule ? Source{id, rule->mode(), rule->file_path(),
                                       rule->text_format(), rule->charset(), rule->missing_pos()}
                              : Source{id, "normal", {}, {}, {}, {}});
    }
  }
  if (next == sources_ && (!refresh || next.empty())) return;
  sources_.swap(next);
  ++generation_;  // Withdraw the previous view before any new I/O.
  if (!worker_.joinable() && !sources_.empty()) {
    worker_ = std::thread(&LexiconWatcher::Run, this);
  }
  wake_.notify_one();
}

ReportData LexiconWatcher::Report(const config::Config& cfg) const {
  ReportData result;
  std::lock_guard<std::mutex> lock(mutex_);
  if (stop_ || !config::ValidLocalLexicons(cfg) || !SameRegistrations(cfg, sources_)) return result;
  for (const auto& name : cfg.local_lexicon_ids()) {
    const auto it = sources_.find(name);
    auto* row = result.add_entries();
    if (published_ != generation_) {
      row->set_state(ReportData::PENDING_READ);
    } else if (const auto found = status_.find(it->second.id);
               found != status_.end()) {
      *row = found->second;
    }
  }
  return result;
}

void LexiconWatcher::Run() {
  const auto pos = make_unique_from_tuples<dictionary::UserPos>(
      modules_.GetDataManager().GetUserPosData());
  LexiconReload reload(*pos);
  LexiconReload::Index ready;
  bool full_retry = false;
  std::map<uint64_t, Probe> probes;
  const std::string profile = SystemUtil::GetUserProfileDirectory();
  uint64_t observed = 0;
  std::unique_lock<std::mutex> lock(mutex_);
  for (;;) {
    if (stop_) return;
    const bool refresh = observed != generation_ || full_retry;
    observed = generation_;
    const auto sources = sources_;
    lock.unlock();

    std::map<uint64_t, Probe> next;
    for (const auto& [name, source] : sources) {
      const auto id = source.id;
      const auto it = probes.find(id);
      next.emplace(id, it == probes.end() ? Probe{} : it->second);
    }
    for (const auto& [id, probe] : probes) {
      if (!next.contains(id)) reload.Remove(id);
    }
    probes.swap(next);
    for (const auto& [name, source] : sources) {
      const auto id = source.id;
      {
        std::lock_guard<std::mutex> check(mutex_);
        if (stop_ || generation_ != observed) break;
      }
      auto& probe = probes.at(id);
      const bool full = refresh || Clock::now() >= probe.refresh;
      const auto* previous = full ? nullptr : &probe.stamp;
      File file = source.path.empty()
          ? dictionary::ReadLocalLexicon(profile, name, previous)
          : dictionary::ReadDictionaryFile(source.path, previous);
      if (file.state == File::kRevoked) {
        reload.Remove(id);
        probe = {};
        probe.status.set_state(ReportData::UNAVAILABLE_SOURCE);
      } else if (file.state == File::kRetry || file.state == File::kTooLarge) {
        probe.status.set_state(file.state == File::kTooLarge
                                   ? ReportData::OVER_LIMIT
                                   : ReportData::RETRY_READ);
        probe.status.set_using_previous(reload.HasRows(id));
        probe.refresh = {};  // Always retry even if the old stamp reappears.
      } else if (file.state == File::kRead) {
        const bool ok = reload.Replace(id, std::move(file.bytes), source.mode,
                                       source.format, source.charset, source.missing_pos);
        probe.status.set_state(!ok ? ReportData::INVALID_DATA
                                   : reload.HasRows(id) ? ReportData::LOADED
                                                        : ReportData::EMPTY_SOURCE);
        probe.status.set_using_previous(!ok && reload.HasRows(id));
        if (ok && reload.HasRows(id)) {
          probe.status.set_last_sync_unix_ms(
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::system_clock::now().time_since_epoch()).count());
        } else if (!reload.HasRows(id)) {
          probe.status.clear_last_sync_unix_ms();
        }
        // Avoid reparsing the same malformed or overloaded source every poll.
        probe.stamp = file.stamp;
        probe.refresh = Clock::now() + std::chrono::seconds(ok ? 30 : 10);
      }
    }

    full_retry = !reload.Finish(&ready);
    std::map<uint64_t, ReportData::Entry> status;
    for (const auto& [id, probe] : probes) {
      auto& row = status[id];
      if (full_retry) {
        row.set_state(ReportData::TOTAL_LIMIT);
      } else {
        row = probe.status;
        if (!reload.HasRows(id)) row.clear_last_sync_unix_ms();
        if (reload.HasRows(id) || row.state() == ReportData::EMPTY_SOURCE)
          row.set_loaded_rows(static_cast<uint32_t>(reload.Rows(id)));
      }
    }
    auto publish = ready;
    lock.lock();
    if (stop_) return;
    if (generation_ != observed) {
      lock.unlock();
      publish.reset();
      lock.lock();
      continue;
    }
    status_.swap(status);  // Publish status and the matching index together.
    active_.swap(publish);
    published_ = observed;
    lock.unlock();
    publish.reset();  // Release the old view outside the mutex.
    lock.lock();
    const auto changed = [&] { return stop_ || generation_ != observed; };
    if (sources_.empty()) {
      wake_.wait(lock, changed);
    } else {
      wake_.wait_for(lock, std::chrono::seconds(full_retry ? 10 : 2), changed);
    }
  }
}

LexiconWatcher::Snapshot LexiconWatcher::Acquire(const config::Config& cfg) const {
  if (cfg.local_lexicon_ids_size() == 0 || config::LocalLexiconsPaused(cfg) ||
      !config::ValidLocalLexicons(cfg)) return {};
  std::lock_guard<std::mutex> lock(mutex_);
  if (stop_ || published_ != generation_ ||
      !SameRegistrations(cfg, sources_)) return {};
  return {active_, generation_};
}

bool LexiconWatcher::IsCurrent(const Snapshot& snapshot) const {
  if (!snapshot.index) return true;  // No external contribution.
  std::lock_guard<std::mutex> lock(mutex_);
  return !stop_ && generation_ == snapshot.generation &&
         published_ == generation_ && active_ == snapshot.index;
}

}  // namespace mozc

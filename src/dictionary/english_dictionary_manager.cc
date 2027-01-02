// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#include "dictionary/english_dictionary_manager.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "composer/english_input_exceptions.h"
#include "config/english_source_config.h"
#include "config/local_lexicon_config.h"
#include "dictionary/english_dictionary_file.h"
#include "dictionary/english_dictionary_merge.h"

namespace mozc::dictionary {
namespace {
using Clock = std::chrono::steady_clock;
using Config = config::Config;
using File = EnglishDictionaryFile;
using Report = commands::LocalLexiconReport::EnglishSource;
using Decision = EnglishMergeResult::Decision;
using Rules = composer::EnglishInputExceptions;

const char* Code(File::Problem problem) {
  switch (problem) {
    case File::Problem::kNone:
      return "";
    case File::Problem::kFile:
      return "file";
    case File::Problem::kChanged:
      return "changed";
    case File::Problem::kEncoding:
      return "encoding";
    case File::Problem::kFormat:
      return "format";
    case File::Problem::kLimit:
      return "limit";
    case File::Problem::kDuplicate:
      return "duplicate";
    case File::Problem::kInvalid:
      return "invalid";
    case File::Problem::kEmpty:
      return "empty";
  }
  return "invalid";
}

struct Source {
  std::string path;
  Report report;
  std::shared_ptr<const File> good;
  std::shared_ptr<const std::string> pending;
  Clock::time_point checked{};
  // Retain only the identity of a rejected file, never its bytes or rows.
  std::optional<LocalLexiconFile::Stamp> rejected;

  void Error(const char* code, size_t line = 0) {
    rejected.reset();
    pending.reset();
    report.set_state(Report::READ_ERROR);
    report.set_problem(code);
    report.set_line(line);
    report.set_stale(good != nullptr);
  }

  void Ready() {
    report.set_state(Report::READY);
    report.clear_problem();
    report.clear_line();
    report.set_stale(false);
    report.set_count(good->entries.size());
  }
};

using Sources = std::vector<Source>;

EnglishMergeResult Merge(const Config& base, const Sources& sources) {
  std::vector<EnglishRows> files;
  files.reserve(sources.size());
  for (const auto& source : sources) {
    files.push_back(source.good ? EnglishRows(source.good->entries)
                                : EnglishRows());
  }
  return MergeEnglishDictionaries(base, files);
}

bool SameRows(EnglishRows a, EnglishRows b) {
  return a.size() == b.size() &&
         std::equal(a.begin(), a.end(), b.begin(),
                    [](const auto& x, const auto& y) {
                      return x.input() == y.input() &&
                             x.preferred() == y.preferred() &&
                             x.enabled() == y.enabled() &&
                             x.behavior() == y.behavior();
                    });
}

// A restored file or a changed stamp must pass two independent reads. Keep
// only the pending bytes between reads, never an extra parsed dictionary.
bool Read(Source& source, bool force) {
  if (source.report.state() == Report::DISABLED) return false;
  const auto now = Clock::now();
  const LocalLexiconFile::Stamp* previous = nullptr;
  if (!force && !source.pending && now - source.checked < std::chrono::minutes(1)) {
    if (source.rejected) {
      previous = &*source.rejected;
    } else if (source.good && source.report.state() == Report::READY) {
      previous = &source.good->stamp;
    }
  }
  // A probe still opens and verifies the file. Only skip parsing when the
  // last stable observation is unchanged. Never extend the full-read timer.
  File file = ReadEnglishDictionaryFile(source.path, previous);
  if (file.unchanged) return false;
  source.rejected.reset();
  if (file.problem != File::Problem::kNone) {
    source.Error(Code(file.problem), file.line);
    if (file.complete) {
      source.rejected = file.stamp;
      source.checked = now;
    }
    return false;
  }
  if (source.good && SameRows(source.good->entries, file.entries)) {
    // A touch, reformat or recovery does not invalidate live/undo work.
    source.pending.reset();
    std::string().swap(file.bytes);
    source.good = std::make_shared<const File>(std::move(file));
    source.checked = now;
    source.Ready();
    return false;
  }
  if (!source.pending || *source.pending != file.bytes) {
    source.pending = std::make_shared<const std::string>(std::move(file.bytes));
    // A rejected update can remain unchanged for many polls. Keep its
    // diagnostic visible until it fits or a different error is observed.
    if (source.report.problem() == "capacity") return false;
    source.report.set_state(Report::LOADING);
    source.report.clear_line();
    source.report.clear_problem();
    source.report.set_stale(source.good != nullptr);
    return false;
  }
  source.pending.reset();
  std::string().swap(file.bytes);
  source.good = std::make_shared<const File>(std::move(file));
  source.checked = now;
  source.Ready();
  source.report.set_last_success_unix_seconds(
      std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
  return true;
}

bool Fits(const Config& base, const Sources& sources) {
  size_t upper_bound = base.english_input_exceptions_size();
  for (const auto& item : sources) {
    if (item.good) upper_bound += item.good->entries.size();
  }
  return upper_bound <= kMaxEnglishFileEntries ||
         !Merge(base, sources).overflow;
}

bool Refresh(const Config& base, Sources& sources, bool force) {
  // Evaluate all stable replacements together. At the limit two dictionaries
  // may rename a shared key in the same update. Neither fits in isolation.
  Sources proposed = sources;
  std::vector<size_t> changed;
  for (size_t i = 0; i < sources.size(); ++i) {
    if (Read(proposed[i], force)) {
      changed.push_back(i);
    } else {
      sources[i] = proposed[i];  // carry over errors, stamps and first reads
    }
  }
  if (changed.empty()) return false;
  if (Fits(base, proposed)) {
    sources = std::move(proposed);
    return true;
  }

  // Over budget. Try the individual updates in registration order, keeping
  // every other serving file, including lower-priority ones. Retain verified
  // pending bytes so staggered edits can converge on the next poll.
  bool accepted = false;
  for (const size_t i : changed) {
    Source& source = sources[i];
    std::swap(source, proposed[i]);
    if (changed.size() > 1 && Fits(base, sources)) {
      accepted = true;
      continue;
    }
    std::swap(source, proposed[i]);
    auto pending = std::move(source.pending);
    source.Error("capacity");
    source.pending = std::move(pending);
  }
  return accepted;
}

struct Published {
  std::shared_ptr<const Config> config;
  std::shared_ptr<const Rules::Index> index;
};

Published Build(std::shared_ptr<const Config> base, Sources& sources) {
  if (std::none_of(sources.begin(), sources.end(),
                   [](const Source& s) { return s.good != nullptr; })) {
    return {std::move(base), nullptr};
  }
  auto result = Merge(*base, sources);
  for (size_t i = 0; i < sources.size(); ++i) {
    auto& source = sources[i];
    if (!source.good) continue;
    const auto& trace = result.decisions[i];
    if (!trace.empty() && trace.front() == Decision::kCapacity) {
      // A real change to the internal catalog can consume the available space.
      // Never hide an internal row or truncate a linked file to make it fit.
      source.good.reset();
      source.report.Clear();
      source.Error("capacity");
      continue;
    }
    source.report.set_conflicts(
        std::count_if(trace.begin(), trace.end(), [](Decision decision) {
          return decision != Decision::kAdded &&
                 decision != Decision::kDuplicate;
        }));
  }
  if (result.entries.empty()) return {std::move(base), nullptr};
  auto effective = std::make_shared<Config>(*base);
  effective->clear_english_input_exceptions();
  for (auto& row : result.entries) {
    *effective->add_english_input_exceptions() = std::move(row);
  }
  return {effective, Rules::SharedIndex(effective)};
}
}  // namespace

class EnglishDictionaryManager::Impl {
 public:
  Impl(std::chrono::milliseconds interval, bool start_worker)
      : interval_(interval), start_worker_(start_worker) {}
  ~Impl() {
    {
      std::lock_guard lock(mu_);
      stopping_ = true;
    }
    cv_.notify_one();
    if (worker_.joinable()) worker_.join();
  }

  void Configure(std::shared_ptr<const Config> config) {
    std::lock_guard lock(mu_);
    if (config == base_) return;
    ++generation_;
    base_ = std::move(config);
    Sources next;
    active_ = false;
    if (config::ValidEnglishSources(*base_)) {
      for (const auto& spec : base_->english_dictionary_sources()) {
        Source& source = next.emplace_back();
        source.path = spec.path();
        source.report.set_state(Report::DISABLED);
        if (!spec.enabled() || !base_->enable_english_input_exceptions() ||
            config::LocalLexiconsPaused(*base_))
          continue;
        active_ = true;
        source.report.set_state(Report::LOADING);
        for (auto& old : sources_) {
          if (source.path == old.path && old.good) {
            source = std::move(old);
            break;
          }
        }
      }
    }
    sources_ = std::move(next);
    // No file access in a settings command. Immediately withdraw removed
    // sources and apply internal changes, retaining good files by path.
    Publish(Build(base_, sources_));
    // A paused worker cannot reap retired snapshots. Inactive profiles
    // retain only the snapshots actually owned by sessions or their Undo.
    if (!active_) retired_.clear();
    if (active_ && start_worker_ && !worker_.joinable()) {
      worker_ = std::thread([this] { Loop(); });
    }
    cv_.notify_one();
  }

  std::shared_ptr<const Config> Snapshot() const {
    std::lock_guard lock(publication_mu_);
    return published_.config;
  }

  void Status(commands::Output* output) const {
    std::lock_guard lock(mu_);
    auto* report = output->mutable_local_lexicon_report();
    report->clear_english_sources();
    for (const auto& source : sources_) {
      *report->add_english_sources() = source.report;
    }
  }

  void Poll(bool force) {
    std::lock_guard poll_lock(poll_mu_);
    std::shared_ptr<const Config> base;
    Sources next;
    uint64_t generation;
    {
      std::lock_guard lock(mu_);
      if (!active_ || stopping_) return;
      base = base_;
      generation = generation_;
      next = sources_;
    }
    const bool changed = Refresh(*base, next, force);
    Published update;
    if (changed) update = Build(base, next);
    std::lock_guard lock(mu_);
    if (stopping_ || generation != generation_) return;
    sources_ = std::move(next);
    if (changed) Publish(std::move(update));
    Reclaim();
  }

 private:
  // Writers hold mu_. Readers only copy one shared_ptr under publication_mu_.
  void Publish(Published update) {
    {
      std::lock_guard lock(publication_mu_);
      std::swap(published_, update);
    }
    if (update.index) retired_.push_back(std::move(update));
    Reclaim();
  }

  void Reclaim() {
    // A retained index owns one Config reference in addition to ours.
    // Reclaim off the typing path once all composing/undo readers let go.
    std::erase_if(retired_, [](const Published& p) {
      return p.index.use_count() == 1 && p.config.use_count() == 2;
    });
  }

  void Loop() {
    std::unique_lock lock(mu_);
    while (!stopping_) {
      cv_.wait(lock, [this] { return stopping_ || active_; });
      if (stopping_) return;
      const auto generation = generation_;
      lock.unlock();
      Poll(false);
      lock.lock();
      cv_.wait_for(lock, interval_, [this, generation] {
        return stopping_ || generation_ != generation;
      });
    }
  }

  const std::chrono::milliseconds interval_;
  const bool start_worker_;
  mutable std::mutex mu_;
  mutable std::mutex publication_mu_;
  std::mutex poll_mu_;
  std::condition_variable cv_;
  std::thread worker_;
  bool active_ = false;
  bool stopping_ = false;
  uint64_t generation_ = 0;
  std::shared_ptr<const Config> base_;
  Sources sources_;
  Published published_;
  std::vector<Published> retired_;
};

EnglishDictionaryManager::EnglishDictionaryManager(
    std::chrono::milliseconds interval, bool start_worker)
    : impl_(std::make_unique<Impl>(interval, start_worker)) {}
EnglishDictionaryManager::~EnglishDictionaryManager() = default;

void EnglishDictionaryManager::SetConfig(std::shared_ptr<const Config> config) {
  impl_->Configure(std::move(config));
}
std::shared_ptr<const Config> EnglishDictionaryManager::GetSnapshot() const {
  return impl_->Snapshot();
}
void EnglishDictionaryManager::GetStatus(commands::Output* output) const {
  impl_->Status(output);
}
void EnglishDictionaryManager::PollOnceForTesting(bool force) {
  impl_->Poll(force);
}

}  // namespace mozc::dictionary

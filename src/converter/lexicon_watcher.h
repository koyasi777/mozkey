// Copyright 2026 Mozkey contributors.
#ifndef MOZC_CONVERTER_LEXICON_WATCHER_H_
#define MOZC_CONVERTER_LEXICON_WATCHER_H_

#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "dictionary/ordinary_lexicon.h"
#include "engine/modules.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"

namespace mozc {

// One lazy worker per configured converter. Modules outlive the worker.
// No directory listing, input text, profile I/O or large rebuild under lock.
class LexiconWatcher final {
 public:
  explicit LexiconWatcher(const engine::Modules& modules) : modules_(modules) {}
  ~LexiconWatcher();

  void Configure(const config::Config& cfg, bool refresh = false);
  commands::LocalLexiconReport Report(
      const config::Config& cfg) const;
  struct Snapshot {
    std::shared_ptr<const dictionary::OrdinaryLexicon> index;
    uint64_t generation = 0;
  };
  Snapshot Acquire(const config::Config& cfg) const;
  bool IsCurrent(const Snapshot& snapshot) const;

 private:
  void Run();
  const engine::Modules& modules_;
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  struct Source {
    uint64_t id;
    std::string mode;
    std::string path;
    std::string format;
    std::string charset;
    std::string missing_pos;
    bool Matches(const config::Config::LocalLexiconDefault* rule) const {
      if (!rule) return path.empty() && mode == "normal";
      return mode == rule->mode() && path == rule->file_path() &&
             format == rule->text_format() && charset == rule->charset() &&
             missing_pos == rule->missing_pos();
    }
    bool operator==(const Source&) const = default;
  };
  std::map<std::string, Source> sources_;
  std::map<uint64_t, commands::LocalLexiconReport::Entry> status_;
  uint64_t next_id_ = 0;
  uint64_t generation_ = 0;
  uint64_t published_ = 0;
  bool stop_ = false;
  std::shared_ptr<const dictionary::OrdinaryLexicon> active_;
  std::thread worker_;
};

}  // namespace mozc
#endif  // MOZC_CONVERTER_LEXICON_WATCHER_H_

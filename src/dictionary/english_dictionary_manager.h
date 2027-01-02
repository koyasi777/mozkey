// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_DICTIONARY_ENGLISH_DICTIONARY_MANAGER_H_
#define MOZC_DICTIONARY_ENGLISH_DICTIONARY_MANAGER_H_

#include <chrono>
#include <memory>

#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"

namespace mozc::dictionary {

// Server-owned. Only the worker (or deterministic test poll) opens files.
// Never send the merged Config to a client or persist it as user settings.
class EnglishDictionaryManager final {
 public:
  explicit EnglishDictionaryManager(
      std::chrono::milliseconds interval = std::chrono::seconds(3),
      bool start_worker = true);
  ~EnglishDictionaryManager();
  EnglishDictionaryManager(const EnglishDictionaryManager&) = delete;
  EnglishDictionaryManager& operator=(const EnglishDictionaryManager&) = delete;

  void SetConfig(std::shared_ptr<const config::Config> config);
  std::shared_ptr<const config::Config> GetSnapshot() const;
  void GetStatus(commands::Output* output) const;
  void PollOnceForTesting(bool force = true);

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace mozc::dictionary
#endif  // MOZC_DICTIONARY_ENGLISH_DICTIONARY_MANAGER_H_

// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_MITSUME_NANO_PROCESS_H_
#define MOZC_MITSUME_NANO_PROCESS_H_

#include <sys/types.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "mitsume/worker.h"

namespace mozc::mitsume::internal {

// Owned solely by the dispatch thread. The production caller supplies only
// validated, absolute installation paths. Tests exercise the same transport.
class NanoProcess final {
 public:
  NanoProcess() = default;
  NanoProcess(const NanoProcess&) = delete;
  NanoProcess& operator=(const NanoProcess&) = delete;
  ~NanoProcess() { Stop(); }

  bool Start(const std::string& executable, const std::string& model_directory,
             Model model = Model::kNano,
             const std::function<bool()>& cancelled = {});
  bool Running();
  // A transport failure or cancellation invalidates the framing. The
  // dispatcher must Stop() before starting another operation on failure.
  std::shared_ptr<const Evidence> Convert(
      const Query& query, const PublishForward& publish = {},
      const std::function<bool()>& cancelled = {});
  void Stop();

 private:
  int fd_ = -1;
  pid_t pid_ = -1;
  uint32_t sequence_ = 0;
};

}  // namespace mozc::mitsume::internal

#endif  // MOZC_MITSUME_NANO_PROCESS_H_

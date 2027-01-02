// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_MITSUME_NANO_LINUX_H_
#define MOZC_MITSUME_NANO_LINUX_H_

#include <memory>

#include "mitsume/worker.h"

namespace mozc::mitsume {

std::shared_ptr<Worker> MakeMitsumeWorker();

}  // namespace mozc::mitsume

#endif  // MOZC_MITSUME_NANO_LINUX_H_

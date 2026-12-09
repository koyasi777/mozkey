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

// Session Server

#ifndef MOZC_SESSION_SESSION_SERVER_H_
#define MOZC_SESSION_SESSION_SERVER_H_

#include <memory>
#include <string>

#include "absl/strings/string_view.h"
#include "ipc/ipc.h"
#include "session/session_handler.h"

#ifdef _WIN32
#include "win32/typing_sound/typing_sound_worker.h"
#endif  // _WIN32

#ifdef __APPLE__
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include "session/macos_dictionary_cost_service.h"
#endif  // TARGET_OS_OSX
#endif  // __APPLE__

namespace mozc {

// Session IPC Server
// Usage:
// SessionServer server;
// server.Loop();   // <- Falls into infinite Loop
//
// or
//
// server.LoopAndReturn();   // make a thread
// ..
// server.Wait();
class SessionServer : public IPCServer {
 public:
  SessionServer();
  SessionServer(const SessionServer&) = delete;
  SessionServer& operator=(const SessionServer&) = delete;

  bool Connected() const;

#if defined(__APPLE__) && TARGET_OS_OSX
  // Called only after Connected(), before starting the ordinary IPC loop.
  void StartDictionaryCostService();
#endif  // __APPLE__ && TARGET_OS_OSX

  bool Process(absl::string_view request, std::string* response) override;

 private:
  std::unique_ptr<SessionHandler> session_handler_;
#ifdef _WIN32
  win32::typing_sound::Worker typing_sound_worker_;
#endif  // _WIN32
#if defined(__APPLE__) && TARGET_OS_OSX
  // Destroy (join) the auxiliary worker before destroying session_handler_.
  MacDictionaryCostService dictionary_cost_service_;
#endif  // __APPLE__ && TARGET_OS_OSX
};

}  // namespace mozc

#endif  // MOZC_SESSION_SESSION_SERVER_H_

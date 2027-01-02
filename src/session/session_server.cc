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

// SessionServer is a subclass of IPCServer. It receives requests from Mozc
// clients via IPC connection. The requests and responses are serialized
// protocol buffers in string.

#include "session/session_server.h"

#include <memory>
#include <string>

#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "base/vlog.h"
#include "engine/engine_factory.h"
#include "ipc/ipc.h"
#include "ipc/named_event.h"
#include "protocol/commands.pb.h"
#include "session/session_handler.h"
#include "typing_sound/typing_sound_request.h"

#if defined(__APPLE__) && TARGET_OS_OSX
#include <libproc.h>
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

#include <string_view>

#include "base/const.h"
#include "base/system_util.h"
#include "ipc/macos_dictionary_cost_socket.h"
#endif  // __APPLE__ && TARGET_OS_OSX

namespace {

#ifdef _WIN32
// On Windows, multiple processes can create named pipe objects whose names are
// the same. To reduce the potential risk of DOS, we limit the maximum number
// of pipe instances to 1 here.
constexpr int kNumConnections = 1;
#else   // _WIN32
constexpr int kNumConnections = 10;
#endif  // _WIN32

constexpr absl::Duration kTimeOut = absl::Milliseconds(5000);
constexpr char kSessionName[] = "session";
constexpr char kEventName[] = "session";

}  // namespace

namespace mozc {

SessionServer::SessionServer()
    : IPCServer(kSessionName, kNumConnections, kTimeOut),
      session_handler_(
          std::make_unique<SessionHandler>(EngineFactory::Create().value())) {
  // start session watch dog timer
  session_handler_->StartWatchDog();

#ifdef _WIN32
  // Optional feedback: failure must not prevent conversion or IPC startup.
  if (Connected()) typing_sound_worker_.Start();
#endif  // _WIN32

  // Send a notification event to the UI.
  NamedEventNotifier notifier(kEventName);
  if (!notifier.Notify()) {
    LOG(WARNING) << "NamedEvent " << kEventName << " is not found";
  }
}

bool SessionServer::Connected() const {
  return (session_handler_ && session_handler_->IsAvailable() &&
          IPCServer::Connected());
}

#if defined(__APPLE__) && TARGET_OS_OSX
void SessionServer::StartDictionaryCostService() {
  namespace cost = ipc::dictionary_cost;
  // A development binary must not claim the installed server's endpoint.
  // Both peer paths are derived from the fixed installed bundle layout, not
  // from environment variables or data supplied by a remote process.
  const std::string server_bundle = SystemUtil::GetServerPath();
  const std::string resources = SystemUtil::GetServerDirectory();
  if (server_bundle.empty() || resources.empty()) return;
  const std::string server =
      server_bundle + "/Contents/MacOS/" kProductPrefix "Converter";
  const std::string client = resources +
      "/DictionaryCostInspector.app/Contents/MacOS/DictionaryCostInspector";
  char expected_server[PATH_MAX] = {};
  char expected_client[PATH_MAX] = {};
  char current[PROC_PIDPATHINFO_MAXSIZE] = {};
  if (realpath(server.c_str(), expected_server) == nullptr ||
      proc_pidpath(getpid(), current, sizeof(current)) <= 0 ||
      std::string_view(current) != expected_server ||
      realpath(client.c_str(), expected_client) == nullptr) {
    // Inspection is optional; an old or incomplete package must not prevent
    // normal Japanese input from starting.
    return;
  }
  if (!dictionary_cost_service_.Start(
          cost::EndpointPath(/*create_directory=*/true), {expected_client, 0},
          [this](std::string_view request, std::string* response) {
            return session_handler_->ProcessDictionaryCostRequest(request,
                                                                   response);
          })) {
    LOG(WARNING) << "Dictionary cost inspection endpoint unavailable";
  }
}
#endif  // __APPLE__ && TARGET_OS_OSX

bool SessionServer::Process(absl::string_view request, std::string* response) {
  if (!session_handler_) {
    LOG(WARNING) << "handler is not available";
    return false;  // shutdown the server if handler doesn't exist
  }

  commands::Command command;
  if (!command.mutable_input()->ParseFromString(request)) {
    LOG(WARNING) << "Invalid request";
    response->clear();
    return true;
  }

#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS) && \
    !defined(GOOGLE_JAPANESE_INPUT_BUILD)
  // Use the strict read-only handler on the authenticated session endpoint.
  // Do this before consuming markers or running normal session bookkeeping.
  if (command.input().type() ==
      commands::Input::LOOKUP_DICTIONARY_COST_ENTRIES) {
    if (!session_handler_->ProcessDictionaryCostRequest(request, response)) {
      response->clear();
    }
    return true;
  }
#endif

  // Strip the one-shot marker before conversion or logging. Only a boolean
  // reaches the worker; the key path never reads settings or calls XAudio2.
  [[maybe_unused]] const bool typing_sound_requested =
      typing_sound::TakeRequest(*command.mutable_input());
#ifdef _WIN32
  if (typing_sound_requested) typing_sound_worker_.TryPlay();
#endif  // _WIN32

#if defined(__APPLE__) && TARGET_OS_OSX
  const bool available = dictionary_cost_service_.RunOrdinary(
      [this, &command] { return session_handler_->EvalCommand(&command); });
#else
  const bool available = session_handler_->EvalCommand(&command);
#endif  // __APPLE__ && TARGET_OS_OSX
  if (!available) {
    LOG(WARNING) << "EvalCommand() returned false. Exiting the loop.";
    response->clear();
    return false;
  }

  if (!command.output().SerializeToString(response)) {
    LOG(WARNING) << "SerializeToString() failed";
    response->clear();
    return true;
  }

  // Both ordinary and configuration requests can contain private text.
  MOZC_VLOG(2) << "Session command: " << command.input().type();

  return true;
}
}  // namespace mozc

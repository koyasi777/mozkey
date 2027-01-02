#ifndef MOZC_SESSION_ZENZ_UNIX_SOCKET_CLIENT_H_
#define MOZC_SESSION_ZENZ_UNIX_SOCKET_CLIENT_H_

#include <functional>
#include <string>

#include "absl/time/time.h"
#include "session/zenz_live_corrector.h"

namespace mozc {
namespace session {

// Zenz transport over a local Unix-domain stream socket.
//
// The endpoint path is injected so the transport can be tested independently
// from scorer discovery and process launch. Production selection remains in
// zenz_client_factory.cc. When a scorer launcher is supplied, the client calls
// it only after an absent or stale socket indicates a cold start.
class ZenzUnixSocketClient final : public ZenzClient {
 public:
  // Returns true when the caller should wait for the scorer socket. This covers
  // both a newly spawned process and a launch already in progress. Returns
  // false only when launch definitively failed.
  using ScorerLauncher = std::function<bool()>;
  using CancelCheck = std::function<bool()>;
  // Linux's process-owner launch manager may wait for another thread.
  // Allow the waiting worker to abandon a superseded launch request without
  // interrupting the shared manager's process ownership or reaping.
  using CancellableScorerLauncher =
      std::function<bool(const CancelCheck&)>;

  explicit ZenzUnixSocketClient(std::string socket_path);
  ZenzUnixSocketClient(std::string socket_path,
                       ScorerLauncher scorer_launcher);
  ZenzUnixSocketClient(std::string socket_path,
                       ScorerLauncher scorer_launcher,
                       absl::Duration startup_timeout);
  // On macOS and desktop Linux, a non-empty |expected_peer_executable|
  // must match the
  // kernel-reported image of the process serving the socket.
  ZenzUnixSocketClient(std::string socket_path,
                       ScorerLauncher scorer_launcher,
                       absl::Duration startup_timeout,
                       std::string expected_peer_executable);
  ZenzUnixSocketClient(std::string socket_path,
                       CancellableScorerLauncher scorer_launcher,
                       absl::Duration startup_timeout,
                       std::string expected_peer_executable = {});
  ~ZenzUnixSocketClient() override = default;

  bool IsAvailable() const override;
  void PrepareRuntime() override;
  ZenzLiveResponse Convert(const ZenzLiveRequest& request) override;

 private:
#if !defined(_WIN32)
  friend class ConnectedSocketTestPeer;
  // Takes ownership of the already connected fd. Verifies peer identity
  // before any write. Does not reopen or grant another request deadline.
  ZenzLiveResponse Exchange(int fd, int cancellation_fd,
                            absl::Duration start, absl::Duration deadline,
                            const ZenzLiveRequest& request) const;
#endif
  const std::string socket_path_;
  const ScorerLauncher scorer_launcher_;
  const CancellableScorerLauncher cancellable_scorer_launcher_;
  const absl::Duration startup_timeout_;
  const std::string expected_peer_executable_;
};

}  // namespace session
}  // namespace mozc

#endif  // MOZC_SESSION_ZENZ_UNIX_SOCKET_CLIENT_H_

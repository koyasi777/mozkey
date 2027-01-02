#ifndef MOZC_SESSION_ZENZ_CONNECTED_SOCKET_TEST_PEER_H_
#define MOZC_SESSION_ZENZ_CONNECTED_SOCKET_TEST_PEER_H_

#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>

#include "absl/time/time.h"
#include "session/zenz_unix_socket_client.h"
#include "zenz_scorer/posix_server.h"

namespace mozc::zenz_scorer {
class ConnectedSocketTestPeer {
 public:
  static void Serve(PosixZenzScorerServer& server, int fd) {
    std::string error;
    server.HandleClient(fd, &error);
    close(fd);
  }
};
}  // namespace mozc::zenz_scorer

namespace mozc::session {
// Linux test transport for environments without a listener. The actual
// exchange, peer checks, frame parser and backend run unmodified. Discovery,
// bind/connect and launcher behavior need separate named-socket tests.
class ConnectedSocketTestPeer {
 public:
  static ZenzLiveResponse Run(const ZenzUnixSocketClient& client,
                              zenz_scorer::PosixZenzScorerServer& server,
                              const ZenzLiveRequest& request) {
    const auto start = std::chrono::steady_clock::now();
    const auto limit = std::min(request.adoption_deadline,
        start + std::chrono::milliseconds(request.timeout_msec));
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, fds)) {
      return {};
    }
    std::thread worker([&server, fd = fds[1]] {
      zenz_scorer::ConnectedSocketTestPeer::Serve(server, fd);
    });
    auto result = client.Exchange(fds[0], -1,
        absl::FromChrono(start.time_since_epoch()),
        absl::FromChrono(limit.time_since_epoch()), request);
    worker.join();
    return result;
  }
};
}  // namespace mozc::session
#endif  // MOZC_SESSION_ZENZ_CONNECTED_SOCKET_TEST_PEER_H_

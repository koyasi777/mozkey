// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/common/candidate_click.h"

#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

namespace mozc::unix_frontend {
namespace {
constexpr size_t kTicketSize = 16;
constexpr int kSocketType = SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC;
using Packet = std::array<unsigned char, kTicketSize + 4>;

// Public routing only. The address carries neither the ticket nor any text.
// Abstract AF_UNIX names go away with the receiver and require no files.
socklen_t Address(uint32_t pid, sockaddr_un* addr) {
  addr->sun_family = AF_UNIX;
  const std::string name = "mozkey.ibus.row." + std::to_string(pid);
  addr->sun_path[0] = '\0';
  std::memcpy(addr->sun_path + 1, name.data(), name.size());
  return offsetof(sockaddr_un, sun_path) + 1 + name.size();
}

bool IsRenderer(const ucred& peer, const std::string& expected) {
  if (peer.pid <= 0 || peer.uid != geteuid() || expected.empty()) return false;
  struct stat app{}, installed{};
  const auto proc = "/proc/" + std::to_string(peer.pid) + "/exe";
  return stat(expected.c_str(), &installed) == 0 &&
         S_ISREG(installed.st_mode) && stat(proc.c_str(), &app) == 0 &&
         app.st_dev == installed.st_dev && app.st_ino == installed.st_ino;
}
}  // namespace

std::string NewPageTicket() {
  std::string bytes(kTicketSize, '\0');
  if (getrandom(bytes.data(), bytes.size(), GRND_NONBLOCK) != kTicketSize)
    return {};
  return bytes;
}

int OpenClickReceiver() {
  const int fd = socket(AF_UNIX, kSocketType, 0);
  if (fd < 0) return -1;
  sockaddr_un addr{};
  const auto size = Address(getpid(), &addr);
  const int enable = 1;
  if (bind(fd, reinterpret_cast<const sockaddr*>(&addr), size) != 0 ||
      setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &enable, sizeof(enable)) != 0) {
    close(fd);
    return -1;
  }
  return fd;
}

namespace {
bool SendPacket(uint32_t engine_pid, std::string_view ticket, uint32_t value,
                size_t bytes) {
  if (!engine_pid || ticket.size() != kTicketSize) return false;
  Packet packet{};
  std::memcpy(packet.data(), ticket.data(), kTicketSize);
  for (size_t i = 0; i < bytes; ++i) packet[kTicketSize + i] = value >> (8 * i);
  const int fd = socket(AF_UNIX, kSocketType, 0);
  if (fd < 0) return false;
  sockaddr_un addr{};
  const auto size = Address(engine_pid, &addr);
  const auto n = sendto(fd, packet.data(), kTicketSize + bytes, MSG_NOSIGNAL,
                        reinterpret_cast<const sockaddr*>(&addr), size);
  close(fd);
  return n == static_cast<ssize_t>(kTicketSize + bytes);
}
}  // namespace

std::optional<PageStep> AccumulateWheel(int delta, int& pending, int threshold) {
  if (threshold <= 0) {
    pending = 0;
    return std::nullopt;
  }
  if (!delta) return std::nullopt;
  if ((pending < 0) != (delta < 0)) pending = 0;
  const int64_t sum = static_cast<int64_t>(pending) + delta;
  if (-threshold < sum && sum < threshold) {
    pending = static_cast<int>(sum);
    return std::nullopt;
  }
  pending = 0;
  return delta > 0 ? PageStep::kPrevious : PageStep::kNext;
}

bool SendClick(uint32_t engine_pid, std::string_view ticket, uint32_t row) {
  return SendPacket(engine_pid, ticket, row, 4);
}

static bool ValidStep(PageStep step) {
  return step == PageStep::kPrevious || step == PageStep::kNext ||
         step == PageStep::kPreviousRow || step == PageStep::kNextRow;
}

bool SendPageStep(uint32_t engine_pid, std::string_view ticket, PageStep step) {
  if (!ValidStep(step)) return false;
  // One payload byte keeps old and new receivers unambiguous. Older builds
  // reject the shorter datagram rather than clicking a row.
  return SendPacket(engine_pid, ticket, static_cast<uint8_t>(step), 1);
}

std::optional<CandidateGesture> ReceiveGesture(
    int fd, std::string_view ticket, const std::string& renderer_path) {
  Packet packet{};
  iovec iov{packet.data(), packet.size()};
  alignas(cmsghdr) unsigned char control[CMSG_SPACE(sizeof(ucred))]{};
  msghdr msg{};
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  msg.msg_control = control;
  msg.msg_controllen = sizeof(control);
  const auto n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
  if (n < 0) return {};
  ucred peer{};
  bool unexpected = false;
  for (auto* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
    if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_CREDENTIALS &&
        c->cmsg_len == CMSG_LEN(sizeof(peer)) && !peer.pid) {
      std::memcpy(&peer, CMSG_DATA(c), sizeof(peer));
      continue;
    }
    unexpected = true;
    // Never accept descriptors; close even on truncated control messages.
    if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
      for (size_t i = 0; CMSG_LEN(i + sizeof(int)) <= c->cmsg_len;
           i += sizeof(int)) {
        int received;
        std::memcpy(&received, CMSG_DATA(c) + i, sizeof(received));
        close(received);
      }
    }
  }
  if (unexpected || (n != packet.size() && n != kTicketSize + 1) ||
      msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC) ||
      ticket.size() != kTicketSize ||
      std::memcmp(packet.data(), ticket.data(), kTicketSize) != 0 ||
      !IsRenderer(peer, renderer_path))
    return {};
  if (n == kTicketSize + 1) {
    const auto step = static_cast<PageStep>(packet[kTicketSize]);
    if (!ValidStep(step)) return {};
    return CandidateGesture{step};
  }
  uint32_t row = 0;
  for (unsigned i = 0; i < 4; ++i)
    row |= static_cast<uint32_t>(packet[kTicketSize + i]) << (8 * i);
  return CandidateGesture{std::nullopt, row};
}
}  // namespace mozc::unix_frontend

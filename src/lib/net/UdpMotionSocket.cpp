/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "net/UdpMotionChannel.h"

#include "base/IEventQueue.h"
#include "base/Log.h"

#include <cstring>
#include <map>

namespace {
using namespace std::chrono_literals;
using Channel = UdpMotionChannel;
using Clock = UdpMotionClient::Clock;
#ifdef _WIN32
using Handle = SOCKET;
using Length = int;
constexpr auto invalid = INVALID_SOCKET;
#else
using Handle = int;
using Length = socklen_t;
constexpr int invalid = -1;
#endif

struct Endpoint
{
  sockaddr_storage address{};
  Length size = sizeof(address);

  sockaddr *addr()
  {
    return reinterpret_cast<sockaddr *>(&address);
  }
  const sockaddr *addr() const
  {
    return reinterpret_cast<const sockaddr *>(&address);
  }

  bool operator==(const Endpoint &other) const
  {
    if (address.ss_family != other.address.ss_family) {
      return false;
    }
    if (address.ss_family == AF_INET) {
      const auto *a = reinterpret_cast<const sockaddr_in *>(addr());
      const auto *b = reinterpret_cast<const sockaddr_in *>(other.addr());
      return a->sin_port == b->sin_port && a->sin_addr.s_addr == b->sin_addr.s_addr;
    }
    const auto *a = reinterpret_cast<const sockaddr_in6 *>(addr());
    const auto *b = reinterpret_cast<const sockaddr_in6 *>(other.addr());
    return a->sin6_port == b->sin6_port && a->sin6_scope_id == b->sin6_scope_id &&
           std::memcmp(&a->sin6_addr, &b->sin6_addr, sizeof(a->sin6_addr)) == 0;
  }

  bool parse(const std::string &ip, uint16_t port)
  {
    auto *v4 = reinterpret_cast<sockaddr_in *>(&address);
    if (inet_pton(AF_INET, ip.c_str(), &v4->sin_addr) == 1) {
      v4->sin_family = AF_INET;
      v4->sin_port = htons(port);
      size = sizeof(*v4);
      return true;
    }
    auto *v6 = reinterpret_cast<sockaddr_in6 *>(&address);
    if (inet_pton(AF_INET6, ip.c_str(), &v6->sin6_addr) == 1) {
      v6->sin6_family = AF_INET6;
      v6->sin6_port = htons(port);
      size = sizeof(*v6);
      return true;
    }
    return false;
  }
};

class DatagramSocket
{
public:
  DatagramSocket() = default;
  DatagramSocket(const DatagramSocket &) = delete;
  DatagramSocket &operator=(const DatagramSocket &) = delete;
  ~DatagramSocket()
  {
    closeSocket();
  }

  bool openSocket(int family)
  {
    closeSocket();
    m_fd = ::socket(family, SOCK_DGRAM, IPPROTO_UDP);
    if (m_fd == invalid) {
      return false;
    }
#ifdef _WIN32
    u_long enable = 1;
    if (ioctlsocket(m_fd, FIONBIO, &enable) != 0) {
      return false;
    }
#else
    if (fcntl(m_fd, F_SETFL, O_NONBLOCK) < 0 || fcntl(m_fd, F_SETFD, FD_CLOEXEC) < 0) {
      return false;
    }
#endif
    const int buffer = 512 * 1024;
    setsockopt(m_fd, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&buffer), sizeof(buffer));
    return true;
  }

  uint16_t listenOn(int family)
  {
    if (!openSocket(family)) {
      return 0;
    }
    Endpoint local;
    const bool dual = family == AF_INET6;
    const int off = 0;
    if (dual && setsockopt(m_fd, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char *>(&off), sizeof(off)) != 0) {
      return 0;
    }
    if (!local.parse(dual ? "::" : "0.0.0.0", 0) || ::bind(m_fd, local.addr(), local.size) != 0 ||
        getsockname(m_fd, local.addr(), &local.size) != 0) {
      return 0;
    }
    return ntohs(
        dual ? reinterpret_cast<sockaddr_in6 *>(local.addr())->sin6_port
             : reinterpret_cast<sockaddr_in *>(local.addr())->sin_port
    );
  }

  bool send(const Endpoint &peer, const Channel::Packet &packet)
  {
    const int size = static_cast<int>(packet.size());
    return ::sendto(m_fd, reinterpret_cast<const char *>(packet.data()), size, 0, peer.addr(), peer.size) == size;
  }

  template <class Receive> bool drain(Receive receive)
  {
    // One extra byte distinguishes oversized datagrams truncated by POSIX recvfrom.
    std::array<uint8_t, Channel::Packet{}.size() + 1> bytes;
    for (;;) {
      Endpoint peer;
      const auto n = ::recvfrom(
          m_fd, reinterpret_cast<char *>(bytes.data()), static_cast<int>(bytes.size()), 0, peer.addr(), &peer.size
      );
      if (n < 0) {
#ifdef _WIN32
        const int error = WSAGetLastError();
        if (error == WSAEMSGSIZE || error == WSAEINTR) {
          continue;
        }
        return error == WSAEWOULDBLOCK;
#else
        if (errno == EINTR) {
          continue;
        }
        return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
      }
      if (n == static_cast<int>(Channel::Packet{}.size())) {
        receive(peer, std::span<const uint8_t>(bytes.data(), n));
      }
    }
  }

  void closeSocket()
  {
    if (m_fd != invalid) {
#ifdef _WIN32
      closesocket(m_fd);
#else
      ::close(m_fd);
#endif
      m_fd = invalid;
    }
  }

private:
  Handle m_fd = invalid;
};

struct Counters
{
  Channel::Stats totals;
  Clock::time_point next = Clock::now() + 10s;

  void report(const char *side, Clock::time_point now)
  {
    if (now >= next) {
      LOG_DEBUG(
          "UDP motion %s sent=%llu received=%llu stale=%llu merged=%llu", side,
          static_cast<unsigned long long>(totals.sent), static_cast<unsigned long long>(totals.received),
          static_cast<unsigned long long>(totals.stale), static_cast<unsigned long long>(totals.merged)
      );
      next = now + 10s;
    }
  }
};
} // namespace

struct UdpMotionServer::Impl
{
  struct Route
  {
    explicit Route(const Channel::Setup &setup) : channel(Channel::Role::Server, setup)
    {
    }
    Channel channel;
    std::optional<Endpoint> peer;
    bool active = false;
    Clock::time_point deadline = Clock::now() + 3s;
  };

  explicit Impl(IEventQueue &queue) : events(queue)
  {
  }

  void stop()
  {
    socket.closeSocket();
    port = 0;
    if (timer) {
      events.removeHandler(EventTypes::Timer, timer);
      events.deleteTimer(timer);
      timer = nullptr;
    }
  }

  IEventQueue &events;
  EventQueueTimer *timer = nullptr;
  DatagramSocket socket;
  uint16_t port = 0;
  std::map<uint64_t, Route> routes;
  Counters stats;
};

UdpMotionServer::UdpMotionServer(IEventQueue &events) : m_impl(std::make_unique<Impl>(events))
{
}

UdpMotionServer::~UdpMotionServer()
{
  m_impl->stop();
}

std::optional<Channel::Setup> UdpMotionServer::addSession()
{
  if (Channel::disabled()) {
    return std::nullopt;
  }
  auto &s = *m_impl;
  if (!s.port) {
    s.port = s.socket.listenOn(AF_INET6);
    if (!s.port) {
      s.port = s.socket.listenOn(AF_INET);
    }
  }
  auto setup = Channel::Setup::generate(s.port);
  if (!setup || s.routes.contains(setup->sessionId)) {
    return std::nullopt;
  }
  auto it = s.routes.try_emplace(setup->sessionId, *setup).first;
  if (!it->second.channel.handshake()) {
    s.routes.erase(it);
    return std::nullopt;
  }
  if (!s.timer) {
    s.timer = s.events.newTimer(.010, nullptr);
    s.events.addHandler(EventTypes::Timer, s.timer, [this](const auto &) { poll(); });
  }
  return setup;
}

void UdpMotionServer::removeSession(uint64_t id)
{
  auto &s = *m_impl;
  s.routes.erase(id);
  if (s.routes.empty()) {
    s.stop();
  }
}

void UdpMotionServer::poll()
{
  auto &s = *m_impl;
  if (s.routes.empty()) {
    return;
  }
  const auto now = Clock::now();
  s.stats.report("server", now);
  std::erase_if(s.routes, [now](const auto &entry) { return !entry.second.active && entry.second.deadline < now; });
  const bool ok = s.socket.drain([&](const Endpoint &peer, auto bytes) {
    const auto id = Channel::sessionId(bytes);
    if (!id) {
      return;
    }
    const auto it = s.routes.find(*id);
    if (it == s.routes.end()) {
      return;
    }
    auto &route = it->second;
    // Pin the first authenticated source. A replay can neither rebind a live
    // route nor keep it alive. Only a TLS confirmation can activate it.
    if (route.active || (route.peer && *route.peer != peer) || !route.channel.open(bytes)) {
      return;
    }
    ++s.stats.totals.received;
    if (s.socket.send(peer, *route.channel.handshake())) {
      route.peer = peer;
      ++s.stats.totals.sent;
    }
  });
  if (!ok) {
    LOG_INFO("UDP listener unavailable, falling back to TCP");
    s.routes.clear();
  }
  if (s.routes.empty()) {
    s.stop();
  }
}

bool UdpMotionServer::confirm(uint64_t id)
{
  auto it = m_impl->routes.find(id);
  if (it == m_impl->routes.end() || !it->second.peer) {
    return false;
  }
  it->second.active = true;
  return true;
}

std::optional<uint64_t> UdpMotionServer::sendMove(uint64_t id, int16_t x, int16_t y, uint8_t flags)
{
  auto it = m_impl->routes.find(id);
  if (it == m_impl->routes.end() || !it->second.active) {
    return std::nullopt;
  }
  auto &route = it->second;
  const auto packet = route.channel.move(x, y, flags);
  if (!packet || !m_impl->socket.send(*route.peer, *packet)) {
    return std::nullopt;
  }
  ++m_impl->stats.totals.sent;
  return route.channel.lastTxSeq();
}

struct UdpMotionClient::Impl
{
  explicit Impl(const Channel::Setup &setup) : channel(Channel::Role::Client, setup)
  {
  }
  Channel channel;
  DatagramSocket socket;
  Endpoint server;
  State state = State::Failed;
  unsigned attempts = 0;
  Clock::time_point retry{};
  Counters stats;
};

UdpMotionClient::UdpMotionClient(const Channel::Setup &setup, const std::string &address)
    : m_impl(std::make_unique<Impl>(setup))
{
  auto &c = *m_impl;
  if (!Channel::disabled() && c.channel.handshake() && c.server.parse(address, setup.port) &&
      c.socket.openSocket(c.server.address.ss_family)) {
    // sendto implicitly binds the client port before the first recvfrom (Winsock).
    if (c.socket.send(c.server, *c.channel.handshake())) {
      c.state = State::Probing;
      c.attempts = 1;
      ++c.stats.totals.sent;
      c.retry = Clock::now() + 200ms;
    }
  }
}

UdpMotionClient::~UdpMotionClient() = default;

UdpMotionClient::State UdpMotionClient::state() const
{
  return m_impl->state;
}

Channel::Stats UdpMotionClient::stats() const
{
  return m_impl->stats.totals;
}

std::optional<Channel::Message> UdpMotionClient::poll(Clock::time_point now)
{
  auto &c = *m_impl;
  if (c.state == State::Failed) {
    return std::nullopt;
  }
  std::optional<Channel::Message> latest;
  auto &stats = c.stats.totals;
  const bool ok = c.socket.drain([&](const Endpoint &peer, auto bytes) {
    if (peer != c.server) {
      return;
    }
    auto message = c.channel.open(bytes);
    if (!message) {
      return;
    }
    ++stats.received;
    if (message->type == Channel::Type::ProbeAck) {
      c.state = State::Ready;
    } else if (c.state == State::Ready) {
      if (latest) {
        ++stats.merged;
      }
      latest = message;
    }
  });
  if (!ok) {
    c.state = State::Failed;
  } else if (c.state == State::Probing && now >= c.retry) {
    if (c.attempts == 5 || !c.socket.send(c.server, *c.channel.handshake())) {
      c.state = State::Failed;
    } else {
      ++c.attempts;
      ++stats.sent;
      c.retry = now + 200ms;
    }
  }
  stats.stale = c.channel.stale();
  c.stats.report("client", now);
  return latest;
}

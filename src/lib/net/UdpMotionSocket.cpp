/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>

// mstcpip.h depends on the Winsock definitions above.
#include <mstcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "net/UdpMotionChannel.h"

#include "base/IEventQueue.h"
#include "base/Log.h"

#include <algorithm>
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
    // Use the numeric address of the TLS peer, including its IPv6 zone.
    // Never perform a second DNS lookup on the event thread.
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
    addrinfo *result = nullptr;
    if (getaddrinfo(ip.c_str(), std::to_string(port).c_str(), &hints, &result) != 0) {
      return false;
    }
    const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> addresses(result, freeaddrinfo);
    for (auto *entry = addresses.get(); entry; entry = entry->ai_next) {
      if (entry->ai_addr && entry->ai_addrlen <= sizeof(address) &&
          (entry->ai_family == AF_INET || entry->ai_family == AF_INET6)) {
        std::memcpy(&address, entry->ai_addr, entry->ai_addrlen);
        size = static_cast<Length>(entry->ai_addrlen);
        return true;
      }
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
    // An ICMP port-unreachable report belongs to one datagram, not the
    // entire socket shared by all clients. Also tolerate it in drain().
    BOOL off = FALSE;
    DWORD returned = 0;
    WSAIoctl(m_fd, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &returned, nullptr, nullptr);
#else
    if (fcntl(m_fd, F_SETFL, O_NONBLOCK) < 0 || fcntl(m_fd, F_SETFD, FD_CLOEXEC) < 0) {
      return false;
    }
#endif
    const int buffer = 512 * 1024;
    setsockopt(m_fd, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&buffer), sizeof(buffer));
    return true;
  }

  uint16_t listenOn(int family, uint16_t preferredPort)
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
    const auto *any = dual ? "::" : "0.0.0.0";
    if (!local.parse(any, preferredPort)) {
      return 0;
    }
    if (::bind(m_fd, local.addr(), local.size) != 0) {
#ifdef _WIN32
      const bool inUse = WSAGetLastError() == WSAEADDRINUSE;
#else
      const bool inUse = errno == EADDRINUSE;
#endif
      if (!preferredPort || !inUse || !local.parse(any, 0) || ::bind(m_fd, local.addr(), local.size) != 0) {
        return 0;
      }
    }
    if (getsockname(m_fd, local.addr(), &local.size) != 0) {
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
        if (error == WSAEMSGSIZE || error == WSAEINTR || error == WSAECONNRESET) {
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

  Impl(IEventQueue &queue, uint16_t preferred) : events(queue), preferredPort(preferred)
  {
  }

  void stopPolling()
  {
    if (timer) {
      events.removeHandler(EventTypes::Timer, timer);
      events.deleteTimer(timer);
      timer = nullptr;
    }
  }

  void releaseIdleResources()
  {
    // Confirmed routes only send. Keep the bound port for them, but only
    // poll while a pending route can still receive a probe.
    if (timer && std::ranges::all_of(routes, [](const auto &entry) { return entry.second.active; })) {
      stopPolling();
    }
    if (routes.empty()) {
      socket.closeSocket();
      port = 0;
    }
  }

  IEventQueue &events;
  const uint16_t preferredPort;
  EventQueueTimer *timer = nullptr;
  DatagramSocket socket;
  uint16_t port = 0;
  std::map<uint64_t, Route> routes;
  Counters stats;
};

UdpMotionServer::UdpMotionServer(IEventQueue &events, uint16_t preferredPort)
    : m_impl(std::make_unique<Impl>(events, preferredPort))
{
}

UdpMotionServer::~UdpMotionServer()
{
  m_impl->stopPolling();
}

std::optional<Channel::Setup> UdpMotionServer::addSession()
{
  if (Channel::disabled()) {
    return std::nullopt;
  }
  auto &s = *m_impl;
  if (!s.port) {
    s.port = s.socket.listenOn(AF_INET6, s.preferredPort);
    if (!s.port) {
      s.port = s.socket.listenOn(AF_INET, s.preferredPort);
    }
  }
  auto setup = Channel::Setup::generate(s.port);
  if (!setup || s.routes.contains(setup->sessionId)) {
    s.releaseIdleResources();
    return std::nullopt;
  }
  auto it = s.routes.try_emplace(setup->sessionId, *setup).first;
  if (!it->second.channel.handshake()) {
    s.routes.erase(it);
    s.releaseIdleResources();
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
  s.releaseIdleResources();
}

void UdpMotionServer::poll()
{
  auto &s = *m_impl;
  if (!s.timer) {
    return;
  }
  const auto now = Clock::now();
  s.stats.report("server", now);
  if (std::erase_if(s.routes, [now](const auto &entry) {
        return !entry.second.active && entry.second.deadline < now;
      })) {
    s.releaseIdleResources();
    if (!s.timer) {
      return;
    }
  }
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
    s.releaseIdleResources();
  }
}

bool UdpMotionServer::confirm(uint64_t id)
{
  auto it = m_impl->routes.find(id);
  if (it == m_impl->routes.end() || !it->second.peer) {
    return false;
  }
  if (!it->second.active) {
    it->second.active = true;
    m_impl->releaseIdleResources();
  }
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
  m_impl->stats.report("server", Clock::now());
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

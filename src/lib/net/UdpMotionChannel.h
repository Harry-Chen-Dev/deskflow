/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/ProtocolTypes.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

class IEventQueue;

//! One key and sequence space per TLS connection. Never copy a live sender.
class UdpMotionChannel
{
public:
  using Packet = std::array<uint8_t, 41>;
  enum class Role
  {
    Server,
    Client
  };
  enum class Type : uint8_t
  {
    Probe = 1,
    ProbeAck,
    MouseMoveAbs
  };

  struct Setup
  {
    uint16_t port = 0;
    uint64_t sessionId = 0;
    std::array<uint8_t, 32> key{};
    ~Setup();
    static constexpr uint32_t wireSize = 42;
    static std::optional<Setup> generate(uint16_t port);
    static std::optional<Setup> deserialize(std::string_view bytes);
    std::string serialize() const;
  };

  struct Message
  {
    Type type;
    uint64_t seq;
    int16_t x, y;
    uint8_t flags;
  };

  struct Stats
  {
    uint64_t sent = 0, received = 0, stale = 0, merged = 0;
  };

  UdpMotionChannel(Role role, const Setup &setup);
  UdpMotionChannel(const UdpMotionChannel &) = delete;
  UdpMotionChannel &operator=(const UdpMotionChannel &) = delete;

  static bool disabled();
  static std::optional<uint64_t> sessionId(std::span<const uint8_t> bytes);
  const std::optional<Packet> &handshake() const
  {
    return m_handshake;
  }
  std::optional<Packet> move(int16_t x, int16_t y, uint8_t flags = 0);
  std::optional<Message> open(std::span<const uint8_t> bytes);
  uint64_t lastRxSeq() const
  {
    return m_lastRxSeq;
  }
  uint64_t lastTxSeq() const
  {
    return m_txSeq;
  }
  uint64_t stale() const
  {
    return m_stale;
  }

private:
  std::optional<Packet> seal(const Message &message) const;

  Role m_role;
  Setup m_setup;
  std::optional<Packet> m_handshake;
  uint64_t m_txSeq = 0;
  uint64_t m_lastRxSeq = 0;
  uint64_t m_stale = 0;
};

//! Shared listener. Routes own only their crypto and endpoint, never a proxy pointer.
//! All socket access and destruction take place on the core event thread.
class UdpMotionServer
{
public:
  explicit UdpMotionServer(IEventQueue &events, uint16_t preferredPort = kDefaultPort);
  ~UdpMotionServer();

  std::optional<UdpMotionChannel::Setup> addSession();
  bool confirm(uint64_t id);
  void removeSession(uint64_t id);
  std::optional<uint64_t> sendMove(uint64_t id, int16_t x, int16_t y, uint8_t flags);
  void poll();

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

class UdpMotionClient
{
public:
  using Clock = std::chrono::steady_clock;
  enum class State
  {
    Probing,
    Ready,
    Failed
  };

  UdpMotionClient(const UdpMotionChannel::Setup &setup, const std::string &address);
  ~UdpMotionClient();

  State state() const;
  UdpMotionChannel::Stats stats() const;
  std::optional<UdpMotionChannel::Message> poll(Clock::time_point now = Clock::now());

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

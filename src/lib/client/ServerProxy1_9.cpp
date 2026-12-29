/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "client/ServerProxy1_9.h"

#include "base/IEventQueue.h"
#include "base/Log.h"
#include "client/Client.h"
#include "deskflow/DeskflowException.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "io/IStream.h"

#include <cstring>
#include <openssl/crypto.h>

ServerProxy1_9::ServerProxy1_9(
    IServerProxyClient *client, deskflow::IStream *stream, IEventQueue *events, std::string address
)
    : ServerProxy1_8(client, stream, events),
      m_events(events),
      m_address(std::move(address))
{
}

ServerProxy1_9::~ServerProxy1_9()
{
  stopUdp();
}

void ServerProxy1_9::setPollingInterval(double interval)
{
  if (m_pollTimer) {
    m_events->removeHandler(EventTypes::Timer, m_pollTimer);
    m_events->deleteTimer(m_pollTimer);
    m_pollTimer = nullptr;
  }
  if (interval > 0) {
    m_pollTimer = m_events->newTimer(interval, nullptr);
    m_events->addHandler(EventTypes::Timer, m_pollTimer, [this](const auto &) { pollUdp(); });
  }
}

void ServerProxy1_9::stopUdp()
{
  setPollingInterval(0.);
  m_udpConfirmed = false;
  m_pending.reset();
  m_udp.reset();
  m_ready = false;
}

void ServerProxy1_9::setupUdp()
{
  std::string data;
  if (!ProtocolUtil::readPayload(getStream(), UdpMotionChannel::Setup::wireSize, data)) {
    throw BadClientException("Invalid DUDP length");
  }
  const auto setup = UdpMotionChannel::Setup::deserialize(data);
  OPENSSL_cleanse(data.data(), data.size());
  if (!getStream()->isSecureReady() || !setup || m_setupSeen) {
    LOG_DEBUG("ignoring unexpected UDP setup");
    return;
  }
  m_setupSeen = true;
  m_udp = std::make_unique<UdpMotionClient>(*setup, m_address);
  if (m_udp->state() != UdpMotionClient::State::Failed) {
    setPollingInterval(.002);
  }
  pollUdp();
}

void ServerProxy1_9::pollUdp()
{
  using namespace std::chrono_literals;
  const auto now = UdpMotionClient::Clock::now();
  auto latest = m_udp->poll(now);
  if (m_udp->state() == UdpMotionClient::State::Failed) {
    LOG_INFO("UDP motion disabled, probe timed out or socket failed, using TCP");
    stopUdp();
    ProtocolUtil::writeUdpState(getStream(), UdpState::Off, 0);
    return;
  }
  if (m_udp->state() != UdpMotionClient::State::Ready) {
    return;
  }
  if (!m_ready) {
    LOG_INFO("UDP motion ready");
    m_ready = true;
    if (!m_entered) {
      setPollingInterval(.050);
    }
    ProtocolUtil::writeUdpState(getStream(), UdpState::Ready, 0);
    m_nextReport = now + 250ms;
  }
  if (latest) {
    m_received = latest->seq;
    m_pending = latest;
  }
  if (m_received != m_reported && now >= m_nextReport) {
    m_reported = m_received;
    ProtocolUtil::writeUdpState(getStream(), UdpState::Ready, m_received);
    m_nextReport = now + 250ms;
  }
  if (m_pending && (m_pending->seq <= m_floor || ignoringMouse())) {
    m_pending.reset();
  }
  // A datagram for a later click/enter may arrive ahead of its TCP control.
  // Keep one latest value, but never inject it on the wrong side of that event.
  if (m_pending && m_entered && m_udpConfirmed && !m_awaitingControl && m_pending->flags == m_epoch) {
    const auto message = *m_pending;
    m_pending.reset();
    client()->mouseMove(message.x, message.y);
  }
}

void ServerProxy1_9::receiveUdpState()
{
  UdpState state;
  uint64_t sequence;
  if (!ProtocolUtil::readUdpState(getStream(), state, sequence)) {
    throw BadClientException("Invalid UDP control");
  }
  if (state == UdpState::Off) {
    LOG_INFO("server reverted to TCP motion");
    stopUdp();
  } else if (m_ready && state == UdpState::Ready) {
    // All TCP-only moves sent during probing have now been consumed.
    m_udpConfirmed = true;
  } else if (m_ready) {
    m_floor = sequence;
    ++m_epoch;
    m_awaitingControl = true;
  }
}

ServerProxy::ConnectionResult ServerProxy1_9::handleMessage(const uint8_t *code)
{
  // CALV is still acknowledged by the parser. Inputs need no application-level ACK.
  if (std::memcmp(code, kMsgDUdpSetup, 4) == 0) {
    setupUdp();
    return ConnectionResult::Okay;
  }
  if (std::memcmp(code, kMsgCUdpState, 4) == 0) {
    receiveUdpState();
    return ConnectionResult::Okay;
  }

  const auto result = parseMessage(code);
  if (result == ConnectionResult::Okay) {
    if (std::memcmp(code, kMsgCEnter, 4) == 0) {
      m_entered = true;
      if (m_ready) {
        setPollingInterval(.002);
      }
    } else if (std::memcmp(code, kMsgCLeave, 4) == 0) {
      m_entered = false;
      if (m_ready) {
        setPollingInterval(.050);
      }
    }
    if (std::memcmp(code, kMsgDMouseMove, 4) != 0) {
      m_awaitingControl = false;
    }
  }
  return result;
}

void ServerProxy1_9::sendInfo(const ClientInfo &info)
{
  // DINF triggers ready/shape-changed on the primary. Publish the matching snapshot first.
  auto data = client()->getMonitorTopology().serialize();
  if (data.empty()) {
    data = MonitorTopology{}.serialize();
  }
  ProtocolUtil::writef(getStream(), kMsgDMonitorTopology, &data);
  ServerProxy1_8::sendInfo(info);
}

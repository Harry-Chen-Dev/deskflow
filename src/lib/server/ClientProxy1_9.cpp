/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "server/ClientProxy1_9.h"

#include "base/IEventQueue.h"
#include "base/Log.h"
#include "deskflow/DeskflowException.h"
#include "deskflow/ProtocolUtil.h"
#include "io/IStream.h"
#include "net/UdpMotionChannel.h"

#include <QtGlobal>
#include <algorithm>
#include <cstring>
#include <openssl/crypto.h>

ClientProxy1_9::ClientProxy1_9(const std::string &name, deskflow::IStream *stream, Server *server, IEventQueue *events)
    : ClientProxy1_8(name, stream, server, events),
      m_events(events)
{
  bool ok = false;
  const int ms = qEnvironmentVariableIntValue("DESKFLOW_MOUSE_PACE_MS", &ok);
  if (ok && ms >= 0) {
    m_paceSeconds = ms / 1000.;
  }
  LOG_DEBUG("absolute mouse pace %.3f ms", m_paceSeconds * 1000.);
}

ClientProxy1_9::~ClientProxy1_9()
{
  stopUdp();
}

void ClientProxy1_9::setupUdp(const std::shared_ptr<UdpMotionServer> &server)
{
  if (m_sessionId || !getStream()->isSecureReady()) {
    return;
  }
  auto setup = server->addSession();
  if (!setup) {
    LOG_INFO("UDP motion unavailable, using TCP");
    return;
  }
  m_udp = server;
  m_sessionId = setup->sessionId;
  auto payload = setup->serialize();
  ProtocolUtil::writef(getStream(), kMsgDUdpSetup, &payload);
  OPENSSL_cleanse(payload.data(), payload.size());
  LOG_DEBUG("offered UDP motion on port %u", setup->port);
}

void ClientProxy1_9::stopUdp()
{
  cancelMotionTimer();
  if (m_watchdog) {
    m_events->removeHandler(EventTypes::Timer, m_watchdog);
    m_events->deleteTimer(m_watchdog);
    m_watchdog = nullptr;
  }
  if (m_udp) {
    m_udp->removeSession(m_sessionId);
    m_udp.reset();
  }
  m_udpActive = false;
}

void ClientProxy1_9::fallback()
{
  const bool correct = m_haveAbsolute && (m_udpActive || m_motionTimer);
  LOG_INFO("UDP motion inactive for %s, falling back to TCP", getName().c_str());
  stopUdp();
  ProtocolUtil::writeUdpState(getStream(), UdpState::Off, m_udpSent);
  if (correct) {
    ClientProxy1_8::mouseMove(m_lastX, m_lastY);
  }
}

void ClientProxy1_9::udpTimeout()
{
  // Only count packets outstanding at the previous tick. A lost final
  // position will never be superseded while the mouse is stationary.
  constexpr uint64_t fallbackThreshold = 8;
  const auto delivered = std::max(m_acknowledged, m_corrected);
  if (m_checked > delivered) {
    if (m_checked - delivered < fallbackThreshold) {
      alignMotion(false);
    } else if (m_acknowledged == m_previousAck) {
      fallback();
      return;
    }
  }
  m_previousAck = m_acknowledged;
  m_checked = m_udpSent;
}

bool ClientProxy1_9::receiveUdpState()
{
  UdpState state;
  uint64_t sequence;
  if (!ProtocolUtil::readUdpState(getStream(), state, sequence) || state == UdpState::Fence) {
    throw BadClientException("Invalid UDP status");
  }
  if (!m_udp) {
    return true;
  }
  if (state == UdpState::Off || sequence > m_udpSent || !m_udp->confirm(m_sessionId)) {
    fallback();
    return true;
  }
  m_acknowledged = std::max<uint64_t>(m_acknowledged, sequence);
  if (!m_udpActive) {
    ProtocolUtil::writeUdpState(getStream(), UdpState::Ready, 0);
    m_udpActive = true;
    LOG_INFO("UDP motion active for %s", getName().c_str());
  }
  return true;
}

void ClientProxy1_9::cancelMotionTimer()
{
  if (m_motionTimer) {
    m_events->removeHandler(EventTypes::Timer, m_motionTimer);
    m_events->deleteTimer(m_motionTimer);
    m_motionTimer = nullptr;
  }
}

void ClientProxy1_9::mouseMove(int32_t x, int32_t y)
{
  m_haveAbsolute = true;
  m_lastX = x;
  m_lastY = y;
  if (m_motionTimer) {
    return;
  }
  if (m_paceSeconds > 0) {
    m_motionTimer = m_events->newOneShotTimer(m_paceSeconds, nullptr);
    if (m_motionTimer) {
      m_events->addHandler(EventTypes::Timer, m_motionTimer, [this](const auto &) { flushMotion(); });
      return;
    }
  }
  sendMotion();
}

void ClientProxy1_9::flushMotion()
{
  if (m_motionTimer) {
    cancelMotionTimer();
    sendMotion();
  }
}

void ClientProxy1_9::sendMotion()
{
  if (m_udpActive) {
    const auto seq =
        m_udp->sendMove(m_sessionId, static_cast<int16_t>(m_lastX), static_cast<int16_t>(m_lastY), m_epoch);
    if (!seq) {
      fallback();
      return;
    }
    m_udpSent = *seq;
    if (!m_watchdog) {
      m_watchdog = m_events->newTimer(1., nullptr);
      m_events->addHandler(EventTypes::Timer, m_watchdog, [this](const auto &) { udpTimeout(); });
    }
  } else {
    ClientProxy1_8::mouseMove(m_lastX, m_lastY);
  }
}

void ClientProxy1_9::alignMotion(bool controlFollows)
{
  if (!m_udpActive) {
    flushMotion();
    return;
  }
  // TCP carries the pending position even if no UDP packet was lost. Fence
  // older datagrams and label subsequent ones with the next input epoch.
  cancelMotionTimer();
  if (m_haveAbsolute) {
    m_corrected = m_udpSent;
    ProtocolUtil::writeUdpState(getStream(), UdpState::Fence, m_udpSent);
    ++m_epoch;
    ClientProxy1_8::mouseMove(m_lastX, m_lastY);
    if (!controlFollows) {
      // End a standalone correction. Otherwise the receiver would hold
      // subsequent UDP motion waiting for a click that never follows.
      ProtocolUtil::writef(getStream(), kMsgCNoop);
    }
  }
}

void ClientProxy1_9::mouseRelativeMove(int32_t dx, int32_t dy)
{
  alignMotion();
  m_haveAbsolute = false;
  ClientProxy1_8::mouseRelativeMove(dx, dy);
}

void ClientProxy1_9::mouseDown(ButtonID button)
{
  alignMotion();
  ClientProxy1_8::mouseDown(button);
}

void ClientProxy1_9::mouseUp(ButtonID button)
{
  alignMotion();
  ClientProxy1_8::mouseUp(button);
}

void ClientProxy1_9::mouseWheel(int32_t dx, int32_t dy)
{
  alignMotion();
  ClientProxy1_8::mouseWheel(dx, dy);
}

void ClientProxy1_9::keyDown(KeyID key, KeyModifierMask mask, KeyButton button, const std::string &lang)
{
  alignMotion();
  ClientProxy1_8::keyDown(key, mask, button, lang);
}

void ClientProxy1_9::keyUp(KeyID key, KeyModifierMask mask, KeyButton button)
{
  alignMotion();
  ClientProxy1_8::keyUp(key, mask, button);
}

void ClientProxy1_9::keyRepeat(
    KeyID key, KeyModifierMask mask, int32_t count, KeyButton button, const std::string &lang
)
{
  alignMotion();
  ClientProxy1_8::keyRepeat(key, mask, count, button, lang);
}

void ClientProxy1_9::enter(int32_t x, int32_t y, uint32_t seqNum, KeyModifierMask mask, bool screensaver)
{
  flushMotion();
  m_lastX = x;
  m_lastY = y;
  m_haveAbsolute = true;
  alignMotion();
  ClientProxy1_8::enter(x, y, seqNum, mask, screensaver);
}

bool ClientProxy1_9::leave()
{
  alignMotion();
  m_haveAbsolute = false;
  return ClientProxy1_8::leave();
}

bool ClientProxy1_9::parseHandshakeMessage(const uint8_t *code)
{
  if (std::memcmp(code, kMsgDMonitorTopology, 4) == 0) {
    return receiveTopology();
  }
  return ClientProxy1_8::parseHandshakeMessage(code);
}

bool ClientProxy1_9::parseMessage(const uint8_t *code)
{
  if (std::memcmp(code, kMsgDMonitorTopology, 4) == 0) {
    return receiveTopology();
  }
  if (std::memcmp(code, kMsgCUdpState, 4) == 0) {
    return receiveUdpState();
  }
  return ClientProxy1_8::parseMessage(code);
}

bool ClientProxy1_9::receiveTopology()
{
  std::string data;
  if (ProtocolUtil::readPayload(getStream(), MonitorTopology::maxWireSize, data)) {
    if (auto topology = MonitorTopology::deserialize(data)) {
      m_monitorTopology = std::move(*topology);
      return true;
    }
  }
  throw BadClientException("Invalid DMON payload");
}

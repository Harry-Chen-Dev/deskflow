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

#include <QtGlobal>
#include <cstring>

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
  cancelMotionTimer();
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
  ClientProxy1_8::mouseMove(x, y);
}

void ClientProxy1_9::flushMotion()
{
  if (m_motionTimer) {
    cancelMotionTimer();
    ClientProxy1_8::mouseMove(m_lastX, m_lastY);
  }
}

void ClientProxy1_9::mouseRelativeMove(int32_t dx, int32_t dy)
{
  flushMotion();
  ClientProxy1_8::mouseRelativeMove(dx, dy);
}

void ClientProxy1_9::mouseDown(ButtonID button)
{
  flushMotion();
  ClientProxy1_8::mouseDown(button);
}

void ClientProxy1_9::mouseUp(ButtonID button)
{
  flushMotion();
  ClientProxy1_8::mouseUp(button);
}

void ClientProxy1_9::mouseWheel(int32_t dx, int32_t dy)
{
  flushMotion();
  ClientProxy1_8::mouseWheel(dx, dy);
}

void ClientProxy1_9::keyDown(KeyID key, KeyModifierMask mask, KeyButton button, const std::string &lang)
{
  flushMotion();
  ClientProxy1_8::keyDown(key, mask, button, lang);
}

void ClientProxy1_9::keyUp(KeyID key, KeyModifierMask mask, KeyButton button)
{
  flushMotion();
  ClientProxy1_8::keyUp(key, mask, button);
}

void ClientProxy1_9::keyRepeat(
    KeyID key, KeyModifierMask mask, int32_t count, KeyButton button, const std::string &lang
)
{
  flushMotion();
  ClientProxy1_8::keyRepeat(key, mask, count, button, lang);
}

void ClientProxy1_9::enter(int32_t x, int32_t y, uint32_t seqNum, KeyModifierMask mask, bool screensaver)
{
  flushMotion();
  ClientProxy1_8::enter(x, y, seqNum, mask, screensaver);
}

bool ClientProxy1_9::leave()
{
  flushMotion();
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

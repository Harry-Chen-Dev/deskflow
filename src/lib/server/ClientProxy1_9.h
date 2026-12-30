/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "server/ClientProxy1_8.h"

#include <memory>

class UdpMotionServer;

class ClientProxy1_9 : public ClientProxy1_8
{
public:
  ClientProxy1_9(const std::string &name, deskflow::IStream *stream, Server *server, IEventQueue *events);
  ~ClientProxy1_9() override;

  void setupUdp(const std::shared_ptr<UdpMotionServer> &server);
  void stopUdp();

  void mouseMove(int32_t x, int32_t y) override;
  void mouseRelativeMove(int32_t dx, int32_t dy) override;
  void mouseDown(ButtonID button) override;
  void mouseUp(ButtonID button) override;
  void mouseWheel(int32_t dx, int32_t dy) override;
  void keyDown(KeyID key, KeyModifierMask mask, KeyButton button, const std::string &lang) override;
  void keyUp(KeyID key, KeyModifierMask mask, KeyButton button) override;
  void keyRepeat(KeyID key, KeyModifierMask mask, int32_t count, KeyButton button, const std::string &lang) override;
  void enter(int32_t x, int32_t y, uint32_t seqNum, KeyModifierMask mask, bool screensaver) override;
  bool leave() override;

  MonitorTopology getMonitorTopology() const override
  {
    return m_monitorTopology;
  }

protected:
  bool parseHandshakeMessage(const uint8_t *code) override;
  bool parseMessage(const uint8_t *code) override;

private:
  bool receiveTopology();

  void cancelMotionTimer();
  void flushMotion();
  void sendMotion();
  void alignMotion(bool controlFollows = true);
  void udpTimeout();
  void fallback();
  bool receiveUdpState();

  std::shared_ptr<UdpMotionServer> m_udp;
  uint64_t m_sessionId = 0;
  uint64_t m_udpSent = 0;
  uint64_t m_acknowledged = 0;
  uint64_t m_previousAck = 0;
  uint64_t m_checked = 0;
  uint64_t m_corrected = 0;
  uint8_t m_epoch = 0;
  bool m_udpActive = false;
  bool m_haveAbsolute = false;
  EventQueueTimer *m_watchdog = nullptr;

  IEventQueue *m_events;
  EventQueueTimer *m_motionTimer = nullptr;
  double m_paceSeconds = 0.004;
  int32_t m_lastX = 0, m_lastY = 0;
  MonitorTopology m_monitorTopology;
};

/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "client/ServerProxy1_8.h"
#include "net/UdpMotionChannel.h"

class ServerProxy1_9 : public ServerProxy1_8
{
public:
  ServerProxy1_9(IServerProxyClient *client, deskflow::IStream *stream, IEventQueue *events, std::string address = {});
  ~ServerProxy1_9() override;

protected:
  ConnectionResult handleMessage(const uint8_t *code) override;
  void sendInfo(const ClientInfo &info) override;

private:
  void setupUdp();
  void stopUdp();
  void setPollingInterval(double interval);
  void pollUdp();
  void receiveUdpState();

  IEventQueue *m_events;
  std::string m_address;
  std::unique_ptr<UdpMotionClient> m_udp;
  EventQueueTimer *m_pollTimer = nullptr;
  bool m_ready = false;
  bool m_setupSeen = false;
  bool m_entered = false;
  bool m_udpConfirmed = false;
  bool m_awaitingControl = false;
  uint8_t m_epoch = 0;
  uint64_t m_floor = 0;
  uint64_t m_received = 0;
  uint64_t m_reported = 0;
  UdpMotionClient::Clock::time_point m_nextReport{};
  std::optional<UdpMotionChannel::Message> m_pending;
};

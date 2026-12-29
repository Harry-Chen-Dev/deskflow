/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "server/ClientProxy1_9.h"

#include "deskflow/DeskflowException.h"
#include "deskflow/ProtocolUtil.h"

#include <cstring>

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

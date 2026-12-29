/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "client/ServerProxy1_9.h"

#include "client/Client.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"

ServerProxy::ConnectionResult ServerProxy1_9::handleMessage(const uint8_t *code)
{
  // CALV is still acknowledged by the parser. Inputs need no application-level ACK.
  return parseMessage(code);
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

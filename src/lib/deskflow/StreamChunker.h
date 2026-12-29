/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2013 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/ClipboardTypes.h"

#include <deque>
#include <string>

class EventQueueTimer;
class IEventQueue;
namespace deskflow {
class IStream;
}

//! Owned by one proxy and driven entirely on its event queue.
class StreamChunker
{
public:
  static constexpr size_t chunkSize = 32 * 1024;

  StreamChunker(IEventQueue *events, deskflow::IStream *stream);
  ~StreamChunker();
  StreamChunker(const StreamChunker &) = delete;
  StreamChunker &operator=(const StreamChunker &) = delete;

  void sendClipboard(std::string data, ClipboardID id, uint32_t sequence);
  void cancel(ClipboardID id);

private:
  struct Transfer
  {
    std::string data;
    ClipboardID id;
    uint32_t sequence;
    size_t offset = 0;
  };

  void tick();
  void stopTimer();

  IEventQueue *m_events;
  deskflow::IStream *m_stream;
  EventQueueTimer *m_timer = nullptr;
  std::deque<Transfer> m_transfers;
};

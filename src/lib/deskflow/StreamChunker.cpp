/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2013 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/StreamChunker.h"

#include "base/IEventQueue.h"
#include "deskflow/ClipboardChunk.h"
#include "io/IStream.h"

#include <memory>

StreamChunker::StreamChunker(IEventQueue *events, deskflow::IStream *stream) : m_events(events), m_stream(stream)
{
}

StreamChunker::~StreamChunker()
{
  stopTimer();
}

void StreamChunker::stopTimer()
{
  if (m_timer) {
    m_events->removeHandler(EventTypes::Timer, m_timer);
    m_events->deleteTimer(m_timer);
    m_timer = nullptr;
  }
}

void StreamChunker::cancel(ClipboardID id)
{
  std::erase_if(m_transfers, [id](const Transfer &transfer) { return transfer.id == id; });
  if (m_transfers.empty()) {
    stopTimer();
  }
}

void StreamChunker::sendClipboard(std::string data, ClipboardID id, uint32_t sequence)
{
  // DataStart replaces an unfinished transfer. Keep the two clipboard IDs
  // serialized because older receivers have a single assembly buffer.
  cancel(id);
  m_transfers.push_back({std::move(data), id, sequence});
  if (!m_timer) {
    m_timer = m_events->newTimer(0.002, nullptr);
    m_events->addHandler(EventTypes::Timer, m_timer, [this](const auto &) { tick(); });
  }
}

void StreamChunker::tick()
{
  if (m_transfers.empty() || m_stream->pendingWriteSize() >= chunkSize) {
    return;
  }
  auto send = [this](ClipboardChunk *chunk) {
    std::unique_ptr<ClipboardChunk> owned(chunk);
    ClipboardChunk::send(m_stream, owned.get());
  };
  auto &[data, id, sequence, offset] = m_transfers.front();
  if (offset == 0) {
    send(ClipboardChunk::start(id, sequence, std::to_string(data.size())));
  }
  const auto bytes = data.substr(offset, chunkSize);
  send(ClipboardChunk::data(id, sequence, bytes));
  offset += bytes.size();
  if (offset == data.size()) {
    send(ClipboardChunk::end(id, sequence));
    m_transfers.pop_front();
    if (m_transfers.empty()) {
      stopTimer();
    }
  }
}

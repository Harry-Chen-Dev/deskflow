/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "MockEventQueue.h"
#include "base/EventQueueTimer.h"

//! Advance a single timer explicitly without sleeping or starting the OS loop.
class ManualTimerQueue : public MockEventQueue
{
public:
  EventQueueTimer *newTimer(double duration, void *) override
  {
    interval = duration;
    return &m_timer;
  }
  EventQueueTimer *newOneShotTimer(double duration, void *target) override
  {
    return newTimer(duration, target);
  }
  void addHandler(EventTypes type, void *target, const EventHandler &handler) override
  {
    if (type == EventTypes::Timer && target == &m_timer) {
      callback = handler;
    }
  }
  void removeHandler(EventTypes type, void *target) override
  {
    if (type == EventTypes::Timer && target == &m_timer) {
      callback = {};
    }
  }
  void tick()
  {
    if (auto invoke = callback) {
      invoke(Event(EventTypes::Timer, &m_timer));
    }
  }

  double interval = 0;
  EventHandler callback;

private:
  EventQueueTimer m_timer;
};

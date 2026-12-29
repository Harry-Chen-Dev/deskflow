/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2011 Nick Bolton
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "OSXKeyStateTests.h"

#include "base/EventQueue.h"

#include <IOKit/hidsystem/IOHIDLib.h>
#define A_CHAR_ID 0x00000061
#define A_CHAR_BUTTON 001

void OSXKeyStateTests::initTestCase()
{
  m_arch.init();
  m_log.setFilter(LogLevel::Level::Verbose);
}

void OSXKeyStateTests::mapModifiersFromOSX_OSXMask()
{
  deskflow::KeyMap keyMap;
  EventQueue eventQueue;
  OSXKeyState keyState(&eventQueue, keyMap, {"en"}, true);

  KeyModifierMask outMask = 0;

  uint32_t shiftMask = 0 | kCGEventFlagMaskShift;
  outMask = keyState.mapModifiersFromOSX(shiftMask);
  QCOMPARE(outMask, KeyModifierShift);

  uint32_t ctrlMask = 0 | kCGEventFlagMaskControl;
  outMask = keyState.mapModifiersFromOSX(ctrlMask);
  QCOMPARE(outMask, KeyModifierControl);

  uint32_t altMask = 0 | kCGEventFlagMaskAlternate;
  outMask = keyState.mapModifiersFromOSX(altMask);
  QCOMPARE(outMask, KeyModifierAlt);

  uint32_t cmdMask = 0 | kCGEventFlagMaskCommand;
  outMask = keyState.mapModifiersFromOSX(cmdMask);
  QCOMPARE(outMask, KeyModifierSuper);

  uint32_t capsMask = 0 | kCGEventFlagMaskAlphaShift;
  outMask = keyState.mapModifiersFromOSX(capsMask);
  QCOMPARE(outMask, KeyModifierCapsLock);

  uint32_t numMask = 0 | kCGEventFlagMaskNumericPad;
  outMask = keyState.mapModifiersFromOSX(numMask);
  QCOMPARE(outMask, KeyModifierNumLock);
}

void OSXKeyStateTests::fakePollShift()
{
  deskflow::KeyMap keyMap;
  EventQueue eventQueue;
  OSXKeyState keyState(&eventQueue, keyMap, {"en"}, true);
  keyState.updateKeyMap();

  // NX_FLAGSCHANGED preserves the side in the HID flags. Carbon GetKeys can
  // report both sides as left Shift, and another event can reset it before a fixed sleep ends.
  auto hasShift = [](CGEventFlags side) {
    const auto flags = CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState);
    return (flags & (kCGEventFlagMaskShift | NX_DEVICELSHIFTKEYMASK | NX_DEVICERSHIFTKEYMASK)) ==
           (side ? (kCGEventFlagMaskShift | side) : 0);
  };
  for (auto [key, side] :
       {std::pair{kKeyShift_L, NX_DEVICELSHIFTKEYMASK}, std::pair{kKeyShift_R, NX_DEVICERSHIFTKEYMASK}}) {
    // A physical input event can replace the synthetic modifier state between
    // posting and polling. Always release before retrying or reporting failure.
    QVERIFY(QTest::qWaitFor([&] { return hasShift(0); }, 500));
    bool pressed = false;
    for (int attempt = 0; !pressed && attempt < 3; ++attempt) {
      keyState.fakeKeyDown(key, 0, 1, "en");
      QDeadlineTimer deadline(150);
      do {
        pressed = hasShift(side);
        if (!pressed) {
          QThread::usleep(250);
        }
      } while (!pressed && !deadline.hasExpired());
      keyState.fakeKeyUp(1);
      QVERIFY(QTest::qWaitFor([&] { return hasShift(0); }, 500));
    }
    QVERIFY(pressed);
  }
}

void OSXKeyStateTests::fakePollChar()
{
  deskflow::KeyMap keyMap;
  EventQueue eventQueue;
  OSXKeyState keyState(&eventQueue, keyMap, {"en"}, true);
  keyState.updateKeyMap();

  keyState.fakeKeyDown(A_CHAR_ID, 0, 1, "en");
  const bool pressed = QTest::qWaitFor([&] { return isKeyPressed(keyState, A_CHAR_BUTTON); }, 1000);
  keyState.fakeKeyUp(1);
  QVERIFY(QTest::qWaitFor([&] { return !isKeyPressed(keyState, A_CHAR_BUTTON); }, 1000));
  QVERIFY(pressed);

  // HACK: delete the key in case it was typed into a text editor.
  // we should really set focus to an invisible window.
  keyState.fakeKeyDown(kKeyBackSpace, 0, 2, "en");
  keyState.fakeKeyUp(2);
}

void OSXKeyStateTests::fakePollCharWithModifier()
{
  deskflow::KeyMap keyMap;
  EventQueue eventQueue;
  OSXKeyState keyState(&eventQueue, keyMap, {"en"}, true);
  keyState.updateKeyMap();

  keyState.fakeKeyDown(A_CHAR_ID, KeyModifierShift, 1, "en");
  const bool pressed = QTest::qWaitFor([&] { return isKeyPressed(keyState, A_CHAR_BUTTON); }, 1000);
  keyState.fakeKeyUp(1);
  QVERIFY(QTest::qWaitFor([&] { return !isKeyPressed(keyState, A_CHAR_BUTTON); }, 1000));
  QVERIFY(pressed);

  // HACK: delete the key in case it was typed into a text editor.
  // we should really set focus to an invisible window.
  keyState.fakeKeyDown(kKeyBackSpace, 0, 2, "en");
  keyState.fakeKeyUp(2);
}

bool OSXKeyStateTests::isKeyPressed(const OSXKeyState &keyState, KeyButton button)
{
  IKeyState::KeyButtonSet pressed;
  keyState.pollPressedKeys(pressed);

  IKeyState::KeyButtonSet::const_iterator it;
  for (it = pressed.begin(); it != pressed.end(); ++it) {
    LOG_DEBUG("checking key %d", *it);
    if (*it == button) {
      return true;
    }
  }
  return false;
}

QTEST_MAIN(OSXKeyStateTests)

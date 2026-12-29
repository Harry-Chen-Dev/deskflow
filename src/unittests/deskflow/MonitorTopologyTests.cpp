/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/MonitorTopology.h"

#include <QTest>

class MonitorTopologyTests : public QObject
{
  Q_OBJECT

  const MonitorTopology mac{{{0, 0, 1512, 982, 302, 196, 127, 127, 2000, true}}};
  const MonitorTopology pc{
      {{-3840, 0, 3840, 2160, 600, 340, 144, 144, 1500}, {0, 0, 2880, 1800, 302, 189, 192, 192, 2000, true}}
  };

private Q_SLOTS:
  void roundTrip()
  {
    const auto bytes = pc.serialize();
    QCOMPARE(bytes.size(), 72u);
    QCOMPARE(QByteArray::fromStdString(bytes).left(6).toHex(), "0102fffff100");
    const auto copy = MonitorTopology::deserialize(bytes);
    QVERIFY(copy);
    QVERIFY(copy->monitors == pc.monitors);
    QVERIFY(MonitorTopology::deserialize(MonitorTopology{}.serialize())->monitors.empty());
  }

  void malformed()
  {
    auto bytes = mac.serialize();
    for (size_t i = 0; i < bytes.size(); ++i) {
      QVERIFY(!MonitorTopology::deserialize(bytes.substr(0, i)));
    }
    QVERIFY(!MonitorTopology::deserialize(bytes + 'x'));
    QVERIFY(!MonitorTopology::deserialize(std::string(1000000, 'x')));
    for (auto offset : {0, 1, 36}) {
      auto malformed = bytes;
      malformed[offset] = 65;
      QVERIFY(!MonitorTopology::deserialize(malformed));
    }
    bytes.replace(10, 4, 4, '\0');
    QVERIFY(!MonitorTopology::deserialize(bytes));
    auto many = pc;
    many.monitors.resize(64, pc.monitors.front());
    QVERIFY(MonitorTopology::deserialize(many.serialize()));
    many.monitors.push_back(pc.monitors.front());
    QVERIFY(many.serialize().empty());
  }

  void gaps()
  {
    QVERIFY(!MonitorTopology{}.findMonitorAt(1, 1));
    QCOMPARE(pc.findMonitorAt(-1, 0), &pc.monitors[0]);
    QCOMPARE(pc.findMonitorAt(0, 0), &pc.monitors[1]);
    QCOMPARE(pc.findMonitorAt(10, 2100), &pc.monitors[0]);
    QCOMPARE(pc.findMonitorAt(2600, 2100), &pc.monitors[1]);
    QVERIFY(pc.findMonitorAt(INT32_MAX, INT32_MIN));
  }

  void density()
  {
    using enum DpiScalingMode;
    auto invalid = pc;
    for (auto mm : {0u, 99u, 3001u}) {
      invalid.monitors.front().widthMm = mm;
      QCOMPARE(invalid.densityAt(-1, 0, Physical).first, 144 / 25.4);
    }
    invalid.monitors.front().widthMm = 100;
    invalid.monitors.front().width = 4096;
    QCOMPARE(invalid.densityAt(-1, 0, Physical).second, 144 / 25.4);
    QCOMPARE(pc.densityAt(-1, 0, Logical).first, 1.5);
    QCOMPARE(pc.densityAt(0, 0, Off).second, 1.);
    const auto src = mac.densityAt(756, 491, Physical);
    const auto external = pc.scaleFrom(src, -20, 80, Physical);
    const auto internal = pc.scaleFrom(src, 20, 80, Physical);
    QCOMPARE(external.first, 3840. * 302 / (600 * 1512));
    QCOMPARE(external.second, 2160. * 196 / (340 * 982));
    QCOMPARE(internal.first, 2880. / 1512);
    QCOMPARE(internal.second, 1800. * 196 / (189 * 982));
    QCOMPARE(pc.scaleFrom({}, 0, 0, Physical).first, 1.);
    QCOMPARE(pc.scaleFrom({1000., .001}, 0, 0, Physical), (std::pair{.1, 10.}));
  }

  void subpixelMotion()
  {
    for (auto scale : {.25, -.25, .75, 1.25}) {
      double rem = 0.;
      int total = 0;
      for (int i = 0; i < 100; ++i) {
        total += scaleMouseDelta(1, scale, rem);
      }
      QCOMPARE(total, int(100 * scale));
      QCOMPARE(rem, 0.);
    }
  }
};

QTEST_APPLESS_MAIN(MonitorTopologyTests)
#include "MonitorTopologyTests.moc"

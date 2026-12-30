/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "../deskflow/ManualTimerQueue.h"
#include "arch/Arch.h"
#include "base/Log.h"
#include "net/UdpMotionChannel.h"

#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QTest>
#include <QUdpSocket>
#include <QtEndian>

using Channel = UdpMotionChannel;
using Role = Channel::Role;
using State = UdpMotionClient::State;

class UdpMotionChannelTests : public QObject
{
  Q_OBJECT

  Arch m_arch;
  Log m_log;
  QByteArray m_disabled;

private Q_SLOTS:
  void initTestCase()
  {
    m_arch.init();
    m_disabled = qgetenv("DESKFLOW_DISABLE_UDP");
    qunsetenv("DESKFLOW_DISABLE_UDP");
  }

  void cleanupTestCase()
  {
    m_disabled.isNull() ? qunsetenv("DESKFLOW_DISABLE_UDP") : qputenv("DESKFLOW_DISABLE_UDP", m_disabled);
  }

  void roundTrip()
  {
    auto setup = Channel::Setup::generate(24800);
    QVERIFY(setup);
    const auto bytes = setup->serialize();
    QCOMPARE(bytes.size(), 42u);
    QCOMPARE(qFromBigEndian<quint16>(bytes.data()), 24800);
    QVERIFY(!Channel::Setup::deserialize(bytes.substr(1)));
    QVERIFY(!Channel::Setup::deserialize(bytes + "x"));
    QVERIFY(!Channel::Setup::deserialize(std::string(42, '\0')));
    const auto copy = Channel::Setup::deserialize(bytes);
    QVERIFY(copy);
    QCOMPARE(copy->sessionId, setup->sessionId);
    QCOMPARE(copy->key, setup->key);
    Channel sender(Role::Server, *setup), receiver(Role::Client, *copy);
    QVERIFY(!receiver.move(1, 1));
    auto probe = sender.open(*receiver.handshake());
    QVERIFY(probe && probe->type == Channel::Type::Probe && probe->seq == 0);
    auto ack = receiver.open(*sender.handshake());
    QVERIFY(ack && ack->type == Channel::Type::ProbeAck && ack->seq == 0);
    QVERIFY(!sender.open(*sender.handshake()));
    const auto packet = sender.move(-32768, 32767, 0xa5);
    QVERIFY(packet);
    QCOMPARE(packet->size(), 41u);
    QCOMPARE(QByteArray(reinterpret_cast<const char *>(packet->data()), 4).toHex(), "44550103");
    QCOMPARE(qFromBigEndian<quint64>(packet->data() + 4), setup->sessionId);
    QCOMPARE(qFromBigEndian<quint64>(packet->data() + 12), 1u);
    const auto move = receiver.open(*packet);
    QVERIFY(move);
    QCOMPARE(move->x, -32768);
    QCOMPARE(move->y, 32767);
    QCOMPARE(move->flags, 0xa5);
    QCOMPARE(receiver.lastRxSeq(), 1u);
  }

  void authenticationAndReplay()
  {
    const auto setup = Channel::Setup::generate(1);
    QVERIFY(setup);
    Channel sender(Role::Server, *setup), receiver(Role::Client, *setup);
    auto other = *setup;
    other.key[0] ^= 0x80;
    Channel wrong(Role::Client, other);
    auto first = sender.move(1, 1);
    auto second = sender.move(2, 2);
    auto third = sender.move(3, 3);
    QVERIFY(first && second && third);
    QVERIFY(!wrong.open(*first));
    QVERIFY(receiver.open(*first));
    for (size_t size = 0; size < second->size(); ++size) {
      QVERIFY(!receiver.open(std::span(*second).first(size)));
    }
    for (size_t index = 0; index < second->size(); ++index) {
      auto forged = *second;
      forged[index] ^= 0x80;
      QVERIFY(!receiver.open(forged));
      QCOMPARE(receiver.lastRxSeq(), 1u);
    }
    auto poisoned = *second;
    qToBigEndian<quint64>(UINT64_MAX, poisoned.data() + 12);
    QVERIFY(!receiver.open(poisoned));
    QCOMPARE(receiver.lastRxSeq(), 1u);
    QVERIFY(receiver.open(*third));
    QVERIFY(!receiver.open(*second));
    QVERIFY(!receiver.open(*third));
    QCOMPARE(receiver.lastRxSeq(), 3u);
    QVERIFY(receiver.open(*sender.handshake()));
    QCOMPARE(receiver.lastRxSeq(), 3u);
  }

  void preferredPort()
  {
    ManualTimerQueue firstEvents, secondEvents;
    UdpMotionServer first(firstEvents, 0);
    const auto occupied = first.addSession();
    QVERIFY(occupied && occupied->port);
    UdpMotionServer second(secondEvents, occupied->port);
    const auto fallback = second.addSession();
    QVERIFY(fallback && fallback->port && fallback->port != occupied->port);
    first.removeSession(occupied->sessionId);
    second.removeSession(fallback->sessionId);
    const auto preferred = second.addSession();
    QVERIFY(preferred);
    QCOMPARE(preferred->port, occupied->port);
  }

#ifdef Q_OS_MACOS
  void scopedLoopback()
  {
    // macOS assigns a link-local IPv6 address to lo0. Exercise both the
    // interface name and the numeric scope used by the resolved TLS peer.
    const auto loop = QNetworkInterface::interfaceFromName("lo0");
    for (const auto &entry : loop.addressEntries()) {
      auto ip = entry.ip();
      if (ip.protocol() != QAbstractSocket::IPv6Protocol || !ip.isLinkLocal()) {
        continue;
      }
      ManualTimerQueue events;
      UdpMotionServer server(events, 0);
      for (const auto &scope : {loop.name(), QString::number(loop.index())}) {
        ip.setScopeId(scope);
        const auto setup = server.addSession();
        QVERIFY(setup);
        UdpMotionClient client(*setup, ip.toString().toStdString());
        QVERIFY(client.state() != State::Failed);
        QTRY_VERIFY_WITH_TIMEOUT(
            ([&] {
              events.tick();
              client.poll();
              return client.state() == State::Ready;
            }()),
            1000
        );
        QVERIFY(server.confirm(setup->sessionId));
        QVERIFY(!events.callback);
        QVERIFY(server.sendMove(setup->sessionId, 17, -18, 0));
        std::optional<Channel::Message> latest;
        QTRY_VERIFY_WITH_TIMEOUT(latest || (latest = client.poll()), 300);
        QCOMPARE(latest->x, 17);
        QCOMPARE(latest->y, -18);
      }
      return;
    }
    QSKIP("No link-local IPv6 loopback address");
  }
#endif

  void sharedLoopback()
  {
    ManualTimerQueue events;
    UdpMotionServer server(events);
    auto first = server.addSession();
    auto second = server.addSession();
    QVERIFY(first && second);
    QCOMPARE(first->port, second->port);
    QVERIFY(first->sessionId != second->sessionId);
    QVERIFY(!server.confirm(first->sessionId));
    UdpMotionClient a(*first, "127.0.0.1"), b(*second, "127.0.0.1");
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&] {
          events.tick();
          a.poll();
          b.poll();
          return a.state() == State::Ready && b.state() == State::Ready;
        }()),
        1000
    );
    QVERIFY(!server.sendMove(first->sessionId, 1, 2, 0));
    QVERIFY(server.confirm(first->sessionId));
    QVERIFY(events.callback);
    QVERIFY(server.confirm(second->sessionId));
    QVERIFY(!events.callback);
    QVERIFY(server.sendMove(first->sessionId, 33, -44, 0));
    QVERIFY(server.sendMove(second->sessionId, -50, 51, 0));
    std::optional<Channel::Message> latest;
    QTRY_VERIFY_WITH_TIMEOUT(latest || (latest = a.poll()), 200);
    QCOMPARE(latest->x, 33);
    latest.reset();
    QTRY_VERIFY_WITH_TIMEOUT(latest || (latest = b.poll()), 200);
    QCOMPARE(latest->x, -50);
    server.removeSession(first->sessionId);
    QVERIFY(!server.sendMove(first->sessionId, 0, 0, 0));
    QVERIFY(!server.confirm(first->sessionId));
    QVERIFY(!events.callback);
    const auto pending = server.addSession();
    QVERIFY(pending);
    QCOMPARE(pending->port, second->port);
    QVERIFY(events.callback);
    QCOMPARE(events.interval, .010);
    server.removeSession(pending->sessionId);
    QVERIFY(!events.callback);
    QVERIFY(server.sendMove(second->sessionId, 77, 88, 0));
    server.removeSession(second->sessionId);
    QVERIFY(!events.callback);
  }

  void reorderedBurst()
  {
    QUdpSocket socket;
    QVERIFY(socket.bind(QHostAddress::LocalHost, 0));
    auto setup = Channel::Setup::generate(socket.localPort());
    QVERIFY(setup);
    Channel sender(Role::Server, *setup);
    UdpMotionClient client(*setup, "127.0.0.1");
    QTRY_VERIFY_WITH_TIMEOUT(socket.hasPendingDatagrams(), 300);
    const auto probe = socket.receiveDatagram();
    const auto data = probe.data();
    QVERIFY(sender.open({reinterpret_cast<const uint8_t *>(data.constData()), size_t(data.size())}));
    auto send = [&](const Channel::Packet &packet) {
      return socket.writeDatagram(
                 reinterpret_cast<const char *>(packet.data()), packet.size(), probe.senderAddress(), probe.senderPort()
             ) == 41;
    };
    QVERIFY(send(*sender.handshake()));
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&] {
          client.poll();
          return client.state() == State::Ready;
        }()),
        300
    );

    for (int i = 1; i <= 200; i += 2) {
      auto a = sender.move(i, -i);
      auto b = sender.move(i + 1, -i - 1);
      QVERIFY(a && b);
      if (i % 4 == 1) {
        QVERIFY(send(*b) && send(*a));
      } else {
        QVERIFY(send(*a) && send(*b));
      }
    }
    QTest::qSleep(10);
    const auto latest = client.poll();
    QVERIFY(latest);
    QCOMPARE(latest->seq, 200u);
    QCOMPARE(latest->x, 200);
    QCOMPARE(latest->y, -200);
    QCOMPARE(client.stats().stale, 50u);
    QCOMPARE(client.stats().merged, 149u);
    QVERIFY(!client.poll());
  }

  void timeoutAndDisabled()
  {
    using namespace std::chrono_literals;
    QUdpSocket sink;
    QVERIFY(sink.bind(QHostAddress::LocalHost, 0));
    auto setup = Channel::Setup::generate(sink.localPort());
    QVERIFY(setup);
    UdpMotionClient client(*setup, "127.0.0.1");
    const auto now = UdpMotionClient::Clock::now();
    QCOMPARE(client.state(), State::Probing);
    for (int i = 1; i <= 4; ++i) {
      QVERIFY(!client.poll(now + i * 200ms));
      QCOMPARE(client.state(), State::Probing);
    }
    QVERIFY(!client.poll(now + 1s));
    QCOMPARE(client.state(), State::Failed);
    QCOMPARE(client.stats().sent, 5u);
    ManualTimerQueue events;
    UdpMotionServer server(events);
    qputenv("DESKFLOW_DISABLE_UDP", "1");
    const auto disabled = server.addSession();
    UdpMotionClient off(*setup, "127.0.0.1");
    qunsetenv("DESKFLOW_DISABLE_UDP");
    QVERIFY(!disabled);
    QCOMPARE(off.state(), State::Failed);
    QCOMPARE(off.stats().sent, 0u);
    QVERIFY(!events.callback);
  }
};

QTEST_GUILESS_MAIN(UdpMotionChannelTests)
#include "UdpMotionChannelTests.moc"

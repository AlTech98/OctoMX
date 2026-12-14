// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k transport: the datagram vectors of the specification and QUIC connections between two endpoints
// on this computer (a named test network, so nothing here can reach the public one).
#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include "ed3k_obfs.h"
#include "ed3k_quic.h"

using namespace mx::ed3k;

static QByteArray hx(const char *s) { return QByteArray::fromHex(s); }
static std::unique_ptr<QuicEndpoint> endpoint(const QString &net = "octomx test")
{
    auto e = std::make_unique<QuicEndpoint>(Identity::generate(), net);
    auto *s = new QUdpSocket;
    if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
    e->setSocket(s);
    return e;
}
static Endpoint at(const QuicEndpoint &e) { return Endpoint::from(QHostAddress(QHostAddress::LocalHost), e.port()); }

class TstEd3kTransport : public QObject {
    Q_OBJECT
private slots:
    // third audit, round 2 item (4.4): a msg_id is not used again towards one address within 3 s; another address
    // has its own; after 3 s it may come again
    void msgIdNotReusedWithin3s()
    {
        MsgIds g;
        QSet<int> seen;
        for (int i = 0; i < 256; ++i) seen.insert(g.pick("a", 1000 + i));
        QCOMPARE(seen.size(), 256);                     // 256 messages within 3 s: all different
        QCOMPARE(g.pick("a", 1300), -1);               // review of 0862668, Low 1: none free, none reused
        QSet<int> late;
        for (int i = 0; i < 256; ++i) late.insert(g.pick("a", 4000 + i));
        QCOMPARE(late.size(), 256);                     // those of 1,000 ms on are free again at 4,000 ms
        const int b = g.pick("b", 1000);
        QVERIFY(b >= 0 && b < 256);
        const auto parts = maskHandshake({}, QByteArray(12, 'a'), ToAcceptor, QByteArray(200, 'q'), true, 77);
        QVERIFY(parts.size() >= 2);
    }

    // review of 0862668, Low 1: on the wire. 160 dials of one endpoint to one silent address within 2.5 s, each
    // sending its first two Initials split: every message's msg_id differs from the others' (past 256 messages in
    // 3 s the rest go whole, none reused)
    void msgIdsOnTheWire()
    {
        auto a = endpoint();
        QUdpSocket raw;
        QVERIFY(raw.bind(QHostAddress::LocalHost, 0));
        raw.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 8 * 1024 * 1024);
        const Endpoint to = Endpoint::from(QHostAddress(QHostAddress::LocalHost), raw.localPort());
        const auto peer = Identity::generate();
        const QByteArray netId = netIdOf("octomx test"), obfId = obfIdOf(peer->nodeId());
        QElapsedTimer t;
        t.start();
        QList<QPointer<QuicConn>> cs;
        for (int i = 0; i < 160; ++i) cs << a->dial(peer->nodeId(), to);
        QList<int> ids;
        int whole = 0;
        while (t.elapsed() < 2500) {
            QTest::qWait(20);
            while (raw.hasPendingDatagrams()) {
                QByteArray d(int(raw.pendingDatagramSize()), Qt::Uninitialized);
                raw.readDatagram(d.data(), d.size());
                Dgram g;
                if (!unmaskDatagram(netId, obfId, ToAcceptor, d, &g)) continue;
                if (g.kind == DgramKind::Handshake) ++whole;
                else if (g.kind == DgramKind::Fragment && g.body.size() > 2 && (quint8(g.body[1]) >> 4) == 0) ids << quint8(g.body[0]);
            }
        }
        // at least 100 (datagrams may be lost): 100 random ids of 256 collide but with a chance of 4 in 10^9
        QVERIFY2(ids.size() >= 100, qPrintable(QString::number(ids.size())));
        QCOMPARE(QSet<int>(ids.cbegin(), ids.cend()).size(), ids.size());
        qInfo("%lld split messages, %d whole", qint64(ids.size()), whole);
        for (const auto &c : std::as_const(cs))
            if (c) c->close(CloseNormal);
    }

    void datagramVectors()
    {
        const QByteArray obf = hx("cf617f4479e97358c9d31741");
        QByteArray body("\xc3");
        for (int i = 1; i < 40; ++i) body += char(i);
        const QByteArray hs = maskDatagram({}, obf, ToAcceptor, DgramKind::Handshake, body, 3, hx("0102030405060708"), hx("aabbcc"));
        QCOMPARE(hs.toHex(), QByteArray("0102030405060708c7cf7179594074fb6e1a0f2d1517dd0fc6ac011ab50118d11530787ba50a25e1c3b67728c5e44ded1e3831c44199cce8"));
        const QByteArray f0 = hx("11121314151617187465c88fdaad03a9b0d3143a5d81e2e0c07e666be20cccf3");
        const QByteArray f1 = hx("2122232425262728f46df8f16fb1babe6be0094bff77f58100c67e8956f37dc665d51fade09f5560");
        QCOMPARE(maskDatagram({}, obf, ToAcceptor, DgramKind::Fragment, hx("5c02") + body.left(15), 2, hx("1112131415161718"), hx("ddee")), f0);
        Reassembler r;
        Dgram d;
        const Endpoint from = Endpoint::parse("192.0.2.1:99");
        QVERIFY(unmaskDatagram({}, obf, ToAcceptor, f1, &d));
        const QByteArray flow = obf + char(ToAcceptor);
        QVERIFY(r.add(from, flow, d.body, 0).isEmpty());
        QVERIFY(unmaskDatagram({}, obf, ToAcceptor, f0, &d));
        QVERIFY(r.add(Endpoint::parse("192.0.2.2:99"), flow, d.body, 1).isEmpty());     // from another address: another message
        // spec 334c62b, 4.3: the same address and port, msg_id and pieces, but another flow (obf_id, dir): another message
        QVERIFY(r.add(from, QByteArray(12, 'z') + char(FromAcceptor), d.body, 1).isEmpty());
        QCOMPARE(r.add(from, flow, d.body, 1), body);
        QByteArray packet("\x40");
        for (int i = 1; i < 80; ++i) packet += char(i);
        const QByteArray data = maskDatagram({}, obf, FromAcceptor, DgramKind::Data, packet, 2, hx("3132333435363738"), hx("f00f"));
        QCOMPARE(data.toHex(), QByteArray("313233343536373859688f3efab84209604dd4fd78a27e225d9ee2a2a657f09908f07d24c828bba0d4f507ad8a602368"
                                          "2e43353f3168ba6744fbaf11f4265723f45897db07a553529bb86c05f5e723404142434445464748494a4b4c4d4e4f"));
        QVERIFY(unmaskDatagram({}, obf, FromAcceptor, data, &d));
        QCOMPARE(d.body, packet);
        QVERIFY(!unmaskDatagram({}, obf, ToAcceptor, data, &d));
        QVERIFY(!unmaskDatagram(netIdOf("ed3k test"), obf, FromAcceptor, data, &d));
        QCOMPARE(maskDatagram({}, obf, ToAcceptor, DgramKind::Probe, hx("a1a2a3a4a5a6a7a8"), 1, hx("4142434445464748"), hx("99")).toHex(),
                 QByteArray("414243444546474860859be56816b55f2f5d527512f3"));
        QCOMPARE(netIdOf("ed3k test").toHex(), QByteArray("19f07e3be153aed603e15b7c7c50ee13"));
    }
    void fragmentsAreBounded()
    {
        Reassembler r;
        for (int i = 0; i < 50; ++i) r.add(Endpoint::parse("192.0.2.1:9"), "f", QByteArray(1, char(i)) + char(2) + "x", i);
        QCOMPARE(r.incomplete(), 4);
        for (int i = 0; i < 9000; ++i) r.add(Endpoint::parse(QString("192.0.2.9:%1").arg(i + 1)), "f", QByteArray(1, 1) + char(15) + QByteArray(1400, 'x'), 100);
        QVERIFY(r.incomplete() <= 3000);                       // 4 MiB together
        r.add(Endpoint::parse("192.0.2.1:9"), "f", hx("010278"), 99999);
        QCOMPARE(r.incomplete(), 1);                           // the others were too old
        for (int i = 0; i < 2000; ++i) {
            const QByteArray q = randomBytes(1200);
            QByteArray back;
            Dgram d;
            const auto parts = maskHandshake({}, QByteArray(12, 'a'), ToAcceptor, q, true);
            for (const QByteArray &p : parts) {
                QVERIFY(p.size() <= 1232);
                QVERIFY(unmaskDatagram({}, QByteArray(12, 'a'), ToAcceptor, p, &d));
                back = r.add(Endpoint::parse("192.0.2.1:9"), "f", d.body, 200000 + i);
            }
            QCOMPARE(back, q);
        }
    }
    void connectAndTransfer()
    {
        auto a = endpoint(), b = endpoint();
        QPointer<QuicConn> in;
        connect(b.get(), &QuicEndpoint::incoming, this, [&](QuicConn *c) { in = c; });
        QPointer<QuicConn> out = a->dial(b->identity().nodeId(), at(*b));
        QTRY_VERIFY_WITH_TIMEOUT(out && out->isReady() && in && in->isReady(), 10000);
        QCOMPARE(out->peerId(), b->identity().nodeId());
        QCOMPARE(in->peerId(), a->identity().nodeId());
        QCOMPARE(in->remote(), at(*a));
        // X25519 alone (4.1), no post-quantum hybrid group
        QCOMPARE(out->keyExchange(), QString("x25519"));
        QCOMPARE(in->keyExchange(), QString("x25519"));
        // a request and its answer
        QByteArray got, answer;
        connect(in, &QuicConn::newStream, this, [&](QuicStream *s) {
            connect(s, &QuicStream::readyRead, s, [&, s] {
                got += s->readAll();
                if (s->atEnd()) s->write("answer to " + got.left(4), true);
            });
        });
        QPointer<QuicStream> s = out->openStream();
        QVERIFY(s);
        connect(s, &QuicStream::readyRead, this, [&] { answer += s->readAll(); });
        const QByteArray big = randomBytes(20 * 1024 * 1024);
        QElapsedTimer t;
        t.start();
        s->write(big, true);
        QTRY_COMPARE_WITH_TIMEOUT(answer, "answer to " + big.left(4), 60000);
        QCOMPARE(got, big);
        qInfo("20 MiB in %lld ms", t.elapsed());
        // the accepting side opens an exchange too
        connect(out, &QuicConn::newStream, this, [&](QuicStream *n) {
            connect(n, &QuicStream::readyRead, n, [&, n] { got = n->readAll(); });
        });
        QuicStream *back = in->openStream();
        QVERIFY(back);
        back->write("from the other side", true);
        QTRY_COMPARE_WITH_TIMEOUT(got, QByteArray("from the other side"), 5000);
        // a reset ends only its exchange
        QPointer<QuicStream> r = out->openStream();
        QSignalSpy peerFailed(in, &QuicConn::closed);
        r->write("x");
        QTest::qWait(50);
        r->reset();
        QTest::qWait(100);
        QVERIFY(out->isReady() && in->isReady() && peerFailed.isEmpty());
        // the close code arrives
        QSignalSpy closed(in, &QuicConn::closed);
        out->close(CloseDenied);
        QTRY_COMPARE_WITH_TIMEOUT(closed.size(), 1, 5000);
        QCOMPARE(closed[0][0].toInt(), int(CloseDenied));
        QCOMPARE(closed[0][1].toBool(), true);
    }
    // fifth fix round, T: datagrams that reach OpenSSL in the last SSL_handle_events of a pump, after the streams
    // were read and written, are acted on at once: the data they bring is read (receiver late) and the credit and
    // acknowledgements they bring let the waiting data out (sender late). Transfers of many sizes, each in 3 s;
    // without the rule one waited for OpenSSL's next deadline, about 15 s
    void lateDatagrams_data()
    {
        QTest::addColumn<bool>("receiverLate");
        QTest::addColumn<bool>("senderLate");
        QTest::newRow("receiver late") << true << false;
        QTest::newRow("sender late") << false << true;
        QTest::newRow("both late") << true << true;
    }
    void lateDatagrams()
    {
        QFETCH(bool, receiverLate);
        QFETCH(bool, senderLate);
        auto a = endpoint(), b = endpoint();
        QPointer<QuicConn> in;
        connect(b.get(), &QuicEndpoint::incoming, this, [&](QuicConn *c) { in = c; });
        QPointer<QuicConn> out = a->dial(b->identity().nodeId(), at(*b));
        QTRY_VERIFY_WITH_TIMEOUT(out && out->isReady() && in && in->isReady(), 10000);
        b->setLateForTests(receiverLate);
        a->setLateForTests(senderLate);
        QByteArray got;
        bool end = false;
        connect(in, &QuicConn::newStream, this, [&](QuicStream *s) {
            connect(s, &QuicStream::readyRead, s, [&, s] {
                got += s->readAll();
                end = end || s->atEnd();
            });
        });
        const QList<int> sizes{1000, 70000, 300000, 1 << 20, 3 << 20, 5000, 700000};
        int slow = 0;
        for (int size : sizes) {
            got.clear();
            end = false;
            QPointer<QuicStream> s = out->openStream();
            QVERIFY(s);
            const QByteArray data = randomBytes(size);
            QElapsedTimer t;
            t.start();
            // in pieces, as an uploader writes, some at once and some after a pause
            for (int at = 0; at < size; at += 128 * 1024) {
                s->write(data.mid(at, 128 * 1024), at + 128 * 1024 >= size);
                if ((at / (128 * 1024)) % 3 == 1) QTest::qWait(5);
            }
            if (!QTest::qWaitFor([&] { return end; }, 3000)) ++slow;
            QTRY_VERIFY_WITH_TIMEOUT(end, 40000);
            QCOMPARE(got, data);
            qInfo("%d bytes in %lld ms", size, t.elapsed());
        }
        QCOMPARE(slow, 0);
    }
    void wrongPeers()
    {
        auto a = endpoint(), b = endpoint(), other = endpoint("another network");
        // a node ID that differs behind its first 12 bytes: found after the handshake
        QByteArray id = b->identity().nodeId();
        id[15] = char(id[15] ^ 1);
        QPointer<QuicConn> c = a->dial(id, at(*b), 5000);
        QSignalSpy wrong(c, &QuicConn::closed);
        QTRY_COMPARE_WITH_TIMEOUT(wrong.size(), 1, 8000);
        QCOMPARE(wrong[0][0].toInt(), int(CloseWrongPeer));
        // one that differs at its start, and a node of another network, do not even read the datagrams
        id[0] = char(id[0] ^ 1);
        QSignalSpy e1(a->dial(id, at(*b), 1000), &QuicConn::closed);
        QSignalSpy e2(a->dial(other->identity().nodeId(), at(*other), 1000), &QuicConn::closed);
        QTRY_VERIFY_WITH_TIMEOUT(e1.size() == 1 && e2.size() == 1, 5000);
        QCOMPARE(e1[0][0].toInt(), -1);
        QCOMPARE(other->flows(), 0);
        // the first 12 bytes are enough to dial (an eD2k user hash holds no more)
        QPointer<QuicConn> ok = a->dial(obfIdOf(b->identity().nodeId()), at(*b));
        QTRY_VERIFY_WITH_TIMEOUT(ok && ok->isReady(), 5000);
    }
    void noise()
    {
        auto a = endpoint(), b = endpoint();
        QSignalSpy probes(b.get(), &QuicEndpoint::probe);
        a->sendProbe(b->identity().nodeId(), at(*b), 0x1122334455667788ull);
        QTRY_COMPARE_WITH_TIMEOUT(probes.size(), 1, 3000);
        QCOMPARE(probes[0][0].toULongLong(), 0x1122334455667788ull);
        QUdpSocket s;
        QVERIFY(s.bind(QHostAddress::LocalHost, 0));
        const QByteArray obf = obfIdOf(b->identity().nodeId()), net = netIdOf("octomx test");
        for (int i = 0; i < 3000; ++i) {
            // random bytes, and random QUIC inside valid datagrams of every kind
            s.writeDatagram(randomBytes(1 + i % 1400), QHostAddress::LocalHost, b->port());
            s.writeDatagram(maskDatagram(net, obf, ToAcceptor, DgramKind(i % 4), randomBytes(i % 1300)), QHostAddress::LocalHost, b->port());
            QByteArray initial = QByteArray::fromHex("c000000001") + randomBytes(1200);
            s.writeDatagram(maskDatagram(net, obf, ToAcceptor, DgramKind::Handshake, initial, 0), QHostAddress::LocalHost, b->port());
            if (i % 50 == 0) QCoreApplication::processEvents();
        }
        QTest::qWait(200);
        QPointer<QuicConn> c = a->dial(b->identity().nodeId(), at(*b));
        QTRY_VERIFY_WITH_TIMEOUT(c && c->isReady(), 5000);
    }
};

QTEST_GUILESS_MAIN(TstEd3kTransport)
#include "tst_ed3k_transport.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
// RatsNode wrapper: start/stop cycles, port fallback, persistence of the node id, JSON / raw bytes /
// pub-sub messaging between two nodes over 127.0.0.1, validator rejection, teardown safety.
#include "ovl_test_support.h"
#include "mx/net_policy.h"

#include <QtNetwork/QNetworkInterface>
#include <QtNetwork/QUdpSocket>

// librats has a method called emit() (EventBus): Qt's keyword macros hidden while it is included (as in rats_node.cpp)
#pragma push_macro("emit")
#pragma push_macro("slots")
#pragma push_macro("signals")
#undef emit
#undef slots
#undef signals
#include <librats/node/node.h>
#include <librats/node/node_context.h>
#include <librats/subsystems/pubsub.h>
#pragma pop_macro("signals")
#pragma pop_macro("slots")
#pragma pop_macro("emit")

#include <mutex>

using namespace mx::ovl;
using namespace ovltest;

namespace {
// [net-612] a node that sends gossip frames of its own making (made up, or broken on their way)
struct GossipForger : librats::Subsystem {
    librats::PeerNetwork *net = nullptr;
    void attach(librats::NodeContext &ctx) override { net = &ctx.network; }
    void start() override {}
    void stop() override {}
    // a PUBLISH frame of librats (pubsub.cpp build_publish): op 0, origin, seqno (u64), topic (u16 length), data
    static librats::Bytes publishFrame(const librats::PeerId &origin, quint64 seqno, const std::string &topic, const QByteArray &data)
    {
        librats::Bytes f;
        f.push_back(0);
        f.insert(f.end(), origin.bytes().begin(), origin.bytes().end());
        for (int i = 7; i >= 0; --i) f.push_back(uint8_t((seqno >> (i * 8)) & 0xFF));
        f.push_back(uint8_t(topic.size() >> 8));
        f.push_back(uint8_t(topic.size() & 0xFF));
        f.insert(f.end(), topic.begin(), topic.end());
        f.insert(f.end(), data.begin(), data.end());
        return f;
    }
};

librats::NodeConfig gossipConfig(bool listen)
{
    librats::NodeConfig c;
    c.bind_address = "127.0.0.1";
    c.enable_listen = listen;
    c.protocol = "octomx-test-gossip";
    return c;
}
#ifdef Q_OS_LINUX   // [win-604] used by the /proc rows only (unused elsewhere: -Wunused-function)
// [ipv6-off] the UDP sockets of this process in one family's table of /proc/net (this network namespace): the local
// ports of those whose inode is one of our open sockets. Linux only, certain (no guess by port alone)
QList<quint16> ownUdpPorts(bool v6)
{
    QSet<QString> mine;
    const QDir fd(QStringLiteral("/proc/self/fd"));
    for (const QString &e : fd.entryList(QDir::System | QDir::NoDotAndDotDot)) {
        const QString t = QFile::symLinkTarget(fd.filePath(e));
        const qsizetype a = t.indexOf(QLatin1String("socket:["));
        if (a >= 0) mine << t.mid(a + 8).chopped(1);
    }
    QList<quint16> ports;
    QFile f(v6 ? QStringLiteral("/proc/net/udp6") : QStringLiteral("/proc/net/udp"));
    if (!f.open(QIODevice::ReadOnly)) return ports;
    const QList<QByteArray> lines = f.readAll().split('\n');
    for (int i = 1; i < lines.size(); ++i) {
        const QList<QByteArray> c = lines[i].simplified().split(' ');
        if (c.size() < 10 || !mine.contains(QString::fromLatin1(c[9]))) continue;
        ports << quint16(c[1].mid(c[1].lastIndexOf(':') + 1).toUInt(nullptr, 16));
    }
    return ports;
}

// [small-612] the local addresses (as /proc/net writes them: hex, "0100007F" is 127.0.0.1) of this process's UDP
// sockets on one port
QStringList ownUdpAddresses(quint16 port, bool v6)
{
    QSet<QString> mine;
    const QDir fd(QStringLiteral("/proc/self/fd"));
    for (const QString &e : fd.entryList(QDir::System | QDir::NoDotAndDotDot)) {
        const QString t = QFile::symLinkTarget(fd.filePath(e));
        const qsizetype a = t.indexOf(QLatin1String("socket:["));
        if (a >= 0) mine << t.mid(a + 8).chopped(1);
    }
    QStringList out;
    QFile f(v6 ? QStringLiteral("/proc/net/udp6") : QStringLiteral("/proc/net/udp"));
    if (!f.open(QIODevice::ReadOnly)) return out;
    const QList<QByteArray> lines = f.readAll().split('\n');
    for (int i = 1; i < lines.size(); ++i) {
        const QList<QByteArray> c = lines[i].simplified().split(' ');
        if (c.size() < 10 || !mine.contains(QString::fromLatin1(c[9]))) continue;
        const qsizetype colon = c[1].lastIndexOf(':');
        if (quint16(c[1].mid(colon + 1).toUInt(nullptr, 16)) == port) out << QString::fromLatin1(c[1].left(colon));
    }
    return out;
}

quint16 freeUdpPort()
{
    QUdpSocket u;
    u.bind(QHostAddress::LocalHost, 0);
    return u.localPort();
}
#endif
} // namespace

class TstRatsNode : public QObject {
    Q_OBJECT
    RatsNodeConfig localCfg(const QString &dir, quint16 port = 0)
    {
        RatsNodeConfig c;
        c.protocol = QStringLiteral("octomx-test/1");
        c.dataDir = dir;
        c.listenPort = port;
        c.dht = false;
        c.mdns = false;
        c.reconnect = true;
        c.pubsub = true;
        c.jsonTypes = {QStringLiteral("hello")};
        c.channels = {QStringLiteral("bin")};
        return c;
    }
    // [small-612] a row about every interface: MX_LOOPBACK_ONLY=1 (ctest) makes it the loopback, so it runs only in its
    // own ctest entry (overlay_tst_rats_node_every_interface: MX_LOOPBACK_ONLY=0) and only where the loopback is the only
    // network (a private network namespace), never where a node on every interface can be reached from outside
    static const char *whyNotEveryInterface()
    {
        if (mx::netpolicy::loopbackOnly()) return "MX_LOOPBACK_ONLY=1 keeps a node to the loopback (the row runs in overlay_tst_rats_node_every_interface)";
        for (const QNetworkInterface &i : QNetworkInterface::allInterfaces())
            if ((i.flags() & QNetworkInterface::IsUp) && !(i.flags() & QNetworkInterface::IsLoopBack))
                return "binds every interface: only where the loopback is the only network (unshare -rn)";
        return nullptr;
    }
private slots:
    // [small-612] MX_LOOPBACK_ONLY=1 (every ctest test): a node asked for every interface listens on the loopback only,
    // asks no DHT routers on the internet, maps no port. Under wine test nodes on every interface on port 6699 were dialled
    // by peers outside and answered the tests' searches (overlay_tst_set1_overlay: 6 results instead of 1)
    void keepsToTheLoopback()
    {
#ifndef Q_OS_LINUX
        QSKIP("reads /proc/net");
#else
        if (!mx::netpolicy::loopbackOnly()) QSKIP("MX_LOOPBACK_ONLY is not 1 (ctest sets it for every test)");
        RatsNodeConfig c = localCfg(freshDir(QStringLiteral("loopback-only")));   // every interface, as the program asks
        c.dht = true;                                                              // with librats' routers on the internet
        RatsNode n;
        QString err;
        QVERIFY2(n.start(c, &err), qPrintable(err));
        const quint16 port = n.listenPort();
        QVERIFY(port != 0);
        QVERIFY2(waitFor([&] { return !ownUdpAddresses(port, false).isEmpty() || !ownUdpAddresses(port, true).isEmpty(); }, 5000),
                 "no UDP socket of the node");
        QCOMPARE(ownUdpAddresses(port, false), QStringList{QStringLiteral("0100007F")});   // 127.0.0.1
        QCOMPARE(ownUdpAddresses(port, true), QStringList());                            // no [::]
        QCOMPARE(n.dhtPort(), quint16(0));                                                 // no DHT without a router here
        n.stop();
        QVERIFY(n.waitStopped(3000));
#endif
    }
    // [net-612] librats marked a message seen (by its origin and sequence number) before it was validated: a copy that
    // failed (broken on its way, or made up by a peer with another's sequence number) hid the good copy that came after
    // it. Now only a valid copy is marked; a broken one is dropped and the good one is still taken
    void brokenCopyDoesNotHideTheGoodOne()
    {
        librats::Node receiver(gossipConfig(true)), forger(gossipConfig(false));
        auto *ps = receiver.add_subsystem(std::make_unique<librats::PubSub>());
        auto *fg = forger.add_subsystem(std::make_unique<GossipForger>());
        std::mutex mu;
        QList<QByteArray> got;
        ps->set_validator("t1", [](const librats::PeerId &, const std::string &, librats::ByteView d) {
            const QByteArray b(reinterpret_cast<const char *>(d.data()), qsizetype(d.size()));
            return b.startsWith("signed:") ? librats::ValidationResult::Accept : librats::ValidationResult::Reject;
        });
        ps->subscribe("t1", [&](const librats::PeerId &, const std::string &, librats::ByteView d) {
            std::lock_guard<std::mutex> l(mu);
            got << QByteArray(reinterpret_cast<const char *>(d.data()), qsizetype(d.size()));
        });
        QVERIFY(receiver.start());
        QVERIFY(forger.start());
        forger.connect("127.0.0.1", receiver.listen_port());
        QVERIFY(waitFor([&] { return fg->net && !fg->net->connected_peers().empty(); }, 10000));
        const librats::PeerId to = receiver.local_id();
        librats::PeerId origin = forger.local_id();            // any node's: the ID is origin and sequence number
        const auto send = [&](quint64 seq, const QByteArray &data) {
            const librats::Bytes f = GossipForger::publishFrame(origin, seq, "t1", data);
            return fg->net->send(to, librats::MessageType::Gossip, librats::ByteView(f.data(), f.size()));
        };
        QVERIFY(send(7, "broken on its way"));                // fails the validator
        QTest::qWait(300);
        QVERIFY(send(7, "signed: the good copy"));
        QVERIFY(send(8, "signed: the next one"));
        QVERIFY(waitFor([&] { std::lock_guard<std::mutex> l(mu); return got.contains("signed: the next one"); }, 10000));
        QTest::qWait(300);
        std::lock_guard<std::mutex> l(mu);
        QCOMPARE(got, (QList<QByteArray>{"signed: the good copy", "signed: the next one"}));
    }
    void initTestCase() { mx::registerMetaTypes(); }

    void startStopCycles()
    {
        const QString dir = freshDir(QStringLiteral("cycles"));
        QString firstId;
        QElapsedTimer total;
        total.start();
        qint64 worstStop = 0;
        for (int i = 0; i < 20; ++i) {
            RatsNode n;
            QString err;
            QVERIFY2(n.start(localCfg(dir), &err), qPrintable(err));
            QVERIFY(n.isRunning());
            QVERIFY(n.listenPort() != 0);
            if (firstId.isEmpty()) firstId = n.nodeId();
            QCOMPARE(n.nodeId(), firstId);   // identity.key persisted in the data dir
            QTest::qWait(30);
            QElapsedTimer st;
            st.start();
            n.stop();
            QVERIFY(n.waitStopped(3000));
            worstStop = qMax(worstStop, st.elapsed());
        }
        qInfo("20 start/stop cycles in %lld ms, worst stop %lld ms", total.elapsed(), worstStop);
        QVERIFY(worstStop < 2500);
        QVERIFY(QFile::exists(dir + QStringLiteral("/identity.key")));
    }

    void cyclesWithTraffic()
    {
        // start/stop while connected and exchanging messages: no crash, no late deliveries
        RatsNode a;
        QVERIFY(a.start(localCfg(freshDir(QStringLiteral("cyc-a")))));
        int got = 0;
        connect(&a, &RatsNode::bytesReceived, this, [&](const QString &, const QString &, const QByteArray &) { ++got; });
        for (int i = 0; i < 20; ++i) {
            auto *b = new RatsNode;
            QVERIFY(b->start(localCfg(freshDir(QStringLiteral("cyc-b")))));
            b->connectTo(QStringLiteral("127.0.0.1"), a.listenPort());
            QVERIFY(waitFor([&] { return b->peerCount() == 1; }, 5000));
            for (int k = 0; k < 50; ++k) b->sendBytes(a.nodeId(), QStringLiteral("bin"), QByteArray(1000, 'x'));
            b->stop();
            delete b;   // deleted right after stop(): teardown continues on a helper thread
        }
        QVERIFY(RatsNode::waitAllStopped(10000) || a.isRunning());
        QVERIFY(waitFor([&] { return a.peerCount() == 0; }, 10000));
        qInfo("received %d of %d frames across 20 connect/stop cycles", got, 20 * 50);
        QVERIFY(got > 0);
    }

    void portFallback()
    {
        RatsNode a, b;
        QVERIFY(a.start(localCfg(freshDir(QStringLiteral("pf-a")))));
        RatsNodeConfig cb = localCfg(freshDir(QStringLiteral("pf-b")), a.listenPort());
        QVERIFY(b.start(cb));
        QVERIFY(b.listenPort() != 0);
        QVERIFY(b.listenPort() != a.listenPort());
        // librats itself walks port+1..+4 first; our fallback to an ephemeral port comes after
        RatsNode c;
        QVERIFY(c.start(cb));
        QVERIFY(c.listenPort() != a.listenPort() && c.listenPort() != b.listenPort());
    }

    void messaging()
    {
        RatsNode a, b;
        QVERIFY(a.start(localCfg(freshDir(QStringLiteral("msg-a")))));
        QVERIFY(b.start(localCfg(freshDir(QStringLiteral("msg-b")))));
        QSignalSpy upA(&a, &RatsNode::peerConnected);
        QSignalSpy upB(&b, &RatsNode::peerConnected);
        b.connectTo(QStringLiteral("127.0.0.1:%1").arg(a.listenPort()));
        QVERIFY(upA.wait(5000) || upA.count() > 0);
        QVERIFY(waitFor([&] { return upB.count() > 0; }));
        const RatsPeer p = upB.first().first().value<RatsPeer>();
        QCOMPARE(p.id, a.nodeId());
        QVERIFY(b.isConnected(a.nodeId()));
        QCOMPARE(a.peers().size(), 1);
        QVERIFY(a.peers().first().inbound);

        // typed JSON, delivered on the main thread
        QSignalSpy js(&a, &RatsNode::jsonReceived);
        QJsonObject o;
        o[QStringLiteral("x")] = 42;
        o[QStringLiteral("s")] = QStringLiteral("héllo");
        b.sendJson(a.nodeId(), QStringLiteral("hello"), o);
        QVERIFY(waitFor([&] { return js.count() == 1; }));
        QCOMPARE(js.first().at(0).toString(), b.nodeId());
        QCOMPARE(js.first().at(1).toString(), QStringLiteral("hello"));
        QCOMPARE(js.first().at(2).toJsonObject().value(QStringLiteral("s")).toString(), QStringLiteral("héllo"));

        // raw bytes, 1 MiB payload intact
        QSignalSpy bs(&a, &RatsNode::bytesReceived);
        QByteArray big(1 << 20, Qt::Uninitialized);
        for (int i = 0; i < big.size(); ++i) big[i] = char(i * 31 + 7);
        b.sendBytes(a.nodeId(), QStringLiteral("bin"), big);
        QVERIFY(waitFor([&] { return bs.count() == 1; }));
        QCOMPARE(bs.first().at(2).toByteArray(), big);

        // pub-sub with a validator: rejected messages are not delivered
        QSignalSpy ts(&a, &RatsNode::topicMessage);
        a.subscribe(QStringLiteral("t1"), [](const QString &, const QByteArray &d) { return !d.startsWith("BAD"); });
        b.subscribe(QStringLiteral("t1"));
        QTest::qWait(1500);   // a GossipSub heartbeat grafts the mesh
        b.publish(QStringLiteral("t1"), "BAD message");
        b.publish(QStringLiteral("t1"), "good message");
        QVERIFY(waitFor([&] { return ts.count() >= 1; }));
        QTest::qWait(300);
        QCOMPARE(ts.count(), 1);
        QCOMPARE(ts.first().at(2).toByteArray(), QByteArray("good message"));
        QCOMPARE(ts.first().at(1).toString(), b.nodeId());
        QCOMPARE(ts.first().at(3).toString(), b.nodeId());   // [maps-1] and brought it (one far away: tst_octomx_map)

        // disconnect notification
        QSignalSpy down(&a, &RatsNode::peerDisconnected);
        const QString bid = b.nodeId();
        b.stop();
        QVERIFY(waitFor([&] { return down.count() == 1; }, 8000));
        QCOMPARE(down.first().at(0).toString(), bid);
    }

    // [ipv6-off] the DHT keeps to the family of the bind address: with IPv6 off ("0.0.0.0") or an IPv4 adapter chosen it
    // holds no IPv6 socket (librats bound the other family on every interface); with no address it runs on both. No
    // public router: its only one is a closed port of this computer
    void dhtKeepsToTheAddress_data()
    {
        QTest::addColumn<QString>("bind");
        QTest::addColumn<bool>("v6");
        QTest::newRow("IPv6 off") << QStringLiteral("0.0.0.0") << false;
        QTest::newRow("an IPv4 adapter") << QStringLiteral("127.0.0.1") << false;
        QTest::newRow("every interface") << QString() << true;
    }
    void dhtKeepsToTheAddress()
    {
#ifndef Q_OS_LINUX
        QSKIP("reads /proc/net");
#else
        QFETCH(QString, bind);
        QFETCH(bool, v6);
        if (const char *why = bind.isEmpty() ? whyNotEveryInterface() : nullptr) QSKIP(why);
        const QList<quint16> before = ownUdpPorts(true);               // a node of a row before may still be closing
        RatsNodeConfig c = localCfg(freshDir(QStringLiteral("dht-family")));
        c.bindAddress = bind;
        c.dht = true;
        c.stun = false;
        c.dhtPort = freeUdpPort();
        c.dhtBootstrap = {QStringLiteral("127.0.0.1:9")};
        RatsNode n;
        QString err;
        QVERIFY2(n.start(c, &err), qPrintable(err));
        const quint16 port = n.dhtPort();
        QVERIFY(port != 0);
        QVERIFY2(waitFor([&] { return ownUdpPorts(false).contains(port); }, 5000), "the IPv4 DHT did not start");
        QTest::qWait(500);
        QList<quint16> six = ownUdpPorts(true);
        six.removeIf([&](quint16 p) { return before.contains(p); });
        qInfo("bind \"%s\": DHT port %u; IPv6 UDP sockets of the process on ports %s", qPrintable(bind), port,
              qPrintable([&] { QStringList l; for (quint16 p : six) l << QString::number(p); return l.join(','); }()));
        if (v6) QVERIFY2(six.contains(port), "no IPv6 DHT with every interface");
        else QVERIFY2(six.isEmpty(), "an IPv6 UDP socket with an IPv4 address");
        n.stop();
        QVERIFY(n.waitStopped(3000));
#endif
    }

    // [ipv6-off] a node bound to an address of one family dials no address of the other one, whoever names it: here its
    // own peers.json (librats' reconnection reads it itself; peer exchange, identify, the DHT and hole punching hand
    // addresses on the same way, through Node::connect / dial_direct: src/net/overlay/librats-patches). With every
    // interface, or an address of its own family, it dials as before
    void dialsKeepToTheFamily_data()
    {
        QTest::addColumn<QString>("bind");
        QTest::addColumn<QString>("remembered");
        QTest::addColumn<bool>("dials");
        QTest::newRow("IPv6 off, an IPv6 peer") << QStringLiteral("0.0.0.0") << QStringLiteral("::1") << false;
        QTest::newRow("IPv6 only, an IPv4 peer") << QStringLiteral("::1") << QStringLiteral("127.0.0.1") << false;
        QTest::newRow("IPv6 off, an IPv4 peer") << QStringLiteral("0.0.0.0") << QStringLiteral("127.0.0.1") << true;
        QTest::newRow("every interface, an IPv6 peer") << QString() << QStringLiteral("::1") << true;
    }
    void dialsKeepToTheFamily()
    {
        QFETCH(QString, bind);
        QFETCH(QString, remembered);
        QFETCH(bool, dials);
        if (const char *why = bind.isEmpty() ? whyNotEveryInterface() : nullptr) QSKIP(why);
        RatsNode a;                                                    // every interface: listens on [::] and 0.0.0.0
        QVERIFY(a.start(localCfg(freshDir(QStringLiteral("fam-a")))));
        const QString db = freshDir(QStringLiteral("fam-b"));
        QFile book(db + QStringLiteral("/peers.json"));
        QVERIFY(book.open(QIODevice::WriteOnly));
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        book.write(QStringLiteral(R"([{"ip":"%1","port":%2,"first_seen":%3,"last_seen":%3,"last_connected":%3,"connect_count":3}])")
                       .arg(remembered).arg(a.listenPort()).arg(now).toUtf8());
        book.close();
        RatsNodeConfig cb = localCfg(db);
        cb.bindAddress = bind;
        RatsNode b;
        QString address;
        connect(&b, &RatsNode::peerConnected, this, [&](const RatsPeer &p) { address = p.address; });
        QVERIFY(b.start(cb));
        QElapsedTimer t;
        t.start();
        const bool dialed = waitFor([&] { return b.peerCount() == 1; }, dials ? 8000 : 5000);
        qInfo("bind \"%s\", a remembered peer at %s: %s %s after %lld ms", qPrintable(bind), qPrintable(remembered),
              dialed ? "connected over" : "not dialed", qPrintable(address), t.elapsed());
        QCOMPARE(dialed, dials);
    }

    void warmStartReconnects()
    {
        // b remembers a in peers.json; after a restart it re-dials a by itself
        const QString da = freshDir(QStringLiteral("warm-a")), db = freshDir(QStringLiteral("warm-b"));
        RatsNode a;
        QVERIFY(a.start(localCfg(da)));
        {
            RatsNode b;
            QVERIFY(b.start(localCfg(db)));
            b.connectTo(QStringLiteral("127.0.0.1"), a.listenPort());
            QVERIFY(waitFor([&] { return b.peerCount() == 1; }));
            QTest::qWait(500);
            b.stop();
            QVERIFY(b.waitStopped(3000));
        }
        QVERIFY(waitFor([&] { return a.peerCount() == 0; }, 8000));
        RatsNode b2;
        QElapsedTimer t;
        t.start();
        QVERIFY(b2.start(localCfg(db)));
        QVERIFY(waitFor([&] { return b2.peerCount() == 1; }, 5000));
        qInfo("warm start re-connected to the remembered peer in %lld ms", t.elapsed());
        QVERIFY(t.elapsed() < 1500);
    }
};

QTEST_GUILESS_MAIN(TstRatsNode)
#include "tst_rats_node.moc"

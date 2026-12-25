// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] BitTorrent over I2P: a fake SAM bridge with a tracker inside, and a record of every address
// the process connects or sends to.
#include "bt_test_util.h"
#include "fake_sam.h"
#include "live_router.h"
#include "net_record.h"

#include "bt_plugin_impl.h"
#include "mx/folder_nets.h"
#include "mx/i2p.h"
#include "mx/net_policy.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QRandomGenerator>
#include <QtCore/QtEndian>
#include <QtCore/QUrlQuery>
#include <QtTest/QSignalSpy>
#include <QtNetwork/QUdpSocket>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/torrent_info.hpp>

using namespace bttest;
using i2ptest::FakeSam;

namespace {
// a clearnet peer that counts who comes
struct Canary {
    QTcpServer server;
    int hits = 0;
    Canary()
    {
        server.listen(QHostAddress::LocalHost);
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            while (QTcpSocket *s = server.nextPendingConnection()) { ++hits; s->close(); s->deleteLater(); }
        });
    }
    int port() const { return server.serverPort(); }
    QString url(const QString &path) const { return QStringLiteral("http://127.0.0.1:%1/%2").arg(port()).arg(path); }
};

// [i2p-616] a tracker of the normal network that keeps what it was asked (and answers 404)
struct ClearTracker {
    QTcpServer server;
    int hits = 0;
    QStringList asked;
    ClearTracker()
    {
        server.listen(QHostAddress::LocalHost);
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            while (QTcpSocket *s = server.nextPendingConnection()) {
                ++hits;
                QObject::connect(s, &QTcpSocket::readyRead, s, [this, s] {
                    const QByteArray q = s->property("q").toByteArray() + s->readAll();
                    s->setProperty("q", q);
                    if (!q.contains("\r\n\r\n")) return;
                    asked << QString::fromLatin1(q.split(' ').value(1));
                    s->write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                    s->disconnectFromHost();
                });
                QObject::connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });
    }
    int port() const { return server.serverPort(); }
    QString url(const QString &path) const { return QStringLiteral("http://127.0.0.1:%1/%2").arg(port()).arg(path); }
};

// [net-611] the library as the plugin sees it: the folders switched off
class FakeLibrary : public mx::LibraryAccess {
public:
    mx::FolderNets nets;
    QList<mx::SharedFile> sharedFiles() const override { return {}; }
    bool findByHash(const mx::FileHashes &, mx::SharedFile *) const override { return false; }
    QByteArray read(const mx::FileHashes &, qint64, qint64) override { return {}; }
    QList<QByteArray> ed2kPartHashes(const mx::FileHashes &) const override { return {}; }
    mx::FolderNets folderNets() const override { return nets; }
};

QList<mx::SharedFile> sharedList(const QStringList &paths)
{
    QList<mx::SharedFile> l;
    for (const QString &p : paths) {
        mx::SharedFile s;
        s.path = QFileInfo(p).absoluteFilePath();
        s.name = QFileInfo(p).fileName();
        s.size = QFileInfo(p).size();
        l << s;
    }
    return l;
}

QByteArray privateTorrent(const QString &file, int pieceSize)
{
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(file).toStdString()), pieceSize, lt::create_torrent::v1_only);
    ct.set_priv(true);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(file).absolutePath()).toStdString());
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    return QByteArray(out.data(), int(out.size()));
}

bool announcedStopped(const FakeSam &sam)
{
    for (const QUrl &u : sam.announces())
        if (QUrlQuery(u).queryItemValue(QStringLiteral("event")) == QLatin1String("stopped"))
            return true;
    return false;
}

// [i2p-615] the tracker got this destination (the "ip" of an announce), and how many announces carried it
int announcesAs(const FakeSam &sam, const QByteArray &dest)
{
    int n = 0;
    for (const QUrl &u : sam.announces())
        n += QUrlQuery(u).queryItemValue(QStringLiteral("ip"), QUrl::FullyDecoded) == QString::fromLatin1(dest + ".i2p");
    return n;
}

struct I2pNode : Node {
    std::unique_ptr<mx::I2p> i2p;
    I2pNode(const QString &profile, const QString &sam) : Node(profile)
    {
        settings.setValue(QString(mx::keys::i2p::Enabled), !sam.isEmpty());
        settings.setValue(QString(mx::keys::i2p::OwnRouter), sam);
        i2p = std::make_unique<mx::I2p>(&settings, profile);
        i2p->setActive(true);
    }
    ~I2pNode() { destroy(); }
    void up(const QStringList &trackers)
    {
        settings.setValue(QString(mx::keys::i2p::Trackers), trackers);
        create(i2p.get());
        static_cast<mx::bt::BtPlugin *>(plugin.get())->setI2pSwitchDelay(0, 0);   // [i2p-1] the switch is tested in tst_i2p_privacy
        plugin->start();
    }
};
// [rev-i2p-615 r2] a seed only over I2P on a bridge set up by a test: the node, its torrent added, its session there
struct RevSeed {
    I2pNode node;
    QString id;
    RevSeed(FakeSam &sam, const QString &dir, int seed) : node(dir + QStringLiteral("/a"), sam.address())
    {
        const QString file = dir + QStringLiteral("/seed/Sample Show - Episode %1.bin").arg(seed);
        makeFile(file, 100000, seed);
        const QByteArray torrent = makeTorrent(file, 32768);
        id = infoHashOf(torrent);
        QString err;
        node.i2p->setTunnelDelay(10);
        node.up({sam.tracker()});
        node.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err);
    }
};
// [rev-i2pmode-616] a server of the normal network that holds every connection open (a web seed or a peer that
// answers nothing): what came, what it asked first, and how many of its connections are still open
struct HoldServer {
    QTcpServer server;
    int hits = 0;
    QStringList firstLines;
    QList<QPointer<QTcpSocket>> held;
    HoldServer()
    {
        server.listen(QHostAddress::LocalHost);
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            while (QTcpSocket *s = server.nextPendingConnection()) {
                ++hits;
                held << s;
                QObject::connect(s, &QTcpSocket::readyRead, s, [this, s] {
                    const QByteArray q = s->property("q").toByteArray() + s->readAll();
                    s->setProperty("q", q);
                    if (!s->property("told").toBool() && q.contains("\r\n")) {
                        s->setProperty("told", true);
                        firstLines << QString::fromLatin1(q.left(q.indexOf("\r\n")));
                    }
                });
            }
        });
    }
    int open() const
    {
        int n = 0;
        for (const QPointer<QTcpSocket> &s : held) n += s && s->state() == QAbstractSocket::ConnectedState;
        return n;
    }
    int port() const { return server.serverPort(); }
};

// [rev-i2pmode-616] a DHT node of the normal network that answers nothing: the datagrams that name an info-hash
struct DhtCanary {
    QUdpSocket sock;
    QList<QByteArray> got;
    DhtCanary()
    {
        sock.bind(QHostAddress::LocalHost, 0);
        QObject::connect(&sock, &QUdpSocket::readyRead, &sock, [this] {
            while (sock.hasPendingDatagrams()) {
                QByteArray d(int(sock.pendingDatagramSize()), Qt::Uninitialized);
                sock.readDatagram(d.data(), d.size());
                got << d;
            }
        });
    }
    int naming(const QByteArray &rawHash) const
    {
        int n = 0;
        for (const QByteArray &d : got) n += d.contains(rawHash);
        return n;
    }
    int port() const { return sock.localPort(); }
};
} // namespace

class TstI2pBt : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("MX_PORT_MAPPING", "0"); }

    // [iss-10] issue #38: the tunnels of Settings, I2P reach libtorrent's SAM session (the options of its SESSION
    // CREATE). By default the values every session had (libtorrent's 3 and 3); a change opens the session again
    void tunnelOptions()
    {
        FakeSam sam;
        const QString dir = freshDir(QStringLiteral("i2p-tunnels"));
        const QString file = dir + QStringLiteral("/seed/big_buck_bunny.bin");
        makeFile(file, 300000, 3);
        const QByteArray torrent = makeTorrent(file, 32768);
        I2pNode a(dir + QStringLiteral("/a"), sam.address());
        a.i2p->setTunnelDelay(10);
        a.up({sam.tracker()});
        QTRY_VERIFY(a.i2p->ready());
        QString err;
        QVERIFY(!a.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!sam.creates().isEmpty(), 20000);
        using Opts = QMap<QByteArray, QByteArray>;
        const Opts first = FakeSam::tunnelOptions(sam.creates().first());
        QVERIFY2(first.value("inbound.length") == "3" && first.value("outbound.length") == "3" && first.value("inbound.quantity") == "3"
                     && first.value("outbound.quantity") == "3",
                 sam.creates().first().constData());

        a.settings.setValue(QString(mx::keys::i2p::InboundLength), 2);
        a.settings.setValue(QString(mx::keys::i2p::OutboundLength), 4);
        a.settings.setValue(QString(mx::keys::i2p::InboundQuantity), 6);
        a.settings.setValue(QString(mx::keys::i2p::OutboundQuantity), 1);
        QTRY_VERIFY_WITH_TIMEOUT(sam.creates().size() >= 2, 30000);
        const Opts now = FakeSam::tunnelOptions(sam.creates().last());
        QVERIFY2(now.value("inbound.length") == "2" && now.value("outbound.length") == "4" && now.value("inbound.quantity") == "6"
                     && now.value("outbound.quantity") == "1",
                 sam.creates().last().constData());
        QTRY_COMPARE_WITH_TIMEOUT(sam.sessionCount(), 1, 10000);   // the old session is closed
    }

    // [i2p-615] issue 68: a seed only over I2P whose SAM session opens again while it runs (here other tunnels; the same
    // after a reconnect of libtorrent or a router started again) is reached again. libtorrent 2.1.3 kept the acceptor of
    // the old session, which ended with an error, and never made one for the new session: no peer could connect to the
    // seed until the program was started again. And its trackers had only its old destination until their next interval
    void seedReachableAfterSamSessionOpensAgain()
    {
        FakeSam sam;
        sam.setInterval(3600);   // nobody learns of anybody again from the tracker during the test
        const QString dir = freshDir(QStringLiteral("i2p-reopen"));
        const QString file = dir + QStringLiteral("/seed/Sample Show - Episode 04.bin");
        makeFile(file, 600000, 68);
        const QByteArray torrent = makeTorrent(file, 32768);
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address()), get(dir + QStringLiteral("/b"), sam.address());
        seed.i2p->setTunnelDelay(10);
        seed.up({sam.tracker()});
        QVERIFY(!seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(seed.snap(id).finished && !sam.announces().isEmpty(), 30000);
        QTRY_COMPARE_WITH_TIMEOUT(sam.sessions().size(), 1, 10000);
        const QByteArray first = sam.sessions().first();
        QTRY_COMPARE_WITH_TIMEOUT(sam.accepting(first), 1, 10000);
        const auto announcedAs = [&sam](const QByteArray &dest) {
            for (const QUrl &u : sam.announces())
                if (QUrlQuery(u).queryItemValue(QStringLiteral("ip"), QUrl::FullyDecoded) == QString::fromLatin1(dest + ".i2p")) return true;
            return false;
        };
        QVERIFY(announcedAs(sam.destinationOf(first)));

        seed.settings.setValue(QString(mx::keys::i2p::InboundQuantity), 4);   // the SAM session opens again
        QTRY_VERIFY_WITH_TIMEOUT(sam.sessions().size() == 1 && sam.sessions().first() != first, 30000);
        const QByteArray second = sam.sessions().first();
        QTRY_COMPARE_WITH_TIMEOUT(sam.accepting(second), 1, 10000);       // it accepts on the new session
        QTRY_VERIFY_WITH_TIMEOUT(announcedAs(sam.destinationOf(second)), 20000);   // the tracker has the new destination

        // a peer that comes now: it learns the new destination from the tracker and connects to the seed (the seed
        // does not learn of it before an hour, it cannot be the one that connects)
        get.up({sam.tracker()});
        QCOMPARE(get.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/got"), false, {}, mx::I2pMode::Only, &err), id);
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 60000);
        QCOMPARE(sha1File(dir + QStringLiteral("/got/Sample Show - Episode 04.bin")), sha1File(file));
        QTRY_COMPARE_WITH_TIMEOUT(sam.accepting(second), 1, 10000);       // and it waits for the next one
    }

    // [rev-i2p-615] review B(1): the acceptor of the replaced SAM session ends only after the new session is open (its
    // error comes late). The new session then gets exactly one acceptor, it is not ended by the late completion of the
    // old one, and a peer reaches the seed through it
    void revOldAcceptorEndsAfterNewSession()
    {
        FakeSam sam;
        sam.setInterval(3600);
        sam.setLateAcceptorEnd(3000);
        const QString dir = freshDir(QStringLiteral("i2p-rev-late"));
        const QString file = dir + QStringLiteral("/seed/Sample Show - Episode 05.bin");
        makeFile(file, 300000, 69);
        const QByteArray torrent = makeTorrent(file, 32768);
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address()), get(dir + QStringLiteral("/b"), sam.address());
        seed.i2p->setTunnelDelay(10);
        seed.up({sam.tracker()});
        QVERIFY(!seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(seed.snap(id).finished && !sam.announces().isEmpty(), 30000);
        QTRY_COMPARE_WITH_TIMEOUT(sam.sessions().size(), 1, 10000);
        const QByteArray first = sam.sessions().first();
        QTRY_COMPARE_WITH_TIMEOUT(sam.accepting(first), 1, 10000);
        const int linesBefore = sam.acceptLines();
        seed.settings.setValue(QString(mx::keys::i2p::InboundQuantity), 4);
        QTRY_VERIFY_WITH_TIMEOUT(sam.sessions().size() == 1 && sam.sessions().first() != first, 30000);
        const QByteArray second = sam.sessions().first();
        QElapsedTimer since;
        since.start();
        // while the old acceptor has not ended, nothing accepts on the new session (the order this row is about)
        QTest::qWait(1000);
        const int earlyAccepting = sam.accepting(second), earlyLines = sam.acceptLines() - linesBefore;
        qInfo("new session: accepting %d, new STREAM ACCEPT lines %d, 1 s after it opened (old acceptor ends at 3 s)", earlyAccepting, earlyLines);
        QTRY_COMPARE_WITH_TIMEOUT(sam.accepting(second), 1, 10000);
        qInfo("an acceptor on the new session %lld ms after it opened", qint64(since.elapsed()));
        for (int i = 0; i < 5; ++i) {   // exactly one, and it stays
            QTest::qWait(1000);
            QCOMPARE(sam.accepting(second), 1);
        }
        const int lines = sam.acceptLines() - linesBefore;
        qInfo("STREAM ACCEPT lines since the change: %d", lines);
        QVERIFY2(lines <= 2, qPrintable(QString::number(lines)));
        get.up({sam.tracker()});
        QCOMPARE(get.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/got"), false, {}, mx::I2pMode::Only, &err), id);
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 60000);
        QTRY_COMPARE_WITH_TIMEOUT(sam.accepting(second), 1, 10000);
    }

    // [rev-i2p-615] review B(2): a bridge that opens the session but refuses every STREAM ACCEPT. How many acceptors
    // libtorrent makes in 10 s (no tight loop), and how many lines the user's log gets for it
    void revAcceptFailsEveryTime()
    {
        FakeSam sam;
        sam.setRefuseAccept(true);
        const QString dir = freshDir(QStringLiteral("i2p-rev-refuse"));
        const QString file = dir + QStringLiteral("/seed/Sample Show - Episode 06.bin");
        makeFile(file, 100000, 70);
        const QByteArray torrent = makeTorrent(file, 32768);
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address());
        seed.i2p->setTunnelDelay(10);
        seed.up({sam.tracker()});
        QSignalSpy log(seed.plugin.get(), &mx::NetworkPlugin::logMessage);
        QVERIFY(!seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(sam.acceptLines() >= 1, 30000);
        QTest::qWait(2000);
        const int lines0 = sam.acceptLines();
        const qsizetype log0 = log.size();
        QTest::qWait(10000);
        const int made = sam.acceptLines() - lines0;
        int i2pFailLines = 0;
        for (qsizetype i = log0; i < log.size(); ++i)
            i2pFailLines += log.at(i).at(0).toString().contains(QLatin1String("i2p")) && log.at(i).at(0).toString().contains(QLatin1String("failed"));
        qInfo("STREAM ACCEPT in 10 s: %d; log lines about it: %d; SAM sessions: %d", made, i2pFailLines, sam.sessionCount());
        QVERIFY2(made <= 12, qPrintable(QString::number(made)));   // at most one a second
        // [i2p-615] round 2: the delay doubles (1, 2, 4, 8 s ... up to 60 s), and the user's log is told once
        QVERIFY2(made <= 3, qPrintable(QString::number(made)));
        int allFailLines = 0;
        for (qsizetype i = 0; i < log.size(); ++i)
            allFailLines += log.at(i).at(0).toString().contains(QLatin1String("i2p")) && log.at(i).at(0).toString().contains(QLatin1String("failed"));
        QCOMPARE(allFailLines, 1);
    }

    // [i2p-615] round 2: a torrent "also over I2P" (on the open session, without libtorrent's i2p_torrent flag) whose
    // SAM session opens again: its .i2p trackers get the new destination at once, not at their next interval
    void alsoOverI2pTrackerToldNewDestination()
    {
        FakeSam sam;
        sam.setInterval(3600);
        const QString dir = freshDir(QStringLiteral("i2p-also-reopen"));
        const QString file = dir + QStringLiteral("/seed/Sample Show - Episode 08.bin");
        makeFile(file, 200000, 72);
        const QByteArray torrent = makeTorrent(file, 32768);
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address());
        seed.i2p->setTunnelDelay(10);
        seed.up({sam.tracker()});
        QCOMPARE(seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Also, &err), id);
        QCOMPARE(seed.be->torrentI2pMode(id), mx::I2pMode::Also);
        // the announce over I2P names the destination of one of the node's SAM sessions (the open side's)
        QByteArray told;
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            for (const QByteArray &s : sam.sessions())
                if (announcesAs(sam, sam.destinationOf(s)) > 0) { told = s; return true; }
            return false;
        }()), 30000);
        const QList<QByteArray> before = sam.sessions();
        seed.settings.setValue(QString(mx::keys::i2p::InboundQuantity), 4);   // its SAM sessions open again
        QTRY_VERIFY_WITH_TIMEOUT(!sam.sessions().contains(told) && sam.sessions().size() == before.size(), 30000);
        QElapsedTimer t;
        t.start();
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            for (const QByteArray &s : sam.sessions())
                if (!before.contains(s) && announcesAs(sam, sam.destinationOf(s)) > 0) return true;
            return false;
        }()), 20000);
        qInfo("the .i2p tracker of the torrent also over I2P got the new destination %lld ms after the sessions opened", qint64(t.elapsed()));
    }

    // [i2p-615] round 2: the announce after a new SAM session has a floor: one at the start (the start announce, not
    // two), one at once after the first reopen, and after a second reopen within five minutes none before the five
    // minutes are over (a SAM connection that keeps dropping must not hit the trackers each time). MX_I2P_SLOW=1 also
    // waits for the announce the floor kept back (about five minutes)
    void reannounceFloor()
    {
        FakeSam sam;
        sam.setInterval(3600);
        const QString dir = freshDir(QStringLiteral("i2p-floor"));
        const QString file = dir + QStringLiteral("/seed/Sample Show - Episode 09.bin");
        makeFile(file, 100000, 73);
        const QByteArray torrent = makeTorrent(file, 32768);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address());
        seed.i2p->setTunnelDelay(10);
        seed.up({sam.tracker()});
        QVERIFY(!seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!sam.announces().isEmpty(), 30000);
        QTest::qWait(8000);
        QCOMPARE(sam.announces().size(), 1);   // the start: one announce
        QTRY_COMPARE_WITH_TIMEOUT(sam.sessions().size(), 1, 10000);
        const QByteArray first = sam.sessions().first();

        seed.settings.setValue(QString(mx::keys::i2p::InboundQuantity), 4);
        QTRY_VERIFY_WITH_TIMEOUT(sam.sessions().size() == 1 && sam.sessions().first() != first, 30000);
        const QByteArray second = sam.sessions().first();
        QElapsedTimer sinceFirstReopen;
        sinceFirstReopen.start();
        QTRY_COMPARE_WITH_TIMEOUT(announcesAs(sam, sam.destinationOf(second)), 1, 20000);   // at once
        const qsizetype afterFirst = sam.announces().size();

        seed.settings.setValue(QString(mx::keys::i2p::InboundQuantity), 5);
        QTRY_VERIFY_WITH_TIMEOUT(sam.sessions().size() == 1 && sam.sessions().first() != second, 30000);
        const QByteArray third = sam.sessions().first();
        QTRY_COMPARE_WITH_TIMEOUT(sam.accepting(third), 1, 10000);
        QTest::qWait(15000);
        QCOMPARE(announcesAs(sam, sam.destinationOf(third)), 0);   // the floor
        QCOMPARE(sam.announces().size(), afterFirst);
        if (qEnvironmentVariableIntValue("MX_I2P_SLOW") != 1)
            return;
        QTRY_COMPARE_WITH_TIMEOUT(announcesAs(sam, sam.destinationOf(third)), 1, 360000);
        qInfo("the destination of the second reopen was announced %lld s after the first reopen", qint64(sinceFirstReopen.elapsed() / 1000));
        QVERIFY(sinceFirstReopen.elapsed() >= 290000);
    }

    // [rev-i2p-615] review B(2)/C: the bridge drops every connection (a router started again on the same port, which
    // OctoMX did not see). libtorrent does not read its SAM control socket: how long until it opens a session again, how
    // many acceptors it makes for the session that is gone (STREAM ACCEPT answered INVALID_ID) until then. Informative:
    // prints, and checks only that a session is there again within 75 s (the tracker interval here is 60 s)
    // [rev-i2p-615 r2] the acceptor backoff grew (a bridge that refused five STREAM ACCEPT in a row), then the bridge is
    // well and the SAM session opens again cleanly (other tunnels): how long the new session has no acceptor
    void revBackoffAfterCleanReopen()
    {
        FakeSam sam;
        sam.setInterval(3600);
        sam.setRefuseAccept(true);
        RevSeed s(sam, freshDir(QStringLiteral("i2p-rev2-backoff")), 81);
        // just after the fifth refusal: libtorrent waits 16 s for the sixth
        QTRY_VERIFY_WITH_TIMEOUT(sam.acceptLines() >= 5, 60000);
        const int refused = sam.acceptLines();
        sam.setRefuseAccept(false);
        const QByteArray first = sam.sessions().value(0);
        s.node.settings.setValue(QString(mx::keys::i2p::InboundQuantity), 4);
        QTRY_VERIFY_WITH_TIMEOUT(sam.sessions().size() == 1 && sam.sessions().first() != first, 30000);
        QElapsedTimer t;
        t.start();
        QTRY_COMPARE_WITH_TIMEOUT(sam.accepting(sam.sessions().first()), 1, 70000);
        qInfo("refused STREAM ACCEPT: %d; after the clean reopen an acceptor after %lld ms", refused, qint64(t.elapsed()));
    }

    // [rev-i2p-615 r2] a bridge that gives every other acceptor a "peer" that is gone at once and refuses the ones
    // between: does the reset to 1 s on an incoming peer keep a fast loop?
    void revGhostPeerThenRefuse()
    {
        FakeSam sam;
        sam.setInterval(3600);
        sam.setGhostThenRefuse(true);
        RevSeed s(sam, freshDir(QStringLiteral("i2p-rev2-ghost")), 82);
        QTRY_VERIFY_WITH_TIMEOUT(sam.acceptLines() >= 1, 30000);
        QTest::qWait(3000);
        const int a0 = sam.acceptLines();
        QTest::qWait(20000);
        const int made = sam.acceptLines() - a0;
        qInfo("STREAM ACCEPT in 20 s (every other one a peer that is gone at once): %d", made);
        QVERIFY2(made <= 45, qPrintable(QString::number(made)));
    }

    // [rev-i2p-615 r2] a bridge that answers INVALID_ID to every STREAM ACCEPT, also for a session it just made: how
    // many SAM sessions libtorrent opens in 60 s (each one a new destination)
    void revInvalidIdForEverySession()
    {
        FakeSam sam;
        sam.setInterval(3600);
        sam.setRefuseInvalidId(true);
        RevSeed s(sam, freshDir(QStringLiteral("i2p-rev2-invalid")), 83);
        QTRY_VERIFY_WITH_TIMEOUT(sam.acceptLines() >= 1, 30000);
        const int c0 = int(sam.creates().size()), a0 = sam.acceptLines(), n0 = int(sam.announces().size());
        QTest::qWait(60000);
        const int sessions = int(sam.creates().size()) - c0, accepts = sam.acceptLines() - a0, announces = int(sam.announces().size()) - n0;
        qInfo("in 60 s: SAM sessions %d, STREAM ACCEPT %d, announces %d", sessions, accepts, announces);
        QVERIFY2(sessions <= 10, qPrintable(QString::number(sessions)));
    }

    // [rev-i2p-615 r2] the user's log was told "again and again", then the bridge loses the session and refuses every
    // new one: no acceptor can be made, so no acceptor fails. "works again" must not be said while nothing listens
    void revNoWorksAgainWithoutSession()
    {
        FakeSam sam;
        sam.setInterval(3600);
        sam.setRefuseAccept(true);
        RevSeed s(sam, freshDir(QStringLiteral("i2p-rev2-works")), 84);
        QSignalSpy log(s.node.plugin.get(), &mx::NetworkPlugin::logMessage);
        auto said = [&log](const char *what) {
            int n = 0;
            for (const QList<QVariant> &l : std::as_const(log)) n += l.at(0).toString().contains(QLatin1String(what));
            return n;
        };
        QTRY_VERIFY_WITH_TIMEOUT(said("again and again") == 1, 30000);
        sam.setRefuseAccept(false);
        sam.setRefuseInvalidId(true);
        sam.setRefuseSession(true);
        sam.dropAll();
        QTest::qWait(170000);
        qInfo("sessions refused: %d; \"works again\" said %d times, SAM sessions open %d", int(sam.creates().size()), said("works again"), sam.sessionCount());
        QCOMPARE(said("works again"), 0);
    }

    // [i2p-616] three changes of the tunnels within 150 s: each opens the SAM session again, and the acceptor of the
    // session that closed ends. The user made them: no "again and again" in the user's log
    void userReopensAreNoFailures()
    {
        FakeSam sam;
        sam.setInterval(3600);
        RevSeed s(sam, freshDir(QStringLiteral("i2p-user-reopen")), 86);
        QSignalSpy log(s.node.plugin.get(), &mx::NetworkPlugin::logMessage);
        auto said = [&log](const char *what) {
            int n = 0;
            for (const QList<QVariant> &l : std::as_const(log)) n += l.at(0).toString().contains(QLatin1String(what));
            return n;
        };
        QTRY_VERIFY_WITH_TIMEOUT(sam.sessions().size() == 1 && sam.accepting(sam.sessions().first()) == 1, 30000);
        QElapsedTimer t;
        t.start();
        for (int quantity : {4, 5, 6}) {
            const QByteArray before = sam.sessions().first();
            s.node.settings.setValue(QString(mx::keys::i2p::InboundQuantity), quantity);
            QTRY_VERIFY_WITH_TIMEOUT(sam.sessions().size() == 1 && sam.sessions().first() != before
                                         && sam.accepting(sam.sessions().first()) == 1, 30000);
        }
        QTest::qWait(3000);
        qInfo("three tunnel changes in %lld ms; \"again and again\" said %d times", qint64(t.elapsed()), said("again and again"));
        QVERIFY(t.elapsed() < 150000);
        QCOMPARE(said("again and again"), 0);
    }

    // [rev-i2p-615 r2] a bridge that refuses every SESSION CREATE: how many libtorrent sends in 30 s (its reconnect
    // backoff, 1 s doubling up to 5 minutes, is set back to 1 s by update_i2p_bridge(), which the reconnect calls).
    // Informative: libtorrent 2.1.3 itself, not the patch
    void revSessionRefusedRate()
    {
        FakeSam sam;
        sam.setRefuseSession(true);
        RevSeed s(sam, freshDir(QStringLiteral("i2p-rev2-session")), 85);
        QTRY_VERIFY_WITH_TIMEOUT(!sam.creates().isEmpty(), 30000);
        const int c0 = int(sam.creates().size());
        QTest::qWait(30000);
        const int again = int(sam.creates().size()) - c0;
        qInfo("SESSION CREATE refused, sent again in 30 s: %d", again);
        QVERIFY2(again <= 8, "the reconnect delay must grow (1, 2, 4, 8, 16 s: about 4 or 5 in 30 s)");
    }

    void revBridgeDropsEverything()
    {
        FakeSam sam;
        sam.setInterval(60);
        const QString dir = freshDir(QStringLiteral("i2p-rev-drop"));
        const QString file = dir + QStringLiteral("/seed/Sample Show - Episode 07.bin");
        makeFile(file, 100000, 71);
        const QByteArray torrent = makeTorrent(file, 32768);
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address());
        seed.i2p->setTunnelDelay(10);
        seed.up({sam.tracker()});
        QVERIFY(!seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(seed.snap(id).finished && !sam.announces().isEmpty(), 30000);
        QTRY_COMPARE_WITH_TIMEOUT(sam.sessions().size(), 1, 10000);
        const QByteArray first = sam.sessions().first();
        QTRY_COMPARE_WITH_TIMEOUT(sam.accepting(first), 1, 10000);
        const int lines0 = sam.acceptLines();
        sam.dropAll();
        QElapsedTimer t;
        t.start();
        qint64 back = -1;
        while (t.elapsed() < 75000) {
            QTest::qWait(500);
            if (back < 0 && sam.sessionCount() == 1 && sam.sessions().first() != first) back = t.elapsed();
            if (back >= 0 && sam.accepting(sam.sessions().first()) == 1) break;
        }
        qInfo("after the drop: a new SAM session after %lld ms; STREAM ACCEPT lines meanwhile %d", back, sam.acceptLines() - lines0);
        // [i2p-615] round 2: the bridge answers the next STREAM ACCEPT with INVALID_ID, libtorrent then opens a new
        // session (unpatched, and with the first patch: never, one STREAM ACCEPT a second meanwhile)
        QVERIFY(back >= 0);
        QTRY_COMPARE_WITH_TIMEOUT(sam.accepting(sam.sessions().first()), 1, 10000);
        QVERIFY2(sam.acceptLines() - lines0 <= 6, qPrintable(QString::number(sam.acceptLines() - lines0)));
    }

    // [iss-12] review M3: names given before a torrent is added (a renamed download added again: Verify File,
    // a restart, the fallback) hold also when it is added "only over I2P" (the hidden session's add), and a
    // rename of a torrent that is there only over I2P reaches it
    void renamedOnlyOverI2p()
    {
        FakeSam sam;
        const QString dir = freshDir(QStringLiteral("i2p-renamed"));
        makeFile(dir + QStringLiteral("/src/Pack/one.bin"), 200000, 21);
        makeFile(dir + QStringLiteral("/src/Pack/sub/two.bin"), 150000, 22);
        const QByteArray torrent = makeTorrent(dir + QStringLiteral("/src/Pack"), 32768);
        const QString id = infoHashOf(torrent);
        // the files as a rename left them: under "Pack 2"
        makeFile(dir + QStringLiteral("/seed/Pack 2/one.bin"), 200000, 21);
        makeFile(dir + QStringLiteral("/seed/Pack 2/sub/two.bin"), 150000, 22);
        // index -> path with another top folder, in the torrent's own order of files
        const auto renamedTo = [&torrent](const QString &top) {
            lt::error_code ec;
            const lt::add_torrent_params atp = lt::load_torrent_buffer(lt::span<char const>(torrent.constData(), torrent.size()), ec, lt::load_torrent_limits{});
            QMap<int, QString> m;
            for (int i = 0; atp.ti && i < atp.ti->num_files(); ++i) {
                const QString p = QDir::fromNativeSeparators(QString::fromStdString(atp.ti->layout().file_path(lt::file_index_t(i))));
                m.insert(i, top + p.mid(p.indexOf(QLatin1Char('/'))));
            }
            return m;
        };
        I2pNode a(dir + QStringLiteral("/a"), sam.address());
        a.up({sam.tracker()});
        QTRY_VERIFY(a.i2p->ready());
        QString err;
        QVERIFY2(a.be->renameTorrentFiles(id, renamedTo(QStringLiteral("Pack 2")), &err), qPrintable(err));
        QCOMPARE(a.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err), id);
        QCOMPARE(a.be->torrentI2pMode(id), mx::I2pMode::Only);
        QTRY_VERIFY_WITH_TIMEOUT(a.snap(id).hasMetadata && a.snap(id).finished, 30000);
        QCOMPARE(a.haveCount(id), a.snap(id).numPieces);   // found under the new names, nothing to download again
        QCOMPARE(a.snap(id).name, QStringLiteral("Pack 2"));
        QVERIFY(!QFileInfo::exists(dir + QStringLiteral("/seed/Pack")));
        // renamed again while it is there only over I2P
        QSignalSpy done(a.be->torrentEvents(), SIGNAL(torrentRenamed(QString, bool, QString)));
        QVERIFY2(a.be->renameTorrentFiles(id, renamedTo(QStringLiteral("Pack 3")), &err), qPrintable(err));
        QTRY_VERIFY_WITH_TIMEOUT(!done.isEmpty(), 20000);
        QVERIFY2(done.first().at(1).toBool(), qPrintable(done.first().at(2).toString()));
        QVERIFY(QFileInfo::exists(dir + QStringLiteral("/seed/Pack 3/sub/two.bin")));
        QVERIFY(!QFileInfo::exists(dir + QStringLiteral("/seed/Pack 2")));
        QCOMPARE(a.snap(id).name, QStringLiteral("Pack 3"));
    }

    // [iss-12] review 3: the names of a torrent's files are decided with the torrents of both sessions; one only over
    // I2P, one of the open session and another only over I2P, each with a file "same.bin" of another size in one
    // folder, never write one file
    void namesAcrossSessions()
    {
        FakeSam sam;
        const QString dir = freshDir(QStringLiteral("i2p-names"));
        makeFile(dir + QStringLiteral("/s1/same.bin"), 200000, 31);
        makeFile(dir + QStringLiteral("/s2/same.bin"), 150000, 32);
        makeFile(dir + QStringLiteral("/s3/same.bin"), 120000, 33);
        const QByteArray t1 = makeTorrent(dir + QStringLiteral("/s1/same.bin"), 32768), t2 = makeTorrent(dir + QStringLiteral("/s2/same.bin"), 32768),
                         t3 = makeTorrent(dir + QStringLiteral("/s3/same.bin"), 32768);
        I2pNode a(dir + QStringLiteral("/a"), sam.address());
        a.up({sam.tracker()});
        QTRY_VERIFY(a.i2p->ready());
        const QString got = dir + QStringLiteral("/got");
        const auto pathOf = [&a](const QString &id) { return QDir::fromNativeSeparators(a.snap(id).files.value(0).path); };
        QString err;
        const QString i1 = a.be->addTorrentI2p(QString(), t1, got, true, {}, mx::I2pMode::Only, &err);
        QVERIFY2(!i1.isEmpty(), qPrintable(err));
        QTRY_VERIFY(a.snap(i1).hasMetadata);
        QCOMPARE(a.be->torrentI2pMode(i1), mx::I2pMode::Only);
        const QString i2 = a.be->addTorrent(QString(), t2, got, true, {}, &err);   // the open session
        QVERIFY2(!i2.isEmpty(), qPrintable(err));
        QTRY_COMPARE(pathOf(i2), QStringLiteral("same (2).bin"));
        const QString i3 = a.be->addTorrentI2p(QString(), t3, got, true, {}, mx::I2pMode::Only, &err);
        QVERIFY2(!i3.isEmpty(), qPrintable(err));
        QTRY_COMPARE(pathOf(i3), QStringLiteral("same (3).bin"));
        QCOMPARE(pathOf(i1), QStringLiteral("same.bin"));
    }

    // off: nothing is started, listened on or connected to
    void offDoesNothing()
    {
        FakeSam sam;
        I2pNode a(freshDir(QStringLiteral("i2p-off")), QString());
        a.settings.setValue(QString(mx::keys::i2p::OwnRouter), sam.address());
        a.up({sam.tracker()});
        netrecord::clear();
        QTest::qWait(1500);
        QCOMPARE(a.i2p->status().state, mx::I2pStatus::Off);
        QCOMPARE(a.i2p->routerPid(), qint64(0));
        QCOMPARE(sam.sessionCount(), 0);
        QVERIFY(!dynamic_cast<mx::bt::BtPlugin *>(a.plugin.get())->hiddenPlugin());
#ifdef MX_NET_RECORD
        QVERIFY2(!netrecord::all().contains(sam.address()), "connected to the bridge");
#endif
    }

    // a magnet link "only over I2P": metadata and data come through the bridge, and every address the
    // process talks to is the bridge. The link and the torrent name clearnet trackers, a web seed, a
    // peer and DHT nodes: none of them is touched. The control run shows that the record sees them.
    void onlyTouchesNothingElse()
    {
        FakeSam sam;
        Canary tracker, webSeed, peer;
        const QString dir = freshDir(QStringLiteral("i2p-only"));
        const QString file = dir + QStringLiteral("/seed/big_buck_bunny.bin");
        makeFile(file, 1200000, 7);
        const QByteArray torrent = makeTorrent(file, 32768);
        const QString id = infoHashOf(torrent);
        const QString magnet = QStringLiteral("magnet:?xt=urn:btih:") + id + QStringLiteral("&tr=") + tracker.url(QStringLiteral("announce"))
                               + QStringLiteral("&ws=") + webSeed.url(QStringLiteral("big_buck_bunny.bin")) + QStringLiteral("&x.pe=127.0.0.1:%1").arg(peer.port())
                               + QStringLiteral("&tr=http://tracker.example.test:8080/announce&tr=udp://tracker2.example.test:6969/announce");

        I2pNode seed(dir + QStringLiteral("/a"), sam.address()), get(dir + QStringLiteral("/b"), sam.address());
        get.settings.setValue(QString(mx::keys::bt::ExtraTrackers), QStringList{tracker.url(QStringLiteral("extra"))});
        // the control: discovery of the normal session on, and the same link as a normal torrent
        seed.up({sam.tracker()});
        QString err;
        netrecord::clear();
        QVERIFY(!seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(seed.snap(id).finished, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!sam.announces().isEmpty(), 20000);

        get.up({sam.tracker()});
        QTRY_VERIFY(get.i2p->ready());
        QCOMPARE(get.be->addTorrentI2p(magnet, QByteArray(), dir + QStringLiteral("/got"), false, {}, mx::I2pMode::Only, &err), id);
        QCOMPARE(get.be->torrentI2pMode(id), mx::I2pMode::Only);
        QCOMPARE(get.snap(id).i2pMode, 2);
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).hasMetadata, 60000);
        // what else the program does for torrents: a peer named by someone, asking again, the same link added normally
        get.ctl->addPeer(id, QStringLiteral("127.0.0.1:%1").arg(peer.port()));
        get.be->reannounce(id);
        QCOMPARE(get.be->addTorrent(magnet, QByteArray(), dir + QStringLiteral("/other"), false, {}, &err), id);
        QCOMPARE(get.be->torrentI2pMode(id), mx::I2pMode::Only);
        QVERIFY(get.be->addTorrentI2p(tracker.url(QStringLiteral("x.torrent")), QByteArray(), dir, false, {}, mx::I2pMode::Only, &err).isEmpty());
        QVERIFY(!err.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 60000);
        QTRY_COMPARE(sha1File(dir + QStringLiteral("/got/big_buck_bunny.bin")), sha1File(file));
        QTest::qWait(2000);
        QCOMPARE(tracker.hits + webSeed.hits + peer.hits, 0);
        for (const QUrl &u : sam.announces()) {
            QVERIFY(!u.toString().contains(QLatin1String("ipv4=")) && !u.toString().contains(QLatin1String("ipv6=")));
            // [i2p-3] the peer id itself: the whole address also holds the random I2P destination (ip=), where "-OX" can
            // come by chance (once under wine)
            const QByteArray peerId = QByteArray::fromPercentEncoding(QUrlQuery(u).queryItemValue(QStringLiteral("peer_id"), QUrl::FullyEncoded).toLatin1());
            QCOMPARE(peerId.size(), 20);
            QVERIFY2(!peerId.startsWith("-OX"), qPrintable(QStringLiteral("the peer id names OctoMX: ") + QString::fromLatin1(peerId.toPercentEncoding())));
        }
#ifdef MX_NET_RECORD
        const QStringList other = netrecord::except({sam.port()});
        QVERIFY2(other.isEmpty(), qPrintable(QStringLiteral("also talked to: ") + other.join(QStringLiteral(", "))));
        QVERIFY(netrecord::all().contains(sam.address()));
#endif
        // the control: the record and the canaries see a normal torrent
        netrecord::clear();
        Node open(dir + QStringLiteral("/c"));
        open.create();
        QVERIFY(open.start());
        open.be->addTorrent(magnet, QByteArray(), dir + QStringLiteral("/open"), false, {}, &err);
        QTRY_VERIFY_WITH_TIMEOUT(tracker.hits > 0 && peer.hits > 0, 20000);
#ifdef MX_NET_RECORD
        QVERIFY(netrecord::all().contains(QStringLiteral("127.0.0.1:%1").arg(tracker.port())));
#endif
    }

    // fourth round, F2: a new magnet link "only over I2P" whose file lies in its folder already (it did not come over
    // I2P) does not take it up when the metadata comes: everything comes from the swarm inside I2P, nothing is counted
    // as there at once. Also after a restart before the metadata came
    void magnetTakesNothingFromTheDisk()
    {
        FakeSam sam;
        const QString dir = freshDir(QStringLiteral("i2p-kept"));
        const QString file = dir + QStringLiteral("/seed/big_buck_bunny.bin");
        makeFile(file, 600000, 9);
        const QByteArray torrent = makeTorrent(file, 32768);
        const QString id = infoHashOf(torrent);
        QDir().mkpath(dir + QStringLiteral("/got"));
        QVERIFY(QFile::copy(file, dir + QStringLiteral("/got/big_buck_bunny.bin")));   // kept from before
        I2pNode seed(dir + QStringLiteral("/a"), sam.address()), get(dir + QStringLiteral("/b"), sam.address());
        QString err;
        get.up({sam.tracker()});
        QTRY_VERIFY(get.i2p->ready());
        QCOMPARE(get.be->addTorrentI2p(QStringLiteral("magnet:?xt=urn:btih:") + id, QByteArray(), dir + QStringLiteral("/got"), false, {}, mx::I2pMode::Only, &err), id);
        QTest::qWait(1500);
        get.destroy();   // a restart before the metadata came
        get.up({sam.tracker()});
        QTRY_VERIFY(get.i2p->ready());
        QTRY_VERIFY(get.be->torrents().contains(id));
        seed.up({sam.tracker()});
        QVERIFY(!seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(seed.snap(id).finished, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!sam.announces().isEmpty(), 20000);
        get.be->reannounce(id);
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).hasMetadata, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 60000);
        // all of it came over I2P (the seed's count follows a moment later)
        QTRY_VERIFY2_WITH_TIMEOUT(seed.snap(id).uploadedBytes >= 600000, qPrintable(QString::number(seed.snap(id).uploadedBytes)), 15000);
        QCOMPARE(sha1File(dir + QStringLiteral("/got/big_buck_bunny.bin")), sha1File(file));
    }

    // I2P is down: the torrent waits and says so, nothing falls back; it goes on when I2P is there
    void onlyWaitsForI2p()
    {
        FakeSam sam;
        Canary tracker;
        const QString dir = freshDir(QStringLiteral("i2p-wait"));
        makeFile(dir + QStringLiteral("/seed/f.bin"), 300000, 3);
        const QByteArray torrent = makeTorrent(dir + QStringLiteral("/seed/f.bin"), 32768);
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address()), get(dir + QStringLiteral("/b"), QString());
        seed.up({sam.tracker()});
        seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err);
        get.up({sam.tracker()});
        netrecord::clear();
        get.be->addTorrentI2p(QStringLiteral("magnet:?xt=urn:btih:%1&tr=%2").arg(id, tracker.url(QStringLiteral("announce"))), QByteArray(), dir + QStringLiteral("/got"), false, {},
                              mx::I2pMode::Only, &err);
        QTRY_VERIFY2(get.snap(id).statusText.startsWith(QLatin1String("Waiting for I2P")), qPrintable(get.snap(id).statusText));
        QTest::qWait(4000);
        QVERIFY(get.snap(id).statusText.startsWith(QLatin1String("Waiting for I2P")));
        QCOMPARE(tracker.hits, 0);
#ifdef MX_NET_RECORD
        const QStringList other = netrecord::except({sam.port()});
        QVERIFY2(other.isEmpty(), qPrintable(other.join(QStringLiteral(", "))));
#endif
        // a restart of OctoMX meanwhile: still only over I2P
        get.destroy();
        get.up({sam.tracker()});
        QCOMPARE(get.be->torrentI2pMode(id), mx::I2pMode::Only);
        QVERIFY(get.be->torrents().contains(id));
        get.settings.setValue(QString(mx::keys::i2p::OwnRouter), sam.address());
        get.settings.setValue(QString(mx::keys::i2p::Enabled), true);
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 60000);
        QCOMPARE(tracker.hits, 0);
    }

    // [i2p-3] the I2P router hangs (it takes connections and answers nothing): OctoMX still closes in a bounded time,
    // and what was downloaded is saved. On macOS a session waited for such a bridge until the test timed out
    void hungRouterClose()
    {
        FakeSam sam;
        const QString dir = freshDir(QStringLiteral("i2p-hung"));
        makeFile(dir + QStringLiteral("/seed/big_buck_bunny.bin"), 600000, 5);
        const QByteArray torrent = makeTorrent(dir + QStringLiteral("/seed/big_buck_bunny.bin"), 32768);
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address()), get(dir + QStringLiteral("/b"), sam.address());
        seed.up({sam.tracker()});
        QVERIFY(!seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(seed.snap(id).finished, 20000);
        get.up({sam.tracker()});
        QTRY_VERIFY(get.i2p->ready());
        QCOMPARE(get.be->addTorrentI2p(QStringLiteral("magnet:?xt=urn:btih:%1").arg(id), QByteArray(), dir + QStringLiteral("/got"), false, {},
                                       mx::I2pMode::Only, &err), id);
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 60000);
        sam.hang();
        // closed as the program closes: prepare, stop (the resume data), the plugin goes
        auto close = [](I2pNode &n) {
            QElapsedTimer t;
            t.start();
            n.plugin->prepareStop(false);
            if (!QTest::qWaitFor([&] { return !n.plugin->savePending(); }, 20000)) return qint64(-1);
            n.plugin->stop();
            n.destroy();
            return t.elapsed();
        };
        const qint64 limit = mx::bt::Worker::kSessionEndMs + 5000;
        qint64 ms = close(get);
        QVERIFY2(ms >= 0 && ms < limit, qPrintable(QString::number(ms)));
        // started again while the router still hangs: everything is there, from the disk
        get.up({sam.tracker()});
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).hasMetadata && get.snap(id).finished, 20000);
        QCOMPARE(get.snap(id).totalDone, qint64(600000));
        // a session that does not end in its time is left to end by itself: the plugin goes at once, nothing is lost
        static_cast<mx::bt::BtPlugin *>(get.plugin.get())->setSessionEndLimit(0);
        ms = close(get);
        QVERIFY2(ms >= 0 && ms < 5000, qPrintable(QString::number(ms)));
        get.up({sam.tracker()});
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).hasMetadata && get.snap(id).finished, 20000);
        ms = close(get);
        QVERIFY2(ms >= 0 && ms < limit, qPrintable(QString::number(ms)));
        ms = close(seed);
        QVERIFY2(ms >= 0 && ms < limit, qPrintable(QString::number(ms)));
        QCOMPARE(sha1File(dir + QStringLiteral("/got/big_buck_bunny.bin")), sha1File(dir + QStringLiteral("/seed/big_buck_bunny.bin")));
    }

    // by hand, over the real I2P: MX_I2P_LIVE = a SAM bridge, MX_I2P_LIVE_FILE = a freely licensed film.
    // Two sessions, the trackers OctoMX brings; the download starts as a magnet link
    void live()
    {
        const QString sam = qEnvironmentVariable("MX_I2P_LIVE"), file = qEnvironmentVariable("MX_I2P_LIVE_FILE");
        if (sam.isEmpty() || !QFileInfo(file).isFile()) QSKIP("MX_I2P_LIVE is not set");
        const QString dir = freshDir(QStringLiteral("i2p-live"));
        const QStringList trackers = mx::findSetting(QString(mx::keys::i2p::Trackers))->defaultValue.toStringList();
        const QByteArray torrent = makeTorrent(file, 65536);
        const QString id = infoHashOf(torrent);
        I2pNode seed(dir + QStringLiteral("/a"), sam), get(dir + QStringLiteral("/b"), sam);
        QString err;
        QElapsedTimer t;
        netrecord::clear();
        t.start();
        seed.up(trackers);
        seed.be->addTorrentI2p(QString(), torrent, QFileInfo(file).absolutePath(), false, {}, mx::I2pMode::Only, &err);
        QTest::qWait(90000);
        get.up(trackers);
        get.be->addTorrentI2p(QStringLiteral("magnet:?xt=urn:btih:") + id, QByteArray(), dir + QStringLiteral("/got"), false, {}, mx::I2pMode::Only, &err);
        QVERIFY(QTest::qWaitFor([&] { return get.snap(id).hasMetadata; }, 600000));
        qInfo("metadata after %lld s", t.elapsed() / 1000);
        QVERIFY(QTest::qWaitFor([&] { return get.snap(id).finished; }, 900000));
        qInfo("complete after %lld s, %lld bytes", t.elapsed() / 1000, get.snap(id).totalSize);
        QCOMPARE(sha1File(dir + QStringLiteral("/got/") + QFileInfo(file).fileName()), sha1File(file));
        QCOMPARE(netrecord::except({sam.section(QLatin1Char(':'), 1).toInt()}), QStringList());
    }

    // [i2p-615] by hand, over the real I2P (issue 68): two nodes, each with its own router (octomx-i2p, MX_I2P_ROUTER)
    // in MX_I2P_LIVE2/ra and /rb (routers.su3 there), and a tap on each SAM bridge (sam-a.log, sam-b.log). A seeds
    // MX_I2P_LIVE_FILE "Only over I2P" to MX_I2P_LIVE_TRACKERS (comma separated; default the first three of OctoMX's),
    // B adds the .torrent file and downloads it. MX_I2P_LIVE_RESTART=1: A (its router too) is restarted when B has a
    // quarter. MX_I2P_LIVE_REOPEN=1: A's SAM session opens again (other tunnels) before B comes. Prints the times;
    // MX_I2P_LIVE_MIN limits the download (default 40 minutes). Logs of a run name others' destinations: keep them there
    void liveTwoRouters()
    {
        const QString root = qEnvironmentVariable("MX_I2P_LIVE2"), file = qEnvironmentVariable("MX_I2P_LIVE_FILE");
        if (root.isEmpty() || !QFileInfo(file).isFile() || qEnvironmentVariableIsEmpty("MX_I2P_ROUTER")) QSKIP("MX_I2P_LIVE2 is not set");
        QStringList trackers = qEnvironmentVariable("MX_I2P_LIVE_TRACKERS").split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (trackers.isEmpty()) trackers = mx::findSetting(QString(mx::keys::i2p::Trackers))->defaultValue.toStringList().mid(0, 3);
        const int limitMs = qMax(1, qEnvironmentVariableIntValue("MX_I2P_LIVE_MIN") ? qEnvironmentVariableIntValue("MX_I2P_LIVE_MIN") : 40) * 60000;
        const bool restart = qEnvironmentVariableIntValue("MX_I2P_LIVE_RESTART") == 1;
        QElapsedTimer t;
        t.start();
        auto say = [&t](const QString &s) { qInfo("T+%4llds %s", t.elapsed() / 1000, qPrintable(s)); };
        i2plive::Router ra(root + QStringLiteral("/ra")), rb(root + QStringLiteral("/rb"));
        QVERIFY(ra.start(1200000));
        say(QStringLiteral("router A has tunnels: ") + ra.state());
        QVERIFY(rb.start(1200000));
        say(QStringLiteral("router B has tunnels: ") + rb.state());
        auto tapA = std::make_unique<i2plive::Tap>(ra.sam(), root + QStringLiteral("/sam-a.log"), QStringLiteral("A"));
        i2plive::Tap tapB(rb.sam(), root + QStringLiteral("/sam-b.log"), QStringLiteral("B"));
        const QByteArray torrent = makeTorrent(file, 65536);
        const QString id = infoHashOf(torrent);
        QDir(root + QStringLiteral("/got")).removeRecursively();
        QDir(root + QStringLiteral("/a")).removeRecursively();
        QDir(root + QStringLiteral("/b")).removeRecursively();
        auto seed = std::make_unique<I2pNode>(root + QStringLiteral("/a"), tapA->address());
        I2pNode get(root + QStringLiteral("/b"), tapB.address());
        QString err;
        seed->up(trackers);
        QVERIFY(QTest::qWaitFor([&] { return seed->i2p->ready(); }, 60000));
        // MX_I2P_LIVE_ALSO=1: A seeds "also over I2P" (the test's nodes have no DHT, LSD or port mapping, and the list
        // has only .i2p trackers: nothing goes to the open net)
        const mx::I2pMode modeA = qEnvironmentVariableIntValue("MX_I2P_LIVE_ALSO") == 1 ? mx::I2pMode::Also : mx::I2pMode::Only;
        QVERIFY2(seed->be->addTorrentI2p(QString(), torrent, QFileInfo(file).absolutePath(), false, {}, modeA, &err) == id, qPrintable(err));
        say(modeA == mx::I2pMode::Also ? QStringLiteral("A seeds also over I2P") : QStringLiteral("A seeds"));
        // the tracker list as the Edit Trackers dialog shows it: "W<seeds>/<peers>" working, "F" not working, "?" asking
        auto trackerLine = [&](I2pNode &n) {
            QSignalSpy spy(n.ev, &mx::TorrentEvents::torrentTrackers);
            if (!n.be->requestTrackers(id) || !QTest::qWaitFor([&] { return !spy.isEmpty(); }, 10000)) return QStringLiteral("(no answer)");
            QStringList out;
            int working = 0;
            for (const mx::Tracker &k : spy.last().at(1).value<mx::TorrentTrackers>().list) {
                const QString m = k.message.isEmpty() ? QString() : QStringLiteral(" [%1]").arg(k.message);
                if (k.state == mx::Tracker::Working) { ++working; out << QStringLiteral("W%1/%2%3").arg(k.seeds).arg(k.peers).arg(m); }
                else if (k.state == mx::Tracker::Failed) out << QStringLiteral("F%1").arg(m);
                else out << QStringLiteral("?%1").arg(m);
            }
            return QStringLiteral("%1 working: ").arg(working) + out.join(QStringLiteral(", "));
        };
        auto workingCount = [&](I2pNode &n) { return trackerLine(n).section(QLatin1Char(' '), 0, 0).toInt(); };
        auto download = [&](const char *name, bool restartSeed) {
            QElapsedTimer d;
            d.start();
            say(QStringLiteral("%1: B adds the .torrent file").arg(QLatin1String(name)));
            if (get.be->addTorrentI2p(QString(), torrent, root + QStringLiteral("/got"), false, {}, mx::I2pMode::Only, &err) != id) return false;
            qint64 peerAt = -1, byteAt = -1, restartedAt = -1, backAt = -1;
            qint64 lastLog = -60000;
            qint64 doneAtRestart = 0;
            while (d.elapsed() < limitMs) {
                QTest::qWait(1000);
                const mx::TorrentSnapshot b = get.snap(id);
                if (peerAt < 0 && b.seeds + b.peers > 0) { peerAt = d.elapsed(); say(QStringLiteral("B has a peer after %1 s").arg(peerAt / 1000)); }
                if (byteAt < 0 && b.totalDone > 0) { byteAt = d.elapsed(); say(QStringLiteral("B has its first piece after %1 s").arg(byteAt / 1000)); }
                if (restartedAt >= 0 && backAt < 0 && b.totalDone > doneAtRestart) {
                    backAt = d.elapsed();
                    say(QStringLiteral("B gets data again %1 s after A was restarted").arg((backAt - restartedAt) / 1000));
                }
                if (restartSeed && restartedAt < 0 && b.totalSize > 0 && b.totalDone * 4 >= b.totalSize) {
                    say(QStringLiteral("A is restarted (with its router); B has %1 of %2 bytes").arg(b.totalDone).arg(b.totalSize));
                    say(QStringLiteral("SAM of A before: ") + tapA->summary());
                    seed->plugin->prepareStop(false);
                    if (!QTest::qWaitFor([&] { return !seed->plugin->savePending(); }, 20000)) say(QStringLiteral("A did not save in 20 s"));
                    seed->plugin->stop();
                    const qint64 stoppedAt = d.elapsed();
                    seed.reset();
                    tapA.reset();
                    ra.stop();
                    QTest::qWait(5000);
                    if (!ra.start(1200000)) return false;
                    tapA = std::make_unique<i2plive::Tap>(ra.sam(), root + QStringLiteral("/sam-a.log"), QStringLiteral("A2"));
                    seed = std::make_unique<I2pNode>(root + QStringLiteral("/a"), tapA->address());
                    seed->up(trackers);
                    restartedAt = d.elapsed();
                    doneAtRestart = get.snap(id).totalDone;
                    say(QStringLiteral("A is back after %1 s; its torrents: %2").arg((restartedAt - stoppedAt) / 1000).arg(seed->be->torrents().size()));
                }
                if (d.elapsed() - lastLog >= 30000) {
                    lastLog = d.elapsed();
                    const mx::TorrentSnapshot a = seed->snap(id);
                    say(QStringLiteral("A: %1 seeds %2 peers %3 up %4 B/s sent %5; trackers %6").arg(a.statusText).arg(a.seeds).arg(a.peers)
                            .arg(a.rateUpBps).arg(a.uploadedSession).arg(trackerLine(*seed)));
                    say(QStringLiteral("B: %1 seeds %2 peers %3 down %4 B/s done %5/%6; trackers %7").arg(b.statusText).arg(b.seeds).arg(b.peers)
                            .arg(b.rateDownBps).arg(b.totalDone).arg(b.totalSize).arg(trackerLine(get)));
                }
                if (b.finished && b.totalDone == b.totalSize && b.totalSize > 0) {
                    say(QStringLiteral("%1: B is complete after %2 s").arg(QLatin1String(name)).arg(d.elapsed() / 1000));
                    say(QStringLiteral("SAM of A: ") + tapA->summary());
                    say(QStringLiteral("SAM of B: ") + tapB.summary());
                    return sha1File(root + QStringLiteral("/got/") + QFileInfo(file).fileName()) == sha1File(file);
                }
            }
            say(QStringLiteral("%1: B is NOT complete after %2 s").arg(QLatin1String(name)).arg(d.elapsed() / 1000));
            say(QStringLiteral("SAM of A: ") + tapA->summary());
            say(QStringLiteral("SAM of B: ") + tapB.summary());
            return false;
        };
        // A's trackers first: the times until they work
        get.up(trackers);
        QVERIFY(QTest::qWaitFor([&] { return get.i2p->ready(); }, 60000));
        bool firstWorking = false;
        while (t.elapsed() < 600000) {
            QTest::qWait(5000);
            const int w = workingCount(*seed);
            if (w > 0 && !firstWorking) { firstWorking = true; say(QStringLiteral("A: a tracker works: ") + trackerLine(*seed)); }
            if (w == trackers.size()) break;
        }
        say(QStringLiteral("A's trackers: ") + trackerLine(*seed));
        if (qEnvironmentVariableIntValue("MX_I2P_LIVE_REOPEN") == 1) {
            // A's SAM session opens again while it runs (here: Settings, I2P, one inbound tunnel more; the same happens
            // when the router is started again or libtorrent loses its SAM connection)
            const int sessions = tapA->sessions(), accepts = tapA->accepts();
            say(QStringLiteral("A's tunnels change; SAM sessions so far %1, accepts %2").arg(sessions).arg(accepts));
            seed->settings.setValue(QString(mx::keys::i2p::InboundQuantity), 4);
            if (!QTest::qWaitFor([&] { return tapA->sessions() > sessions; }, 600000)) say(QStringLiteral("no new SAM session in 10 minutes"));
            QTest::qWait(10000);
            say(QStringLiteral("A's new SAM session is open; accepts now %1 (a new one for the new session: %2)").arg(tapA->accepts())
                    .arg(tapA->accepts() > accepts ? QStringLiteral("yes") : QStringLiteral("NO")));
        }
        const bool done = download(restart ? "restart run" : "run", restart);
        say(QStringLiteral("final A: ") + trackerLine(*seed));
        get.be->removeTorrent(id, false);
        QTest::qWait(3000);   // the "stopped" announces
        seed->be->removeTorrent(id, false);
        QTest::qWait(3000);
        QVERIFY(done);
    }

    // "also over I2P": both; changing the mode moves the torrent between the sessions, its data stays
    void alsoAndChangingTheMode()
    {
        FakeSam sam;
        Canary tracker;
        const QString dir = freshDir(QStringLiteral("i2p-also"));
        makeFile(dir + QStringLiteral("/seed/g.bin"), 700000, 9);
        const QByteArray torrent = makeTorrent(dir + QStringLiteral("/seed/g.bin"), 32768);
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address()), get(dir + QStringLiteral("/b"), sam.address());
        seed.up({sam.tracker()});
        seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err);
        get.up({sam.tracker()});
        get.be->addTorrentI2p(QStringLiteral("magnet:?xt=urn:btih:%1&tr=%2").arg(id, tracker.url(QStringLiteral("announce"))), QByteArray(), dir + QStringLiteral("/got"), false, {},
                              mx::I2pMode::Also, &err);
        QCOMPARE(get.be->torrentI2pMode(id), mx::I2pMode::Also);
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 60000);
        QVERIFY(tracker.hits > 0);

        // [i2p-616] issue #70: it ran openly and becomes "only" all the same (the window asks first); its tracker on the
        // normal network is not asked again, not even to be told that it stopped (ranOpenlyBecomesOnly)
        const int hits = tracker.hits;
        QVERIFY(get.be->setTorrentI2pMode(id, mx::I2pMode::Only));
        QCOMPARE(get.be->torrentI2pMode(id), mx::I2pMode::Only);
        QCOMPARE(get.removed.count(id), 0);
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 20000);
        QTest::qWait(2000);
        QCOMPARE(tracker.hits, hits);
        QVERIFY(get.be->setTorrentI2pMode(id, mx::I2pMode::Off));
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 20000);
        QCOMPARE(get.be->torrentI2pMode(id), mx::I2pMode::Off);
        QCOMPARE(get.be->torrents().count(id), 1);
        QVERIFY(QFileInfo::exists(dir + QStringLiteral("/got/g.bin")));
        get.be->removeTorrent(id, false);
        QTRY_COMPARE(get.removed.count(id), 1);
    }

    // [i2p-616] issue #70: a seed that ran on the normal network (its tracker there and a peer there saw it) becomes
    // "only". From the change on, nothing reaches that tracker or that peer, nor any address but the bridge's, while
    // another user gets the whole file from it over I2P, the seed's data used as it is (no download again)
    void ranOpenlyBecomesOnly()
    {
        FakeSam sam;
        ClearTracker tracker;
        Canary peer;
        const QString dir = freshDir(QStringLiteral("i2p-ran-only"));
        const QString file = dir + QStringLiteral("/seed/Sample Show - Episode 7.bin");
        makeFile(file, 600000, 17);
        lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(file).toStdString()), 32768, lt::create_torrent::v1_only);
        ct.add_tracker(tracker.url(QStringLiteral("announce")).toStdString());
        lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(file).absolutePath()).toStdString());
        std::vector<char> buf;
        lt::bencode(std::back_inserter(buf), ct.generate());
        const QByteArray torrent(buf.data(), int(buf.size()));
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address()), get(dir + QStringLiteral("/b"), sam.address());
        seed.up({sam.tracker()});
        QCOMPARE(seed.be->addTorrent(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, &err), id);
        QTRY_VERIFY_WITH_TIMEOUT(seed.snap(id).finished, 20000);
        seed.ctl->addPeer(id, QStringLiteral("127.0.0.1:%1").arg(peer.port()));
        // the control: the record and the two see the normal network's traffic. [i2p-616] round 4: the record of addresses
        // exists only where the C library's functions can be replaced (net_record.h, Linux with glibc); elsewhere (Windows,
        // macOS) the tracker's and the peer's own counts are the control, as in onlyTouchesNothingElse
        QTRY_VERIFY_WITH_TIMEOUT(tracker.hits > 0 && peer.hits > 0, 60000);
        QVERIFY(seed.snap(id).ranOpenly);
#ifdef MX_NET_RECORD
        QTRY_VERIFY(netrecord::all().contains(QStringLiteral("127.0.0.1:%1").arg(tracker.port())));
#endif

        QVERIFY(seed.be->setTorrentI2pMode(id, mx::I2pMode::Only));
        QCOMPARE(seed.be->torrentI2pMode(id), mx::I2pMode::Only);
        QCOMPARE(seed.snap(id).i2pMode, 2);
        // it left without a word: no "stopped" (what the moment it left would tell). Then what was under way is over
        QTest::qWait(1500);
        QVERIFY2(tracker.asked.filter(QStringLiteral("event=stopped")).isEmpty(), qPrintable(tracker.asked.join(QLatin1Char(' '))));
        netrecord::clear();
        tracker.hits = peer.hits = 0;
        get.up({sam.tracker()});
        QCOMPARE(get.be->addTorrentI2p(QStringLiteral("magnet:?xt=urn:btih:") + id, QByteArray(), dir + QStringLiteral("/got"), false, {},
                                       mx::I2pMode::Only, &err),
                 id);
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 90000);
        QCOMPARE(sha1File(dir + QStringLiteral("/got/Sample Show - Episode 7.bin")), sha1File(file));
        QVERIFY(seed.snap(id).finished);   // its data as it was: seeded from the first moment
        QTest::qWait(3000);
        qInfo("after the change: tracker %d, peer %d; addresses: %s", tracker.hits, peer.hits, qPrintable(netrecord::all().join(QLatin1Char(' '))));
        QCOMPARE(tracker.hits + peer.hits, 0);
#ifdef MX_NET_RECORD
        const QStringList away = netrecord::except({sam.port()});
        QVERIFY2(away.isEmpty(), qPrintable(away.join(QLatin1Char(' '))));
#endif
    }

    // [rev-i2pmode-616] review 1 (a, c, e, h): a torrent that downloads on the normal network, with a web seed, a peer, a
    // tracker and a DHT node of the normal network (all on this computer), becomes "only over I2P". Its connections to the
    // web seed and the peer are closed at once, nothing of the normal network hears of it again (no web seed request, no
    // DHT datagram naming it, no tracker request), and the hidden session announces with another peer id and key
    void revOnlyCutsWebSeedPeerAndDht()
    {
        FakeSam sam;
        HoldServer seedServer, peer;
        ClearTracker tracker;
        DhtCanary dht;
        const QString dir = freshDir(QStringLiteral("i2p-rev616-cut"));
        const QString file = dir + QStringLiteral("/src/Sample Show - Episode 9.bin");
        makeFile(file, 600000, 19);
        lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(file).toStdString()), 32768, lt::create_torrent::v1_only);
        ct.add_tracker(tracker.url(QStringLiteral("announce")).toStdString());
        ct.add_url_seed(QStringLiteral("http://127.0.0.1:%1/files/").arg(seedServer.port()).toStdString());
        lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(file).absolutePath()).toStdString());
        std::vector<char> buf;
        lt::bencode(std::back_inserter(buf), ct.generate());
        const QByteArray torrent(buf.data(), int(buf.size()));
        const QString id = infoHashOf(torrent);
        const QByteArray raw = QByteArray::fromHex(id.toLatin1());
        QString err;
        I2pNode n(dir + QStringLiteral("/a"), sam.address());
        n.up({sam.tracker()});
        n.settings.setValue(QString(mx::keys::bt::DhtBootstrapNodes), QStringList{QStringLiteral("127.0.0.1:%1").arg(dht.port())});
        n.settings.setValue(QString(mx::keys::bt::Dht), true);
        QTest::qWait(1500);
        QCOMPARE(n.be->addTorrent(QString(), torrent, dir + QStringLiteral("/dl"), false, {}, &err), id);
        n.ctl->addPeer(id, QStringLiteral("127.0.0.1:%1").arg(peer.port()));
        // the control: the normal network hears of it
        QTRY_VERIFY_WITH_TIMEOUT(seedServer.hits > 0 && peer.hits > 0 && tracker.hits > 0, 60000);
        QTest::qWait(3000);
        const int dhtBefore = dht.naming(raw);
        qInfo("before: web seed %d (%s), peer %d, tracker %d, DHT datagrams naming it %d (of %d)", seedServer.hits,
              qPrintable(seedServer.firstLines.value(0)), peer.hits, tracker.hits, dhtBefore, int(dht.got.size()));
        const QString openAsk = tracker.asked.value(0);
        QVERIFY(n.snap(id).ranOpenly);

        QVERIFY(n.be->setTorrentI2pMode(id, mx::I2pMode::Only));
        const int seedHits = seedServer.hits, peerHits = peer.hits, trackerHits = tracker.hits;
        QTRY_VERIFY_WITH_TIMEOUT(seedServer.open() == 0 && peer.open() == 0, 5000);   // closed by us, at once
        QTest::qWait(3000);
        const int dhtAt = dht.naming(raw);
        QTest::qWait(20000);
        qInfo("after: web seed %d, peer %d, tracker %d, DHT naming it %d then %d", seedServer.hits - seedHits, peer.hits - peerHits,
              tracker.hits - trackerHits, dhtAt - dhtBefore, dht.naming(raw) - dhtAt);
        QCOMPARE(seedServer.hits, seedHits);
        QCOMPARE(peer.hits, peerHits);
        QCOMPARE(tracker.hits, trackerHits);
        QCOMPARE(dht.naming(raw), dhtAt);
        // (h) the hidden session announces with a peer id and key of its own
        QTRY_VERIFY_WITH_TIMEOUT(!sam.announces().isEmpty(), 30000);
        const QUrlQuery hidden(sam.announces().last());
        const QUrlQuery open(QUrl(QStringLiteral("http://x") + openAsk));
        qInfo("peer id: open %s, hidden %s; key: open %s, hidden %s", qPrintable(open.queryItemValue(QStringLiteral("peer_id"))),
              qPrintable(hidden.queryItemValue(QStringLiteral("peer_id"))), qPrintable(open.queryItemValue(QStringLiteral("key"))),
              qPrintable(hidden.queryItemValue(QStringLiteral("key"))));
        QVERIFY(!open.queryItemValue(QStringLiteral("peer_id")).isEmpty());
        QVERIFY(open.queryItemValue(QStringLiteral("peer_id"), QUrl::FullyEncoded) != hidden.queryItemValue(QStringLiteral("peer_id"), QUrl::FullyEncoded));
        QVERIFY(open.queryItemValue(QStringLiteral("key")).isEmpty() || open.queryItemValue(QStringLiteral("key")) != hidden.queryItemValue(QStringLiteral("key")));
    }

    // [rev-i2pmode-616] review 1 (i, j): a seed that ran openly (a tracker and a peer of the normal network know it, its
    // resume data has that peer) becomes "only" with the delay of 10 to 30 minutes (here 60 s), and the program is
    // started again within the delay. It must not come back to the open session, the open tracker and peer must not hear
    // of it, and the hidden session must not dial the peer it knew openly; it waits for the rest of its delay
    void revOnlyDelayAcrossRestart()
    {
        FakeSam sam;
        ClearTracker tracker;
        Canary peer;
        const QString dir = freshDir(QStringLiteral("i2p-rev616-delay"));
        const QString file = dir + QStringLiteral("/seed/Sample Show - Episode 10.bin");
        makeFile(file, 300000, 20);
        lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(file).toStdString()), 32768, lt::create_torrent::v1_only);
        ct.add_tracker(tracker.url(QStringLiteral("announce")).toStdString());
        lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(file).absolutePath()).toStdString());
        std::vector<char> buf;
        lt::bencode(std::back_inserter(buf), ct.generate());
        const QByteArray torrent(buf.data(), int(buf.size()));
        const QString id = infoHashOf(torrent);
        QString err;
        auto n = std::make_unique<I2pNode>(dir + QStringLiteral("/a"), sam.address());
        n->up({sam.tracker()});
        QCOMPARE(n->be->addTorrent(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, &err), id);
        QTRY_VERIFY_WITH_TIMEOUT(n->snap(id).finished, 20000);
        n->ctl->addPeer(id, QStringLiteral("127.0.0.1:%1").arg(peer.port()));
        QTRY_VERIFY_WITH_TIMEOUT(tracker.hits > 0 && peer.hits > 0, 60000);
        QTest::qWait(2000);   // the peer goes into its resume data
        static_cast<mx::bt::BtPlugin *>(n->plugin.get())->setI2pSwitchDelay(60000, 60001);
        QVERIFY(n->be->setTorrentI2pMode(id, mx::I2pMode::Only));
        QTest::qWait(2000);
        const int trackerHits = tracker.hits, peerHits = peer.hits;
        qInfo("during the delay: %s", qPrintable(n->snap(id).statusText));
        n.reset();   // the program ends within the delay
        QTest::qWait(1000);
        n = std::make_unique<I2pNode>(dir + QStringLiteral("/a"), sam.address());
        n->up({sam.tracker()});
        QTRY_VERIFY_WITH_TIMEOUT(n->be->torrents().contains(id), 20000);
        QCOMPARE(n->be->torrentI2pMode(id), mx::I2pMode::Only);
        QTest::qWait(10000);
        qInfo("after the restart: %s; open tracker %d, open peer %d, I2P announces %d", qPrintable(n->snap(id).statusText),
              tracker.hits - trackerHits, peer.hits - peerHits, int(sam.announces().size()));
        QCOMPARE(tracker.hits, trackerHits);
        QCOMPARE(peer.hits, peerHits);
        QCOMPARE(int(sam.announces().size()), 0);   // still within its delay
        // after the delay it runs over I2P, and still never dials the peer it knew openly
        QTRY_VERIFY_WITH_TIMEOUT(!sam.announces().isEmpty(), 90000);
        QTest::qWait(5000);
        QCOMPARE(peer.hits, peerHits);
        QCOMPARE(tracker.hits, trackerHits);
    }

    // [iss-4] bt/autoTrackers: never for a torrent only over I2P (they would be asked over I2P, and must never be asked
    // directly), also not when the list changes; a torrent also over I2P gets them and asks them directly
    void autoTrackersNeverOnlyOverI2p()
    {
        FakeSam sam;
        Canary tracker;
        const QString dir = freshDir(QStringLiteral("i2p-auto"));
        makeFile(dir + QStringLiteral("/seed/big_buck_bunny.bin"), 300000, 21);
        makeFile(dir + QStringLiteral("/seed/debian.iso"), 300000, 22);
        const QByteArray only = makeTorrent(dir + QStringLiteral("/seed/big_buck_bunny.bin"), 32768),
                         also = makeTorrent(dir + QStringLiteral("/seed/debian.iso"), 32768);
        const QString onlyId = infoHashOf(only), alsoId = infoHashOf(also);
        // (libtorrent asks a tracker on 127.0.0.1 only at /announce: SSRF mitigation)
        const QString every = tracker.url(QStringLiteral("announce?k=every")), more = tracker.url(QStringLiteral("announce?k=more"));
        I2pNode n(dir + QStringLiteral("/a"), sam.address());
        n.settings.setValue(QString(mx::keys::bt::AutoTrackers), true);
        n.settings.setValue(QString(mx::keys::bt::AutoTrackerList), every);
        n.up({sam.tracker()});
        QTRY_VERIFY(n.i2p->ready());
        const auto has = [&n](const QString &id, const QString &url) {
            QSignalSpy spy(n.ev, &mx::TorrentEvents::torrentTrackers);
            if (!n.be->requestTrackers(id) || !QTest::qWaitFor([&] { return !spy.isEmpty(); }, 10000)) return -1;
            int c = 0;
            for (const mx::Tracker &t : spy.last().at(1).value<mx::TorrentTrackers>().list) c += mx::trackerKey(t.url) == mx::trackerKey(url);
            return c;
        };
        QString err;
        QCOMPARE(n.be->addTorrentI2p(QString(), only, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err), onlyId);
        QCOMPARE(n.be->addTorrentI2p(QString(), also, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Also, &err), alsoId);
        QCOMPARE(n.be->torrentI2pMode(onlyId), mx::I2pMode::Only);
        QTRY_COMPARE_WITH_TIMEOUT(has(alsoId, every), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(tracker.hits > 0, 15000);   // asked directly, as its other trackers
        QTRY_VERIFY_WITH_TIMEOUT(n.snap(onlyId).hasMetadata, 10000);
        QTest::qWait(1000);
        QCOMPARE(has(onlyId, every), 0);
        n.settings.setValue(QString(mx::keys::bt::AutoTrackerList), every + QStringLiteral("\n") + more);
        QTRY_COMPARE_WITH_TIMEOUT(has(alsoId, more), 1, 10000);
        QTest::qWait(500);
        QCOMPARE(has(onlyId, every), 0);
        QCOMPARE(has(onlyId, more), 0);
    }

    // [iss-1] issue 26: the default trackers inside I2P are HTTP trackers named by their b32 address (a new router
    // has no address book for minutes, libtorrent cannot announce to udp:// over I2P); a name of the router's
    // address book works too: libtorrent asks the bridge for it (NAMING LOOKUP) and announces there
    void namedTrackersAndTheDefaults()
    {
        const QStringList defaults = mx::findSetting(QString(mx::keys::i2p::Trackers))->defaultValue.toStringList();
        QCOMPARE(defaults.size(), 7);   // 5.12 had two; the seven that answered and counted us (2026-12-09)
        for (const QString &u : defaults) {
            const QUrl url(u);
            QCOMPARE(url.scheme(), QStringLiteral("http"));
            QVERIFY2(url.host().endsWith(QLatin1String(".b32.i2p")) && url.host().size() == 52 + 8, qPrintable(u));
        }
        QCOMPARE(QSet<QString>(defaults.cbegin(), defaults.cend()).size(), defaults.size());

        FakeSam sam;
        const QString named = sam.namedTracker(QStringLiteral("opentracker.test.i2p"));
        const QString dir = freshDir(QStringLiteral("i2p-named"));
        makeFile(dir + QStringLiteral("/seed/big_buck_bunny.bin"), 600000, 5);
        const QByteArray torrent = makeTorrent(dir + QStringLiteral("/seed/big_buck_bunny.bin"), 32768);
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address()), get(dir + QStringLiteral("/b"), sam.address());
        seed.up({named});
        QVERIFY(!seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!sam.announces().isEmpty(), 30000);
        QVERIFY(sam.lookups().contains(QStringLiteral("opentracker.test.i2p")));
        get.up({named});
        QCOMPARE(get.be->addTorrentI2p(QStringLiteral("magnet:?xt=urn:btih:") + id, QByteArray(), dir + QStringLiteral("/got"), false, {},
                                       mx::I2pMode::Only, &err),
                 id);
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 60000);
        QCOMPARE(sha1File(dir + QStringLiteral("/got/big_buck_bunny.bin")), sha1File(dir + QStringLiteral("/seed/big_buck_bunny.bin")));
    }

    // [iss-1] issue 23: libtorrent's I2P peer exchange runs in the hidden session: three users of a torrent only over
    // I2P offer i2p_pex in their extension handshakes and send each other the peers they are connected to
    // [net-611] the torrents "only over I2P" follow the shared list and the folders switched off, as the open ones:
    // without its row it stays while its file is shared (the session gets the list when it is made, too); unshared,
    // its torrent stops (the tracker inside I2P hears "stopped"), shared again it seeds; the folder switched off for
    // BitTorrent holds it with the words that name it.
    // Nothing of it reaches anything but the router, and the library is not seeded there (6.10 gave that session no
    // list at all: unsharing did not stop its torrents)
    void onlyFollowsTheSharedList()
    {
        FakeSam sam;
        const QString dir = freshDir(QStringLiteral("i2p-shared"));
        const QString file = dir + QStringLiteral("/seed/only-shared.bin");
        makeFile(file, 300000, 31);
        const QString other = dir + QStringLiteral("/seed/library-only.bin");   // shared, from no torrent
        makeFile(other, 70000, 32);
        const QByteArray torrent = makeTorrent(file, 32768);
        const QString id = infoHashOf(torrent);
        FakeLibrary lib;
        I2pNode a(dir + QStringLiteral("/a"), sam.address());
        a.library = &lib;
        a.up({sam.tracker()});
        QTRY_VERIFY(a.i2p->ready());
        const QList<mx::SharedFile> list = sharedList({file, other});
        a.plugin->setSharedFiles(list);   // before the I2P session is there: it gets the list when it is made
        QString err;
        QCOMPARE(a.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err), id);
        QTRY_VERIFY_WITH_TIMEOUT(a.snap(id).finished && a.snap(id).hasMetadata, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!sam.announces().isEmpty(), 20000);
        QTest::qWait(1500);
        QVERIFY(!a.snap(id).paused);
        // without its row: kept while its file is shared (the I2P session has the list it was made with)
        QVERIFY(a.be->keepWithoutRow(id));
        QTRY_VERIFY_WITH_TIMEOUT(a.snap(id).noRow, 10000);
        // the open session seeds the library: the other file, in the open session only; none for the torrent's file
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        QTRY_VERIFY_WITH_TIMEOUT(a.seeded.contains(QFileInfo(other).canonicalFilePath()) || a.seeded.contains(QFileInfo(other).absoluteFilePath()), 30000);
        QTest::qWait(1500);
        QCOMPARE(a.be->torrents().size(), 2);
        for (const QString &t : a.be->torrents())
            QCOMPARE(a.snap(t).i2pMode, t == id ? 2 : 0);
        netrecord::clear();

        // unshared: it stops, the tracker inside I2P hears it
        a.plugin->setSharedFiles(sharedList({other}));
        QTRY_VERIFY_WITH_TIMEOUT(a.snap(id).paused, 15000);
        QVERIFY2(a.snap(id).notSeeding.contains(QStringLiteral("no longer shared")), qPrintable(a.snap(id).notSeeding));
        QTRY_VERIFY_WITH_TIMEOUT(announcedStopped(sam), 20000);
        a.plugin->setSharedFiles(list);
        QTRY_VERIFY_WITH_TIMEOUT(!a.snap(id).paused, 15000);

        // its folder switched off for BitTorrent
        QVERIFY(lib.nets.set(QFileInfo(dir + QStringLiteral("/seed")).absoluteFilePath(), mx::Net::BitTorrent, false));
        a.plugin->setSharedFiles(list);   // (the core would leave it out of the list too)
        QTRY_VERIFY_WITH_TIMEOUT(a.snap(id).paused, 15000);
        QVERIFY2(a.snap(id).notSeeding.contains(QStringLiteral("switched off for BitTorrent")), qPrintable(a.snap(id).notSeeding));
        QVERIFY(lib.nets.set(QFileInfo(dir + QStringLiteral("/seed")).absoluteFilePath(), mx::Net::BitTorrent, true));
        a.plugin->setSharedFiles(list);
        QTRY_VERIFY_WITH_TIMEOUT(!a.snap(id).paused, 15000);
        QVERIFY(a.snap(id).noRow);
#ifdef MX_NET_RECORD
        const QStringList talked = netrecord::except({sam.port()});
        QVERIFY2(talked.isEmpty(), qPrintable(QStringLiteral("also talked to: ") + talked.join(QStringLiteral(", "))));
#endif
    }

    // [net-611] a private torrent only over I2P whose row is removed with its files kept: its file is never offered with
    // a torrent of OctoMX in the open session (seed-611's rule for private torrents, across the two sessions)
    void privateOnlyFileNeverSeededOpenly()
    {
        FakeSam sam;
        const QString dir = freshDir(QStringLiteral("i2p-private"));
        const QString file = dir + QStringLiteral("/seed/only-private.bin");
        makeFile(file, 200000, 41);
        const QByteArray torrent = privateTorrent(file, 32768);
        const QString id = infoHashOf(torrent);
        I2pNode a(dir + QStringLiteral("/a"), sam.address());
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        a.up({sam.tracker()});
        QTRY_VERIFY(a.i2p->ready());
        QString err;
        QCOMPARE(a.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err), id);
        QTRY_VERIFY_WITH_TIMEOUT(a.snap(id).finished && a.snap(id).hasMetadata, 30000);
        a.be->removeTorrent(id, false);   // the row goes, its file stays
        QTRY_VERIFY_WITH_TIMEOUT(!a.be->torrents().contains(id), 15000);
        a.plugin->setSharedFiles(sharedList({file}));
        QTest::qWait(4000);
        QVERIFY2(a.seeded.isEmpty() && a.be->torrents().isEmpty(), qPrintable(a.be->torrents().join(QLatin1Char(','))));
    }

    // [i2p-616] two peers that dial each other at the same moment (the bridge pairs both connections at once): one of
    // the two connections stays. libtorrent 2.1.3 kept the newer one on each end, so each end dropped the one the other
    // kept, and the two had none for about a minute (libtorrent patch -i2p-duplicates, level 2)
    void dialledAtOnceKeepsOne()
    {
        FakeSam sam;
        sam.setInterval(3600);
        const QString dir = freshDir(QStringLiteral("i2p-at-once"));
        const QString file = dir + QStringLiteral("/seed/Sample Show - Episode 9.bin");
        makeFile(file, 400000, 19);
        const QByteArray torrent = makeTorrent(file, 32768);
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address()), get(dir + QStringLiteral("/b"), sam.address());
        seed.up({sam.tracker()});
        QVERIFY(!seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(seed.snap(id).finished && !sam.announces().isEmpty(), 30000);
        sam.holdConnects();
        get.up({sam.tracker()});
        QCOMPARE(get.be->addTorrentI2p(QStringLiteral("magnet:?xt=urn:btih:") + id, QByteArray(), dir + QStringLiteral("/got"), false, {},
                                       mx::I2pMode::Only, &err),
                 id);
        QTRY_VERIFY_WITH_TIMEOUT(sam.heldConnects() >= 1, 30000);   // the downloader dials the seed
        seed.be->reannounce(id);                                     // the seed learns of it and dials it too
        QTRY_VERIFY_WITH_TIMEOUT(sam.heldConnects() >= 2, 30000);
        QElapsedTimer t;
        t.start();
        sam.releaseConnects();
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 20000);
        qInfo("the whole file %lld ms after both connections were made", qint64(t.elapsed()));
        QCOMPARE(sha1File(dir + QStringLiteral("/got/Sample Show - Episode 9.bin")), sha1File(file));
    }

    // [i2p-616] round 2: a connection to ourselves (the tracker names us too) is dropped, both of its ends. The libtorrent
    // patch -i2p-duplicates takes our own destination from the outgoing one of the two connections (libtorrent's PR 9376)
    void connectionToItselfIsDropped()
    {
        FakeSam sam;
        sam.setInterval(3600);
        sam.setListSelf(true);
        const QString dir = freshDir(QStringLiteral("i2p-itself"));
        const QString file = dir + QStringLiteral("/seed/Sample Show - Episode 12.bin");
        makeFile(file, 200000, 29);
        const QByteArray torrent = makeTorrent(file, 32768);
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address());
        seed.up({sam.tracker()});
        QVERIFY(!seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(seed.snap(id).finished && !sam.announces().isEmpty(), 30000);   // the answer names it
        const QString own = QString::fromLatin1(i2ptest::b32Of(sam.destinationOf(sam.sessions().first())));
        QTRY_VERIFY_WITH_TIMEOUT(sam.connects().contains(own), 30000);   // it dialled itself
        int most = 0;
        for (int i = 0; i < 40; ++i) {   // 8 s: no connection stays
            QTest::qWait(200);
            most = qMax(most, seed.snap(id).peers + seed.snap(id).seeds);
        }
        qInfo("dialled itself %lld times, connected peers at most %d", qint64(sam.connects().count(own)), most);
        QCOMPARE(seed.snap(id).peers + seed.snap(id).seeds, 0);
    }

    // [i2p-616] a session that has peers of the normal network too ("Also Over I2P") and a chosen network adapter
    // (outgoing_interfaces): an I2P peer that connects to it is taken. libtorrent 2.1.3 checked its connection to the
    // bridge (127.0.0.1) against the listen sockets and the adapter, and refused every one (libtorrent patch
    // -i2p-interfaces, level 2)
    void alsoTakesI2pPeersWithAnAdapter()
    {
        namespace np = mx::netpolicy;
        np::setAdapterResolver([](const QString &wanted) {
            np::Adapter a;
            a.name = wanted;
            a.addresses << QHostAddress(wanted == QLatin1String("test-adapter") ? QStringLiteral("127.0.0.2") : wanted);
            return a;
        });
        FakeSam sam;
        sam.setInterval(3600);   // the seed never learns of the other: only the other connects
        const QString dir = freshDir(QStringLiteral("i2p-also-adapter"));
        const QString file = dir + QStringLiteral("/seed/Sample Show - Episode 11.bin");
        makeFile(file, 300000, 23);
        const QByteArray torrent = makeTorrent(file, 32768);
        const QString id = infoHashOf(torrent);
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address()), get(dir + QStringLiteral("/b"), sam.address());
        seed.up({sam.tracker()});
        seed.settings.setValue(QString(mx::keys::connection::BindInterface), QStringLiteral("test-adapter"));
        const auto bound = [&seed] {   // the session listens on the adapter's address (and not on 127.0.0.1)
            QTcpSocket t;
            t.connectToHost(QHostAddress(QStringLiteral("127.0.0.2")), quint16(seed.plugin->status().listenPort));
            return t.waitForConnected(500);
        };
        QTRY_VERIFY_WITH_TIMEOUT(bound(), 20000);
        QCOMPARE(seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Also, &err), id);
        QTRY_VERIFY_WITH_TIMEOUT(seed.snap(id).finished && !sam.announces().isEmpty(), 30000);
        get.up({sam.tracker()});
        QCOMPARE(get.be->addTorrentI2p(QStringLiteral("magnet:?xt=urn:btih:") + id, QByteArray(), dir + QStringLiteral("/got"), false, {},
                                       mx::I2pMode::Only, &err),
                 id);
        const bool done = QTest::qWaitFor([&] { return get.snap(id).finished; }, 60000);
        np::setAdapterResolver({});
        QVERIFY2(done, qPrintable(QStringLiteral("connections to the seed: %1").arg(sam.connects().size())));
        QCOMPARE(sha1File(dir + QStringLiteral("/got/Sample Show - Episode 11.bin")), sha1File(file));
    }

    // [i2p-616] one i2p_pex message that names 200 peers: at most 50 are taken (each one would be a name lookup on the
    // bridge, one at a time). The test is the peer that sends it, through the fake bridge (libtorrent patch -i2p-pex)
    void pexTakesAtMostFifty()
    {
        FakeSam sam;
        sam.setInterval(3600);
        RevSeed s(sam, freshDir(QStringLiteral("i2p-pex-cap")), 87);
        QTRY_VERIFY_WITH_TIMEOUT(sam.sessions().size() == 1 && sam.accepting(sam.sessions().first()) == 1, 30000);
        const QByteArray seedDest = sam.destinationOf(sam.sessions().first());
        const auto line = [](QTcpSocket &t) {
            while (!t.canReadLine())
                if (!t.waitForReadyRead(10000)) return QByteArray();
            return t.readLine().trimmed();
        };
        QTcpSocket control, stream;
        control.connectToHost(QHostAddress::LocalHost, sam.port());
        QVERIFY(control.waitForConnected(5000));
        control.write("HELLO VERSION MIN=3.1 MAX=3.1\n");
        QVERIFY(line(control).contains("RESULT=OK"));
        control.write("SESSION CREATE STYLE=STREAM ID=pexcap DESTINATION=TRANSIENT\n");
        QVERIFY(line(control).contains("RESULT=OK"));
        stream.connectToHost(QHostAddress::LocalHost, sam.port());
        QVERIFY(stream.waitForConnected(5000));
        stream.write("HELLO VERSION MIN=3.1 MAX=3.1\n");
        QVERIFY(line(stream).contains("RESULT=OK"));
        stream.write("STREAM CONNECT ID=pexcap DESTINATION=" + seedDest + "\n");
        QVERIFY(line(stream).contains("RESULT=OK"));
        // the BitTorrent handshake (with the extension bit), then the extension handshake that names i2p_pex
        QByteArray hs("\x13" "BitTorrent protocol", 20);
        QByteArray reserved(8, '\0');
        reserved[5] = 0x10;
        stream.write(hs + reserved + QByteArray::fromHex(s.id.toLatin1()) + QByteArray("-XX0000-pexcaptest00", 20));
        const auto message = [&stream](const QByteArray &body) {
            QByteArray len(4, '\0');
            qToBigEndian<quint32>(quint32(body.size()), len.data());
            stream.write(len + body);
        };
        message(QByteArray("\x14\x00", 2) + "d1:md7:i2p_pexi9eee");
        QVERIFY(stream.waitForBytesWritten(5000));
        QTRY_VERIFY_WITH_TIMEOUT(stream.bytesAvailable() >= 68, 20000);   // the seed's handshake: it took the connection
        QTest::qWait(500);
        QByteArray added;
        QStringList names;
        static const char abc[] = "abcdefghijklmnopqrstuvwxyz234567";
        for (int i = 0; i < 200; ++i) {
            QByteArray h(32, '\0');
            for (char &c : h) c = char(QRandomGenerator::global()->generate());
            added += h;
            QByteArray b32;
            quint32 acc = 0;
            int bits = 0;
            for (const char c : h) {
                acc = (acc << 8) | quint8(c);
                for (bits += 8; bits >= 5; bits -= 5) b32 += abc[(acc >> (bits - 5)) & 31];
            }
            if (bits) b32 += abc[(acc << (5 - bits)) & 31];
            names << QString::fromLatin1(b32);
        }
        message(QByteArray("\x14\x09", 2) + "d5:added" + QByteArray::number(added.size()) + ':' + added + 'e');
        QVERIFY(stream.waitForBytesWritten(5000));
        // the seed looks them up as it tries them: wait until it stops
        int looked = -1;
        for (int quiet = 0; quiet < 10;) {
            QTest::qWait(1000);
            int n = 0;
            for (const QString &l : sam.lookups())
                for (const QString &name : std::as_const(names)) n += l.startsWith(name);
            quiet = n == looked ? quiet + 1 : 0;
            looked = n;
        }
        qInfo("of 200 peers named in one i2p_pex message, %d looked up", looked);
        QVERIFY2(looked > 0, "none looked up: the test does not see what it measures");
        QVERIFY2(looked <= 50, qPrintable(QString::number(looked)));
    }

    void i2pPexRuns()
    {
        FakeSam sam;
        const QString dir = freshDir(QStringLiteral("i2p-pex"));
        makeFile(dir + QStringLiteral("/seed/big_buck_bunny.bin"), 900000, 6);
        const QByteArray torrent = makeTorrent(dir + QStringLiteral("/seed/big_buck_bunny.bin"), 32768);
        const QString id = infoHashOf(torrent);
        {   // nobody gets the whole file, so nobody becomes a seed: two seeds part, then there is nobody left to name
            QFile f(dir + QStringLiteral("/seed/big_buck_bunny.bin"));
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.seek(600000));
            f.write(QByteArray(300000, '\0'));
        }
        QString err;
        I2pNode seed(dir + QStringLiteral("/a"), sam.address()), b(dir + QStringLiteral("/b"), sam.address()),
            c(dir + QStringLiteral("/c"), sam.address());
        seed.up({sam.tracker()});
        QVERIFY(!seed.be->addTorrentI2p(QString(), torrent, dir + QStringLiteral("/seed"), false, {}, mx::I2pMode::Only, &err).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(seed.snap(id).totalDone >= 32768 * 18, 20000);
        for (I2pNode *n : {&b, &c}) {
            n->up({sam.tracker()});
            QCOMPARE(n->be->addTorrentI2p(QStringLiteral("magnet:?xt=urn:btih:") + id, QByteArray(), dir + QStringLiteral("/got-")
                                          + QFileInfo(n->profile).fileName(), false, {}, mx::I2pMode::Only, &err),
                     id);
        }
        const auto counts = [&] {
            return QStringLiteral("extension handshakes %1, offering i2p_pex %2, i2p_pex messages %3, with peers %4, sessions %5")
                .arg(sam.extHandshakes()).arg(sam.pexOffers()).arg(sam.pexMessages()).arg(sam.pexAdded()).arg(sam.sessionCount());
        };
        // [i2p-616] the two that download dial each other at once after the forced announce. libtorrent 2.1.3 dropped both
        // connections then (dialledAtOnceKeepsOne): each had one peer only, its lists named nobody, and the next try came
        // a minute later (on Linux; on the arm64 macOS runner the two dialled at once again, 170 s with no list that named
        // anyone). Since the libtorrent patch -i2p-duplicates one connection stays and this takes seconds.
        // the first full list goes out at the first tick with two peers, often while the links are still in their
        // handshakes (then it names nobody); the lists after it every 60 s. A list names only peers this user
        // connected to (over I2P nobody sends a listen port), so each one tells of those it dialled.
        QElapsedTimer waited;
        waited.start();
        while (!(sam.pexOffers() >= 4 && sam.pexAdded() >= 1) && waited.elapsed() < 170000) {
            QTest::qWait(1000);
            if (qEnvironmentVariableIsSet("MX_SAM_LOG") && waited.elapsed() % 10000 < 1000)
                for (I2pNode *n : {&seed, &b, &c}) {
                    const mx::TorrentSnapshot t = n->snap(id);
                    qInfo("%s: %d seeds, %d peers, done %lld, %s", qPrintable(QFileInfo(n->profile).fileName()), t.seeds, t.peers,
                          t.totalDone, qPrintable(counts()));
                }
        }
        QVERIFY2(sam.pexOffers() >= 4 && sam.pexAdded() >= 1, qPrintable(counts()));
        qInfo("%s", qPrintable(counts()));
        const qint64 has = seed.snap(id).totalDone;   // and the two get what there is
        QTRY_VERIFY_WITH_TIMEOUT(b.snap(id).totalDone == has && c.snap(id).totalDone == has, 60000);
    }
};

QTEST_GUILESS_MAIN(TstI2pBt)
#include "tst_i2p_bt.moc"

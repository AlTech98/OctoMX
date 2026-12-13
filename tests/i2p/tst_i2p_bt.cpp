// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] BitTorrent over I2P: a fake SAM bridge with a tracker inside, and a record of every address
// the process connects or sends to.
#include "bt_test_util.h"
#include "fake_sam.h"
#include "net_record.h"

#include "bt_plugin_impl.h"
#include "mx/i2p.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QUrlQuery>
#include <QtTest/QSignalSpy>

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

        // it ran openly: it does not become "only" (that is for torrents that never ran openly, tst_i2p_privacy)
        QVERIFY(!get.be->setTorrentI2pMode(id, mx::I2pMode::Only));
        QCOMPARE(get.be->torrentI2pMode(id), mx::I2pMode::Also);
        QCOMPARE(get.removed.count(id), 0);
        QVERIFY(get.be->setTorrentI2pMode(id, mx::I2pMode::Off));
        QTRY_VERIFY_WITH_TIMEOUT(get.snap(id).finished, 20000);
        QCOMPARE(get.be->torrentI2pMode(id), mx::I2pMode::Off);
        QCOMPARE(get.be->torrents().count(id), 1);
        QVERIFY(QFileInfo::exists(dir + QStringLiteral("/got/g.bin")));
        get.be->removeTorrent(id, false);
        QTRY_COMPARE(get.removed.count(id), 1);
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

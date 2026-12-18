// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-5] issues #31 and #29 with the REAL BitTorrent plugin (libtorrent), offline on 127.0.0.1:
//  - #31 Pause / Resume of a finished torrent that seeds: a leecher gets data from the engine's finished
//    torrent; Pause: it gets no more, the tracker hears "stopped", the upload rows end; Resume: data
//    again; paused survives a restart of the engine and the plugin; the seed limit stops are told apart.
//    An unfinished torrent is paused and resumed the same way (the menu offered only that before).
//  - #29 Verify File of finished torrents: after a restart, several at once, while BitTorrent checks
//    the files by itself, and a torrent that left the BitTorrent session.
#include <QtCore/QDirIterator>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QTest>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/torrent_info.hpp>

#include "../bt/fresh_report.h"   // [flaky-1]
#include "../bt/sync_waits.h"     // [flaky-1]
#include "bt_node.h"
#include "engine_env.h"

using namespace mx;
using namespace mx::etest;

namespace {

// answers every announce with no peers; notes "<port> <event>" of each (event "" = a regular announce)
class TestTracker : public QTcpServer {
public:
    QStringList heard;
    TestTracker()
    {
        listen(QHostAddress::LocalHost);
        connect(this, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *s = nextPendingConnection();
            connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            connect(s, &QTcpSocket::readyRead, this, [this, s] {
                // [flaky-1] a request can come in more than one piece: one announce is one request, heard once
                const QByteArray q = s->property("q").toByteArray() + s->readAll();
                s->setProperty("q", q);
                if (!q.contains("\r\n\r\n") || s->property("answered").toBool()) return;
                s->setProperty("answered", true);
                const QString line = QString::fromLatin1(q).section(QLatin1Char('\n'), 0, 0);
                auto arg = [&line](const char *k) {
                    return line.section(QStringLiteral("%1=").arg(QLatin1String(k)), 1).section(QLatin1Char('&'), 0, 0).section(QLatin1Char(' '), 0, 0);
                };
                heard << arg("port") + QLatin1Char(' ') + arg("event");
                const QByteArray body = "d8:intervali1800e5:peers0:e";
                s->write("HTTP/1.0 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                s->disconnectFromHost();
            });
        });
    }
    QString url() const { return QStringLiteral("http://127.0.0.1:%1/announce").arg(serverPort()); }
    int count(int port, const QString &event) const { return int(heard.count(QStringLiteral("%1 %2").arg(port).arg(event))); }
};

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(data);
}

QByteArray makeTorrent(const QString &file, const QString &tracker)
{
    lt::create_torrent ct(lt::list_files(QDir::toNativeSeparators(file).toStdString()), 16384, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(file).absolutePath()).toStdString());
    if (!tracker.isEmpty()) ct.add_tracker(tracker.toStdString(), 0);
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    return QByteArray(out.data(), int(out.size()));
}

QString idOf(const QByteArray &torrent)
{
    lt::error_code ec;
    const lt::add_torrent_params atp = lt::load_torrent_buffer(lt::span<char const>(torrent.constData(), torrent.size()), ec, lt::load_torrent_limits{});
    return ec || !atp.ti ? QString() : QString::fromLatin1(QByteArray(atp.ti->info_hashes().v1.data(), 20).toHex());
}

// a swarm of one seed (node A) for `n` files; the .torrent files lie in <root>/torrents
struct Swarm {
    QStringList ids, torrentFiles, names;
    QList<QByteArray> data;
};

Swarm makeSwarm(Env &env, BtNode &a, int n, qint64 size, const QString &tracker)
{
    Swarm s;
    for (int i = 0; i < n; ++i) {
        const QString name = QStringLiteral("Big Buck Bunny part %1.mkv").arg(i + 1);
        const QByteArray d = randomBytes(size + 1000 * i, 500 + i);
        const QString file = env.root + QStringLiteral("/seed/") + name;
        writeFile(file, d);
        const QByteArray t = makeTorrent(file, tracker);
        const QString tf = env.root + QStringLiteral("/torrents/") + name + QStringLiteral(".torrent");
        writeFile(tf, t);
        QString err;
        const QString id = a.be->addTorrent(QString(), t, env.root + QStringLiteral("/seed"), false, {}, &err);
        if (id != idOf(t)) qWarning("seed node: %s", qPrintable(err));
        s.ids << id;
        s.torrentFiles << tf;
        s.names << name;
        s.data << d;
    }
    for (const QString &id : std::as_const(s.ids))
        if (!QTest::qWaitFor([&] { return a.be->snapshot(id).finished; }, 60000)) qWarning("the seed did not check %s", qPrintable(id));
    return s;
}

// downloads every torrent of the swarm into the engine (node B); the ids of the downloads
QStringList downloadAll(Env &env, BtNode &a, BtNode &b, const Swarm &s)
{
    QStringList out;
    for (const QString &tf : s.torrentFiles) {
        DownloadRequest r;
        r.uri = tf;
        out << env.engine->download(r);
    }
    for (int i = 0; i < out.size(); ++i) {
        (void)QTest::qWaitFor([&] { return !b.be->snapshot(s.ids.at(i)).id.isEmpty(); }, 10000);
        b.ctl->addPeer(s.ids.at(i), a.endpoint());
    }
    for (const QString &id : std::as_const(out))
        if (!env.waitDone(id, 120000)) qWarning("not finished: %s", qPrintable(env.info(id).statusText));
    return out;
}

qint64 doneOf(BtNode &n, const QString &tid) { return n.be->snapshot(tid).totalDone; }

// bytes `who` receives in `ms` (something arrives: an old snapshot only makes it later; nothing arrives: settled())
qint64 grows(BtNode &who, const QString &tid, int ms)
{
    const qint64 before = doneOf(who, tid);
    QTest::qWait(ms);
    return doneOf(who, tid) - before;
}

// [flaky-1] the node's snapshot as it is now (fresh_report.h): under load the worker was held in synced writes, a
// second without growth was a second without a report, and what the leecher received before the pause came with
// the next report, counted as received after it (80 KiB, 5 pieces)
using freshreport::reported;

// what `who` has of the torrent once nothing is on its way any more (its peer paused, or it is paused itself):
// what it received is in the files (flushTorrent waits for every write queued before it), reported, and the
// same in two reports in a row. -1: not settled
qint64 settled(BtNode &who, const QString &tid)
{
    QSignalSpy flushed(qobject_cast<TorrentEvents *>(who.be->torrentEvents()), &TorrentEvents::torrentFlushed);
    const auto done = [&] {
        for (const QList<QVariant> &f : std::as_const(flushed))
            if (f.at(0).toString() == tid) return true;
        return false;
    };
    if (!who.be->flushTorrent(tid) || !QTest::qWaitFor(done, 60000)) return -1;
    qint64 last = -1;
    for (int i = 0; i < 20; ++i) {
        if (!reported(who)) return -1;
        const qint64 now = doneOf(who, tid);
        if (now == last) return now;
        last = now;
    }
    return -1;
}

// [flaky-1] the seed `n` runs the torrent again (a Resume reached libtorrent, a check without resume data is over), as
// reported after now. The engine says "seeding" at once, the plugin's worker gets there later (seconds later behind
// synced writes, a check first without resume data): a leecher that asked before was refused, and libtorrent tries a
// peer that refused it again only after a minute (the leecher got nothing in 30 s and 60 s)
bool seedsAgain(BtNode &n, const QString &tid)
{
    for (int i = 0; i < 40; ++i) {
        if (!reported(n)) return false;
        const TorrentSnapshot sn = n.be->snapshot(tid);
        if (!sn.paused && sn.state == TransferState::Seeding) return true;
    }
    return false;
}

// what `who` received since it settled at `from`, `ms` later and reported (nothing arrives)
qint64 receivedSince(BtNode &who, const QString &tid, qint64 from, int ms)
{
    QTest::qWait(ms);
    return reported(who) ? doneOf(who, tid) - from : -1;
}

// [flaky-1] BtNode::start() gives the session 10 s to listen. A node that starts again restores its torrents first, and
// what it writes then is synced: on a busy machine the worker waited 9 s for the disk between "restored 4 torrents"
// and "session online" (strace), and the start failed. The 10 s hold for the rest of it (sync_waits.h)
bool listening(BtNode &n)
{
    const syncwaits::Count before = syncwaits::now();
    QElapsedTimer clock;
    clock.start();
    if (n.start()) return true;
    const auto listens = [&] { return n.plugin->status().listenPort > 0; };
    (void)QTest::qWaitFor([&] { return listens() || clock.elapsed() - syncwaits::mostOneThreadMs(before, syncwaits::now()) > 10000; }, 120000);
    qInfo("the session listens after %lld ms, %lld ms of it waiting for the disk to confirm synced writes: %s", clock.elapsed(),
          syncwaits::mostOneThreadMs(before, syncwaits::now()), listens() ? "yes" : "no");
    return listens();
}

// [flaky-1] concurrentChecks() runs 8 rounds of 6 checks, each check followed by the synced writes of its resume data: on a
// busy disk that took longer than QtTest's 5 minutes for one test function, and the test was stopped in its last part.
// How long it takes is not what it checks
const bool g_functionTimeout = [] {
    if (!qEnvironmentVariableIsSet("QTEST_FUNCTION_TIMEOUT")) qputenv("QTEST_FUNCTION_TIMEOUT", "900000");
    return true;
}();

QString why(Env &env, const QString &id)
{
    QString w;
    return env.engine->canVerifyDownload(id, &w) ? QStringLiteral("can") : w;
}

} // namespace

class TstEngineSeedPause : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("MX_PORT_MAPPING", "0"); }
    void pauseUnfinishedTorrent();   // [iss-5] #31: what the menu offered already works
    void pauseFinishedTorrent();     // [iss-5] #31
    void verifyFinishedTorrents();   // [iss-5] #29
    void concurrentChecks();         // [iss-5] #29: checks at once never lose an intact piece
    void seedLimitResumes();         // [iss-47] round 2, audit point 10: Resume and a changed limit let it seed again
};

void TstEngineSeedPause::pauseUnfinishedTorrent()
{
    Env env(QStringLiteral("seedpause-unfinished"));
    TestTracker tracker;
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(listening(a));
    const Swarm s = makeSwarm(env, a, 1, 8 * 1024 * 1024, QString());
    BtNode b(env.root + QStringLiteral("/nodeB"), /*limitLan*/ true);
    QVERIFY(listening(b));
    b.ctl->setRateLimits(256 * 1024, 0);
    env.engineUp(b.be, b.plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
    DownloadRequest r;
    r.uri = s.torrentFiles.first();
    const QString id = env.engine->download(r);
    const QString tid = s.ids.first();
    QVERIFY(QTest::qWaitFor([&] { return !b.be->snapshot(tid).id.isEmpty(); }, 10000));
    b.ctl->addPeer(tid, a.endpoint());
    QVERIFY2(QTest::qWaitFor([&] { return doneOf(b, tid) > 1024 * 1024; }, 60000), qPrintable(env.info(id).statusText));
    env.engine->pause(id);
    QCOMPARE(env.info(id).state, TransferState::Paused);   // at once
    QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).paused; }, 10000));
    const qint64 atPause = settled(b, tid);   // what was on the way (was: a second without growth)
    QVERIFY(atPause >= 0);
    const qint64 still = receivedSince(b, tid, atPause, 4000);
    qInfo("paused unfinished torrent: %lld bytes in 4 s (at %lld of %lld)", still, doneOf(b, tid), qint64(s.data.first().size()));
    QCOMPARE(still, qint64(0));
    // [iss-5] Verify File of an unfinished torrent in the session (the same recheck): nothing it has is lost
    {
        QSignalSpy notices(env.engine.get(), &TransferService::downloadNotice);
        QVERIFY(env.engine->verifyDownload(id));
        QVERIFY(QTest::qWaitFor([&] { return !notices.isEmpty(); }, 60000));
        const QString text = notices.first().at(1).toString();
        qInfo("verify of the paused unfinished torrent: %s", qPrintable(text));
        QVERIFY2(text.startsWith(QStringLiteral("Verified: the ")) && text.endsWith(QStringLiteral("received so far are intact.")), qPrintable(text));
    }
    env.engine->resume(id);
    QVERIFY(env.info(id).state != TransferState::Paused);
    int tick = 0;
    QVERIFY(QTest::qWaitFor([&] {
        if (tick++ % 40 == 0) b.ctl->addPeer(tid, a.endpoint());
        return grows(b, tid, 250) > 0;
    }, 30000));
    // Pause All / Resume All
    env.engine->pauseAll();
    QCOMPARE(env.info(id).state, TransferState::Paused);
    env.engine->resumeAll();
    QVERIFY(env.info(id).state != TransferState::Paused);
    b.ctl->setRateLimits(0, 0);
    tick = 0;
    QVERIFY(QTest::qWaitFor([&] {
        if (tick++ % 40 == 0) b.ctl->addPeer(tid, a.endpoint());
        return env.info(id).state == TransferState::Completed;
    }, 120000));
}

void TstEngineSeedPause::pauseFinishedTorrent()
{
    Env env(QStringLiteral("seedpause-finished"));
    TestTracker tracker;
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(listening(a));
    const Swarm s = makeSwarm(env, a, 2, 6 * 1024 * 1024, tracker.url());
    auto b = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeB"));
    QVERIFY(listening(*b));
    env.engineUp(b->be, b->plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};   // before the plugin goes, also on a failure
    const QStringList ids = downloadAll(env, a, *b, s);
    for (const QString &id : ids) QCOMPARE(env.info(id).state, TransferState::Completed);
    const QString id = ids.first(), tid = s.ids.first();
    QCOMPARE(env.info(id).sharing, 1);
    // the engine's finished torrent is the only seed now
    for (const QString &t : s.ids) a.be->removeTorrent(t, false);
    QVERIFY(QTest::qWaitFor([&] { return a.be->torrents().isEmpty(); }, 10000));

    // a leecher, slow enough to pause in the middle
    BtNode c(env.root + QStringLiteral("/nodeC"), /*limitLan*/ true);
    QVERIFY(listening(c));
    c.ctl->setRateLimits(160 * 1024, 0);
    QString err;
    QVERIFY2(c.be->addTorrent(QString(), readFile(s.torrentFiles.first()), env.root + QStringLiteral("/leech"), false, {}, &err) == tid, qPrintable(err));
    QHash<QString, TransferInfo> ups;   // the engine node's upload rows of this torrent
    QStringList ended;
    QObject watch;   // goes before ups and ended (also when a check fails half way)
    QObject::connect(b->plugin.get(), &NetworkPlugin::uploadChanged, &watch, [&](const TransferInfo &t) { ups.insert(t.id, t); });
    QObject::connect(b->plugin.get(), &NetworkPlugin::uploadFinished, &watch, [&](const QString &uid) { ended << uid; });
    auto leech = [&](int ms) {   // the leecher is told where the seed is, again and again (a refused try waits long)
        int tick = 0;
        return QTest::qWaitFor([&] {
            if (tick++ % 12 == 0) {   // both ways: a peer that closed on the leecher is tried again only after a while
                c.ctl->addPeer(tid, b->endpoint());
                b->ctl->addPeer(tid, c.endpoint());
            }
            return grows(c, tid, 250) > 0;
        }, ms);
    };
    // [flaky-1] what both sides say when the leecher got nothing
    auto sides = [&] {
        const TorrentSnapshot sc = c.be->snapshot(tid), sb = b->be->snapshot(tid);
        return QStringLiteral("leecher: %1 bytes, %2 peers %3 seeds, \"%4\", paused %5; seed: \"%6\", paused %7, %8 peers")
            .arg(QString::number(sc.totalDone), QString::number(sc.peers), QString::number(sc.seeds), sc.statusText,
                 QString::number(int(sc.paused)), sb.statusText, QString::number(int(sb.paused)), QString::number(sb.peers));
    };
    // libtorrent tries a peer that closed the connection again only after min_reconnect_time (60 s): after a
    // Resume the leecher takes the torrent anew, so it asks the seed at once. [flaky-1] From nothing: what it had
    // is deleted. On a busy machine the steps between took long enough for the leecher to get the whole file
    // (160 KiB/s), and then nothing could grow after Resume All
    auto freshLeecher = [&] {
        c.be->removeTorrent(tid, true);
        if (!QTest::qWaitFor([&] { return c.be->snapshot(tid).id.isEmpty(); }, 10000)) return false;
        const auto filesLeft = [&] {   // libtorrent deletes them after the torrent left
            QDirIterator it(env.root + QStringLiteral("/leech"), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
            return it.hasNext();
        };
        if (!QTest::qWaitFor([&] { return !filesLeft(); }, 60000)) return false;
        QString e;
        if (c.be->addTorrent(QString(), readFile(s.torrentFiles.first()), env.root + QStringLiteral("/leech"), false, {}, &e) != tid) return false;
        // [flaky-1] in the leecher's session, as its worker reports it, before both are told about each other (on a busy
        // machine, told at once, both sides still had 0 peers 30 s later: a refused try waits a minute)
        return QTest::qWaitFor([&] { return !c.be->snapshot(tid).id.isEmpty(); }, 10000) && reported(c);
    };
    QVERIFY2(leech(30000), qPrintable(sides()));
    QVERIFY(QTest::qWaitFor([&] { return doneOf(c, tid) > 512 * 1024; }, 30000));
    QVERIFY(QTest::qWaitFor([&] { return !ups.isEmpty(); }, 30000));   // [flaky-1] the seed's report of its upload comes later on a busy machine
    const int bPort = b->plugin->status().listenPort;
    const int stoppedBefore = tracker.count(bPort, QStringLiteral("stopped"));

    // ---- Pause: shown at once, no more data, the tracker hears "stopped", the upload rows end
    env.engine->pause(id);
    QCOMPARE(env.info(id).sharing, 0);
    QCOMPARE(env.info(id).state, TransferState::Completed);
    QCOMPARE(env.info(id).statusText, QStringLiteral("Complete, paused"));
    QCOMPARE(env.info(ids.at(1)).sharing, 1);   // the other one seeds on
    QVERIFY(QTest::qWaitFor([&] { return b->be->snapshot(tid).paused && b->be->snapshot(tid).seedPaused; }, 10000));
    QVERIFY2(QTest::qWaitFor([&] { return tracker.count(bPort, QStringLiteral("stopped")) > stoppedBefore; }, 15000), qPrintable(tracker.heard.join(QLatin1Char(','))));
    QVERIFY(QTest::qWaitFor([&] {
        for (const TransferInfo &t : std::as_const(ups))
            if (!ended.contains(t.id)) return false;
        return true;
    }, 10000));
    for (const TransferInfo &t : std::as_const(ups)) QCOMPARE(ended.count(t.id), 1);
    const qint64 atPause = settled(c, tid);   // [flaky-1] what was on its way to the leecher (was: 1.5 s)
    QVERIFY(atPause >= 0);
    for (int i = 0; i < 3; ++i) {   // asked again: nothing comes
        c.ctl->addPeer(tid, b->endpoint());
        QCOMPARE(receivedSince(c, tid, atPause, 2000), qint64(0));
    }
    qInfo("paused seed: the leecher stays at %lld of %lld bytes for 6 s; tracker heard %s", atPause, qint64(s.data.first().size()),
          qPrintable(tracker.heard.join(QLatin1Char(','))));

    // ---- Resume: data again, the tracker hears "started"
    const int startedBefore = tracker.count(bPort, QStringLiteral("started"));
    env.engine->resume(id);
    QCOMPARE(env.info(id).sharing, 1);
    QCOMPARE(env.info(id).statusText, QStringLiteral("Complete, seeding"));   // [iss-47] round 3
    QVERIFY(seedsAgain(*b, tid));   // [flaky-1]
    QVERIFY(freshLeecher());
    QVERIFY2(leech(30000), qPrintable(sides()));
    QVERIFY(QTest::qWaitFor([&] { return tracker.count(bPort, QStringLiteral("started")) > startedBefore; }, 15000));

    // ---- paused over a restart of the engine and of the plugin: with its resume data, and without it (the
    // record of the plugin holds the pause too; libtorrent then checks the files only when it is resumed)
    env.engine->pause(id);
    QVERIFY(QTest::qWaitFor([&] { return b->be->snapshot(tid).seedPaused; }, 10000));
    QTest::qWait(1500);
    for (const bool dropResume : {false, true}) {
        env.engineDown(true);
        b.reset();
        if (dropResume) QVERIFY(QFile::remove(env.root + QStringLiteral("/nodeB/bt/torrents/") + tid + QStringLiteral(".fastresume")));
        b = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeB"));
        QVERIFY(listening(*b));
        env.engineUp(b->be, b->plugin.get());
        QCOMPARE(env.info(id).sharing, 0);
        QCOMPARE(env.info(id).statusText, QStringLiteral("Complete, paused"));
        QVERIFY(QTest::qWaitFor([&] {
            const TorrentSnapshot sn = b->be->snapshot(tid);
            return sn.paused && (dropResume || (sn.finished && sn.seedPaused));   // unchecked, it is not finished yet
        }, 20000));
        const qint64 atRestart = settled(c, tid);   // [flaky-1] (was: 1.5 s)
        QVERIFY(atRestart >= 0);
        for (int i = 0; i < 3; ++i) {
            c.ctl->addPeer(tid, b->endpoint());
            QCOMPARE(receivedSince(c, tid, atRestart, 2000), qint64(0));
        }
        QCOMPARE(env.info(id).sharing, 0);
        QCOMPARE(env.info(ids.at(1)).sharing, 1);
        qInfo("restart %s its resume data: still paused, the leecher gets nothing", dropResume ? "without" : "with");
    }

    // ---- Pause All includes the finished torrents (as qBittorrent), Resume All lets them seed again
    env.engine->pauseAll();
    for (const QString &x : ids) QCOMPARE(env.info(x).sharing, 0);
    env.engine->resumeAll();
    for (const QString &x : ids) QCOMPARE(env.info(x).sharing, 1);
    QVERIFY(seedsAgain(*b, tid));   // [flaky-1] without its resume data the torrent is checked first
    QVERIFY(freshLeecher());
    QVERIFY2(leech(60000), qPrintable(sides()));

    // ---- the seed limit stops it: told apart from the user's pause, and nothing to pause
    b->settings.setValue(QString(keys::bt::SeedRatioLimit), 0.05);
    QVERIFY2(QTest::qWaitFor([&] { return env.info(id).statusText.contains(QStringLiteral("not seeding")); }, 20000), qPrintable(env.info(id).statusText));
    QVERIFY2(env.info(id).statusText.startsWith(QStringLiteral("Complete, not seeding: the seed limit was reached")), qPrintable(env.info(id).statusText));
    QCOMPARE(env.info(id).sharing, 0);   // [iss-47] round 2: Resume is offered (it was -1: nothing could let it seed)
    env.engine->pause(id);   // nothing happens
    QCOMPARE(env.info(id).sharing, 0);
    // a torrent the user paused stays paused when the limit goes: only the user resumes it
    env.engine->pause(ids.at(1));
    QCOMPARE(env.info(ids.at(1)).sharing, 0);
    b->settings.setValue(QString(keys::bt::SeedRatioLimit), 0.0);
    QTest::qWait(3000);
    QCOMPARE(env.info(ids.at(1)).sharing, 0);
    QVERIFY(b->be->snapshot(s.ids.at(1)).paused);
    QCOMPARE(env.info(id).sharing, 1);   // [iss-47] round 2: the one the limit stopped seeds again without a limit
    env.engineDown(true);
}

// [iss-47] round 2, audit point 10: a finished torrent the seed limit stopped could never seed again (the record kept
// "limit reached" for good, Resume was not offered, a changed limit was not looked at). Now:
//  - Resume is offered on the row and lets it seed, the limit counted from that moment: it stops again once it sent
//    the limit's share anew;
//  - a higher limit in Settings, or none, lets the torrents the old limit stopped seed again; a lower one does not;
//  - the row says in each state what is true.
void TstEngineSeedPause::seedLimitResumes()
{
    Env env(QStringLiteral("seedpause-limit"));
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(listening(a));
    const qint64 size = 8 * 1024 * 1024;
    const Swarm s = makeSwarm(env, a, 1, size, QString());
    auto b = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeB"));
    QVERIFY(listening(*b));
    env.engineUp(b->be, b->plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
    const QString id = downloadAll(env, a, *b, s).first(), tid = s.ids.first();
    QCOMPARE(env.info(id).state, TransferState::Completed);
    a.be->removeTorrent(tid, false);   // the engine's torrent is the only seed
    QVERIFY(QTest::qWaitFor([&] { return a.be->torrents().isEmpty(); }, 10000));

    BtNode c(env.root + QStringLiteral("/nodeC"), /*limitLan*/ true);
    QVERIFY(listening(c));
    c.ctl->setRateLimits(200 * 1024, 0);
    // a leecher from nothing that is told where the seed is (a peer that closed on it is tried again only after a minute)
    auto freshLeecher = [&] {
        if (!c.be->snapshot(tid).id.isEmpty()) {
            c.be->removeTorrent(tid, true);
            if (!QTest::qWaitFor([&] { return c.be->snapshot(tid).id.isEmpty(); }, 10000)) return false;
            const auto filesLeft = [&] {   // libtorrent deletes them after the torrent left
                QDirIterator it(env.root + QStringLiteral("/leech"), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
                return it.hasNext();
            };
            if (!QTest::qWaitFor([&] { return !filesLeft(); }, 60000)) return false;
        }
        QString e;
        if (c.be->addTorrent(QString(), readFile(s.torrentFiles.first()), env.root + QStringLiteral("/leech"), false, {}, &e) != tid) return false;
        return QTest::qWaitFor([&] { return !c.be->snapshot(tid).id.isEmpty(); }, 10000) && reported(c);
    };
    // [small-612] `ms` counts while the seed does not seed (paused, or its row says the limit holds): that is what these
    // rows look for. While it seeds, a new leecher on a loaded machine may take longer than that to start and connect
    // (seen under wine with Linux suites beside it: 30 s and the leecher's torrent had not started): up to 180 s then
    auto leech = [&](int ms) {
        int tick = 0;
        bool got = false;
        QElapsedTimer refused;
        (void)QTest::qWaitFor([&] {   // what it ended on is in `got`
            if (tick++ % 12 == 0) {
                c.ctl->addPeer(tid, b->endpoint());
                b->ctl->addPeer(tid, c.endpoint());
            }
            // the leecher is a new one: what it has came from this seed. On a slow machine the seed can send all that its
            // limit allows between two looks, and then nothing grows any more
            if (grows(c, tid, 250) > 0 || c.be->snapshot(tid).totalDone > 0)
                return got = true;
            const bool seeds = !b->be->snapshot(tid).paused && !env.info(id).statusText.startsWith(QStringLiteral("Complete, not seeding"));
            if (seeds)
                refused.invalidate();
            else if (!refused.isValid())
                refused.start();
            return refused.isValid() && refused.elapsed() > ms;
        }, qMax(ms, 180000));
        return got;
    };
    const auto sent = [&] { return b->be->snapshot(tid).uploadedBytes; };
    auto sides = [&] {
        const TorrentSnapshot sc = c.be->snapshot(tid), sb = b->be->snapshot(tid);
        return QStringLiteral("leecher: %1 bytes, %2 peers %3 seeds, \"%4\", paused %5; seed: \"%6\", paused %7, %8 peers; row \"%9\"")
            .arg(QString::number(sc.totalDone), QString::number(sc.peers), QString::number(sc.seeds), sc.statusText,
                 QString::number(int(sc.paused)), sb.statusText, QString::number(int(sb.paused)), QString::number(sb.peers), env.info(id).statusText);
    };
    const auto stoppedByLimit = [&](int ms) {
        return QTest::qWaitFor([&] { return env.info(id).statusText.startsWith(QStringLiteral("Complete, not seeding: the seed limit was reached")); }, ms);
    };

    // ---- the limit stops it (5 % of the file: 410 KiB sent)
    b->settings.setValue(QString(keys::bt::SeedRatioLimit), 0.05);
    QVERIFY(freshLeecher());
    QVERIFY2(leech(30000), qPrintable(sides()));
    QVERIFY2(stoppedByLimit(60000), qPrintable(env.info(id).statusText));
    const qint64 atFirstStop = settled(*b, tid) >= 0 ? sent() : -1;
    qInfo("stopped by the limit after %lld bytes sent: \"%s\", sharing %d", atFirstStop, qPrintable(env.info(id).statusText), env.info(id).sharing);
    QVERIFY(atFirstStop >= size / 20);
    QCOMPARE(env.info(id).sharing, 0);   // Resume is offered (before: -1, nothing to do)
    env.engine->pause(id);   // Pause changes nothing: it does not seed
    QCOMPARE(env.info(id).sharing, 0);
    QVERIFY(env.info(id).statusText.startsWith(QStringLiteral("Complete, not seeding: the seed limit was reached")));

    // ---- Resume: it seeds, and the limit counts from now: it stops again after 5 % more
    env.engine->resume(id);
    QCOMPARE(env.info(id).sharing, 1);
    QCOMPARE(env.info(id).statusText, QStringLiteral("Complete, seeding"));   // [iss-47] round 3
    QVERIFY(seedsAgain(*b, tid));
    QVERIFY(freshLeecher());
    QVERIFY2(leech(30000), qPrintable(sides()));
    QVERIFY2(stoppedByLimit(60000), qPrintable(env.info(id).statusText));
    const qint64 atSecondStop = settled(*b, tid) >= 0 ? sent() : -1;
    qInfo("after Resume it sent %lld bytes more and stopped again", atSecondStop - atFirstStop);
    QVERIFY(atSecondStop - atFirstStop >= size / 20);
    QVERIFY(atSecondStop - atFirstStop < size / 2);   // counted from the Resume, not the end of the limit for good
    QCOMPARE(env.info(id).sharing, 0);

    // ---- a lower limit keeps it stopped; a higher one lets it seed again
    b->settings.setValue(QString(keys::bt::SeedRatioLimit), 0.02);
    QTest::qWait(3000);
    QVERIFY(env.info(id).statusText.startsWith(QStringLiteral("Complete, not seeding: the seed limit was reached")));
    b->settings.setValue(QString(keys::bt::SeedRatioLimit), 5.0);
    QVERIFY2(QTest::qWaitFor([&] { return env.info(id).sharing == 1 && env.info(id).statusText == QStringLiteral("Complete, seeding"); }, 20000),
             qPrintable(env.info(id).statusText));
    QVERIFY(seedsAgain(*b, tid));
    QVERIFY(freshLeecher());
    QVERIFY2(leech(30000), qPrintable(sides()));

    // ---- stopped again, then no limit at all: it seeds again
    b->settings.setValue(QString(keys::bt::SeedRatioLimit), 0.01);
    QVERIFY2(stoppedByLimit(60000), qPrintable(env.info(id).statusText));
    b->settings.setValue(QString(keys::bt::SeedRatioLimit), 0.0);
    QVERIFY2(QTest::qWaitFor([&] { return env.info(id).sharing == 1 && env.info(id).statusText == QStringLiteral("Complete, seeding"); }, 20000),
             qPrintable(env.info(id).statusText));
    QVERIFY(seedsAgain(*b, tid));
}

void TstEngineSeedPause::verifyFinishedTorrents()
{
    Env env(QStringLiteral("seedpause-verify"));
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(listening(a));
    const Swarm s = makeSwarm(env, a, 4, 12 * 1024 * 1024, QString());
    auto b = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeB"));
    QVERIFY(listening(*b));
    env.engineUp(b->be, b->plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};   // before the plugin goes, also on a failure
    const QStringList ids = downloadAll(env, a, *b, s);
    for (const QString &id : ids) QCOMPARE(why(env, id), QStringLiteral("can"));

    // ---- restart of the engine and the plugin: the finished torrents can be verified at once
    env.engineDown(true);
    b.reset();
    b = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeB"));
    QVERIFY(listening(*b));
    env.engineUp(b->be, b->plugin.get());
    for (const QString &id : ids) qInfo("after a restart: %s: %s", qPrintable(env.info(id).name), qPrintable(why(env, id)));
    QTest::qWait(3000);
    for (const QString &id : ids) QCOMPARE(why(env, id), QStringLiteral("can"));

    // ---- three at once (the reporter's picture): the fourth stays possible, and each one after its check
    QSignalSpy notices(env.engine.get(), &TransferService::downloadNotice);
    for (int i = 0; i < 3; ++i) QVERIFY(env.engine->verifyDownload(ids.at(i)));
    qInfo("three verifying: the fourth: %s", qPrintable(why(env, ids.at(3))));
    QCOMPARE(why(env, ids.at(3)), QStringLiteral("can"));
    QVERIFY(QTest::qWaitFor([&] { return notices.size() >= 3; }, 120000));
    // intact files are intact: a check never reports a piece it found as lost (concurrentChecks below)
    for (int i = 0; i < 3; ++i) {
        QVERIFY2(env.info(ids.at(i)).statusText == QStringLiteral("Complete, verified intact"), qPrintable(notices.at(i).at(1).toString()));
        QCOMPARE(env.info(ids.at(i)).state, TransferState::Completed);
    }
    for (const QString &id : ids) QCOMPARE(why(env, id), QStringLiteral("can"));

    // ---- BitTorrent checks the files by itself (the files changed while OctoMX was closed: libtorrent rechecks
    // them when it loads them). The row says "Complete" all along: the reason of a greyed Verify File
    env.engineDown(true);
    b.reset();
    for (int i = 0; i < 4; ++i) {
        QFile f(env.root + QStringLiteral("/incoming/") + s.names.at(i));
        QVERIFY(f.open(QIODevice::ReadWrite));
        f.setFileTime(QDateTime::currentDateTime().addSecs(-3600 * (i + 1)), QFileDevice::FileModificationTime);
    }
    b = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeB"));
    b->ctl->setRateLimits(0, 0);
    QVERIFY(listening(*b));
    env.engineUp(b->be, b->plugin.get());
    QStringList seen;
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < 20000) {
        for (const QString &id : ids) {
            const QString w = why(env, id), line = env.info(id).statusText + QStringLiteral(" | ") + w;
            if (!seen.contains(line)) seen << line;
        }
        QTest::qWait(50);
    }
    for (const QString &l : std::as_const(seen)) qInfo("files changed, restart: %s", qPrintable(l));
    for (const QString &id : ids) QCOMPARE(why(env, id), QStringLiteral("can"));

    // ---- the torrent left the BitTorrent session (what bt/seedLimitAction "remove" does): before, Verify File
    // was greyed ("The torrent is no longer in the BitTorrent session"); now the torrent comes back paused from
    // its .torrent file for the check and leaves again when the file is intact. No library here: no checksum
    // of the whole file is known, so the pieces of the torrent judge it
    QSignalSpy gone(b->be->torrentEvents(), SIGNAL(torrentRemoved(QString)));
    for (int i = 0; i < 3; ++i) b->be->removeTorrent(s.ids.at(i), false);
    QVERIFY(QTest::qWaitFor([&] { return b->be->torrents().size() == 1 && gone.size() >= 3; }, 20000));   // out of libtorrent too
    for (int i = 0; i < 3; ++i) QCOMPARE(env.info(ids.at(i)).statusText.left(8), QStringLiteral("Complete"));
    QCOMPARE(why(env, ids.at(0)), QStringLiteral("can"));
    QSignalSpy notices2(env.engine.get(), &TransferService::downloadNotice);   // the engine of this start
    QVERIFY(env.engine->verifyDownload(ids.at(0)));
    // [iss-11] Verify File takes its turn in the engine's check line: waiting a moment, then verified
    QVERIFY2(why(env, ids.at(0)) == QStringLiteral("It is being verified now.")
                 || why(env, ids.at(0)) == QStringLiteral("It waits to be verified: a few files are checked at a time."),
             qPrintable(why(env, ids.at(0))));
    QVERIFY2(QTest::qWaitFor([&] { return !notices2.isEmpty(); }, 60000),
             qPrintable(QStringLiteral("row: %1; torrent: %2, state %3, paused %4, checks %5")
                            .arg(env.info(ids.at(0)).statusText, b->be->snapshot(s.ids.at(0)).statusText)
                            .arg(int(b->be->snapshot(s.ids.at(0)).state)).arg(b->be->snapshot(s.ids.at(0)).paused)
                            .arg(b->be->snapshot(s.ids.at(0)).checksDone)));
    qInfo("not in the session, intact: %s | %s", qPrintable(notices2.first().at(1).toString()), qPrintable(env.info(ids.at(0)).statusText));
    QCOMPARE(env.info(ids.at(0)).statusText, QStringLiteral("Complete, verified intact"));
    QVERIFY(QTest::qWaitFor([&] { return !b->be->torrents().contains(s.ids.at(0)); }, 10000));   // out again
    QCOMPARE(env.info(ids.at(0)).state, TransferState::Completed);
    // damage in a file whose torrent left: found, and the download fetches the piece again
    {
        QFile f(env.root + QStringLiteral("/incoming/") + s.names.at(1));
        QVERIFY(f.open(QIODevice::ReadWrite));
        f.seek(5 * 1024 * 1024);
        f.write(QByteArray(100, 'x'));
    }
    notices2.clear();
    QVERIFY(env.engine->verifyDownload(ids.at(1)));
    QVERIFY(QTest::qWaitFor([&] { return !notices2.isEmpty(); }, 60000));
    qInfo("not in the session, damaged: %s | %s", qPrintable(notices2.first().at(1).toString()), qPrintable(env.info(ids.at(1)).statusText));
    QVERIFY2(notices2.first().at(1).toString().contains(QStringLiteral("1 piece")), qPrintable(notices2.first().at(1).toString()));
    QVERIFY(b->be->torrents().contains(s.ids.at(1)));   // it stays: the download needs it
    b->ctl->addPeer(s.ids.at(1), a.endpoint());
    QVERIFY2(env.waitDone(ids.at(1), 60000), qPrintable(env.info(ids.at(1)).statusText));
    QCOMPARE(readFile(env.root + QStringLiteral("/incoming/") + s.names.at(1)), s.data.at(1));
    // no .torrent file and no checksum of the whole file: greyed, and it says why
    QVERIFY(QFile::remove(s.torrentFiles.at(2)));
    QVERIFY2(why(env, ids.at(2)).startsWith(QStringLiteral("The torrent is no longer in the BitTorrent session, its .torrent file is not on this computer")),
             qPrintable(why(env, ids.at(2))));
    env.engineDown(true);
}

// [iss-5] several finished torrents rechecked at once, round after round, on the plugin alone: when a check is
// reported done (checksDone grew, not checking any more), the piece map of the snapshot must hold every piece
void TstEngineSeedPause::concurrentChecks()
{
    // the disk is slow to confirm what is written (a flush comes back 1.5 s late, as with other checks running):
    // the order that made Verify File report intact pieces lost, on every run instead of now and then
    const QByteArray delay = qEnvironmentVariableIsSet("MX_BT_TEST_FLUSH_DELAY_MS") ? qgetenv("MX_BT_TEST_FLUSH_DELAY_MS") : QByteArray("1500");
    qputenv("MX_BT_TEST_FLUSH_DELAY_MS", delay);
    struct Unset { ~Unset() { qunsetenv("MX_BT_TEST_FLUSH_DELAY_MS"); } } unset;
    Env env(QStringLiteral("seedpause-checks"));
    auto a = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeA"));
    QVERIFY(listening(*a));
    const int n = qEnvironmentVariableIntValue("MX_ISS5_CHECKS") > 0 ? qEnvironmentVariableIntValue("MX_ISS5_CHECKS") : 6;
    const int rounds = qEnvironmentVariableIntValue("MX_ISS5_ROUNDS") > 0 ? qEnvironmentVariableIntValue("MX_ISS5_ROUNDS") : 8;
    const Swarm s = makeSwarm(env, *a, n, 8 * 1024 * 1024, QString());
    int bad = 0, seen = 0;
    QStringList lines;
    QElapsedTimer all;
    all.start();
    for (int r = 0; r < rounds; ++r) {
        QHash<QString, int> before;
        for (const QString &id : s.ids) before.insert(id, a->be->snapshot(id).checksDone);
        for (const QString &id : s.ids) a->be->recheck(id);
        QSet<QString> done;
        QElapsedTimer clock;
        clock.start();
        // read as the engine does (pollTorrentVerify): the first snapshot that says the check is over
        while (done.size() < s.ids.size() && clock.elapsed() < 120000) {
            for (const QString &id : s.ids) {
                if (done.contains(id)) continue;
                const TorrentSnapshot sn = a->be->snapshot(id);
                if (sn.checksDone > before.value(id) && sn.state != TransferState::Verifying) {
                    done.insert(id);
                    ++seen;
                    const int have = int(sn.have.count(true));
                    if (have != sn.numPieces) {
                        ++bad;
                        lines << QStringLiteral("round %1 %2: have %3 of %4, totalDone %5 of %6, checksDone %7, state %8")
                                     .arg(r).arg(id.left(8)).arg(have).arg(sn.numPieces).arg(sn.totalDone).arg(sn.totalSize)
                                     .arg(sn.checksDone).arg(int(sn.state));
                    }
                }
            }
            QTest::qWait(5);
        }
        QCOMPARE(done.size(), s.ids.size());
    }
    qInfo("%d rounds of %d checks in %lld ms", rounds, n, all.elapsed());
    // the check libtorrent does by itself when a torrent comes without resume data: when it is over, every piece
    a.reset();
    for (const QString &id : s.ids) QVERIFY(QFile::remove(env.root + QStringLiteral("/nodeA/bt/torrents/") + id + QStringLiteral(".fastresume")));
    a = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeA"));
    QVERIFY(listening(*a));
    QSet<QString> started;
    QElapsedTimer clock;
    clock.start();
    while (started.size() < s.ids.size() && clock.elapsed() < 120000) {
        for (const QString &id : s.ids) {
            if (started.contains(id)) continue;
            const TorrentSnapshot sn = a->be->snapshot(id);
            if (sn.id.isEmpty() || !sn.hasMetadata || sn.state == TransferState::Verifying || sn.totalDone < sn.totalSize) continue;
            started.insert(id);
            ++seen;
            const int have = int(sn.have.count(true));
            if (have != sn.numPieces) {
                ++bad;
                lines << QStringLiteral("start without resume data %1: have %2 of %3, totalDone %4 of %5, state %6")
                             .arg(id.left(8)).arg(have).arg(sn.numPieces).arg(sn.totalDone).arg(sn.totalSize).arg(int(sn.state));
            }
        }
        QTest::qWait(5);
    }
    QCOMPARE(started.size(), s.ids.size());
    qInfo("the start without resume data checked in %lld ms", clock.elapsed());
    for (const QString &l : std::as_const(lines)) qInfo("lost: %s", qPrintable(l));
    qInfo("%d checks of intact files, %d reported pieces lost", seen, bad);
    QCOMPARE(bad, 0);
}

QTEST_GUILESS_MAIN(TstEngineSeedPause)
#include "tst_engine_seedpause.moc"

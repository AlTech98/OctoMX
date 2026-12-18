// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-612] The rows of the second review of "a new torrent meets files of the same names in its folder" (the rig of
// tst_engine_exist: exist_rig.h; the real BitTorrent plugin on 127.0.0.1). A user's file is compared byte for byte and
// with its modification time. Generated content, invented names.
//   killChild           the engine and its session in a child process, killed (SIGKILL) while the row waits, and 0 to
//                       200 ms after each answer (also while the row is paused): after the next start it completes, the
//                       user's file as it was ("Use my file": written into, as asked). Before: 20 to 100 ms after the
//                       answer it stayed at "Finding sources..." for good, every file at priority 0
//   restartFull         a full stop while it waits (the session and the engine); real: both start together; late: the
//                       session runs 5 s before the engine's rows are read (it decided the names itself before: the
//                       user's file was written into); quitAnswer: answered right before the stop (the stop came during
//                       the answer's look: asked again after the start, nothing written)
//   urlHoldsOthers      a download of a .torrent by its web address while the session fetches it: another new torrent
//                       is not held for it (before: every torrent added meanwhile waited for its names for good), also
//                       when the fetch fails; the control without a fetch
//   orphanGate          the session alone with a gate: a torrent held while no download holds it any more decides its
//                       names itself after a look (a file of its names there gets a free name, nothing is written into it;
//                       nothing there: its own names)
//   ownClaimSameSize    a file a removed row made, replaced by the user's of the same size and an old time: the user's,
//                       not OctoMX's (before: taken up as its own and written into)
//   deleteNewNames      a download saved under new names, deleted while held, while its names are given, right after, young,
//                       complete, after a restart: nothing of it stays, the user's file stays as it was (before: deleted
//                       right after the names were given, its files stayed under the new names)
//   otherFilesMine      Shared Files > Other Files Of This Torrent...: the file shown as here is taken up, a file of the
//                       user's at a newly ticked path is asked about (before: written into)
#include "exist_rig.h"

#include <QtCore/QProcess>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

#include <csignal>
#include <cstring>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

// the priorities of a torrent's files, for a message
QString priorities(const TorrentSnapshot &sn)
{
    QStringList pr;
    for (const TorrentFile &f : sn.files) pr << QString::number(f.priority);
    return pr.join(QLatin1Char(','));
}

// waits for the row to complete, telling B where A is every 5 s (a peer that closed is dialled again only after a while)
bool doneWithPeer(Rig &r, BtNode &b, const QString &id, int ms)
{
    QElapsedTimer t;
    t.start();
    qint64 told = -10000;
    return waitEvent(QStringLiteral("complete"), [&] {
        if (t.elapsed() - told >= 5000) {
            told = t.elapsed();
            b.ctl->addPeer(r.tid, r.a.endpoint());
        }
        return r.env.engine->transfer(id).state == TransferState::Completed;
    }, ms);
}

constexpr unsigned kKilledCode = 0xDEAD;   // Windows: the exit code of the child's TerminateProcess

// the child of killChild: node B and the engine on the kept profile; a window's start of the magnet link; once it waits
// for the answer: "wait" is killed 500 ms later; "new:<ms>" / "mine:<ms>" are answered and killed <ms> later;
// "pausedNew:<ms>": paused by the user, then answered, killed <ms> later
int killChildMain(const QString &name, const QString &endpoint, const QString &mode)
{
    Env env(name, false, true);
    BtNode b(env.root + QStringLiteral("/nodeB"));
    if (!b.start()) return 2;
    env.engineUp(b.be, b.plugin.get());
    const QString tid = QString::fromLatin1(readFile(env.root + QStringLiteral("/tid.txt")));
    DownloadRequest q;
    q.uri = magnetOf(tid, kTorrentName);
    env.engine->setStartMode(int(IfExists::Ask), false);
    const QString id = env.engine->download(q);
    env.engine->clearStartMode();
    if (!QTest::qWaitFor([&] { return b.be->torrents().contains(tid); }, 30000)) return 3;
    b.ctl->addPeer(tid, endpoint);
    if (!QTest::qWaitFor([&] { return env.engine->transfer(id).existWait == 2; }, 90000)) return 4;
    writeFile(env.root + QStringLiteral("/id.txt"), id.toUtf8());
    int ms = 500;
    const QString how = mode.section(QLatin1Char(':'), 0, 0);
    if (how != QLatin1String("wait")) {
        ms = mode.section(QLatin1Char(':'), 1).toInt();
        if (how == QLatin1String("pausedNew")) env.engine->pause(id);
        env.engine->answerExisting(id, how == QLatin1String("mine") ? int(IfExists::UseMine) : int(IfExists::NewName));
    }
    if (ms > 0) QTest::qWait(ms);
#ifdef Q_OS_WIN
    ::TerminateProcess(::GetCurrentProcess(), kKilledCode);   // as a kill: nothing is flushed or saved
#else
    ::raise(SIGKILL);
#endif
    return 6;
}

} // namespace

class TestExist2 : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { registerMetaTypes(); }

    void killChild_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::newRow("while it waits") << QStringLiteral("wait");
        for (int ms : {0, 20, 50, 100, 200}) QTest::newRow(qPrintable(QStringLiteral("%1 ms after new name").arg(ms))) << QStringLiteral("new:%1").arg(ms);
        QTest::newRow("20 ms after use mine") << QStringLiteral("mine:20");
        QTest::newRow("100 ms after use mine") << QStringLiteral("mine:100");
        QTest::newRow("paused, 50 ms after new name") << QStringLiteral("pausedNew:50");
    }
    void killChild()
    {
        QFETCH(QString, mode);
        const QString name = QStringLiteral("exist2_kill_") + QString(mode).replace(QLatin1Char(':'), QLatin1Char('_'));
        Rig r(name);
        UserFile mine;
        mine.put(r.inTorrent(0), randomBytes(kSizes.at(0), 8002));
        QVERIFY(r.a.start());
        QString err;
        r.a.be->addTorrent(QString(), r.tor, r.env.root + QStringLiteral("/seed"), false, {}, &err);
        QVERIFY(QTest::qWaitFor([&] { return r.a.be->snapshot(r.tid).finished; }, 60000));
        writeFile(r.env.root + QStringLiteral("/tid.txt"), r.tid.toUtf8());
        QProcess child;
        child.setProcessChannelMode(QProcess::ForwardedChannels);
        child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--kill-child"), name, r.a.endpoint(), mode});
        QVERIFY(child.waitForFinished(180000));
        QVERIFY2(child.exitStatus() == QProcess::CrashExit || unsigned(child.exitCode()) == kKilledCode, "the child was not killed");
        const QString id = QString::fromUtf8(readFile(r.env.root + QStringLiteral("/id.txt")));
        QVERIFY(!id.isEmpty());
        if (!mode.startsWith(QLatin1String("mine"))) mine.verifySame();   // "use my file": it may be written into already
        if (QTest::currentTestFailed()) return;
        BtNode nb(r.env.root + QStringLiteral("/nodeB"));
        QVERIFY(nb.start());
        r.env.engineUp(nb.be, nb.plugin.get());
        QVERIFY(waitEvent(QStringLiteral("torrent in the session"), [&] { return nb.be->torrents().contains(r.tid); }, 30000));
        nb.ctl->addPeer(r.tid, r.a.endpoint());
        QTest::qWait(3000);
        qInfo() << mode << "after the start:" << r.row(id) << "priorities" << priorities(nb.be->snapshot(r.tid));
        if (!mode.startsWith(QLatin1String("mine"))) mine.verifySame();
        if (QTest::currentTestFailed()) { r.env.engineDown(true); return; }
        if (r.env.engine->transfer(id).existWait == 2) r.env.engine->answerExisting(id, int(IfExists::NewName));   // killed while it waited
        if (mode.startsWith(QLatin1String("paused"))) {
            QCOMPARE(r.env.engine->transfer(id).state, TransferState::Paused);   // the user's pause stays
            r.env.engine->resume(id);
        }
        const bool done = doneWithPeer(r, nb, id, 60000);
        qInfo() << mode << "at the end:" << r.row(id) << "priorities" << priorities(nb.be->snapshot(r.tid));
        if (!mode.startsWith(QLatin1String("mine"))) {
            mine.verifySame();
            if (done) QCOMPARE(readFile(r.inTorrent(0, kTorrentName + QStringLiteral(" (2)"))), r.data.at(0));
        } else if (done) {
            QCOMPARE(readFile(mine.path), r.data.at(0));   // "use my file": checked, the rest downloaded into it
        }
        r.env.engineDown(true);
        QVERIFY2(done, "it never completed after the start");
    }

    void restartFull_data()
    {
        QTest::addColumn<QString>("order");
        QTest::newRow("real") << QStringLiteral("real");
        QTest::newRow("late") << QStringLiteral("late");
        QTest::newRow("quitAnswer") << QStringLiteral("quitAnswer");
    }
    void restartFull()
    {
        QFETCH(QString, order);
        Rig r(QStringLiteral("exist2_restart_") + order);
        UserFile mine;
        mine.put(r.inTorrent(0), randomBytes(kSizes.at(0), 8001));
        QVERIFY(r.up());
        const QString id = r.start(r.magnet(), true);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitAsks(id), qPrintable(r.row(id)));
        if (order == QLatin1String("quitAnswer")) r.env.engine->answerExisting(id, int(IfExists::NewName));
        r.env.engineDown(true);
        r.b.plugin.reset();   // the session goes too (a quit)
        BtNode nb(r.env.root + QStringLiteral("/nodeB"));
        if (order == QLatin1String("late")) {
            QVERIFY(nb.start());
            nb.ctl->addPeer(r.tid, r.a.endpoint());
            QTest::qWait(5000);   // the session alone: it never decides the names the engine holds
            mine.verifySame();
            QCOMPARE(nb.be->snapshot(r.tid).totalDone, qint64(0));
            r.env.engineUp(nb.be, nb.plugin.get());
        } else {
            nb.plugin->start();
            r.env.engineUp(nb.be, nb.plugin.get());
            QVERIFY(QTest::qWaitFor([&] { return nb.plugin->status().listenPort > 0; }, 60000));
        }
        QVERIFY(waitEvent(QStringLiteral("torrent in the session"), [&] { return nb.be->torrents().contains(r.tid); }, 30000));
        nb.ctl->addPeer(r.tid, r.a.endpoint());
        QTest::qWait(4000);
        qInfo() << order << "after the restart:" << r.row(id);
        mine.verifySame();
        if (QTest::currentTestFailed()) { r.env.engineDown(true); return; }
        if (order != QLatin1String("quitAnswer")) {
            QVERIFY2(waitEvent(QStringLiteral("it still waits"), [&] { return r.env.engine->transfer(id).existWait == 2; }, 30000), qPrintable(r.row(id)));
            r.env.engine->answerExisting(id, int(IfExists::NewName));
        } else if (r.env.engine->transfer(id).existWait == 2) {
            r.env.engine->answerExisting(id, int(IfExists::NewName));   // the stop came before the answer's look: asked again
        }
        const bool done = doneWithPeer(r, nb, id, 90000);
        qInfo() << order << "at the end:" << r.row(id) << "priorities" << priorities(nb.be->snapshot(r.tid));
        mine.verifySame();
        r.env.engineDown(true);
        QVERIFY(done);
    }

    void urlHoldsOthers_data()
    {
        QTest::addColumn<QString>("other");
        QTest::newRow("magnet") << QStringLiteral("magnet");
        QTest::newRow(".torrent file") << QStringLiteral("file");
        QTest::newRow("magnet, the fetch fails after 8 s") << QStringLiteral("magnetFails");
        QTest::newRow("control: magnet, no fetch") << QStringLiteral("magnetControl");
    }
    void urlHoldsOthers()
    {
        QFETCH(QString, other);
        Rig r(QStringLiteral("exist2_url_") + other);
        QTcpServer silent;   // accepts and never answers: the fetch stays pending
        QVERIFY(silent.listen(QHostAddress::LocalHost));
        QList<QTcpSocket *> held;
        connect(&silent, &QTcpServer::newConnection, &silent, [&] {
            while (QTcpSocket *c = silent.nextPendingConnection()) held << c;
        });
        QVERIFY(r.up());
        QString uid;
        if (other != QLatin1String("magnetControl")) {
            DownloadRequest u;
            u.uri = QStringLiteral("http://127.0.0.1:%1/sample-other.torrent").arg(silent.serverPort());
            uid = r.start(u, true);
            QVERIFY(!uid.isEmpty());
            QVERIFY(waitEvent(QStringLiteral("the fetch reached the server"), [&] { return !held.isEmpty(); }, 15000));
        }
        // another torrent, nothing in its way, its files taken up as they are (no look: the API's "useMine")
        DownloadRequest t = other.startsWith(QLatin1String("magnet")) ? r.magnet() : r.singleFile();
        t.ifExists = int(IfExists::UseMine);
        const QString id = r.env.engine->download(t);
        QVERIFY(!id.isEmpty());
        const QString tid = other.startsWith(QLatin1String("magnet")) ? r.tid : r.singleTid;
        QVERIFY(r.peer(tid));
        if (other == QLatin1String("magnetFails")) {   // the fetch fails once the other torrent has its metadata
            QVERIFY(waitEvent(QStringLiteral("metadata"), [&] { return r.b.be->snapshot(tid).hasMetadata; }, 30000));
            QTest::qWait(3000);
            const QString was = r.env.engine->transfer(uid).statusText;
            for (QTcpSocket *c : std::as_const(held)) c->abort();
            silent.close();
            // [wine-612] the reset is seen at once on Linux; under wine the client never sees it and the fetch ends by its
            // transfer timeout (60 s, BtPlugin::fetchUrl: "Operation timed out" 56.6 s after the reset): either is a failed
            // fetch
            QVERIFY(waitEvent(QStringLiteral("the fetch failed"), [&] { return r.env.engine->transfer(uid).statusText != was; }, 75000));
        }
        const bool done = r.waitDone(id, 45000);
        qInfo() << other << "url row:" << r.env.engine->transfer(uid).statusText << "other row:" << r.row(id)
                << "the session holds its names:" << r.b.be->namesWait(tid);
        QVERIFY2(done, "the other torrent never got its names while the .torrent was fetched");
        r.env.engineDown(true);
    }

    // the session alone, with a gate of the test's: held while the gate says so, then no download holds it
    void orphanGate_data()
    {
        QTest::addColumn<bool>("inTheWay");
        QTest::newRow("a file of the user's in the way") << true;
        QTest::newRow("nothing there") << false;
    }
    void orphanGate()
    {
        QFETCH(bool, inTheWay);
        Rig r(QStringLiteral("exist2_orphan_%1").arg(int(inTheWay)));
        UserFile mine;
        if (inTheWay) mine.put(r.inTorrent(1), randomBytes(kSizes.at(1), 8020));
        QVERIFY(r.a.start() && r.b.start());
        QString err;
        r.a.be->addTorrent(QString(), r.tor, r.env.root + QStringLiteral("/seed"), false, {}, &err);
        QVERIFY(QTest::qWaitFor([&] { return r.a.be->snapshot(r.tid).finished; }, 60000));
        int holds = 1;
#if MX_BT_NAMES_GATE >= 2
        r.b.be->setNamesGate([&holds](const QString &, const QString &) { return holds; });
#else
        r.b.be->setNamesGate([&holds](const QString &) { return holds == 1; });
#endif
        QCOMPARE(r.b.be->addTorrent(magnetOf(r.tid, kTorrentName), QByteArray(), r.inc, false, {}, &err), r.tid);
        r.b.ctl->addPeer(r.tid, r.a.endpoint());
        QVERIFY(waitEvent(QStringLiteral("held with its metadata"), [&] { return r.b.be->snapshot(r.tid).hasMetadata && r.b.be->namesWait(r.tid); }, 30000));
        QTest::qWait(2000);
        QCOMPARE(r.b.be->snapshot(r.tid).totalDone, qint64(0));
        holds = 0;   // its download went
        const bool decided = waitEvent(QStringLiteral("decided by the session"), [&] { return !r.b.be->namesWait(r.tid); }, 30000);
        bool done = false;
        if (decided)
            done = waitEvent(QStringLiteral("complete"), [&] {
                const TorrentSnapshot sn = r.b.be->snapshot(r.tid);
                return sn.finished && sn.totalDone > 0;
            }, 60000);
        const TorrentSnapshot sn = r.b.be->snapshot(r.tid);
        QStringList paths;
        for (const TorrentFile &f : sn.files) paths << QDir::fromNativeSeparators(f.path);
        qInfo() << "decided" << decided << "done" << done << "paths" << paths << "disk" << entriesUnder(r.inc);
        if (inTheWay) mine.verifySame();
        QVERIFY2(decided, "held for good while no download holds it");
        QVERIFY(done);
        const QString top = kTorrentName + QLatin1Char('/');
        if (inTheWay) {
            QCOMPARE(paths.value(1), top + QStringLiteral("Sample Show 2x02 Middle (2).bin"));
            QCOMPARE(readFile(r.inc + QLatin1Char('/') + paths.value(1)), r.data.at(1));
        } else {
            QCOMPARE(paths.value(1), top + kFiles.at(1));
        }
        QCOMPARE(paths.value(0), top + kFiles.at(0));
        QCOMPARE(readFile(r.inTorrent(0)), r.data.at(0));
    }

    // a download saved under new names, deleted at each moment: nothing of its own stays (no file, no folder), nothing
    // of the user's goes. Before: deleted right after the names were given, its plan had the old names (the user's file;
    // all of its own stayed in "... (2)")
    void deleteNewNames_data()
    {
        QTest::addColumn<QString>("moment");
        // [own2-612] rightAfterLate: a file libtorrent was writing is written once more after the torrent left (as its last
        // write); lateNotOurs: a file libtorrent never wrote appears at its place then (the user's: it stays)
        for (const char *m : {"held", "giving", "rightAfter", "rightAfterLate", "lateNotOurs", "young", "later", "afterRestart"})
            QTest::newRow(m) << QString::fromLatin1(m);
    }
    void deleteNewNames()
    {
        QFETCH(QString, moment);
        auto is = [&](const char *m) { return moment == QLatin1String(m); };
        Rig r(QStringLiteral("exist2_del_") + moment);
        if (is("rightAfterLate") || is("lateNotOurs")) {   // the engine hears late that the torrent left
            r.env.tuning.removeFallbackMs = 1;
            r.env.tuning.removeEventDelayMs = 4000;
        }
        UserFile mine;
        mine.put(r.inTorrent(0), randomBytes(kSizes.at(0), 8030));
        const QStringList userOnly = entriesUnder(r.inc);
        QVERIFY(r.up());
        if (is("lateNotOurs")) {   // [own2-612] the seed has no piece of file 2: libtorrent here never writes into it
            QVERIFY(QFile::remove(r.env.root + QStringLiteral("/seed/") + kTorrentName + QLatin1Char('/') + kFiles.at(2)));
            const int checks = r.a.be->snapshot(r.tid).checksDone;
            r.a.be->recheck(r.tid);
            QVERIFY(waitEvent(QStringLiteral("the seed without file 2"), [&] {
                const TorrentSnapshot s = r.a.be->snapshot(r.tid);
                return s.checksDone > checks && s.checkPpm < 0 && s.have.count(true) > 0 && s.have.count(true) < s.numPieces;
            }, 30000));
            qInfo() << "the seed has" << r.a.be->snapshot(r.tid).have.count(true) << "of" << r.a.be->snapshot(r.tid).numPieces << "pieces";
        }
        const bool window = is("held") || is("giving");
        const QString id = r.start(r.magnet(), window);   // not from a window: the policy, a new name
        QVERIFY(r.peer(r.tid));
        const QString renamed = r.inTorrent(1, kTorrentName + QStringLiteral(" (2)"));
        if (window) {
            QVERIFY2(r.waitAsks(id), qPrintable(r.row(id)));
            if (is("giving")) r.env.engine->answerExisting(id, int(IfExists::NewName));   // the look runs, the names go next
        } else if (is("rightAfter") || is("rightAfterLate") || is("lateNotOurs")) {
            QVERIFY(waitEvent(QStringLiteral("names given"), [&] { return r.b.be->snapshot(r.tid).hasMetadata && !r.b.be->namesWait(r.tid); }, 60000));
        } else if (is("young")) {
            QVERIFY(waitEvent(QStringLiteral("a file under its new name"), [&] { return QFileInfo::exists(renamed) || QFileInfo::exists(r.inTorrent(0, kTorrentName + QStringLiteral(" (2)"))); }, 60000));
        } else {
            QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        }
        std::unique_ptr<BtNode> nb;
        if (is("afterRestart")) {
            QTest::qWait(1500);
            r.env.engineDown(true);
            r.b.plugin.reset();
            nb = std::make_unique<BtNode>(r.env.root + QStringLiteral("/nodeB"));
            nb->plugin->start();
            r.env.engineUp(nb->be, nb->plugin.get());
            QVERIFY(waitEvent(QStringLiteral("torrent in the session"), [&] { return nb->be->torrents().contains(r.tid); }, 30000));
            QTest::qWait(1000);
        }
        TorrentBackend *be = nb ? nb->be : r.b.be;
        // [own2-612] a file libtorrent has written into (rightAfterLate), or one it has not (lateNotOurs): what the backend
        // counts at the click (TorrentBackend::fileOrigins), with its path under the names given
        QString late;
        if (is("rightAfterLate") || is("lateNotOurs")) {
            const bool written = is("rightAfterLate");
            if (written) {
                QVERIFY(waitEvent(QStringLiteral("a file written"), [&] {
                    const TorrentBackend::FileOrigins fo = be->fileOrigins(r.tid);
                    for (qint64 w : fo.written)
                        if (w > 0) return true;
                    return false;
                }, 60000));
            } else {   // all the seed has
                QVERIFY(waitEvent(QStringLiteral("what the seed has"), [&] {
                    return be->snapshot(r.tid).have.count(true) >= r.a.be->snapshot(r.tid).have.count(true);
                }, 60000));
            }
            const TorrentBackend::FileOrigins fo = be->fileOrigins(r.tid);
            const TorrentSnapshot sn = be->snapshot(r.tid);
            const auto at = [&](int i) { return QDir::cleanPath(QDir(sn.savePath).filePath(sn.files.at(i).path)); };
            if (written) {
                for (int i = 0; i < sn.files.size() && late.isEmpty(); ++i)
                    if (fo.written.value(i) > 0 && !QFileInfo::exists(at(i))) late = at(i);
                for (int i = 0; i < sn.files.size() && late.isEmpty(); ++i)
                    if (fo.written.value(i) > 0) late = at(i);
            } else {
                // (libtorrent may have made file 2 at its size, only zeros: the look takes that one as its own)
                QVERIFY2(fo.written.value(0) > 0 && fo.written.value(2) == 0, qPrintable(r.row(id)));
                late = at(2);
            }
            QVERIFY2(!late.isEmpty(), "nothing written");
            qInfo() << moment << "the late file:" << late << "written at the click:" << fo.written;
        }
        qInfo() << moment << "deleted at:" << r.row(id);
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(id, FileRemoval::Delete);
        QVERIFY(waitEvent(QStringLiteral("deleted"), [&] { return !deleted.isEmpty(); }, 60000));
        QVERIFY(waitEvent(QStringLiteral("torrent gone"), [&] { return !be->torrents().contains(r.tid); }, 30000));
        QStringList expected = userOnly;
        if (is("rightAfterLate")) {   // as libtorrent's last write of a file it was writing, before the engine heard it left
            QDir().mkpath(QFileInfo(late).absolutePath());
            writeFile(late, QByteArray(1000, 'x'));
            QVERIFY2(waitEvent(QStringLiteral("the late file gone"), [&] { return !QFileInfo::exists(late); }, 15000), "a file it wrote stayed");
        } else if (is("lateNotOurs")) {   // [own2-612] one libtorrent never wrote (the word counts nothing of it): it stays
            QDir().mkpath(QFileInfo(late).absolutePath());
            const QByteArray users = randomBytes(1000, 8031);
            writeFile(late, users);
            QTest::qWait(6000);   // (the engine hears that the torrent left 4 s later, then the second look)
            QCOMPARE(readFile(late), users);
            for (QString rel = QDir(r.inc).relativeFilePath(late); !rel.isEmpty() && rel != QLatin1String(".");) {
                expected << (rel == QDir(r.inc).relativeFilePath(late) ? rel + QStringLiteral(" 1000") : rel + QLatin1Char('/'));
                const int cut = rel.lastIndexOf(QLatin1Char('/'));
                rel = cut < 0 ? QString() : rel.left(cut);
            }
        }
        QTest::qWait(1500);
        qInfo() << moment << "deleted" << deleted.first().at(3).toStringList().size() << "failed" << deleted.first().at(4).toStringList();
        mine.verifySame();
        const QStringList left = entriesUnder(r.inc);
        QCOMPARE(QSet<QString>(left.cbegin(), left.cend()), QSet<QString>(expected.cbegin(), expected.cend()));
        r.env.engineDown(true);
    }

    void ownClaimSameSize()
    {
        Rig r(QStringLiteral("exist2_ownclaim"));
        QVERIFY(r.up());
        const QString id = r.start(r.magnet({0}), true);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        QTest::qWait(1500);
        r.env.engine->removeDownload(id, FileRemoval::Keep);
        QVERIFY(waitEvent(QStringLiteral("row gone"), [&] { return r.env.engine->transfer(id).id.isEmpty(); }, 10000));
        QTest::qWait(1000);
        // the user puts a file of their own there (a copy that keeps its old time), of the same size
        QFile::remove(r.inTorrent(0));
        UserFile mine;
        mine.put(r.inTorrent(0), randomBytes(kSizes.at(0), 8004));
        const QString id2 = r.start(r.magnet(), true);
        QVERIFY(r.peer(r.tid));
        const bool asked = waitEvent(QStringLiteral("complete or asked"), [&] {
            const TransferInfo t = r.env.engine->transfer(id2);
            return t.state == TransferState::Completed || t.existWait == 2;
        }, 120000);
        qInfo() << "second start:" << r.row(id2);
        mine.verifySame();
        QVERIFY(asked);
        QCOMPARE(r.env.engine->transfer(id2).existWait, 2);   // the user's file: the question
        QCOMPARE(r.env.engine->transfer(id2).existFiles, QStringList({kTorrentName + QLatin1Char('/') + kFiles.at(0)}));
    }

    // what Shared Files > Other Files Of This Torrent... asks for: file 0 is the library's (shown as here), file 1 is ticked
    // newly and a file of the user's is at its path
    void otherFilesMine()
    {
        Rig r(QStringLiteral("exist2_otherfiles"));
        UserFile here;   // the torrent's own data, listed by the library
        here.put(r.inTorrent(0), r.data.at(0));
        UserFile mine;
        mine.put(r.inTorrent(1), randomBytes(kSizes.at(1), 8010));
        QVERIFY(r.up());
        DownloadRequest q = r.magnet({0, 1});
#ifdef MX_REQUEST_MINE_FILES
        q.ifExists = int(IfExists::Ask);   // as SharedPage::otherTorrentFiles
        q.mineFiles = {0};
#else
        q.ifExists = int(IfExists::UseMine);   // as SharedPage::otherTorrentFiles of 6.12 before the review
#endif
        const QString id = r.env.engine->download(q);
        QVERIFY(r.peer(r.tid));
        const bool asked = waitEvent(QStringLiteral("complete or asked"), [&] {
            const TransferInfo t = r.env.engine->transfer(id);
            return t.state == TransferState::Completed || t.existWait == 2;
        }, 120000);
        qInfo() << "asked:" << (r.found ? r.found->size() : -1) << r.row(id);
        mine.verifySame();
        here.verifySame();
        QVERIFY(asked);
        QCOMPARE(r.env.engine->transfer(id).existWait, 2);
        QCOMPARE(r.env.engine->transfer(id).existFiles, QStringList({kTorrentName + QLatin1Char('/') + kFiles.at(1)}));   // not file 0
        r.env.engine->answerExisting(id, int(IfExists::NewName));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        mine.verifySame();
        QCOMPARE(readFile(r.inTorrent(1, kTorrentName + QStringLiteral(" (2)"))), r.data.at(1));
    }
};

int main(int argc, char **argv)
{
    if (argc >= 5 && std::strcmp(argv[1], "--kill-child") == 0) {
        QCoreApplication app(argc, argv);
        registerMetaTypes();
        return killChildMain(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]), QString::fromLocal8Bit(argv[4]));
    }
    QCoreApplication app(argc, argv);
    TestExist2 tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "tst_engine_exist2.moc"

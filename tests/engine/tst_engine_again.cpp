// SPDX-License-Identifier: GPL-3.0-or-later
// [mine-614] A torrent added again while it seeds without its row, with only a new file ticked (the real BitTorrent
// plugin on 127.0.0.1, the library sharing the incoming folder). Generated content, invented names.
//   againSeedsAndShares  files 0 and 1 complete from an earlier download of it, shared, its row removed keeping its files
//                        (it seeds them without a row); then the same .torrent again with file 2 ticked, from the window
//                        (ask: the file choice comes first) or with its files given (direct). Measured while file 2
//                        downloads: are files 0 and 1 held from the library (busy), their priority in the session, what
//                        the BitTorrent column says of them, and whether a third node that knows only this one gets
//                        file 0 from it (does the torrent still offer the pieces it had). rowKept: its row stays and
//                        Select Files... ticks file 2 as well.
//                        Red before mine-614: direct and rowKept (the torrent was paused for good, "no longer shared",
//                        when its files were held for the download: file 2 never came; since 6.11), ask (the column said
//                        "seeding of shared files is off" for file 0, which the torrent serves)
//   unwantedCompleteStops [mine-614b] a file it does not want but has whole: unsharing it (the file, its folder,
//                        BitTorrent off for its folder) stops the torrent, with its row and without; shared again, on
//   rev2UnshareRule      the reviewer's rows (rev2-m614-rows): during, untick, after
//   rev2RuleDuring       the reviewer's rows (rev2-m614b-rows): file 0 taken out by a rule while file 2 downloads (a
//                        pattern, its folder excluded, BitTorrent off for it, the incoming folder not shared, the types):
//                        stopped within seconds, nothing of file 0 served, the rule undone: it completes
//   rev2RuleBeforeFinish the reviewer's rows: a rule in place before the download completes; documents today's
//                        behaviour ([owner's call, 6.14]: a pattern does not stop the torrent, BitTorrent off does)
//   rev2PauseThenShare   the reviewer's row: stopped by an unshare, paused by the user, shared again: it stays paused
//   unshareRestart       [mine-614b] the rule across a stop of the program: during the download, and while closed
//   unshareRule          [mine-614b] a finished row downloads again (Select Files... ticks file 2): unsharing file 0
//                        during the download stops it at once (and after the end, and with file 2 unticked again); a
//                        third node gets nothing of file 0; shared again, the download goes on and completes
//   heldUntilRead        [mine-614i] Verify File repairs a shared file of a finished torrent: at the completion the file
//                        is hidden until read again, and its reading is held up past the hold of mine-614b (a scan
//                        after the release): never "no longer shared", it seeds on once read.
//                        Red before mine-614i: stopped about 3 s after the completion
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QElapsedTimer>
#include <QtCore/QScopeGuard>
#include <QtCore/QFileInfo>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/torrent_info.hpp>

#include "bt_node.h"
#include "core/library.h"
#include "engine_env.h"
#include "mx/publish_info.h"
#include "torrent_files.h"

using namespace mx;
using namespace mx::etest;

namespace {

const QString kPack = QStringLiteral("Sample Again Pack");

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size()) qWarning("cannot write %s", qPrintable(path));
}

QByteArray makeTorrent(const QString &folder)
{
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(folder).toStdString()), 16384, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(folder).absolutePath()).toStdString());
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

SharedFile sharedOf(const QString &path)
{
    SharedFile s;
    s.path = path;
    s.name = QFileInfo(path).fileName();
    s.size = QFileInfo(path).size();
    s.mtime = QFileInfo(path).lastModified();
    return s;
}

QString prios(const TorrentSnapshot &sn)
{
    QStringList l;
    for (const TorrentFile &f : sn.files) l << QString::number(f.priority);
    return l.join(QLatin1Char(','));
}

// [tests-614] a second seed of the same files, for the end of a download that ran again after a stop: libtorrent calls a
// peer it was connected to again only after its min_reconnect_time (60 s), so with node A alone the rest came about 50 s
// later. What these rows prove there, that the download goes on and completes, does not need node A itself
bool secondSeed(BtNode &n, const QByteArray &tor, const QString &seedRoot, const QString &tid)
{
    if (!n.start()) return false;
    QString err;
    if (n.be->addTorrent(QString(), tor, seedRoot, false, {}, &err) != tid) return false;
    return QTest::qWaitFor([&] { return n.be->snapshot(tid).finished; }, 60000);
}

} // namespace

class TstEngineAgain : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        qputenv("MX_PORT_MAPPING", "0");
        registerMetaTypes();
    }

    void againSeedsAndShares_data()
    {
        QTest::addColumn<bool>("ask");
        QTest::addColumn<bool>("keepRow");
        QTest::newRow("ask") << true << false;
        QTest::newRow("direct") << false << false;
        QTest::newRow("rowKept") << false << true;   // its row stays, finished: Select Files... ticks file 2 as well
    }
    void againSeedsAndShares()
    {
        QFETCH(bool, ask);
        QFETCH(bool, keepRow);
        Env env(QStringLiteral("again-") + QLatin1String(QTest::currentDataTag()), true);
        env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        BtNode a(env.root + QStringLiteral("/nodeA"));
        QVERIFY(a.start());
        // three files: 0 and 1 of 2 MB, 2 of 3 MB (it takes a while at 96 KB/s)
        const QString seed = env.root + QStringLiteral("/seed/") + kPack;
        QStringList names;
        QList<QByteArray> data;
        for (int i = 0; i < 3; ++i) {
            names << QStringLiteral("Sample Again %1.bin").arg(i + 1);
            data << randomBytes((i < 2 ? 2 : 3) * 1024 * 1024 + 7919 * i, quint32(6140 + i));
            writeFile(seed + QLatin1Char('/') + names.last(), data.last());
        }
        const QByteArray tor = makeTorrent(seed);
        const QString tid = idOf(tor);
        const QString torrentFile = env.root + QStringLiteral("/torrents/again.torrent");
        writeFile(torrentFile, tor);
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
        QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 60000));
        BtNode b(env.root + QStringLiteral("/nodeB"), true, env.library.get());
        QVERIFY(b.start());
        env.engineUp(b.be, b.plugin.get());
        struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
        Library *lib = env.library.get();
        QObject::connect(lib, &Library::sharedFilesUpdated, b.plugin.get(), [&b](const QList<SharedFile> &l) { b.plugin->setSharedFiles(l); });
        const QString folder = env.root + QStringLiteral("/incoming/") + kPack;
        auto path = [&](int i) { return folder + QLatin1Char('/') + names.at(i); };

        // the earlier download: files 0 and 1, complete, shared
        DownloadRequest r1;
        r1.uri = torrentFile;
        r1.wantedFiles = {0, 1};
        const QString id1 = env.engine->download(r1);
        QVERIFY(!id1.isEmpty());
        int tick = 0;
        QVERIFY2(QTest::qWaitFor([&] {
                     if (tick++ % 100 == 0 && b.be->torrents().contains(tid)) b.ctl->addPeer(tid, a.endpoint());
                     return env.info(id1).state == TransferState::Completed;
                 }, 120000),
                 qPrintable(env.info(id1).statusText));
        SharedFile sf;
        QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), &sf) && sf.hashed && lib->sharedFileAt(path(1), &sf) && sf.hashed; }, 60000));
        const QDateTime t0 = QFileInfo(path(0)).lastModified();
        b.plugin->setSharedFiles(lib->files());   // as the core gives the library's list to the networks
        QVERIFY2(lib->files().size() >= 2, qPrintable(QString::number(lib->files().size())));
        if (!keepRow) {
            env.engine->removeDownload(id1, FileRemoval::Keep);
            QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).noRow; }, 20000));
        }
        QTest::qWait(1000);
        qInfo("without its row: %s; priorities %s; file 0 busy %d; BitTorrent column: state %d reason %d", qPrintable(QString(b.be->snapshot(tid).paused ? "paused" : "runs")),
              qPrintable(prios(b.be->snapshot(tid))), int(lib->isBusy(path(0))), int(b.plugin->publishInfo(sharedOf(path(0))).state),
              int(b.plugin->publishInfo(sharedOf(path(0))).reason));
        QSignalSpy hashed(lib, &Library::fileHashed);

        // again, with file 2 ticked; B fetches slowly (96 KB/s)
        b.ctl->setRateLimits(96 * 1024, 0);
        DownloadRequest r2;
        r2.uri = torrentFile;
        if (ask) r2.askFiles = true;
        else r2.wantedFiles = {2};
        QSignalSpy asked(env.engine.get(), &TransferService::filesToChoose);
        // rowKept: Select Files... on the finished row, file 2 ticked as well
        const QString id2 = keepRow ? id1 : env.engine->download(r2);
        if (keepRow) env.engine->setWantedFiles(id1, {0, 1, 2});
        QVERIFY(!id2.isEmpty());
        QCOMPARE(id2 == id1, keepRow);
        QElapsedTimer c;
        c.start();
        QString busyFrom, busyTo, prioZeroAt, offAt, lastState;
        QStringList timeline;   // every change of: paused, priorities, busy, the BitTorrent column of file 0
        auto look = [&](const char *phase) {
            {
                const TorrentSnapshot sn = b.be->snapshot(tid);
                const PublishInfo pi = b.plugin->publishInfo(sharedOf(path(0)));
                const QString now = QStringLiteral("paused %1 prio %2 busy %3 listed %7 col %4/%5 notSeeding '%6' file 2 busy %8 listed %9")
                                        .arg(int(sn.paused)).arg(prios(sn)).arg(int(lib->isBusy(path(0))))
                                        .arg(int(pi.state)).arg(int(pi.reason)).arg(sn.notSeeding).arg(int(lib->sharedFileAt(path(0), nullptr)))
                                        .arg(int(lib->isBusy(path(2)))).arg(int(lib->sharedFileAt(path(2), nullptr)));
                if (now != lastState) {
                    lastState = now;
                    timeline << QStringLiteral("%1 %2 ms: %3").arg(QLatin1String(phase)).arg(c.elapsed()).arg(now);
                }
            }
            // held from the networks' list: busy (the download may write it) or withheld (a running download's file)
            const bool busy = !lib->sharedFileAt(path(0), nullptr) || !lib->sharedFileAt(path(1), nullptr);
            const QString at = QStringLiteral("%1 %2 ms").arg(QLatin1String(phase)).arg(c.elapsed());
            if (busy && busyFrom.isEmpty()) busyFrom = at;
            if (!busy && !busyFrom.isEmpty() && busyTo.isEmpty()) busyTo = at;
            const TorrentSnapshot sn = b.be->snapshot(tid);
            if (prioZeroAt.isEmpty() && sn.files.size() == 3 && (sn.files.at(0).priority <= 0 || sn.files.at(1).priority <= 0))
                prioZeroAt = at + QStringLiteral(" (") + prios(sn) + QLatin1Char(')');
            const PublishInfo pi = b.plugin->publishInfo(sharedOf(path(0)));
            if (offAt.isEmpty() && pi.state != PublishState::Confirmed && pi.state != PublishState::Waiting && pi.state != PublishState::NotKnown)
                offAt = at + QStringLiteral(" (state %1 reason %2)").arg(int(pi.state)).arg(int(pi.reason));
        };
        if (ask) {
            QVERIFY(QTest::qWaitFor([&] { look("asking"); return !asked.isEmpty(); }, 30000));
            const qint64 e = c.elapsed();
            while (c.elapsed() < e + 3000) { look("asking"); QTest::qWait(20); }   // the user takes 3 s
            env.engine->setWantedFiles(id2, {2});
        }
        b.ctl->addPeer(tid, a.endpoint());
        const bool moves = QTest::qWaitFor([&] { look("running"); return b.be->snapshot(tid).files.value(2).done > 256 * 1024; }, 60000);
        if (!moves) qInfo("file 2 does not come: %s", qPrintable(timeline.join(QStringLiteral("; "))));
        QVERIFY2(moves, qPrintable(env.info(id2).statusText));
        const TorrentSnapshot mid = b.be->snapshot(tid);
        qInfo("while file 2 downloads (%lld of %lld): priorities %s, have %lld of %lld pieces, row %s", mid.files.value(2).done, qint64(data.at(2).size()),
              qPrintable(prios(mid)), qint64(mid.have.count(true)), qint64(mid.have.size()), qPrintable(env.info(id2).statusText));

        // a third node that knows only B asks for file 0
        BtNode cnode(env.root + QStringLiteral("/nodeC"));
        QVERIFY(cnode.start());
        QCOMPARE(cnode.be->addTorrent(QString(), tor, env.root + QStringLiteral("/leech"), false, {0}, &err), tid);
        const QString leech0 = env.root + QStringLiteral("/leech/") + kPack + QLatin1Char('/') + names.at(0);
        int t2 = 0;
        const bool served = QTest::qWaitFor([&] {
            look("served?");
            if (t2++ % 100 == 0) cnode.ctl->addPeer(tid, b.endpoint());   // only node B
            return QFileInfo(leech0).size() == data.at(0).size() && cnode.be->snapshot(tid).files.value(0).done == data.at(0).size();
        }, 40000);
        const qint64 got = cnode.be->snapshot(tid).files.value(0).done;
        b.ctl->setRateLimits(0, 0);
        const bool done = QTest::qWaitFor([&] { look("to the end"); return env.info(id2).state == TransferState::Completed; }, 120000);
        const qint64 e2 = c.elapsed();
        while (c.elapsed() < e2 + 3000) { look("after"); QTest::qWait(20); }
        // file 0 back in the list the library gives the networks: what the BitTorrent column says of it now
        SharedFile back;
        const bool listed = QTest::qWaitFor([&] {
            look("after");
            return lib->sharedFileAt(path(0), &back) && back.hashed && b.plugin->publishInfo(sharedOf(path(0))).state != PublishState::NotKnown;
        }, 20000);
        const PublishInfo endInfo = b.plugin->publishInfo(sharedOf(path(0)));
        qInfo("after the download (%s): file 0 listed %d, BitTorrent column state %d reason %d", QTest::currentDataTag(), int(listed), int(endInfo.state),
              int(endInfo.reason));
        const TorrentSnapshot end = b.be->snapshot(tid);
        qInfo("again (%s): file 0/1 out of the networks' list from %s to %s; a priority 0 at %s; BitTorrent column not confirmed at %s; third node got %lld of %lld bytes of "
              "file 0 (%s); done %d; at the end priorities %s, have %lld of %lld; file 0 announced as hashed %d times; file 0 time kept %d",
              QTest::currentDataTag(), qPrintable(busyFrom), qPrintable(busyTo), qPrintable(prioZeroAt), qPrintable(offAt), got, qint64(data.at(0).size()),
              served ? "served" : "NOT served", int(done), qPrintable(prios(end)), qint64(end.have.count(true)), qint64(end.have.size()),
              int(std::count_if(hashed.cbegin(), hashed.cend(), [&](const QList<QVariant> &a) { return a.value(0).value<SharedFile>().path == path(0); })),
              int(QFileInfo(path(0)).lastModified() == t0));
        qInfo("timeline: %s", qPrintable(timeline.join(QStringLiteral("; "))));
        QVERIFY(done);
        // [mine-614b] no stop on the way: a file held for the download (or let go a moment ago, not listed again yet) is
        // not unshared (before: in "direct" the row went "Complete, not seeding: no longer shared" for a few seconds at
        // the end, until the library listed the files it let go again)
        QVERIFY2(!timeline.join(QLatin1Char(';')).contains(QStringLiteral("notSeeding 'no longer")), qPrintable(timeline.join(QStringLiteral("; "))));
        // the torrent keeps offering what it had: a third node gets file 0 from it alone
        QVERIFY2(served, qPrintable(QStringLiteral("%1 of %2").arg(got).arg(data.at(0).size())));
        // the column says so when file 0 is in the list again (before: "seeding of shared files is off" for a file the
        // torrent has but does not want)
        QVERIFY(listed);
        QCOMPARE(endInfo.reason, PublishReason::BtOwnTorrent);
        QVERIFY(endInfo.state != PublishState::Off && endInfo.state != PublishState::NotPossible);
        // [mine-614] finding 1, as it is today (the owner decides): the files it had are held from the library (not shared
        // on the other networks) from the moment it is added again until the download is complete
        // Select Files... on its finished row (rowKept): they stay in the list meanwhile (6.12 too)
        if (keepRow) QVERIFY(busyFrom.isEmpty());
        else QVERIFY(!busyFrom.isEmpty() && !busyTo.isEmpty());
        // (unchanged size and time: the library takes its hashes from its cache when it lists it again, the log says
        // "N from cache, 0 to hash"; fileHashed then is that answer, not a reading)
        QCOMPARE(QFileInfo(path(0)).lastModified(), t0);
        QCOMPARE(readFile(path(0)), data.at(0));
        QCOMPARE(readFile(path(1)), data.at(1));
        QCOMPARE(readFile(path(2)), data.at(2));
    }

    // [mine-614b] a file the torrent does not want but has whole (unticked after it was complete) is served: unsharing
    // it (the file, its folder, BitTorrent off for its folder) stops the torrent, with its row and without it, as for a
    // wanted file; shared again, it goes on. Red before mine-614b: the torrent went on serving it
    void unwantedCompleteStops_data()
    {
        QTest::addColumn<bool>("rowless");
        QTest::addColumn<int>("how");   // 0 the file, 1 its folder, 2 BitTorrent off for its folder
        for (const bool rowless : {false, true})
            for (int how = 0; how < 3; ++how)
                QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(rowless ? QStringLiteral("rowless") : QStringLiteral("row"),
                                                                     how == 0 ? QStringLiteral("file") : how == 1 ? QStringLiteral("folder") : QStringLiteral("btOff"))))
                    << rowless << how;
    }
    void unwantedCompleteStops()
    {
        QFETCH(bool, rowless);
        QFETCH(int, how);
        Env env(QStringLiteral("held-") + QLatin1String(QTest::currentDataTag()), true);
        env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        BtNode a(env.root + QStringLiteral("/nodeA"));
        QVERIFY(a.start());
        const QString pack = QStringLiteral("Sample Held Pack");
        const QString seed = env.root + QStringLiteral("/seed/") + pack;
        const QStringList rel{QStringLiteral("a/Held 1.bin"), QStringLiteral("b/Held 2.bin")};   // each in a folder of its own
        for (int i = 0; i < 2; ++i) writeFile(seed + QLatin1Char('/') + rel.at(i), randomBytes(1024 * 1024 + 4099 * i, quint32(6150 + i)));
        const QByteArray tor = makeTorrent(seed);
        const QString tid = idOf(tor);
        const QString torrentFile = env.root + QStringLiteral("/torrents/held.torrent");
        writeFile(torrentFile, tor);
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
        QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 60000));
        BtNode b(env.root + QStringLiteral("/nodeB"), false, env.library.get());
        QVERIFY(b.start());
        env.engineUp(b.be, b.plugin.get());
        struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
        Library *lib = env.library.get();
        QObject::connect(lib, &Library::sharedFilesUpdated, b.plugin.get(), [&b](const QList<SharedFile> &l) { b.plugin->setSharedFiles(l); });
        const QString folder = env.root + QStringLiteral("/incoming/") + pack;
        const QString p0 = folder + QLatin1Char('/') + rel.at(0), p1 = folder + QLatin1Char('/') + rel.at(1);
        DownloadRequest r;
        r.uri = torrentFile;
        r.wantedFiles = {0, 1};
        const QString id = env.engine->download(r);
        QVERIFY(!id.isEmpty());
        int tick = 0;
        QVERIFY2(QTest::qWaitFor([&] {
                     if (tick++ % 100 == 0 && b.be->torrents().contains(tid)) b.ctl->addPeer(tid, a.endpoint());
                     return env.info(id).state == TransferState::Completed;
                 }, 120000),
                 qPrintable(env.info(id).statusText));
        SharedFile sf;
        QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(p0, &sf) && sf.hashed && lib->sharedFileAt(p1, &sf) && sf.hashed; }, 60000));
        b.plugin->setSharedFiles(lib->files());
        // Select Files...: file 0 unticked, it stays on the disk, complete; the torrent has it whole
        env.engine->setWantedFiles(id, {1});
        QVERIFY(QTest::qWaitFor([&] {
            const TorrentSnapshot sn = b.be->snapshot(tid);
            return sn.files.size() == 2 && sn.files.at(0).priority == 0 && sn.files.at(0).done == sn.files.at(0).size;
        }, 20000));
        QVERIFY(QFileInfo::exists(p0));
        if (rowless) {
            env.engine->removeDownload(id, FileRemoval::Keep);
            QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).noRow; }, 20000));
        }
        auto runs = [&] {
            const TorrentSnapshot sn = b.be->snapshot(tid);
            return !sn.paused && sn.notSeeding.isEmpty();
        };
        QTest::qWait(1500);
        QVERIFY2(runs(), qPrintable(b.be->snapshot(tid).notSeeding));
        const QString folderA = QFileInfo(p0).absolutePath();
        if (how == 0) lib->unshareFile(p0);
        else if (how == 1) lib->excludeFolder(folderA, true);
        else lib->setFolderNet({folderA}, Net::BitTorrent, false);
        const bool stopped = QTest::qWaitFor([&] {
            const TorrentSnapshot sn = b.be->snapshot(tid);
            return sn.paused && !sn.notSeeding.isEmpty();
        }, 30000);
        const TorrentSnapshot st = b.be->snapshot(tid);
        const PublishInfo other = b.plugin->publishInfo(sharedOf(p1));
        qInfo("%s: stopped %d (paused %d, '%s'), the column of the wanted file: state %d reason %d", QTest::currentDataTag(), int(stopped),
              int(st.paused), qPrintable(st.notSeeding), int(other.state), int(other.reason));
        QVERIFY2(stopped, "the torrent goes on serving a file the user unshared");
        // the words, as for a wanted file of it: the other file's column names this one
        QCOMPARE(other.state, PublishState::NotPossible);
        QCOMPARE(other.reason, how == 2 ? PublishReason::BtOtherFileFolderOff : PublishReason::BtOtherFileUnshared);
        if (how == 0) lib->reshareFile(p0);
        else if (how == 1) lib->excludeFolder(folderA, false);
        else lib->setFolderNet({folderA}, Net::BitTorrent, true);
        QVERIFY2(QTest::qWaitFor(runs, 60000), qPrintable(b.be->snapshot(tid).notSeeding));
    }

    // [mine-614b] the rule while a finished row downloads again (Select Files... ticks file 2): a file it shared that the
    // user unshares stops it at once (during), as after the end (after) and when file 2 is unticked again (untick); a
    // third node that knows only B gets nothing of it. Shared again during the download, the download goes on and
    // completes. Red before mine-614b: during (mine-614 cleared the noted files: never stopped, file 0 served for good)
    void unshareRule_data()
    {
        QTest::addColumn<int>("when");   // 0 during, 1 after, 2 untick
        QTest::newRow("during") << 0;
        QTest::newRow("after") << 1;
        QTest::newRow("untick") << 2;
    }
    void unshareRule()
    {
        QFETCH(int, when);
        Env env(QStringLiteral("rule-") + QLatin1String(QTest::currentDataTag()), true);
        env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        BtNode a(env.root + QStringLiteral("/nodeA"));
        QVERIFY(a.start());
        const QString seed = env.root + QStringLiteral("/seed/") + kPack;
        QStringList names;
        QList<QByteArray> data;
        for (int i = 0; i < 3; ++i) {
            names << QStringLiteral("Sample Rule %1.bin").arg(i + 1);
            data << randomBytes((i < 2 ? 2 : 3) * 1024 * 1024 + 7919 * i, quint32(6160 + i));
            writeFile(seed + QLatin1Char('/') + names.last(), data.last());
        }
        const QByteArray tor = makeTorrent(seed);
        const QString tid = idOf(tor);
        const QString torrentFile = env.root + QStringLiteral("/torrents/rule.torrent");
        writeFile(torrentFile, tor);
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
        QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 60000));
        BtNode b(env.root + QStringLiteral("/nodeB"), true, env.library.get());
        QVERIFY(b.start());
        env.engineUp(b.be, b.plugin.get());
        struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
        Library *lib = env.library.get();
        QObject::connect(lib, &Library::sharedFilesUpdated, b.plugin.get(), [&b](const QList<SharedFile> &l) { b.plugin->setSharedFiles(l); });
        const QString folder = env.root + QStringLiteral("/incoming/") + kPack;
        auto path = [&](int i) { return folder + QLatin1Char('/') + names.at(i); };
        DownloadRequest r;
        r.uri = torrentFile;
        r.wantedFiles = {0, 1};
        const QString id = env.engine->download(r);
        QVERIFY(!id.isEmpty());
        int tick = 0;
        auto peerA = [&] { if (tick++ % 100 == 0 && b.be->torrents().contains(tid)) b.ctl->addPeer(tid, a.endpoint()); };
        QVERIFY2(QTest::qWaitFor([&] { peerA(); return env.info(id).state == TransferState::Completed; }, 120000), qPrintable(env.info(id).statusText));
        SharedFile sf;
        QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), &sf) && sf.hashed && lib->sharedFileAt(path(1), &sf) && sf.hashed; }, 60000));
        b.plugin->setSharedFiles(lib->files());
        QTest::qWait(1500);
        QVERIFY(!b.be->snapshot(tid).paused);
        // Select Files...: file 2 as well, slowly
        b.ctl->setRateLimits(96 * 1024, 0);
        env.engine->setWantedFiles(id, {0, 1, 2});
        QVERIFY(QTest::qWaitFor([&] { peerA(); return b.be->snapshot(tid).files.value(2).done > 256 * 1024; }, 60000));
        if (when == 1) {
            b.ctl->setRateLimits(0, 0);
            QVERIFY2(QTest::qWaitFor([&] { peerA(); return env.info(id).state == TransferState::Completed; }, 120000), qPrintable(env.info(id).statusText));
            QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), nullptr); }, 30000));
            QTest::qWait(2000);
            QVERIFY(!b.be->snapshot(tid).paused);
        } else if (when == 2) {
            env.engine->setWantedFiles(id, {0, 1});
            QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).files.value(2).priority == 0; }, 20000));
            QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), nullptr); }, 30000));
            QTest::qWait(2000);
        }
        lib->unshareFile(path(0));
        QElapsedTimer c;
        c.start();
        // finished: "Complete, not seeding: no longer shared"; while it downloads: stopped, and the row says why
        const bool stopped = QTest::qWaitFor([&] {
            const TorrentSnapshot sn = b.be->snapshot(tid);
            return sn.paused && (when == 0 ? env.info(id).statusText.contains(QStringLiteral("is no longer shared on BitTorrent"))
                                           : !sn.notSeeding.isEmpty());
        }, 20000);
        qInfo("%s: stopped %d after %lld ms ('%s'), the row: %s", QTest::currentDataTag(), int(stopped), c.elapsed(),
              qPrintable(b.be->snapshot(tid).notSeeding), qPrintable(env.info(id).statusText));
        QVERIFY2(stopped, "a file the user unshared is still offered");
        // a third node that knows only B: nothing of file 0
        BtNode cnode(env.root + QStringLiteral("/nodeC"));
        QVERIFY(cnode.start());
        QCOMPARE(cnode.be->addTorrent(QString(), tor, env.root + QStringLiteral("/leech"), false, {0}, &err), tid);
        for (int i = 0; i < 16; ++i) {
            if (i % 4 == 0) cnode.ctl->addPeer(tid, b.endpoint());
            QTest::qWait(500);
        }
        QCOMPARE(cnode.be->snapshot(tid).files.value(0).done, qint64(0));
        if (when != 0)
            return;
        // shared again: the download goes on and completes, and it seeds
        BtNode a2(env.root + QStringLiteral("/nodeA2"));
        QVERIFY(secondSeed(a2, tor, env.root + QStringLiteral("/seed"), tid));
        lib->reshareFile(path(0));
        b.ctl->setRateLimits(0, 0);
        QVERIFY2(QTest::qWaitFor([&] {
                     if (tick++ % 100 == 0 && b.be->torrents().contains(tid)) b.ctl->addPeer(tid, a2.endpoint());
                     return env.info(id).state == TransferState::Completed;
                 }, 120000), qPrintable(env.info(id).statusText));
        QVERIFY(QTest::qWaitFor([&] {
            const TorrentSnapshot sn = b.be->snapshot(tid);
            return !sn.paused && sn.notSeeding.isEmpty() && lib->sharedFileAt(path(0), nullptr);
        }, 30000));
        QCOMPARE(readFile(path(2)), data.at(2));
    }

    // [mine-614i] a file a download held and changed (its time, as a repair does) is hidden at the completion until it
    // is read again; held for as long (heldForDownload): the torrent is never stopped "no longer shared" for it, also
    // when the reading waits past a scan that started after the release (which ends mine-614b's hold). The reading is
    // held up by the gate (HashGate::hold: it waits with the file closed, a prompt one too)
    void heldUntilRead()
    {
        Env env(QStringLiteral("held-read"), true);
        env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        BtNode a(env.root + QStringLiteral("/nodeA"));
        QVERIFY(a.start());
        const QString seed = env.root + QStringLiteral("/seed/") + kPack;
        QStringList names;
        QList<QByteArray> data;
        for (int i = 0; i < 3; ++i) {
            names << QStringLiteral("Sample Held %1.bin").arg(i + 1);
            data << randomBytes((i < 2 ? 2 : 3) * 1024 * 1024 + 7919 * i, quint32(6260 + i));
            writeFile(seed + QLatin1Char('/') + names.last(), data.last());
        }
        const QByteArray tor = makeTorrent(seed);
        const QString tid = idOf(tor);
        const QString torrentFile = env.root + QStringLiteral("/torrents/held.torrent");
        writeFile(torrentFile, tor);
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
        QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 60000));
        BtNode b(env.root + QStringLiteral("/nodeB"), true, env.library.get());
        QVERIFY(b.start());
        env.engineUp(b.be, b.plugin.get());
        struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
        Library *lib = env.library.get();
        QObject::connect(lib, &Library::sharedFilesUpdated, b.plugin.get(), [&b](const QList<SharedFile> &l) { b.plugin->setSharedFiles(l); });
        const QString folder = env.root + QStringLiteral("/incoming/") + kPack;
        auto path = [&](int i) { return folder + QLatin1Char('/') + names.at(i); };
        auto listed = [&](int i) {
            SharedFile sf;
            return lib->sharedFileAt(path(i), &sf) && sf.hashed;
        };
        DownloadRequest r;
        r.uri = torrentFile;
        r.wantedFiles = {0, 1};
        const QString id = env.engine->download(r);
        QVERIFY(!id.isEmpty());
        int tick = 0;
        auto peerA = [&] { if (tick++ % 100 == 0 && b.be->torrents().contains(tid)) b.ctl->addPeer(tid, a.endpoint()); };
        QVERIFY2(QTest::qWaitFor([&] { peerA(); return env.info(id).state == TransferState::Completed; }, 120000), qPrintable(env.info(id).statusText));
        QVERIFY(QTest::qWaitFor([&] { return listed(0) && listed(1); }, 60000));
        b.plugin->setSharedFiles(lib->files());
        QTest::qWait(1500);
        QVERIFY(!b.be->snapshot(tid).paused);
        // a piece of file 0 goes bad on the disk (its time as it was: the library sees nothing); Verify File repairs it
        {
            const QDateTime was = QFileInfo(path(0)).lastModified();
            QFile f(path(0));
            QVERIFY(f.open(QIODevice::ReadWrite) && f.seek(100));
            f.write("XYZ");
            QVERIFY(f.setFileTime(was, QFileDevice::FileModificationTime));
        }
        const quint64 hold = lib->hashGate()->hold(path(0));   // its reading after the repair waits
        auto unhold = qScopeGuard([&] { lib->hashGate()->release(hold); });
        QSignalSpy scans(lib, &Library::scanListed);
        b.ctl->setRateLimits(1024, 0);   // the bad piece comes slowly until the check has said so
        QVERIFY(env.engine->verifyDownload(id));
        QVERIFY2(QTest::qWaitFor([&] { return env.info(id).state != TransferState::Completed; }, 60000), "the damage was not found");
        QVERIFY2(QTest::qWaitFor([&] { return !lib->sharedFileAt(path(0), nullptr); }, 20000), "file 0 is not held for the repair: the row tests nothing");
        b.ctl->setRateLimits(0, 0);
        QVERIFY2(QTest::qWaitFor([&] { peerA(); return env.info(id).state == TransferState::Completed; }, 120000), qPrintable(env.info(id).statusText));
        scans.clear();
        QStringList bad;
        auto look = [&](const QString &when) {
            const TorrentSnapshot sn = b.be->snapshot(tid);
            const QString row = env.info(id).statusText;
            if (sn.paused || !sn.notSeeding.isEmpty() || row.contains(QStringLiteral("no longer shared")))
                bad << QStringLiteral("%1: paused %2, '%3', the row: %4").arg(when).arg(int(sn.paused)).arg(sn.notSeeding, row);
        };
        QElapsedTimer c;
        c.start();
        bool everListed = false;
        while (c.elapsed() < 10000) {   // the scan the release asks for comes after 3 s, the lists after it
            look(QStringLiteral("held, %1 ms after the completion").arg(c.elapsed()));
            everListed = everListed || listed(0);
            QTest::qWait(50);
        }
        qInfo("10 s after the completion: %lld scan(s) listed the folder; file 0 listed %d, held %d; %lld stop(s) seen",
              qint64(scans.count()), int(everListed), int(lib->heldForDownload(path(0))), qint64(bad.size()));
        QVERIFY2(scans.count() >= 1, "no scan after the release: the row tests nothing");
        QVERIFY2(!everListed, "file 0 was read before the scan: the row tests nothing");
        lib->hashGate()->release(hold);
        unhold.dismiss();
        QVERIFY2(QTest::qWaitFor([&] { look(QStringLiteral("read")); return listed(0); }, 30000), "file 0 not listed once read");
        c.restart();
        while (c.elapsed() < 3000) {
            look(QStringLiteral("listed again"));
            QTest::qWait(50);
        }
        QVERIFY2(bad.isEmpty(), qPrintable(QStringLiteral("%1 times, first: %2").arg(bad.size()).arg(bad.value(0))));
        QCOMPARE(readFile(path(0)), data.at(0));
    }

    void rev2RuleDuring_data()
    {
        QTest::addColumn<int>("how");   // 0 a pattern, 1 its folder excluded, 2 BitTorrent off for it, 3 the incoming folder not shared, 4 types
        QTest::newRow("pattern") << 0;
        QTest::newRow("folderExcluded") << 1;
        QTest::newRow("btOff") << 2;
        QTest::newRow("incomingOff") << 3;
        QTest::newRow("typeRule") << 4;
    }
    void rev2RuleDuring()
    {
        QFETCH(int, how);
        const int when = 0;
        Env env(QStringLiteral("rev2-rule-") + QLatin1String(QTest::currentDataTag()), true);
        env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        BtNode a(env.root + QStringLiteral("/nodeA"));
        QVERIFY(a.start());
        const QString seed = env.root + QStringLiteral("/seed/") + kPack;
        QStringList names;
        QList<QByteArray> data;
        for (int i = 0; i < 3; ++i) {
            names << QStringLiteral("Sample Rule %1.bin").arg(i + 1);
            data << randomBytes((i < 2 ? 2 : 3) * 1024 * 1024 + 7919 * i, quint32(6160 + i));
            writeFile(seed + QLatin1Char('/') + names.last(), data.last());
        }
        const QByteArray tor = makeTorrent(seed);
        const QString tid = idOf(tor);
        const QString torrentFile = env.root + QStringLiteral("/torrents/rule.torrent");
        writeFile(torrentFile, tor);
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
        QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 60000));
        BtNode b(env.root + QStringLiteral("/nodeB"), true, env.library.get());
        QVERIFY(b.start());
        env.engineUp(b.be, b.plugin.get());
        struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
        Library *lib = env.library.get();
        QObject::connect(lib, &Library::sharedFilesUpdated, b.plugin.get(), [&b](const QList<SharedFile> &l) { b.plugin->setSharedFiles(l); });
        const QString folder = env.root + QStringLiteral("/incoming/") + kPack;
        auto path = [&](int i) { return folder + QLatin1Char('/') + names.at(i); };
        DownloadRequest r;
        r.uri = torrentFile;
        r.wantedFiles = {0, 1};
        const QString id = env.engine->download(r);
        QVERIFY(!id.isEmpty());
        int tick = 0;
        auto peerA = [&] { if (tick++ % 100 == 0 && b.be->torrents().contains(tid)) b.ctl->addPeer(tid, a.endpoint()); };
        QVERIFY2(QTest::qWaitFor([&] { peerA(); return env.info(id).state == TransferState::Completed; }, 120000), qPrintable(env.info(id).statusText));
        SharedFile sf;
        QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), &sf) && sf.hashed && lib->sharedFileAt(path(1), &sf) && sf.hashed; }, 60000));
        b.plugin->setSharedFiles(lib->files());
        QTest::qWait(1500);
        QVERIFY(!b.be->snapshot(tid).paused);
        // Select Files...: file 2 as well, slowly
        b.ctl->setRateLimits(96 * 1024, 0);
        env.engine->setWantedFiles(id, {0, 1, 2});
        QVERIFY(QTest::qWaitFor([&] { peerA(); return b.be->snapshot(tid).files.value(2).done > 256 * 1024; }, 60000));
        if (when == 1) {
            b.ctl->setRateLimits(0, 0);
            QVERIFY2(QTest::qWaitFor([&] { peerA(); return env.info(id).state == TransferState::Completed; }, 120000), qPrintable(env.info(id).statusText));
            QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), nullptr); }, 30000));
            QTest::qWait(2000);
            QVERIFY(!b.be->snapshot(tid).paused);
        } else if (when == 2) {
            env.engine->setWantedFiles(id, {0, 1});
            QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).files.value(2).priority == 0; }, 20000));
            QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), nullptr); }, 30000));
            QTest::qWait(2000);
        }
        const QStringList pats0 = env.settings.sl(keys::library::ExcludePatterns);
        if (how == 0) env.settings.setValue(QString(keys::library::ExcludePatterns), QStringList(pats0) << QStringLiteral("*Rule 1.bin"));
        else if (how == 1) lib->excludeFolder(folder, true);
        else if (how == 2) lib->setFolderNet({folder}, Net::BitTorrent, false);
        else if (how == 3) env.settings.setValue(QString(keys::transfers::ShareCompleted), false);
        else {
            env.settings.setValue(QString(keys::library::ShareUnlistedTypes), false);
            lib->setSharedTypes({QStringLiteral("audio")});
        }
        QElapsedTimer c;
        c.start();
        // finished: "Complete, not seeding: no longer shared"; while it downloads: stopped, and the row says why
        const bool stopped = QTest::qWaitFor([&] {
            const TorrentSnapshot sn = b.be->snapshot(tid);
            return sn.paused && env.info(id).statusText.startsWith(QStringLiteral("Stopped"));
        }, 20000);
        qInfo("%s: stopped %d after %lld ms ('%s'), the row: %s", QTest::currentDataTag(), int(stopped), c.elapsed(),
              qPrintable(b.be->snapshot(tid).notSeeding), qPrintable(env.info(id).statusText));
        QVERIFY2(stopped, "a file the user unshared is still offered");
        // a third node that knows only B: nothing of file 0
        BtNode cnode(env.root + QStringLiteral("/nodeC"));
        QVERIFY(cnode.start());
        QCOMPARE(cnode.be->addTorrent(QString(), tor, env.root + QStringLiteral("/leech"), false, {0}, &err), tid);
        for (int i = 0; i < 16; ++i) {
            if (i % 4 == 0) cnode.ctl->addPeer(tid, b.endpoint());
            QTest::qWait(500);
        }
        QCOMPARE(cnode.be->snapshot(tid).files.value(0).done, qint64(0));
        // shared again: the download goes on and completes, and it seeds
        BtNode a2(env.root + QStringLiteral("/nodeA2"));
        QVERIFY(secondSeed(a2, tor, env.root + QStringLiteral("/seed"), tid));
        if (how == 0) env.settings.setValue(QString(keys::library::ExcludePatterns), pats0);
        else if (how == 1) lib->excludeFolder(folder, false);
        else if (how == 2) lib->setFolderNet({folder}, Net::BitTorrent, true);
        else if (how == 3) env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        else {
            env.settings.setValue(QString(keys::library::ShareUnlistedTypes), true);
            lib->setSharedTypes(sharedTypeIds());
        }
        b.ctl->setRateLimits(0, 0);
        QVERIFY2(QTest::qWaitFor([&] {
                     if (tick++ % 100 == 0 && b.be->torrents().contains(tid)) b.ctl->addPeer(tid, a2.endpoint());
                     return env.info(id).state == TransferState::Completed;
                 }, 120000), qPrintable(env.info(id).statusText));
        QVERIFY(QTest::qWaitFor([&] {
            const TorrentSnapshot sn = b.be->snapshot(tid);
            return !sn.paused && sn.notSeeding.isEmpty() && lib->sharedFileAt(path(0), nullptr);
        }, 30000));
        QCOMPARE(readFile(path(2)), data.at(2));
    }

    void rev2RuleBeforeFinish_data()
    {
        QTest::addColumn<int>("how");   // 0 a pattern, 1 BitTorrent off for the incoming folder
        QTest::newRow("pattern") << 0;
        QTest::newRow("btOff") << 1;
    }
    // [rev2 mine-614b] a rule that excludes file 0 before the download completes: the file is never in the list, is it
    // seeded when the torrent is finished? As it is today (6.13 too): a pattern of "Never share files matching" does not
    // stop the torrent (the file was never noted as shared, so it is never "gone"): its row seeds it whole. BitTorrent
    // off for the folder does (G4: a finished torrent with a file in such a folder does not seed).
    // [owner's call, 6.14] the pattern row flips if excluded files are to stop the torrent
    void rev2RuleBeforeFinish()
    {
        QFETCH(int, how);
        Env env(QStringLiteral("rev2-before-") + QLatin1String(QTest::currentDataTag()), true);
        env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        BtNode a(env.root + QStringLiteral("/nodeA"));
        QVERIFY(a.start());
        const QString seed = env.root + QStringLiteral("/seed/") + kPack;
        QStringList names;
        QList<QByteArray> data;
        for (int i = 0; i < 3; ++i) {
            names << QStringLiteral("Sample Rule %1.bin").arg(i + 1);
            data << randomBytes((i < 2 ? 2 : 3) * 1024 * 1024 + 7919 * i, quint32(6160 + i));
            writeFile(seed + QLatin1Char('/') + names.last(), data.last());
        }
        const QByteArray tor = makeTorrent(seed);
        const QString tid = idOf(tor);
        const QString torrentFile = env.root + QStringLiteral("/torrents/rule.torrent");
        writeFile(torrentFile, tor);
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
        QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 60000));
        BtNode b(env.root + QStringLiteral("/nodeB"), true, env.library.get());
        QVERIFY(b.start());
        env.engineUp(b.be, b.plugin.get());
        struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
        Library *lib = env.library.get();
        QObject::connect(lib, &Library::sharedFilesUpdated, b.plugin.get(), [&b](const QList<SharedFile> &l) { b.plugin->setSharedFiles(l); });
        const QString folder = env.root + QStringLiteral("/incoming/") + kPack;
        auto path = [&](int i) { return folder + QLatin1Char('/') + names.at(i); };
        if (how == 0) env.settings.setValue(QString(keys::library::ExcludePatterns), QStringList(env.settings.sl(keys::library::ExcludePatterns)) << QStringLiteral("*Rule 1.bin"));
        else { QDir().mkpath(folder); lib->setFolderNet({env.root + QStringLiteral("/incoming")}, Net::BitTorrent, false); }
        QTest::qWait(3000);
        DownloadRequest r;
        r.uri = torrentFile;
        r.wantedFiles = {0, 1};
        const QString id = env.engine->download(r);
        QVERIFY(!id.isEmpty());
        int tick = 0;
        auto peerA = [&] { if (tick++ % 100 == 0 && b.be->torrents().contains(tid)) b.ctl->addPeer(tid, a.endpoint()); };
        QVERIFY2(QTest::qWaitFor([&] { peerA(); return env.info(id).state == TransferState::Completed; }, 120000), qPrintable(env.info(id).statusText));
        QTest::qWait(5000);
        const TorrentSnapshot sn = b.be->snapshot(tid);
        qInfo("rev2 %s: finished; paused %d notSeeding '%s' row '%s'; file 0 listed %d", QTest::currentDataTag(), int(sn.paused), qPrintable(sn.notSeeding),
              qPrintable(env.info(id).statusText), int(lib->sharedFileAt(path(0), nullptr)));
        BtNode cnode(env.root + QStringLiteral("/nodeC"));
        QVERIFY(cnode.start());
        QCOMPARE(cnode.be->addTorrent(QString(), tor, env.root + QStringLiteral("/leech"), false, {0}, &err), tid);
        for (int i = 0; i < 20; ++i) {
            if (i % 4 == 0) cnode.ctl->addPeer(tid, b.endpoint());
            QTest::qWait(500);
        }
        const qint64 got = cnode.be->snapshot(tid).files.value(0).done;
        qInfo("rev2 %s: a third node got %lld of %lld bytes of file 0", QTest::currentDataTag(), got, qint64(data.at(0).size()));
        if (how == 0) QCOMPARE(got, qint64(data.at(0).size()));   // [owner's call, 6.14] today: served whole
        else QCOMPARE(got, qint64(0));
    }

    void rev2PauseThenShare()
    {
        const int when = 0;
        Env env(QStringLiteral("rev2-pause"), true);
        env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        BtNode a(env.root + QStringLiteral("/nodeA"));
        QVERIFY(a.start());
        const QString seed = env.root + QStringLiteral("/seed/") + kPack;
        QStringList names;
        QList<QByteArray> data;
        for (int i = 0; i < 3; ++i) {
            names << QStringLiteral("Sample Rule %1.bin").arg(i + 1);
            data << randomBytes((i < 2 ? 2 : 3) * 1024 * 1024 + 7919 * i, quint32(6160 + i));
            writeFile(seed + QLatin1Char('/') + names.last(), data.last());
        }
        const QByteArray tor = makeTorrent(seed);
        const QString tid = idOf(tor);
        const QString torrentFile = env.root + QStringLiteral("/torrents/rule.torrent");
        writeFile(torrentFile, tor);
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
        QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 60000));
        BtNode b(env.root + QStringLiteral("/nodeB"), true, env.library.get());
        QVERIFY(b.start());
        env.engineUp(b.be, b.plugin.get());
        struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
        Library *lib = env.library.get();
        QObject::connect(lib, &Library::sharedFilesUpdated, b.plugin.get(), [&b](const QList<SharedFile> &l) { b.plugin->setSharedFiles(l); });
        const QString folder = env.root + QStringLiteral("/incoming/") + kPack;
        auto path = [&](int i) { return folder + QLatin1Char('/') + names.at(i); };
        DownloadRequest r;
        r.uri = torrentFile;
        r.wantedFiles = {0, 1};
        const QString id = env.engine->download(r);
        QVERIFY(!id.isEmpty());
        int tick = 0;
        auto peerA = [&] { if (tick++ % 100 == 0 && b.be->torrents().contains(tid)) b.ctl->addPeer(tid, a.endpoint()); };
        QVERIFY2(QTest::qWaitFor([&] { peerA(); return env.info(id).state == TransferState::Completed; }, 120000), qPrintable(env.info(id).statusText));
        SharedFile sf;
        QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), &sf) && sf.hashed && lib->sharedFileAt(path(1), &sf) && sf.hashed; }, 60000));
        b.plugin->setSharedFiles(lib->files());
        QTest::qWait(1500);
        QVERIFY(!b.be->snapshot(tid).paused);
        // Select Files...: file 2 as well, slowly
        b.ctl->setRateLimits(96 * 1024, 0);
        env.engine->setWantedFiles(id, {0, 1, 2});
        QVERIFY(QTest::qWaitFor([&] { peerA(); return b.be->snapshot(tid).files.value(2).done > 256 * 1024; }, 60000));
        if (when == 1) {
            b.ctl->setRateLimits(0, 0);
            QVERIFY2(QTest::qWaitFor([&] { peerA(); return env.info(id).state == TransferState::Completed; }, 120000), qPrintable(env.info(id).statusText));
            QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), nullptr); }, 30000));
            QTest::qWait(2000);
            QVERIFY(!b.be->snapshot(tid).paused);
        } else if (when == 2) {
            env.engine->setWantedFiles(id, {0, 1});
            QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).files.value(2).priority == 0; }, 20000));
            QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), nullptr); }, 30000));
            QTest::qWait(2000);
        }
        lib->unshareFile(path(0));
        QElapsedTimer c;
        c.start();
        // finished: "Complete, not seeding: no longer shared"; while it downloads: stopped, and the row says why
        const bool stopped = QTest::qWaitFor([&] {
            const TorrentSnapshot sn = b.be->snapshot(tid);
            return sn.paused && (when == 0 ? env.info(id).statusText.contains(QStringLiteral("is no longer shared on BitTorrent"))
                                           : !sn.notSeeding.isEmpty());
        }, 20000);
        qInfo("%s: stopped %d after %lld ms ('%s'), the row: %s", QTest::currentDataTag(), int(stopped), c.elapsed(),
              qPrintable(b.be->snapshot(tid).notSeeding), qPrintable(env.info(id).statusText));
        QVERIFY2(stopped, "a file the user unshared is still offered");
        // a third node that knows only B: nothing of file 0
        BtNode cnode(env.root + QStringLiteral("/nodeC"));
        QVERIFY(cnode.start());
        QCOMPARE(cnode.be->addTorrent(QString(), tor, env.root + QStringLiteral("/leech"), false, {0}, &err), tid);
        for (int i = 0; i < 16; ++i) {
            if (i % 4 == 0) cnode.ctl->addPeer(tid, b.endpoint());
            QTest::qWait(500);
        }
        QCOMPARE(cnode.be->snapshot(tid).files.value(0).done, qint64(0));
        // [rev2] the user pauses the stopped download, then (still unshared) resumes it: what the row says
        env.engine->pause(id);
        QTest::qWait(2000);
        env.engine->resume(id);
        QTest::qWait(3000);
        qInfo("rev2: resumed while file 0 is unshared: paused %d, row '%s'", int(b.be->snapshot(tid).paused), qPrintable(env.info(id).statusText));
        // the user pauses it again, then shares file 0 again: it must stay paused
        env.engine->pause(id);
        QVERIFY(QTest::qWaitFor([&] { return env.info(id).state == TransferState::Paused; }, 10000));
        QTest::qWait(2000);
        const qint64 had2 = b.be->snapshot(tid).files.value(2).done;
        lib->reshareFile(path(0));
        b.ctl->setRateLimits(0, 0);
        QElapsedTimer w;
        w.start();
        QString ranAt;
        while (w.elapsed() < 15000) {
            peerA();
            if (ranAt.isEmpty() && !b.be->snapshot(tid).paused) ranAt = QStringLiteral("%1 ms").arg(w.elapsed());
            QTest::qWait(50);
        }
        qInfo("rev2: paused by the user, file 0 shared again: the torrent ran at '%s'; file 2 %lld -> %lld bytes; row '%s' state %d",
              qPrintable(ranAt), had2, b.be->snapshot(tid).files.value(2).done, qPrintable(env.info(id).statusText), int(env.info(id).state));
        QVERIFY2(ranAt.isEmpty(), qPrintable(QStringLiteral("a download the user paused ran when its file was shared again, at ") + ranAt));
        QCOMPARE(b.be->snapshot(tid).files.value(2).done, had2);
    }

    // [rev2 mine-614] the owner's rule "unshare = stop" around wantsMore. Its row kept (finished, seeding 0 and 1, both
    // shared); Select Files... ticks file 2 (slow). during: file 0 unshared while file 2 downloads; untick: file 2
    // unticked again before it completes, then file 0 unshared; after (control): file 0 unshared after the download.
    // Then: is the torrent paused ("no longer shared"), and does a third node that knows only B get file 0?
    void rev2UnshareRule_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::newRow("during") << QStringLiteral("during");
        QTest::newRow("untick") << QStringLiteral("untick");
        QTest::newRow("after") << QStringLiteral("after");
    }
    void rev2UnshareRule()
    {
        QFETCH(QString, mode);
        Env env(QStringLiteral("again-rev2-") + mode, true);
        env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        BtNode a(env.root + QStringLiteral("/nodeA"));
        QVERIFY(a.start());
        const QString seed = env.root + QStringLiteral("/seed/") + kPack;
        QStringList names;
        QList<QByteArray> data;
        for (int i = 0; i < 3; ++i) {
            names << QStringLiteral("Sample Again %1.bin").arg(i + 1);
            data << randomBytes((i < 2 ? 2 : 3) * 1024 * 1024 + 7919 * i, quint32(6140 + i));
            writeFile(seed + QLatin1Char('/') + names.last(), data.last());
        }
        const QByteArray tor = makeTorrent(seed);
        const QString tid = idOf(tor);
        const QString torrentFile = env.root + QStringLiteral("/torrents/again.torrent");
        writeFile(torrentFile, tor);
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
        QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 60000));
        BtNode b(env.root + QStringLiteral("/nodeB"), true);
        QVERIFY(b.start());
        env.engineUp(b.be, b.plugin.get());
        struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
        Library *lib = env.library.get();
        QObject::connect(lib, &Library::sharedFilesUpdated, b.plugin.get(), [&b](const QList<SharedFile> &l) { b.plugin->setSharedFiles(l); });
        const QString folder = env.root + QStringLiteral("/incoming/") + kPack;
        auto path = [&](int i) { return folder + QLatin1Char('/') + names.at(i); };
        DownloadRequest r1;
        r1.uri = torrentFile;
        r1.wantedFiles = {0, 1};
        const QString id1 = env.engine->download(r1);
        int tick = 0;
        QVERIFY(QTest::qWaitFor([&] {
            if (tick++ % 100 == 0 && b.be->torrents().contains(tid)) b.ctl->addPeer(tid, a.endpoint());
            return env.info(id1).state == TransferState::Completed;
        }, 120000));
        SharedFile sf;
        QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), &sf) && sf.hashed && lib->sharedFileAt(path(1), &sf) && sf.hashed; }, 60000));
        b.plugin->setSharedFiles(lib->files());
        QTest::qWait(3000);   // recorded as shared (checkSharing)
        auto state = [&] {
            const TorrentSnapshot sn = b.be->snapshot(tid);
            return QStringLiteral("paused %1 notSeeding '%2' prio %3 row %4").arg(int(sn.paused)).arg(sn.notSeeding).arg(prios(sn)).arg(env.info(id1).statusText);
        };
        qInfo("before: %s", qPrintable(state()));
        b.ctl->setRateLimits(96 * 1024, 0);
        env.engine->setWantedFiles(id1, {0, 1, 2});
        b.ctl->addPeer(tid, a.endpoint());
        QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).files.value(2).done > 256 * 1024; }, 60000));
        if (mode == QLatin1String("during")) {
            lib->unshareFile(path(0));
            qInfo("file 0 unshared while file 2 downloads: %s", qPrintable(state()));
            QTest::qWait(3000);
            qInfo("3 s later: %s", qPrintable(state()));
            b.ctl->setRateLimits(0, 0);
            // [mine-614b] the one change to the reviewer's row: the unshare stops the download at once (it does not wait
            // for the end, which then does not come while file 0 is out): to the end, or stopped
            QVERIFY(QTest::qWaitFor([&] { return env.info(id1).state == TransferState::Completed || b.be->snapshot(tid).paused; }, 120000));
        } else if (mode == QLatin1String("untick")) {
            env.engine->setWantedFiles(id1, {0, 1});
            QTest::qWait(3000);
            qInfo("file 2 unticked again: %s", qPrintable(state()));
            QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), nullptr) && lib->sharedFileAt(path(1), nullptr); }, 30000));
            QTest::qWait(3000);
            lib->unshareFile(path(0));
        } else {
            b.ctl->setRateLimits(0, 0);
            QVERIFY(QTest::qWaitFor([&] { return env.info(id1).state == TransferState::Completed; }, 120000));
            QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), nullptr) && lib->sharedFileAt(path(2), nullptr); }, 30000));
            QTest::qWait(3000);
            lib->unshareFile(path(0));
        }
        QTest::qWait(8000);
        const TorrentSnapshot sn = b.be->snapshot(tid);
        qInfo("rev2 %s: 8 s after the unshare: %s; file 0 listed %d", qPrintable(mode), qPrintable(state()), int(lib->sharedFileAt(path(0), nullptr)));
        // a third node that knows only B asks for file 0
        BtNode cnode(env.root + QStringLiteral("/nodeC"));
        QVERIFY(cnode.start());
        QCOMPARE(cnode.be->addTorrent(QString(), tor, env.root + QStringLiteral("/leech"), false, {0}, &err), tid);
        int t2 = 0;
        (void)QTest::qWaitFor([&] {   // it may never come: what it got is judged below
            if (t2++ % 100 == 0) cnode.ctl->addPeer(tid, b.endpoint());
            return cnode.be->snapshot(tid).files.value(0).done == data.at(0).size();
        }, 20000);
        const qint64 got = cnode.be->snapshot(tid).files.value(0).done;
        qInfo("rev2 %s: the third node got %lld of %lld bytes of the unshared file 0; B: %s", qPrintable(mode), got, qint64(data.at(0).size()), qPrintable(state()));
        QVERIFY2(sn.paused || !sn.notSeeding.isEmpty(), "the torrent goes on after its file was unshared");
        QCOMPARE(got, qint64(0));
    }

    // [mine-614b] the rule across a stop of the program (the worker's "it downloads again" is not saved). during: file 0
    // unshared while file 2 downloads, then BitTorrent, the engine and the library stop and start again: it stays
    // stopped and nothing of file 0 is served; shared again, the download goes on and completes. closed: a finished row
    // that seeds 0 and 1; file 0 unshared while BitTorrent and the engine are closed: at the start it does not seed
    // ("no longer shared"), as before
    void unshareRestart_data()
    {
        QTest::addColumn<bool>("during");
        QTest::newRow("during") << true;
        QTest::newRow("closed") << false;
    }
    void unshareRestart()
    {
        QFETCH(bool, during);
        Env env(QStringLiteral("again-restart-") + QLatin1String(QTest::currentDataTag()), true);
        env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        BtNode a(env.root + QStringLiteral("/nodeA"));
        QVERIFY(a.start());
        const QString seed = env.root + QStringLiteral("/seed/") + kPack;
        QStringList names;
        QList<QByteArray> data;
        for (int i = 0; i < 3; ++i) {
            names << QStringLiteral("Sample Restart %1.bin").arg(i + 1);
            data << randomBytes((i < 2 ? 2 : 3) * 1024 * 1024 + 7919 * i, quint32(6180 + i));
            writeFile(seed + QLatin1Char('/') + names.last(), data.last());
        }
        const QByteArray tor = makeTorrent(seed);
        const QString tid = idOf(tor);
        const QString torrentFile = env.root + QStringLiteral("/torrents/restart.torrent");
        writeFile(torrentFile, tor);
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
        QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 60000));
        const QString folder = env.root + QStringLiteral("/incoming/") + kPack;
        auto path = [&](int i) { return folder + QLatin1Char('/') + names.at(i); };
        std::unique_ptr<BtNode> b;
        QMetaObject::Connection listConn;
        auto up = [&] {
            b = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeB"), true, env.library.get());
            if (!b->start()) return false;
            env.engineUp(b->be, b->plugin.get());
            listConn = QObject::connect(env.library.get(), &Library::sharedFilesUpdated, b->plugin.get(),
                                        [p = b->plugin.get()](const QList<SharedFile> &l) { p->setSharedFiles(l); });
            return true;
        };
        auto down = [&] {   // the program closes: the engine, BitTorrent, the library
            env.engineDown(true);
            QObject::disconnect(listConn);
            b.reset();
        };
        struct Down { std::function<void()> f; ~Down() { f(); } } downAtEnd{[&] { if (b) down(); }};
        QVERIFY(up());
        Library *lib = env.library.get();
        DownloadRequest r;
        r.uri = torrentFile;
        r.wantedFiles = {0, 1};
        const QString id = env.engine->download(r);
        QVERIFY(!id.isEmpty());
        int tick = 0;
        auto peerA = [&] { if (tick++ % 100 == 0 && b && b->be->torrents().contains(tid)) b->ctl->addPeer(tid, a.endpoint()); };
        QVERIFY2(QTest::qWaitFor([&] { peerA(); return env.info(id).state == TransferState::Completed; }, 120000), qPrintable(env.info(id).statusText));
        SharedFile sf;
        QVERIFY(QTest::qWaitFor([&] { return lib->sharedFileAt(path(0), &sf) && sf.hashed && lib->sharedFileAt(path(1), &sf) && sf.hashed; }, 60000));
        b->plugin->setSharedFiles(lib->files());
        QTest::qWait(3000);   // noted as shared
        QVERIFY(!b->be->snapshot(tid).paused);
        if (during) {
            b->ctl->setRateLimits(96 * 1024, 0);
            env.engine->setWantedFiles(id, {0, 1, 2});
            QVERIFY(QTest::qWaitFor([&] { peerA(); return b->be->snapshot(tid).files.value(2).done > 256 * 1024; }, 60000));
            lib->unshareFile(path(0));
            QVERIFY2(QTest::qWaitFor([&] { return b->be->snapshot(tid).paused; }, 20000), qPrintable(env.info(id).statusText));
            down();
        } else {
            down();
            lib->unshareFile(path(0));   // while OctoMX's BitTorrent is closed
        }
        // the library too: a new one on the same profile (its unshared files are kept)
        env.library->stop(2000);
        env.library.reset();
        env.library = std::make_unique<Library>(&env.settings, env.db.get());
        env.libraryStarted = false;
        lib = env.library.get();
        QVERIFY(up());
        QVERIFY(QTest::qWaitFor([&] { return lib->scanComplete() && lib->sharedFileAt(path(1), nullptr); }, 60000));
        b->plugin->setSharedFiles(lib->files());
        QTest::qWait(8000);
        const TorrentSnapshot sn = b->be->snapshot(tid);
        qInfo("%s: after the start: paused %d notSeeding '%s' prio %s; row: %s; file 0 listed %d", QTest::currentDataTag(), int(sn.paused),
              qPrintable(sn.notSeeding), qPrintable(prios(sn)), qPrintable(env.info(id).statusText), int(lib->sharedFileAt(path(0), nullptr)));
        QVERIFY(!lib->sharedFileAt(path(0), nullptr));
        QVERIFY2(sn.paused, "the torrent runs again after the start while a file of it is unshared");
        if (!during) QCOMPARE(sn.notSeeding, QStringLiteral("no longer shared"));
        else QVERIFY2(env.info(id).statusText.contains(QStringLiteral("is no longer shared on BitTorrent")), qPrintable(env.info(id).statusText));
        {   // a third node that knows only B: nothing of file 0
            BtNode cnode(env.root + QStringLiteral("/nodeC"));
            QVERIFY(cnode.start());
            QCOMPARE(cnode.be->addTorrent(QString(), tor, env.root + QStringLiteral("/leech"), false, {0}, &err), tid);
            for (int i = 0; i < 16; ++i) {
                if (i % 4 == 0) cnode.ctl->addPeer(tid, b->endpoint());
                QTest::qWait(500);
            }
            QCOMPARE(cnode.be->snapshot(tid).files.value(0).done, qint64(0));
        }
        if (!during)
            return;
        // shared again: the download goes on, completes, and it seeds
        lib->reshareFile(path(0));
        b->ctl->setRateLimits(0, 0);
        QVERIFY2(QTest::qWaitFor([&] { peerA(); return env.info(id).state == TransferState::Completed; }, 120000), qPrintable(env.info(id).statusText));
        QVERIFY(QTest::qWaitFor([&] {
            const TorrentSnapshot s2 = b->be->snapshot(tid);
            return !s2.paused && s2.notSeeding.isEmpty() && lib->sharedFileAt(path(0), nullptr);
        }, 30000));
        QCOMPARE(readFile(path(2)), data.at(2));
    }
};

QTEST_MAIN(TstEngineAgain)
#include "tst_engine_again.moc"

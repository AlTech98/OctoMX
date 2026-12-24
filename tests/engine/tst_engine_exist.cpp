// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-612] A new torrent meets files of the same names in its folder: nothing of the user's is written to, truncated or
// renamed until the answer (DownloadRequest::ifExists, TransferService::existingFilesFound / answerExisting). The real
// BitTorrent plugin on 127.0.0.1: node A seeds a generated folder torrent of three files (16 KiB pieces, so that files
// share pieces) and a torrent of one file; the engine runs on node B. A user's file is compared byte for byte and with
// its modification time before and after. Generated content, invented names.
//   newNameMagnetApi        a request with nobody to ask (the default, the local API): a file of the torrent is in its
//                           folder; the download goes to "Sample Show Season 2 (2)", the user's file stays as it was
//   newNameTorrentFileApi   the same for a .torrent of one file: "Sample Single Clip (2).bin"
//   askWaitsWithoutData     a window's start: it waits (existWait 2, the signal, the files named), A sends nothing, the
//                           file stays; "Save under a new name": the download goes beside it
//   askUseMine              "Use my file": checked, the rest downloaded into it; recorded as on the disk before (a
//                           delete keeps it)
//   askCancel               Cancel: the row goes, nothing is kept or changed
//   restartKeepsWaiting     a clean restart while it waits: it still waits, nothing is written, the window is not
//                           told again; then answered
//   appearsBeforeAnswer     a file of the torrent appears between the question and "Use my file": asked again
//   unwantedNeighbour       a file of the torrent that is not wanted is in the folder: never written into, also where
//                           it shares a piece with a wanted file (libtorrent writes such pieces into a file that is there)
//   noFilesNoQuestion       nothing in the way: no question, the download runs as before
//   ownFilesNoQuestion      the files this torrent's earlier row made here (removed, its files kept): no question, no
//                           "(2)", what is there whole is not fetched again
//   finishedIsHere          [B] a finished download of the torrent: hereFor names its file
//   untickedMineShared      [mine-612] a complete file of the torrent at its own path in the shared incoming folder,
//                           the user's (no row of it); the torrent added again without it: the file stays shared the
//                           whole time and untouched, and no second file of it ("(2)") is made beside it
//   untickedMineFinishedRow [mine-612] the same with the row of the download that made it still there, finished, and
//                           the .torrent as the window sends it (no hash): that row is widened, no second row (6.12 made
//                           one, which stayed at "Verifying..."). For the file it is a guard only: file 1 is wanted then
//                           and stays the row's complete, shared file (it passes without the second check too)
//   untickedMineQueued      [mine-612] the same while the queue holds the download (one at a time, another one runs)
//   untickedMineMagnet      [mine-612] the same from a magnet link with its seed connected: it does not wait after its
//                           names are decided (the check that keeps the part file in use ends its connections)
//   rev2TorrentIdOfFile     [mine-612] the reviewer's row: the id read from a .torrent is the one addTorrent gives (v1,
//                           v2-only, hybrid), nothing for files that are no torrent; the same .torrent twice: one row
//   rev2StaleIdCache        [mine-613] the reviewer's row: a .torrent replaced at the same path by another torrent of the
//                           same size and time after the window's look: its request makes its own row, not A's
//   hybridMagnetThenFile    [mine-612] a hybrid torrent's row from a magnet link of its v1 hash, then its .torrent: one row
//   goneTorrentFileFails    [mine-612] a queued download of a .torrent whose file is deleted before it starts fails (as
//                           in 6.12: no magnet link made from the hash, which a private torrent could never use)
//   lostStageRestart        [mine-612] the engine's record says "names held" (existStage 1) while the session has
//                           them and the torrent downloads (a power cut lost the engine's stage-3 record, the worker's
//                           record was synced): after the start its incomplete files are held from the library
//   untickedWhileRunning    [mine-612] a file unticked while the download runs, part of it on the disk: libtorrent still
//                           writes the pieces it shares with wanted files into it, so it stays held from the library
//                           (never hashed, never offered) until the download has ended
//   rev2UseMineWatch        [rev2, mine-614d] "Use my files" with the library on: the used file leaves the networks' list
//                           before the session has the names, is never listed while written, and once the names are
//                           decided never listed at another size or with other bytes than stay on the disk (firstLonger:
//                           a longer file is cut on Linux and macOS, on Windows its tail stays, [mine-614f])
//   rev2TickLongerLater     [mine-614g] "Use my files" while file 0, a longer file of the user's at its name, is not
//                           wanted: is it cut when Select Files ticks it later (libtorrent on Linux cuts a file the first
//                           time it opens it for writing)? No: a file the download does not want is not one of the user's
//                           files it uses, the torrent's file 0 gets a free name beside it at once, and ticked later it
//                           downloads there. The user's file stays as it was and in the list all along, on every system
#include <QtCore/QCborValue>
#include <QtCore/QElapsedTimer>
#include <QtCore/QTimer>
#include <QtCore/QUrl>

#include "core/dao.h"

#include "exist_rig.h"

class TestExist : public QObject {
    Q_OBJECT
    // [own-count-612] the seed A's count of the payload it sent, once it is at least `atLeast` and has not changed for
    // 2.5 s (its status comes at most once a second); what it is after 30 s otherwise
    static qint64 settledSent(Rig &r, qint64 atLeast)
    {
        qint64 last = -1;
        QElapsedTimer since, all;
        since.start();
        all.start();
        while (all.elapsed() < 30000) {
            const qint64 now = r.a.be->snapshot(r.tid).uploadedBytes;
            if (now != last) {
                last = now;
                since.restart();
            } else if (now >= atLeast && since.elapsed() >= 2500) {
                break;
            }
            QTest::qWait(100);
        }
        return last;
    }

    // [mine-612] file 1 complete at its own path, shared by the library: put there by the user (rowKept false), or by a
    // download of it whose row is still there, finished (rowKept true). Then the torrent is added from its .torrent with
    // files 0 and 2 (each shares a piece with file 1); A comes only after a while (the operator's download sat without
    // peers). Watched every 20 ms from the add until 3 s after the end: file 1 never busy, always shared; no other file of
    // file 1's name made ("(2)")
    // magnet: from a magnet link with A given at once (its metadata comes from A; the connection is there while the names
    // are decided, and the download goes on at once after them)
    // queued: one download at a time, another one runs: it waits in the queue first (its torrent is added only when it
    // has its place, so its names are never decided while the queue holds it)
    void untickedMine(bool rowKept, bool magnet = false, bool queued = false)
    {
        Rig r(rowKept ? QStringLiteral("exist_mine_row") : magnet ? QStringLiteral("exist_mine_magnet")
                      : queued ? QStringLiteral("exist_mine_queued") : QStringLiteral("exist_mine"), true);
        r.env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        const QString path1 = r.inTorrent(1);
        if (!rowKept) {
            UserFile mine;
            mine.put(path1, r.data.at(1));   // the torrent's own bytes, complete
        }
        QVERIFY(r.up());
        QString first;
        if (rowKept) {
            first = r.start(r.magnet({1}), true);
            QVERIFY(r.peer(r.tid));
            QVERIFY2(r.waitDone(first), qPrintable(r.row(first)));
            r.a.be->removeTorrent(r.tid, false);   // A leaves: the second download has no peer until it is given A again
            QVERIFY(waitEvent(QStringLiteral("A without the torrent"), [&] { return !r.a.be->torrents().contains(r.tid); }, 30000));
        }
        Library *lib = r.env.library.get();
        const QString abs1 = QFileInfo(path1).absoluteFilePath();
        auto shared = [&] {
            for (const SharedFile &sf : lib->sharedFiles())
                if (QFileInfo(sf.path).absoluteFilePath() == abs1) return true;
            return false;
        };
        QVERIFY2(waitEvent(QStringLiteral("file 1 shared"), shared, 60000), qPrintable(r.row(first)));
        const QByteArray before = readFile(path1);
        const QDateTime mtime = QFileInfo(path1).lastModified();
        QCOMPARE(before, r.data.at(1));
        const QString dir = r.inc + QLatin1Char('/') + kTorrentName;
        const QString stem = QFileInfo(kFiles.at(1)).completeBaseName();
        QString busyAt, unsharedAt, secondAt, second;
        QElapsedTimer clock;
        clock.start();
        auto look = [&](const char *phase) {
            const QString at = QStringLiteral("%1 at %2 ms").arg(QLatin1String(phase)).arg(clock.elapsed());
            if (busyAt.isEmpty() && lib->isBusy(path1)) busyAt = at;
            if (unsharedAt.isEmpty() && !shared()) unsharedAt = at;
            if (secondAt.isEmpty())
                for (const QString &e : QDir(dir).entryList(QDir::Files | QDir::Hidden | QDir::System))
                    if (e != kFiles.at(1) && e.startsWith(stem)) {
                        secondAt = at;
                        second = QStringLiteral("%1 (%2 bytes long)").arg(e).arg(QFileInfo(QDir(dir).filePath(e)).size());
                    }
        };
        QString other;
        if (queued) {
            r.env.settings.setValue(QString(keys::transfers::MaxDownloads), 1);
            other = r.start(r.singleFile(), false);   // no peer for it yet: it holds the one place
            QVERIFY(!other.isEmpty());
        }
        DownloadRequest q = magnet ? r.magnet({0, 2}) : r.torrentFile({0, 2});
        // rowKept: the .torrent as the window sends it (a drop, a double-click: no hash), here as a file: URL: the row of
        // the torrent widens
        if (rowKept) q.uri = QUrl::fromLocalFile(q.uri).toString();
        const QString id = r.start(q, true);
        QVERIFY(!id.isEmpty());
        qInfo("the second request: row %s (the first %s)", qPrintable(id), qPrintable(first));
        if (rowKept) QCOMPARE(id, first);   // [mine-612] not a second row of the torrent
        if (magnet) QVERIFY(r.peer(r.tid));
        if (queued) {   // 5 s in the queue (its torrent is not added before it has its place), then the other one completes
            QElapsedTimer inQueue;
            inQueue.start();
            while (inQueue.elapsed() < 5000) {
                look("queued");
                QTest::qWait(20);
            }
            qInfo("queued: %s; its torrent in the session: %d", qPrintable(r.row(id)), int(r.b.be->torrents().contains(r.tid)));
            QVERIFY(r.peer(r.singleTid));
            QVERIFY2(waitEvent(QStringLiteral("the other download complete"), [&] {
                look("queued");
                return r.env.engine->transfer(other).state == TransferState::Completed;
            }, 60000), qPrintable(r.row(other)));
        }
        // without a peer: the names decided, then 5 s
        QVERIFY2(waitEvent(QStringLiteral("names decided"), [&] {
            look("without a peer");
            const TorrentSnapshot sn = r.b.be->snapshot(r.tid);
#ifdef MX_BT_NAMES_GATE
            const bool answered = r.env.engine->transfer(id).existWait == 0;
#else
            const bool answered = true;   // 6.11: built against it
#endif
            return sn.hasMetadata && sn.files.size() == kFiles.size() && sn.files.at(0).priority > 0 && !r.env.engine->transfer(id).id.isEmpty()
                   && answered;
        }, 60000), qPrintable(r.row(id)));
        QElapsedTimer quiet;
        quiet.start();
        while (!magnet && quiet.elapsed() < 5000) {
            look("without a peer");
            QTest::qWait(20);
        }
        qInfo("without a peer: %s; file 1 busy: %s, not shared: %s", qPrintable(r.row(id)), qPrintable(busyAt), qPrintable(unsharedAt));

        // A again: the download runs to its end
        QString err;
        QVERIFY(r.a.be->torrents().contains(r.tid) || !r.a.be->addTorrent(QString(), r.tor, r.env.root + QStringLiteral("/seed"), false, {}, &err).isEmpty());
        QVERIFY(waitEvent(QStringLiteral("A seeds"), [&] { return r.a.be->snapshot(r.tid).finished; }, 60000));
        if (!magnet) r.b.ctl->addPeer(r.tid, r.a.endpoint());
        QElapsedTimer run;
        run.start();
        const bool done = waitEvent(QStringLiteral("files 0 and 2 complete"), [&] {
            look("downloading");
            return readFile(r.inTorrent(0)) == r.data.at(0) && readFile(r.inTorrent(2)) == r.data.at(2)
                   && r.env.engine->transfer(id).state == TransferState::Completed;
        }, 120000);
        qInfo("complete %lld ms after A was given", run.elapsed());
        if (magnet) QVERIFY2(run.elapsed() < 30000, "the download waited (a connection ended by the second check dialled again late?)");
        quiet.restart();
        while (quiet.elapsed() < 3000) {
            look("after the end");
            QTest::qWait(20);
        }
        qInfo("at the end: %s; disk: %s", qPrintable(r.row(id)), qPrintable(entriesUnder(r.inc).join(QLatin1String(", "))));
        qInfo("file 1 busy: %s; not shared: %s; a second file of it: %s %s", qPrintable(busyAt), qPrintable(unsharedAt), qPrintable(secondAt), qPrintable(second));
        QVERIFY2(done, qPrintable(r.row(id)));
        QVERIFY2(readFile(path1) == before, "file 1 was changed");
        QCOMPARE(QFileInfo(path1).lastModified(), mtime);
        QVERIFY2(busyAt.isEmpty(), qPrintable(QStringLiteral("file 1 was held from the networks: ") + busyAt));
        QVERIFY2(unsharedAt.isEmpty(), qPrintable(QStringLiteral("file 1 was not shared: ") + unsharedAt));
        QVERIFY2(secondAt.isEmpty(), qPrintable(QStringLiteral("a second file of file 1 was made: ") + second + QStringLiteral(", ") + secondAt));
    }

private slots:
    void newNameMagnetApi()
    {
        Rig r(QStringLiteral("exist_newname"));
        UserFile mine;
        mine.put(r.inTorrent(0), randomBytes(kSizes.at(0), 7001));   // the same size, other content
        QVERIFY(r.up());
        const QString id = r.start(r.magnet(), false);
        QVERIFY(!id.isEmpty());
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        if (r.found) QCOMPARE(r.found->size(), 0);   // nobody was asked
        mine.verifySame();
        for (int i = 0; i < kFiles.size(); ++i)
            QVERIFY2(readFile(r.inTorrent(i, kTorrentName + QStringLiteral(" (2)"))) == r.data.at(i), qPrintable(r.row(id)));
        QVERIFY(!QFileInfo::exists(r.inTorrent(1)));   // nothing else of it in the user's folder
        QVERIFY(!QFileInfo::exists(r.inTorrent(2)));
        QCOMPARE(QDir::cleanPath(r.env.engine->transfer(id).savePath), QDir::cleanPath(r.inc + QLatin1Char('/') + kTorrentName + QStringLiteral(" (2)")));
    }

    void newNameTorrentFileApi()
    {
        Rig r(QStringLiteral("exist_newname_single"));
        UserFile mine;
        mine.put(r.inc + QLatin1Char('/') + kSingle, randomBytes(kSingleSize, 7002));
        QVERIFY(r.up());
        const QString id = r.start(r.singleFile(), false);
        QVERIFY(!id.isEmpty());
        QVERIFY(r.peer(r.singleTid));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        mine.verifySame();
        QVERIFY2(readFile(r.inc + QStringLiteral("/Sample Single Clip (2).bin")) == r.singleData, qPrintable(r.row(id)));
    }

#ifdef MX_BT_NAMES_GATE
    void askWaitsWithoutData()
    {
        Rig r(QStringLiteral("exist_ask"));
        UserFile mine;
        mine.put(r.inTorrent(1), randomBytes(kSizes.at(1) + 17, 7003));   // another size
        QVERIFY(r.up());
        const QString id = r.start(r.magnet(), true);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitAsks(id), qPrintable(r.row(id)));
        QCOMPARE(r.found->size(), 1);
        QCOMPARE(r.found->first().value(0).toString(), id);
        const TransferInfo t = r.env.engine->transfer(id);
        QCOMPARE(t.existFiles, QStringList{kTorrentName + QLatin1Char('/') + kFiles.at(1)});
        QCOMPARE(t.existSameSize, 0);
        QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(t.existFolder)), QDir::cleanPath(r.inc));
        QCOMPARE(QString(t.statusText), QStringLiteral("Waiting: a file of this name is in its folder"));
        r.verifyQuiet(4000, r.tid);
        if (QTest::currentTestFailed()) return;
        mine.verifySame();
        if (QTest::currentTestFailed()) return;
        QCOMPARE(entriesUnder(r.inc), (QStringList{kTorrentName + QLatin1Char('/'), kTorrentName + QLatin1Char('/') + kFiles.at(1) + QStringLiteral(" %1").arg(kSizes.at(1) + 17)}));
        r.env.engine->answerExisting(id, int(IfExists::NewName));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        mine.verifySame();
        for (int i = 0; i < kFiles.size(); ++i) QVERIFY(readFile(r.inTorrent(i, kTorrentName + QStringLiteral(" (2)"))) == r.data.at(i));
        QCOMPARE(r.found->size(), 1);
    }

    void askUseMine()
    {
        Rig r(QStringLiteral("exist_usemine"));
        // the first half of the torrent's file, then other bytes: its good pieces are used, the rest comes into it
        QByteArray half = r.data.at(0).left(int(kSizes.at(0) / 2));
        half += randomBytes(kSizes.at(0) - half.size(), 7004);
        UserFile mine;
        mine.put(r.inTorrent(0), half);
        QVERIFY(r.up());
        const QString id = r.start(r.magnet(), true);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitAsks(id), qPrintable(r.row(id)));
        QCOMPARE(r.env.engine->transfer(id).existSameSize, 1);
        mine.verifySame();
        r.env.engine->answerExisting(id, int(IfExists::UseMine));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        for (int i = 0; i < kFiles.size(); ++i) QVERIFY(readFile(r.inTorrent(i)) == r.data.at(i));
        // the file it used was the user's: a delete keeps it, and says so
        const DownloadDiskInfo di = r.env.engine->diskInfo(id);
        const QString p = QDir::cleanPath(r.inTorrent(0));
        bool kept = false, deleted = false;
        for (const QString &k : di.kept) kept = kept || QDir::cleanPath(k) == p;
        for (const QString &k : di.paths) deleted = deleted || QDir::cleanPath(k) == p;
        QVERIFY2(kept && !deleted, qPrintable(di.kept.join(QLatin1String(", ")) + QStringLiteral(" | ") + di.paths.join(QLatin1String(", "))));
        QVERIFY(!di.keptWhy.isEmpty());
    }

    // [rev2 mine-614-share] "Use my files" with the library on: the user's files are used where they are; is the watched
    // one ever written (content or time) while the library lists it? modes per file: 0 not there, 1 the torrent's bytes,
    // 2 the torrent's bytes but the second half other, 3 the first half other
    void rev2UseMineWatch_data()
    {
        QTest::addColumn<QList<int>>("modes");
        QTest::addColumn<int>("watch");
        QTest::newRow("middleGood") << QList<int>{0, 1, 0} << 1;
        QTest::newRow("middleBad") << QList<int>{0, 2, 0} << 1;
        QTest::newRow("lastGood") << QList<int>{0, 0, 1} << 2;
        QTest::newRow("firstGoodNextBadTail") << QList<int>{1, 2, 0} << 0;
        QTest::newRow("firstGoodNextBadHead") << QList<int>{1, 3, 0} << 0;
        QTest::newRow("allButLastGood") << QList<int>{1, 1, 3} << 0;
        QTest::newRow("firstLonger") << QList<int>{4, 1, 1} << 0;   // the torrent's bytes and 5000 more of the user's
        // [mine-614f] (the wine gate) what happens to those 5000 bytes is libtorrent's, by system: its storage (pread_storage)
        // opens a file for writing the first time with "truncate" (open_file: m_file_created), here when the decided
        // names give the file a priority. On Linux and macOS that is ftruncate() to the torrent's size: the tail goes
        // (file.cpp). On Windows the end of the file is set only with enable_set_file_valid_data, which OctoMX leaves off
        // (and never for a sparse file, the default): the file keeps its tail, at a Verify and after a restart too (the
        // resume data is refused only for a file shorter than the torrent's). Either way the library lists what is on
        // the disk, and the torrent serves its own bytes, the head of the file
    }
    void rev2UseMineWatch()
    {
        QFETCH(QList<int>, modes);
        QFETCH(int, watch);
        Rig r(QStringLiteral("exist_rev2_usemine_") + QLatin1String(QTest::currentDataTag()), true, true);
        r.env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        QList<UserFile> ufs(modes.size());
        QByteArray mine;
        for (int i = 0; i < modes.size(); ++i) {
            if (!modes.at(i)) continue;
            QByteArray d = r.data.at(i);
            const int h = int(d.size() / 2);
            if (modes.at(i) == 2) d = d.left(h) + randomBytes(d.size() - h, 7104 + i);
            if (modes.at(i) == 3) d = randomBytes(h, 7204 + i) + d.mid(h);
            if (modes.at(i) == 4) d = d + randomBytes(5000, 7304 + i);
            ufs[i].put(r.inTorrent(i), d);
            if (i == watch) mine = d;
        }
        QVERIFY(r.up());
        Library *lib = r.env.library.get();
        const QString path = QFileInfo(r.inTorrent(watch)).absoluteFilePath();
        qint64 listedSize = -1;   // [mine-614f] the size the library gives, at the last look
        auto listed = [&] {
            for (const SharedFile &sf : lib->sharedFiles())
                if (QFileInfo(sf.path).absoluteFilePath() == path) {
                    listedSize = sf.size;
                    return true;
                }
            return false;
        };
#ifdef Q_OS_WIN
        const QByteArray stays = modes.at(watch) == 4 ? mine : r.data.at(watch);   // [mine-614f] the tail is not cut
#else
        const QByteArray stays = r.data.at(watch);
#endif
        QVERIFY2(waitEvent(QStringLiteral("the user's file shared"), listed, 60000), "not shared at first");
        const QString id = r.start(r.magnet(), true);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitAsks(id), qPrintable(r.row(id)));
        r.b.ctl->setRateLimits(16 * 1024, 0);
        QDateTime lastM = QFileInfo(path).lastModified();
        QByteArray lastC = readFile(path);
        bool wasListed = listed();
        // [mine-614d] the moment the file leaves the networks' list (the library tells it at once, on this thread):
        // its time on the disk then. A write found at a look after which it is no longer listed was while it was listed
        // only if the file had changed already when it left the list (the looks, 20 ms apart, cannot tell the order).
        // And it leaves the list while the session still holds the names (they reach it at once in decideNames):
        // before libtorrent can open it at all, by the order of the calls and not by who is faster
        bool unlistSeen = false, namesHeldAtUnlist = false;
        QDateTime mAtUnlist;
        QObject unlistWatch;
        QObject::connect(lib, &Library::sharedFilesUpdated, &unlistWatch, [&](const QList<SharedFile> &l) {
            if (unlistSeen) return;
            for (const SharedFile &sf : l)
                if (QFileInfo(sf.path).absoluteFilePath() == path) return;
            unlistSeen = true;
            mAtUnlist = QFileInfo(path).lastModified();
            namesHeldAtUnlist = r.b.be->namesWait(r.tid);
        });
        const QDateTime mBefore = lastM;
        QStringList bad, log;
        // [mine-614h] what the library gives of the file is true of the disk: in every list it pushes, and at the
        // completion, when the download lets go of it (looked at right after, before a reading of it can come back)
        auto untrueNow = [&](const QString &when) {
            SharedFile sf;
            if (lib->sharedFileAt(path, &sf) && sf.hashed && sf.size != QFileInfo(path).size())
                bad << QStringLiteral("%1: listed with %2 bytes, %3 on the disk").arg(when).arg(sf.size).arg(QFileInfo(path).size());
        };
        QObject::connect(lib, &Library::sharedFilesUpdated, &unlistWatch, [&](const QList<SharedFile> &l) {
            for (const SharedFile &sf : l)
                if (QFileInfo(sf.path).absoluteFilePath() == path && sf.size != QFileInfo(path).size())
                    bad << QStringLiteral("pushed with %1 bytes, %2 on the disk").arg(sf.size).arg(QFileInfo(path).size());
        });
        QObject::connect(r.env.engine.get(), &TransferService::downloadCompleted, &unlistWatch, [&](const TransferInfo &t) {
            if (t.id != id) return;
            untrueNow(QStringLiteral("at the completion"));
            QTimer::singleShot(0, &unlistWatch, [&] { untrueNow(QStringLiteral("right after the completion")); });
        });
        r.env.engine->answerExisting(id, int(IfExists::UseMine));
        QElapsedTimer c;
        c.start();
        bool done = false;
        qint64 doneAt = -1;
        int listedMs = 0;
        while (c.elapsed() < 150000) {
            const bool decided = r.env.engine->transfer(id).existWait == 0;   // the names are decided (after its look)
            const bool l0 = listed();
            const QDateTime m = QFileInfo(path).lastModified();
            const QByteArray now = readFile(path);
            const bool l1 = listed();
            const bool l = l0 || l1;
            if (m != lastM || now != lastC) {
                const QString what = now == lastC ? QStringLiteral("time only") : now == r.data.at(watch) ? QStringLiteral("now the torrent's")
                                     : now == mine ? QStringLiteral("now the user's") : QStringLiteral("now other");
                const QString e = QStringLiteral("%1 ms: written, %2 [%6 -> %7, now %8] (listed before %3, at the look %4/%5)").arg(c.elapsed()).arg(what).arg(int(wasListed)).arg(int(l0)).arg(int(l1)).arg(lastM.toUTC().toString(Qt::ISODateWithMs), m.toUTC().toString(Qt::ISODateWithMs), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
                log << e;
                const bool beforeUnlist = !unlistSeen || mAtUnlist != mBefore;   // it had changed when it left the list
                if (l || (wasListed && beforeUnlist)) bad << e;
            }
            if (l1 != wasListed) log << QStringLiteral("%1 ms: listed %2").arg(c.elapsed()).arg(int(l1));
            if (l && now != r.data.at(watch) && now != mine) bad << QStringLiteral("%1 ms: listed with mixed content").arg(c.elapsed());
            // [mine-614d] once the names are decided a used file is listed only with the bytes that stay on the disk:
            // the torrent's, or [mine-614f] on Windows the torrent's and the user's tail (firstLonger, see its row)
            if (decided && l && now != stays)
                bad << QStringLiteral("%1 ms: listed after the names were decided with %2 bytes, %3").arg(c.elapsed()).arg(now.size())
                           .arg(now == r.data.at(watch) ? QStringLiteral("the torrent's") : now == mine ? QStringLiteral("the user's") : QStringLiteral("others"));
            // [mine-614f] and at the size it has on the disk
            if (decided && l1 && listedSize != now.size())
                bad << QStringLiteral("%1 ms: listed with %2 bytes, %3 on the disk").arg(c.elapsed()).arg(listedSize).arg(now.size());
            if (l) listedMs += 20;
            lastM = m;
            lastC = now;
            wasListed = l1;
            if (!done && r.env.engine->transfer(id).state == TransferState::Completed) { done = true; doneAt = c.elapsed(); }
            if (done && c.elapsed() > doneAt + 8000) break;
            QTest::qWait(20);
        }
        qInfo("rev2 %s: done %d at %lld ms, listed about %d ms in all; %s", QTest::currentDataTag(), int(done), doneAt, listedMs, qPrintable(log.join(QLatin1String("; "))));
        QVERIFY(done);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1String("; "))));
        QVERIFY2(unlistSeen && namesHeldAtUnlist, unlistSeen ? "it left the list after the session had the names" : "it never left the list");
        QCOMPARE(readFile(path), stays);
    }

    void rev2TickLongerLater()
    {
        Rig r(QStringLiteral("exist_rev2_tick_longer"), true, true);
        r.env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        const QByteArray mine = r.data.at(0) + randomBytes(5000, 7404);   // the torrent's bytes and 5000 more of the user's
        UserFile u0, u1;
        u0.put(r.inTorrent(0), mine);
        u1.put(r.inTorrent(1), r.data.at(1));
        QVERIFY(r.up());
        Library *lib = r.env.library.get();
        const QString path = QFileInfo(r.inTorrent(0)).absoluteFilePath();
        qint64 listedSize = -1;
        auto listedAt = [&](const QString &p) {
            for (const SharedFile &sf : lib->sharedFiles())
                if (QFileInfo(sf.path).absoluteFilePath() == p) {
                    listedSize = sf.size;
                    return true;
                }
            return false;
        };
        auto listed = [&] { return listedAt(path); };
        QVERIFY2(waitEvent(QStringLiteral("the user's file shared"), listed, 60000), "not shared at first");
        bool unlisted = false;   // the user's file left the list at some moment (the library tells it at once, on this thread)
        QObject unlistWatch;
        QObject::connect(lib, &Library::sharedFilesUpdated, &unlistWatch, [&](const QList<SharedFile> &l) {
            for (const SharedFile &sf : l)
                if (QFileInfo(sf.path).absoluteFilePath() == path) return;
            unlisted = true;
        });
        const QString id = r.start(r.magnet({1, 2}), true);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitAsks(id), qPrintable(r.row(id)));
        r.env.engine->answerExisting(id, int(IfExists::UseMine));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        // the user's file 0 is not used: the torrent's file 0 has a free name beside it
        const TorrentSnapshot sn = r.b.be->snapshot(r.tid);
        const QString given = QFileInfo(QDir(sn.savePath).filePath(QDir::fromNativeSeparators(sn.files.value(0).path))).absoluteFilePath();
        QVERIFY2(given != path, qPrintable(given));
        // a second seed: B dials A again only after libtorrent's min_reconnect_time (60 s) once the download completed
        BtNode a2(r.env.root + QStringLiteral("/nodeA2"));
        QVERIFY(a2.start());
        QString err;
        QCOMPARE(a2.be->addTorrent(QString(), r.tor, r.env.root + QStringLiteral("/seed"), false, {}, &err), r.tid);
        QVERIFY(QTest::qWaitFor([&] { return a2.be->snapshot(r.tid).finished; }, 60000));
        QDateTime lastM = QFileInfo(path).lastModified();
        QStringList bad;
        r.env.engine->setWantedFiles(id, {0, 1, 2});   // Select Files ticks file 0
        r.b.ctl->addPeer(r.tid, a2.endpoint());
        QElapsedTimer c;
        c.start();
        bool done = false;
        qint64 doneAt = -1;
        while (c.elapsed() < 120000) {
            const bool l = listed();
            const QDateTime m = QFileInfo(path).lastModified();
            const QByteArray now = readFile(path);
            if (m != lastM || now != mine) bad << QStringLiteral("%1 ms: the user's file written, %2 bytes now (listed %3)").arg(c.elapsed()).arg(now.size()).arg(int(l));
            if (!l) bad << QStringLiteral("%1 ms: the user's file not listed").arg(c.elapsed());
            else if (listedSize != now.size()) bad << QStringLiteral("%1 ms: listed with %2 bytes, %3 on the disk").arg(c.elapsed()).arg(listedSize).arg(now.size());
            lastM = m;
            if (!done && r.env.engine->transfer(id).state == TransferState::Completed && c.elapsed() > 500) { done = true; doneAt = c.elapsed(); }
            if (done && c.elapsed() > doneAt + 8000) break;
            QTest::qWait(20);
        }
        bad.removeDuplicates();
        qInfo("rev2 tick later: file 0 of the torrent at %s, done %d at %lld ms", qPrintable(QFileInfo(given).fileName()), int(done), doneAt);
        QVERIFY(done);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.mid(0, 5).join(QLatin1String("; "))));
        QVERIFY2(!unlisted, "the user's file left the list: it was held for a file it is not");
        QCOMPARE(readFile(path), mine);
        QCOMPARE(readFile(given), r.data.at(0));
        QVERIFY2(QTest::qWaitFor([&] { return listedAt(given) && listedSize == r.data.at(0).size(); }, 15000), "the torrent's file 0 not shared");
    }

    void askCancel()
    {
        Rig r(QStringLiteral("exist_cancel"));
        UserFile mine;
        mine.put(r.inTorrent(2), randomBytes(kSizes.at(2), 7005));
        QVERIFY(r.up());
        const QString id = r.start(r.magnet(), true);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitAsks(id), qPrintable(r.row(id)));
        const QStringList before = entriesUnder(r.inc);
        r.env.engine->answerExisting(id, int(IfExists::Cancel));
        QTRY_VERIFY_WITH_TIMEOUT(r.env.engine->transfer(id).id.isEmpty(), 10000);
        QTest::qWait(1500);
        mine.verifySame();
        QCOMPARE(entriesUnder(r.inc), before);
        QVERIFY(r.env.engine->keptDownloads().isEmpty());
        QCOMPARE(r.a.be->snapshot(r.tid).uploadedBytes, qint64(0));
    }

    void restartKeepsWaiting()
    {
        Rig r(QStringLiteral("exist_restart"));
        UserFile mine;
        mine.put(r.inTorrent(0), randomBytes(kSizes.at(0), 7006));
        QVERIFY(r.up());
        const QString id = r.start(r.magnet(), true);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitAsks(id), qPrintable(r.row(id)));
        r.env.engineDown(true);
        r.engineUp();
        QVERIFY2(r.waitAsks(id, 30000), qPrintable(r.row(id)));
        QVERIFY(r.peer(r.tid));
        r.verifyQuiet(4000, r.tid);
        if (QTest::currentTestFailed()) return;
        QCOMPARE(r.env.engine->transfer(id).existWait, 2);
        QCOMPARE(r.found->size(), 0);   // as [ask-files]: the row says it, the window is not opened again
        mine.verifySame();
        if (QTest::currentTestFailed()) return;
        r.env.engine->answerExisting(id, int(IfExists::NewName));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        mine.verifySame();
        QVERIFY(readFile(r.inTorrent(0, kTorrentName + QStringLiteral(" (2)"))) == r.data.at(0));
    }

    void appearsBeforeAnswer()
    {
        Rig r(QStringLiteral("exist_appears"));
        UserFile mine, late;
        mine.put(r.inTorrent(0), randomBytes(kSizes.at(0), 7007));
        QVERIFY(r.up());
        const QString id = r.start(r.magnet(), true);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitAsks(id), qPrintable(r.row(id)));
        late.put(r.inTorrent(2), randomBytes(kSizes.at(2), 7008));   // came after the question
        r.env.engine->answerExisting(id, int(IfExists::UseMine));
        QVERIFY2(waitEvent(QStringLiteral("asked again"), [&] { return r.found->size() == 2; }, 30000), qPrintable(r.row(id)));
        QCOMPARE(r.env.engine->transfer(id).existFiles.size(), 2);
        r.verifyQuiet(2000, r.tid);
        if (QTest::currentTestFailed()) return;
        mine.verifySame();
        late.verifySame();
        if (QTest::currentTestFailed()) return;
        r.env.engine->answerExisting(id, int(IfExists::NewName));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        mine.verifySame();
        late.verifySame();
    }

#endif
    void unwantedNeighbour()
    {
        Rig r(QStringLiteral("exist_neighbour"));
        UserFile mine;
        mine.put(r.inTorrent(1), randomBytes(kSizes.at(1), 7009));   // not wanted; it shares a piece with 0 and with 2
        QVERIFY(r.up());
        const QString id = r.start(r.magnet({0, 2}), true);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        if (r.found) QCOMPARE(r.found->size(), 0);   // only wanted files count for the question
        mine.verifySame();
        QVERIFY(readFile(r.inTorrent(0)) == r.data.at(0));
        QVERIFY(readFile(r.inTorrent(2)) == r.data.at(2));
    }

    void noFilesNoQuestion()
    {
        Rig r(QStringLiteral("exist_none"));
        QVERIFY(r.up());
        const QString id = r.start(r.magnet(), true);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        if (r.found) QCOMPARE(r.found->size(), 0);
        for (int i = 0; i < kFiles.size(); ++i) QVERIFY(readFile(r.inTorrent(i)) == r.data.at(i));
        QVERIFY(!QFileInfo::exists(r.inc + QLatin1Char('/') + kTorrentName + QStringLiteral(" (2)")));
    }

    // files OctoMX made for this torrent: removed with its files kept (it seeds on without its row), started again in
    // the window with every file: no question, its file is taken up, no "(2)"
    void ownFilesNoQuestion()
    {
        Rig r(QStringLiteral("exist_own"));
        QVERIFY(r.up());
        const QString id = r.start(r.magnet({0}), true);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        // [own-count-612] the seed's count of what it sent comes with its status (at most once a second, later on a busy
        // machine): waited for until it holds what the first download got (file 0 at least) and stays, not for a time
        QTest::qWait(1500);
        const qint64 sentAfterWait = r.a.be->snapshot(r.tid).uploadedBytes;   // the read of before: logged
        const qint64 sentBefore = settledSent(r, kSizes.at(0));
        qInfo("the seed's count after the first download: %lld after 1.5 s, %lld settled", sentAfterWait, sentBefore);
        QVERIFY2(sentBefore >= kSizes.at(0), "the seed's count did not reach the first download's file");
        r.env.engine->removeDownload(id, FileRemoval::Keep);
        QTRY_VERIFY_WITH_TIMEOUT(r.env.engine->transfer(id).id.isEmpty(), 10000);
        QVERIFY(readFile(r.inTorrent(0)) == r.data.at(0));
        const QString id2 = r.start(r.magnet(), true);
        QVERIFY(!id2.isEmpty());
        // [own-count-612] logged: the most pieces of file 0 the downloader had before a piece of the rest came (piece 18 is
        // file 0's and file 1's, it came the first time), and the seed's count then: all of them, with nothing sent yet,
        // is file 0 taken up from the disk
        const int file0Pieces = int((kSizes.at(0) + kPiece - 1) / kPiece);
        int piecesBefore = -1;
        qint64 sentThen = -1;
        QTimer look;
        connect(&look, &QTimer::timeout, &look, [&] {
            const TorrentSnapshot sn = r.b.be->snapshot(r.tid);
            if (!sn.hasMetadata || sn.have.size() != sn.numPieces) return;
            int mine = 0, rest = 0;
            for (int i = 0; i < sn.numPieces; ++i)
                if (sn.have.testBit(i)) ++(i < file0Pieces ? mine : rest);
            if (rest > 0) {
                look.stop();
                return;
            }
            if (mine > piecesBefore) {
                piecesBefore = mine;
                sentThen = r.a.be->snapshot(r.tid).uploadedBytes;
            }
        });
        look.start(10);
        QVERIFY(r.peer(r.tid));
        QVERIFY2(r.waitDone(id2), qPrintable(r.row(id2)));
        look.stop();
        qInfo("the downloader before a piece of the rest came: %d of the %d pieces of file 0; the seed's count then %lld",
              piecesBefore, file0Pieces, sentThen);
        if (r.found) QCOMPARE(r.found->size(), 0);
        for (int i = 0; i < kFiles.size(); ++i) QVERIFY2(readFile(r.inTorrent(i)) == r.data.at(i), qPrintable(r.row(id2)));
        QVERIFY(!QFileInfo::exists(r.inc + QLatin1Char('/') + kTorrentName + QStringLiteral(" (2)")));
        // taken up: what the seed sent the second time is the rest (and the pieces file 0 shares with file 1), not file 0
        const qint64 sent = settledSent(r, sentBefore + kSizes.at(1) + kSizes.at(2) - 2 * kPiece) - sentBefore;
        qInfo("the seed sent %lld bytes the second time", sent);
        QVERIFY2(sent < kSizes.at(1) + kSizes.at(2) + 2 * kPiece, qPrintable(QStringLiteral("sent %1 bytes the second time").arg(sent)));
    }

    void untickedMineShared() { untickedMine(false); }
    void untickedMineFinishedRow() { untickedMine(true); }
    void untickedMineMagnet() { untickedMine(false, true); }
    void untickedMineQueued() { untickedMine(false, false, true); }

    void goneTorrentFileFails()
    {
        Rig r(QStringLiteral("exist_gone_file"));
        r.env.settings.setValue(QString(keys::transfers::MaxDownloads), 1);
        QVERIFY(r.up());
        const QString holder = r.start(r.singleFile(), false);   // no peer for it: it holds the one place
        QVERIFY(!holder.isEmpty());
        const DownloadRequest q = r.torrentFile();
        const QString id = r.start(q, true);
        QVERIFY(!id.isEmpty() && id != holder);
        QTest::qWait(1000);
        QVERIFY(QFile::remove(q.uri));
        r.env.engine->removeDownload(holder, FileRemoval::Keep);
        const bool failed = waitEvent(QStringLiteral("the row fails"), [&] { return r.env.engine->transfer(id).state == TransferState::Error; }, 30000);
        qInfo("the row: %s; its torrent in the session: %d", qPrintable(r.row(id)), int(r.b.be->torrents().contains(r.tid)));
        QVERIFY2(failed, qPrintable(r.row(id)));
        QVERIFY(!r.b.be->torrents().contains(r.tid));
    }

    void lostStageRestart()
    {
        const QByteArray minuteWas = qgetenv("MX_TEST_MINUTE_MS");
        qputenv("MX_TEST_MINUTE_MS", "6000");
        struct Minute { QByteArray was; ~Minute() { if (was.isEmpty()) qunsetenv("MX_TEST_MINUTE_MS"); else qputenv("MX_TEST_MINUTE_MS", was); } } minute{minuteWas};
        Rig r(QStringLiteral("exist_lost_stage"), true, true);
        r.env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        QVERIFY(r.up());
        r.b.ctl->setRateLimits(16 * 1024, 0);   // the whole torrent takes about 40 s
        const QString id = r.start(r.torrentFile(), true);
        QVERIFY(!id.isEmpty());
        QVERIFY(r.peer(r.tid));
        QVERIFY2(waitEvent(QStringLiteral("names decided, file 0 written in part"), [&] {
            const TorrentSnapshot sn = r.b.be->snapshot(r.tid);
            return r.env.engine->transfer(id).existWait == 0 && sn.files.size() == kFiles.size() && sn.files.at(0).done > 0
                   && !r.b.be->namesWait(r.tid);
        }, 60000), qPrintable(r.row(id)));
        r.env.engineDown(true);
        // the engine's record as a power cut may leave it: the stage of the look (1), the session's names decided
        DownloadsDao dao(r.env.db.get());
        DownloadRecord rec;
        QVERIFY(dao.get(id, &rec));
        QVariantMap m = QCborValue::fromCbor(rec.engineState).toVariant().toMap();
        QVariantMap e = m.value(QStringLiteral("exist")).toMap();
        qInfo("the engine's record had: %s", qPrintable(QString::fromUtf8(QCborValue::fromVariant(e).toDiagnosticNotation().toUtf8())));
        e.insert(QStringLiteral("s"), 1);
        e.remove(QStringLiteral("given"));
        m.insert(QStringLiteral("exist"), e);
        rec.engineState = QCborValue::fromVariant(m).toCbor();
        QVERIFY(dao.upsert(rec));
        r.env.library->setBusyPaths({});   // a new start: nothing of the engine before is left in the library
        r.env.engineUp(r.b.be, r.b.plugin.get());
        QVERIFY2(waitEvent(QStringLiteral("the row back"), [&] { return !r.env.engine->transfer(id).id.isEmpty(); }, 30000), "the row did not come back");
        qInfo("after the start: %s; the session holds its names: %d", qPrintable(r.row(id)), int(r.b.be->namesWait(r.tid)));
        Library *lib = r.env.library.get();
        const QString path0 = r.inTorrent(0);
        QString freeAt;
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < 8000 && r.b.be->snapshot(r.tid).files.value(0).done < kSizes.at(0)) {
            if (freeAt.isEmpty() && QFileInfo::exists(path0) && !lib->isBusy(path0))
                freeAt = QStringLiteral("%1 ms (%2 of %3 bytes)").arg(clock.elapsed()).arg(r.b.be->snapshot(r.tid).files.value(0).done).arg(kSizes.at(0));
            QTest::qWait(20);
        }
        qInfo("file 0, incomplete: not held at %s; the row: %s", qPrintable(freeAt), qPrintable(r.row(id)));
        QVERIFY2(clock.elapsed() >= 8000, "file 0 complete too soon: the rate limit did not hold");
        QVERIFY2(freeAt.isEmpty(), qPrintable(QStringLiteral("the incomplete file 0 was not held from the library: ") + freeAt));
    }

    void untickedWhileRunning()
    {
        // a minute of the library's rescan is 6 s here: it looks at the folder again without a push
        const QByteArray minuteWas = qgetenv("MX_TEST_MINUTE_MS");
        qputenv("MX_TEST_MINUTE_MS", "6000");
        struct Minute { QByteArray was; ~Minute() { if (was.isEmpty()) qunsetenv("MX_TEST_MINUTE_MS"); else qputenv("MX_TEST_MINUTE_MS", was); } } minute{minuteWas};
        Rig r(QStringLiteral("exist_untick"), true, true);
        r.env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
        QVERIFY(r.up());
        r.b.ctl->setRateLimits(24 * 1024, 0);   // the whole torrent takes about 25 s
        const QString id = r.start(r.torrentFile(), true);
        QVERIFY(!id.isEmpty());
        QVERIFY(r.peer(r.tid));
        const QString path1 = r.inTorrent(1);
        // part of file 1 on the disk, not all of it
        QVERIFY2(waitEvent(QStringLiteral("a part of file 1 written"), [&] {
            const TorrentSnapshot sn = r.b.be->snapshot(r.tid);
            return sn.files.size() == kFiles.size() && sn.files.at(1).done > 0;
        }, 60000), qPrintable(r.row(id)));
        const qint64 had = r.b.be->snapshot(r.tid).files.at(1).done;
        QVERIFY2(had < kSizes.at(1), "file 1 complete already: the rate limit did not hold");
        r.env.engine->setWantedFiles(id, {0, 2});
        qInfo("file 1 unticked at %lld of %lld bytes", had, kSizes.at(1));
        Library *lib = r.env.library.get();
        const QString abs1 = QFileInfo(path1).absoluteFilePath();
        QString freeAt, sharedAt, hashedAt;
        QSignalSpy hashed(lib, &Library::fileHashed);
        QElapsedTimer clock;
        clock.start();
        auto look = [&](const char *phase) {
            const QString at = QStringLiteral("%1 at %2 ms").arg(QLatin1String(phase)).arg(clock.elapsed());
            if (freeAt.isEmpty() && QFileInfo::exists(path1) && !lib->isBusy(path1)) freeAt = at;
            if (sharedAt.isEmpty())
                for (const SharedFile &sf : lib->sharedFiles())
                    if (QFileInfo(sf.path).absoluteFilePath() == abs1) sharedAt = at;
            if (hashedAt.isEmpty())
                for (const QList<QVariant> &h : std::as_const(hashed))
                    if (QFileInfo(h.at(0).value<SharedFile>().path).absoluteFilePath() == abs1) hashedAt = at;
        };
        const bool done = waitEvent(QStringLiteral("files 0 and 2 complete"), [&] {
            look("downloading");
            return r.env.engine->transfer(id).state == TransferState::Completed;
        }, 120000);
        const qint64 doneMs = clock.elapsed();
        qInfo("complete %lld ms after the untick; %s", doneMs, qPrintable(r.row(id)));
        QElapsedTimer quiet;
        quiet.start();
        while (quiet.elapsed() < 8000) {   // more than a rescan after the end
            look("after the end");
            QTest::qWait(20);
        }
        qInfo("file 1: not held at %s; shared at %s; hashed at %s; on the disk: %s", qPrintable(freeAt), qPrintable(sharedAt),
              qPrintable(hashedAt), qPrintable(entriesUnder(r.inc).join(QLatin1String(", "))));
        QVERIFY2(done, qPrintable(r.row(id)));
        QVERIFY2(doneMs > 9000, "the download ended less than a rescan and a half after the untick: the row shows nothing");
        QVERIFY2(sharedAt.isEmpty(), qPrintable(QStringLiteral("the unticked, incomplete file 1 was offered: ") + sharedAt));
        QVERIFY2(hashedAt.isEmpty(), qPrintable(QStringLiteral("the unticked, incomplete file 1 was hashed: ") + hashedAt));
        QVERIFY2(freeAt.isEmpty() || !QFileInfo::exists(path1) || readFile(path1) == r.data.at(1),
                 qPrintable(QStringLiteral("the unticked, incomplete file 1 was not held from the library: ") + freeAt));
    }

    // [rev2 mine-612b] review row: torrentIdOfFile against the id addTorrent gives, for v1, v2-only and hybrid torrents,
    // and what it does with files that are not torrents; then the engine: the same .torrent twice makes one row
    void rev2TorrentIdOfFile()
    {
        Rig r(QStringLiteral("exist_rev2_idof"));
        QVERIFY(r.up());
        const QString src = r.env.root + QStringLiteral("/kinds/Kinds Folder");
        writeFile(src + QStringLiteral("/a.bin"), randomBytes(70000, 501));
        writeFile(src + QStringLiteral("/b.bin"), randomBytes(50001, 502));
        struct Kind { const char *name; lt::create_flags_t flags; };
        const Kind kinds[] = {{"v1", lt::create_torrent::v1_only}, {"v2", lt::create_torrent::v2_only}, {"hybrid", {}}};
        QStringList bad;
        for (const Kind &k : kinds) {
            lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(src).toStdString()), 16384, k.flags);
            lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(src).absolutePath()).toStdString());
            std::vector<char> out;
            lt::bencode(std::back_inserter(out), ct.generate());
            const QString file = r.env.root + QStringLiteral("/kinds/%1.torrent").arg(QLatin1String(k.name));
            writeFile(file, QByteArray(out.data(), int(out.size())));
            const QString of = r.b.be->torrentIdOfFile(file);
            QString err;
            const QString added = r.b.be->addTorrent(file, QByteArray(), r.env.root + QStringLiteral("/kinds-save-%1").arg(QLatin1String(k.name)), true, {}, &err);
            qInfo("%s: torrentIdOfFile %s, addTorrent %s %s", k.name, qPrintable(of), qPrintable(added), qPrintable(err));
            if (of.isEmpty() || of != added) bad << QLatin1String(k.name);
            r.b.be->removeTorrent(added, false);
        }
        // not torrents
        const QString junk = r.env.root + QStringLiteral("/kinds/junk.torrent");
        writeFile(junk, randomBytes(4000, 9));
        const QString big = r.env.root + QStringLiteral("/kinds/big.torrent");
        writeFile(big, QByteArray(11 * 1000 * 1000, 'd'));
        const QString nearBig = r.env.root + QStringLiteral("/kinds/near.torrent");
        writeFile(nearBig, QByteArray("d4:infod") + QByteArray(9 * 1000 * 1000, '0'));
        const QString empty = r.env.root + QStringLiteral("/kinds/empty.torrent");
        writeFile(empty, QByteArray());
        QDir().mkpath(r.env.root + QStringLiteral("/kinds/dir.torrent"));
        for (const QString &f : {junk, big, nearBig, empty, r.env.root + QStringLiteral("/kinds/dir.torrent"), r.env.root + QStringLiteral("/kinds/missing.torrent")}) {
            QElapsedTimer t;
            t.start();
            const QString of = r.b.be->torrentIdOfFile(f);
            qInfo("%s: \"%s\" in %lld ms", qPrintable(QFileInfo(f).fileName()), qPrintable(of), t.elapsed());
            if (!of.isEmpty()) bad << QFileInfo(f).fileName();
        }
        // the engine: the v2-only .torrent twice, then the hybrid twice: one row each
        for (const char *k : {"v2", "hybrid"}) {
            DownloadRequest q;
            q.uri = r.env.root + QStringLiteral("/kinds/%1.torrent").arg(QLatin1String(k));
            const QString id1 = r.env.engine->download(q);
            QTest::qWait(1500);
            const QString id2 = r.env.engine->download(q);
            qInfo("%s twice: %s, %s; rows %lld", k, qPrintable(id1), qPrintable(id2), qint64(r.env.engine->downloads().size()));
            if (id1.isEmpty() || id1 != id2) bad << QStringLiteral("%1 twice").arg(QLatin1String(k));
        }
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral(", "))));
    }

    // [mine-612] a hybrid torrent (v1 and v2) whose row came from a magnet link of its v1 hash, then its .torrent opened:
    // the same row (the session knows the torrent by its truncated v2 hash, the link by the v1 hash)
    void hybridMagnetThenFile()
    {
        Rig r(QStringLiteral("exist_hybrid"));
        QVERIFY(r.up());
        const QString src = r.env.root + QStringLiteral("/hybrid/Hybrid Sample Folder");
        writeFile(src + QStringLiteral("/a.bin"), randomBytes(70000, 601));
        writeFile(src + QStringLiteral("/b.bin"), randomBytes(50001, 602));
        lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(src).toStdString()), 16384, {});
        lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(src).absolutePath()).toStdString());
        std::vector<char> out;
        lt::bencode(std::back_inserter(out), ct.generate());
        const QString file = r.env.root + QStringLiteral("/hybrid/Hybrid Sample.torrent");
        writeFile(file, QByteArray(out.data(), int(out.size())));
        QString v1;
        const QString best = r.b.be->torrentIdOfFile(file, &v1);
        QVERIFY(best.size() == 40 && v1.size() == 40 && v1 != best);
        DownloadRequest m;
        m.uri = QStringLiteral("magnet:?xt=urn:btih:%1&dn=Hybrid+Sample+Folder").arg(v1);
        const QString id1 = r.env.engine->download(m);
        QVERIFY(!id1.isEmpty());
        QString err;   // A seeds it: the magnet row gets its metadata (a row widens only then)
        QVERIFY(!r.a.be->addTorrent(QString(), QByteArray(out.data(), int(out.size())), r.env.root + QStringLiteral("/hybrid"), false, {}, &err).isEmpty());
        QVERIFY(QTest::qWaitFor([&] { return r.b.be->torrents().contains(v1); }, 30000));
        r.b.ctl->addPeer(v1, r.a.endpoint());
        QVERIFY2(waitEvent(QStringLiteral("the magnet row has its metadata and its names"), [&] {
            return r.b.be->snapshot(v1).hasMetadata && r.env.engine->transfer(id1).existWait == 0 && !r.b.be->namesWait(v1);
        }, 60000), qPrintable(r.row(id1)));
        qInfo("before the .torrent: %s; its hash %s; the session has %s", qPrintable(r.row(id1)), r.env.engine->transfer(id1).hashes.btih.toHex().left(8).constData(),
              qPrintable(r.b.be->torrents().join(QLatin1Char(' '))));
        DownloadRequest q;
        q.uri = file;
        const QString id2 = r.env.engine->download(q);
        qInfo("v1 %s, best %s: magnet row %s, .torrent row %s; rows %lld", qPrintable(v1.left(8)), qPrintable(best.left(8)), qPrintable(id1),
              qPrintable(id2), qint64(r.env.engine->downloads().size()));
        QCOMPARE(id2, id1);
        QCOMPARE(r.env.engine->downloads().size(), qsizetype(1));
    }

    // [rev2 mine-612c] the reviewer's row (the id cache, removed in mine-613): a .torrent replaced at the same path by ANOTHER torrent of the same size, with the
    // same time (a copy that keeps the time, a coarse clock): which row does the request reach?
    void rev2StaleIdCache()
    {
        Rig r(QStringLiteral("exist_rev2_stale"));
        QVERIFY(r.up());
        const DownloadRequest q = r.torrentFile();
        const QString path = q.uri;
        const QDateTime t0 = QFileInfo(path).lastModified();
        const QString id1 = r.env.engine->download(qEnvironmentVariableIsSet("REV2_SAMEPATH") ? q : r.magnet());   // the row of A: from its magnet
        QVERIFY(!id1.isEmpty());
        QVERIFY(waitEvent(QStringLiteral("row 1 has its torrent"), [&] { return r.env.engine->transfer(id1).hashes.btih.size() == 20; }, 30000));
        QVERIFY(r.peer(r.tid));
        QVERIFY(waitEvent(QStringLiteral("row 1 has its metadata"), [&] { return r.b.be->snapshot(r.tid).hasMetadata; }, 30000));
        // torrent B: the same names and sizes, other bytes
        for (int i = 0; i < kFiles.size(); ++i)
            writeFile(r.env.root + QStringLiteral("/seedB/") + kTorrentName + QLatin1Char('/') + kFiles.at(i), randomBytes(kSizes.at(i), quint32(7100 + i)));
        const QByteArray torB = makeTorrent(r.env.root + QStringLiteral("/seedB/") + kTorrentName);
        const QString tidB = idOf(torB);
        qInfo("A %s (%lld bytes), B %s (%lld bytes)", qPrintable(r.tid.left(8)), qint64(r.tor.size()), qPrintable(tidB.left(8)), qint64(torB.size()));
        if (torB.size() != r.tor.size()) QSKIP("the two .torrent files differ in size");
        // the window's look first (it fills the cache when it had not been filled), then the file is replaced
        (void)r.env.engine->hereFor(q);
        writeFile(path, torB);
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.setFileTime(t0, QFileDevice::FileModificationTime));
        }
        const QList<HereFile> here = r.env.engine->hereFor(q);
        const QString id2 = r.env.engine->download(q);
        QTest::qWait(1500);
        qInfo("B at the same path, size and time: hereFor %lld, download gives %s (row 1 %s); rows %lld; B in the session %d",
              qint64(here.size()), qPrintable(id2), qPrintable(id1), qint64(r.env.engine->downloads().size()), int(r.b.be->torrents().contains(tidB)));
        QVERIFY2(id2 != id1, "the request for torrent B reached the row of torrent A");
    }
#ifdef MX_BT_NAMES_GATE
    void finishedIsHere()
    {
        Rig r(QStringLiteral("exist_here"));
        QVERIFY(r.up());
        const QString id = r.start(r.singleFile(), false);
        QVERIFY(r.peer(r.singleTid));
        QVERIFY2(r.waitDone(id), qPrintable(r.row(id)));
        DownloadRequest q;
        q.uri = magnetOf(r.singleTid, kSingle);
        const QList<HereFile> here = r.env.engine->hereFor(q);
        QCOMPARE(here.size(), 1);
        QCOMPARE(here.first().rowId, id);
        QVERIFY(here.first().torrentRow);
        QCOMPARE(QDir::cleanPath(here.first().path), QDir::cleanPath(r.inc + QLatin1Char('/') + kSingle));
        DownloadRequest other;   // another torrent: nothing here
        other.uri = magnetOf(r.tid, kTorrentName);
        QVERIFY(r.env.engine->hereFor(other).isEmpty());
    }
#endif
};

QTEST_GUILESS_MAIN(TestExist)
#include "tst_engine_exist.moc"

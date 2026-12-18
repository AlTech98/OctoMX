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
#include <QtCore/QElapsedTimer>
#include <QtCore/QTimer>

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

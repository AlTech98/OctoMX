// SPDX-License-Identifier: GPL-3.0-or-later
// [own2-612] what TorrentBackend::fileOrigins and leftWord count as written (a delete takes a file of a torrent only by it, by a noted
// origin or by its content: Download::diskPlan). Two sessions on 127.0.0.1, the downloader at 200 B/s: blocks are asked
// of the seed and arrive a few bytes at a time, none is complete. Taken over from the second review of own2-612 (Q1:
// blocks only asked of a peer were counted, and a user's file at that wanted place was deleted). Every name is made up.
#include "bt_test_util.h"

#include <QtCore/QElapsedTimer>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>

using namespace bttest;

namespace {
constexpr int kPiece = 16384;
struct Made {
    QString id;
    QByteArray torrent;
    QString save;
};
Made makeData(const QString &save, const QString &top, const QList<QPair<QString, qint64>> &names, quint32 seed)
{
    Made m;
    m.save = save;
    const QString root = save + QLatin1Char('/') + top;
    for (int i = 0; i < names.size(); ++i)
        makeFile(root + QLatin1Char('/') + names.at(i).first, names.at(i).second, seed + quint32(i));
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(root).toStdString()), kPiece, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(save).toStdString());
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    m.torrent = QByteArray(out.data(), int(out.size()));
    m.id = infoHashOf(m.torrent);
    return m;
}
} // namespace

class TstBtWritten : public QObject {
    Q_OBJECT
private slots:
    // blocks asked of the seed and arriving slowly: nothing of them is in the file, nothing is counted
    void askedBlocksAreNotWritten()
    {
        const QString root = freshDir(QStringLiteral("own2-written"));
        const Made pack = makeData(root + QStringLiteral("/src"), QStringLiteral("Sample Pack"),
                                   {{QStringLiteral("Sample Clip 01.bin"), 2 * 1024 * 1024 + 123}, {QStringLiteral("Sample Clip 02.bin"), 40001}}, 911);
        Node seed(root + QStringLiteral("/s"));
        seed.create();
        QVERIFY(seed.start());
        QString err;
        QCOMPARE(seed.be->addTorrent(QString(), pack.torrent, pack.save, false, {}, &err), pack.id);
        QVERIFY(QTest::qWaitFor([&] { return seed.snap(pack.id).finished; }, 60000));
        Node a(root + QStringLiteral("/a"), /*limitLan*/ true);
        a.create();
        QVERIFY(a.start());
        a.ctl->setRateLimits(200, 0);
        const QString aSave = root + QStringLiteral("/a-data");
        QCOMPARE(a.be->addTorrent(QString(), pack.torrent, aSave, false, {}, &err), pack.id);
        QVERIFY(QTest::qWaitFor([&] { return a.snap(pack.id).hasMetadata; }, 20000));
        // the user's own file at the place of file 0 (a wanted file), put there after the torrent was added
        const QString f0 = aSave + QStringLiteral("/Sample Pack/Sample Clip 01.bin");
        QDir().mkpath(QFileInfo(f0).absolutePath());
        const QByteArray users = QByteArray("the user's own file, not the torrent's ") + QByteArray(100000, 'u');
        {
            QFile f(f0);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(users), qint64(users.size()));
        }
        a.ctl->addPeer(pack.id, seed.endpoint());
        QElapsedTimer t;
        t.start();
        // a block of file 0 asked of the seed (its piece in the download queue)
        QVERIFY2(QTest::qWaitFor([&] { return a.snap(pack.id).downloading.count(true) > 0; }, 60000), "nothing asked of the seed");
        qint64 most = 0;
        while (t.elapsed() < 8000) {
            const mx::TorrentBackend::FileOrigins fo = a.be->fileOrigins(pack.id);
            QVERIFY(fo.known);
            most = qMax(most, fo.written.value(0));
            QTest::qWait(250);
        }
        QFile f(f0);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray now = f.readAll();
        qInfo("%lld ms with blocks asked of the seed: at most %lld bytes of file 0 counted as written, done %lld; the user's "
              "file unchanged: %d", t.elapsed(), most, a.snap(pack.id).files.value(0).done, int(now == users));
        QVERIFY2(now == users, "a block was written into the file meanwhile (rate too high?)");
        QCOMPARE(most, qint64(0));
    }

    // [own2-612] TorrentBackend::leftWord with blocks only asked: the torrent leaves for a delete, the word counts nothing
    // of file 0 and the user's file there is unchanged; asked once only
    void leftWordAfterAskedBlocks()
    {
        const QString root = freshDir(QStringLiteral("own2-leftword-asked"));
        const Made pack = makeData(root + QStringLiteral("/src"), QStringLiteral("Sample Pack"),
                                   {{QStringLiteral("Sample Clip 01.bin"), 2 * 1024 * 1024 + 123}, {QStringLiteral("Sample Clip 02.bin"), 40001}}, 921);
        Node seed(root + QStringLiteral("/s"));
        seed.create();
        QVERIFY(seed.start());
        QString err;
        QCOMPARE(seed.be->addTorrent(QString(), pack.torrent, pack.save, false, {}, &err), pack.id);
        QVERIFY(QTest::qWaitFor([&] { return seed.snap(pack.id).finished; }, 60000));
        Node a(root + QStringLiteral("/a"), /*limitLan*/ true);
        a.create();
        QVERIFY(a.start());
        a.ctl->setRateLimits(200, 0);
        const QString aSave = root + QStringLiteral("/a-data");
        QCOMPARE(a.be->addTorrent(QString(), pack.torrent, aSave, false, {}, &err), pack.id);
        QVERIFY(QTest::qWaitFor([&] { return a.snap(pack.id).hasMetadata; }, 20000));
        const QString f0 = aSave + QStringLiteral("/Sample Pack/Sample Clip 01.bin");
        QDir().mkpath(QFileInfo(f0).absolutePath());
        const QByteArray users = QByteArray("the user's own file, not the torrent's ") + QByteArray(100000, 'u');
        {
            QFile f(f0);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(users), qint64(users.size()));
        }
        a.ctl->addPeer(pack.id, seed.endpoint());
        QVERIFY2(QTest::qWaitFor([&] { return a.snap(pack.id).downloading.count(true) > 0; }, 60000), "nothing asked of the seed");
        QTest::qWait(1000);
        a.be->wantLeftWord(pack.id);
        a.be->removeTorrent(pack.id, false);
        QVERIFY(QTest::qWaitFor([&] { return a.removed.contains(pack.id); }, 30000));
        const mx::TorrentBackend::FileOrigins w = a.be->leftWord(pack.id);
        qInfo() << "the word as it left: known" << w.known << "written" << w.written << "in" << w.savePath;
        QVERIFY(w.known);
        QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(w.savePath)), QDir::cleanPath(aSave));   // [own2-612] its folder
        QCOMPARE(w.written.value(0), qint64(0));
        QFile f(f0);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY2(f.readAll() == users, "a block was written into the file (rate too high?)");
        QVERIFY2(!a.be->leftWord(pack.id).known, "given twice");
    }

    // [own2-612] TorrentBackend::leftWord while blocks arrive fast: every file that holds a byte of the torrent once it
    // has left (a byte not zero: the data here has none) is counted in the word. A file it does not count and that is
    // there holds only zeros. Taken at several moments of the download, 60 small files across the pieces
    void leftWordCountsEveryWrittenFile_data()
    {
        QTest::addColumn<int>("afterMs");
        for (int ms : {300, 700, 1200, 2000, 3000})
            QTest::newRow(qPrintable(QStringLiteral("%1 ms").arg(ms))) << ms;
    }
    void leftWordCountsEveryWrittenFile()
    {
        QFETCH(int, afterMs);
        const QString root = freshDir(QStringLiteral("own2-leftword-all-%1").arg(afterMs));
        QList<QPair<QString, qint64>> names;
        for (int i = 0; i < 60; ++i)
            names << qMakePair(QStringLiteral("Part %1/Sample Note %2.bin").arg(i / 10).arg(i, 2, 10, QLatin1Char('0')), qint64(9000 + 1777 * (i % 13)));
        const Made pack = makeData(root + QStringLiteral("/src"), QStringLiteral("Sample Notes"), names, 1301);
        Node seed(root + QStringLiteral("/s"));
        seed.create();
        QVERIFY(seed.start());
        QString err;
        QCOMPARE(seed.be->addTorrent(QString(), pack.torrent, pack.save, false, {}, &err), pack.id);
        QVERIFY(QTest::qWaitFor([&] { return seed.snap(pack.id).finished; }, 60000));
        Node a(root + QStringLiteral("/a"), /*limitLan*/ true);
        a.create();
        QVERIFY(a.start());
        a.ctl->setRateLimits(300 * 1000, 0);
        const QString aSave = root + QStringLiteral("/a-data");
        QCOMPARE(a.be->addTorrent(QString(), pack.torrent, aSave, false, {}, &err), pack.id);
        QVERIFY(QTest::qWaitFor([&] { return a.snap(pack.id).hasMetadata; }, 20000));
        const mx::TorrentSnapshot sn = a.snap(pack.id);
        a.ctl->addPeer(pack.id, seed.endpoint());
        QVERIFY2(QTest::qWaitFor([&] { return a.snap(pack.id).downloading.count(true) > 0 || a.haveCount(pack.id) > 0; }, 60000), "nothing asked");
        QTest::qWait(afterMs);
        a.be->wantLeftWord(pack.id);
        a.be->removeTorrent(pack.id, false);
        QVERIFY(QTest::qWaitFor([&] { return a.removed.contains(pack.id); }, 30000));
        const mx::TorrentBackend::FileOrigins w = a.be->leftWord(pack.id);
        QVERIFY(w.known);
        QTest::qWait(500);   // (nothing is written after it left: looked at a moment later)
        int there = 0, counted = 0, data = 0;
        QStringList missed;
        for (int i = 0; i < sn.files.size(); ++i) {
            const QString path = QDir(aSave).filePath(sn.files.at(i).path);
            if (w.written.value(i) > 0) ++counted;
            QFile f(path);
            if (!f.exists()) continue;
            ++there;
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QByteArray all = f.readAll();
            if (all.count('\0') == all.size()) continue;
            ++data;
            if (w.written.value(i) <= 0) missed << sn.files.at(i).path;
        }
        qInfo("after %d ms: %d files there, %d with data, %d counted in the word; with data and not counted: %lld",
              afterMs, there, data, counted, qint64(missed.size()));
        QVERIFY2(missed.isEmpty(), qPrintable(missed.join(QStringLiteral(", "))));
    }

    // [own2-612] (the review of own2d) the other way: a file the word counts holds at least that many bytes of the torrent
    // once it has left (of the torrent's zero bytes nothing can be told: those count as there). No rate limit: many
    // blocks in the disk queue as it leaves. 60 small files, 8 moments of the download
    void leftWordCountsNoMoreThanOnDisk_data()
    {
        QTest::addColumn<int>("afterMs");
        for (int ms : {50, 150, 300, 500, 800, 1200, 1700, 2500})
            QTest::newRow(qPrintable(QStringLiteral("%1 ms").arg(ms))) << ms;
    }
    void leftWordCountsNoMoreThanOnDisk()
    {
        QFETCH(int, afterMs);
        const QString root = freshDir(QStringLiteral("own2-leftword-over-%1").arg(afterMs));
        QList<QPair<QString, qint64>> names;
        for (int i = 0; i < 60; ++i)
            names << qMakePair(QStringLiteral("Part %1/Sample Note %2.bin").arg(i / 10).arg(i, 2, 10, QLatin1Char('0')), qint64(9000 + 1777 * (i % 13)));
        const Made pack = makeData(root + QStringLiteral("/src"), QStringLiteral("Sample Notes"), names, 1301);
        Node seed(root + QStringLiteral("/s"));
        seed.create();
        QVERIFY(seed.start());
        QString err;
        QCOMPARE(seed.be->addTorrent(QString(), pack.torrent, pack.save, false, {}, &err), pack.id);
        QVERIFY(QTest::qWaitFor([&] { return seed.snap(pack.id).finished; }, 60000));
        Node a(root + QStringLiteral("/a"), /*limitLan*/ true);
        a.create();
        QVERIFY(a.start());
        a.ctl->setRateLimits(0, 0);
        const QString aSave = root + QStringLiteral("/a-data");
        QCOMPARE(a.be->addTorrent(QString(), pack.torrent, aSave, false, {}, &err), pack.id);
        QVERIFY(QTest::qWaitFor([&] { return a.snap(pack.id).hasMetadata; }, 20000));
        const mx::TorrentSnapshot sn = a.snap(pack.id);
        a.ctl->addPeer(pack.id, seed.endpoint());
        QVERIFY2(QTest::qWaitFor([&] { return a.snap(pack.id).downloading.count(true) > 0 || a.haveCount(pack.id) > 0; }, 60000), "nothing asked");
        QTest::qWait(afterMs);
        a.be->wantLeftWord(pack.id);
        a.be->removeTorrent(pack.id, false);
        QVERIFY(QTest::qWaitFor([&] { return a.removed.contains(pack.id); }, 30000));
        const mx::TorrentBackend::FileOrigins w = a.be->leftWord(pack.id);
        QVERIFY(w.known);
        QTest::qWait(500);   // (nothing is written after it left: looked at a moment later)
        int counted = 0;
        QStringList over;
        for (int i = 0; i < sn.files.size(); ++i) {
            const qint64 c = w.written.value(i);
            if (c <= 0) continue;
            ++counted;
            QFile f(QDir(aSave).filePath(sn.files.at(i).path)), src(QDir(pack.save).filePath(sn.files.at(i).path));
            QByteArray got;
            if (f.open(QIODevice::ReadOnly)) got = f.readAll();
            QVERIFY(src.open(QIODevice::ReadOnly));
            const QByteArray want = src.readAll();
            qint64 same = 0;
            for (qsizetype k = 0; k < qMin(got.size(), want.size()); ++k) same += got.at(k) == want.at(k) && want.at(k) != '\0' ? 1 : 0;
            const qint64 zeros = want.count('\0');
            if (same + zeros < qMin(c, qint64(want.size())))
                over << QStringLiteral("%1: counted %2, the torrent's bytes there %3 of %4").arg(sn.files.at(i).path).arg(c).arg(same).arg(want.size());
        }
        qInfo("after %d ms: %d files counted in the word; counted beyond what is there: %lld", afterMs, counted, qint64(over.size()));
        QVERIFY2(over.isEmpty(), qPrintable(over.join(QStringLiteral("; "))));
    }
};

QTEST_GUILESS_MAIN(TstBtWritten)
#include "tst_bt_written.moc"

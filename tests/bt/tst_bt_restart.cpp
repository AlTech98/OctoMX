// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: BitTorrent plugin: persistence across a clean restart and across kill -9.
#include <QtCore/QElapsedTimer>
#include <QtCore/QProcess>
#include <QtCore/QTextStream>
#include <QtCore/QTimer>

#include <cstdio>
#include <cstring>

#include "bt_test_util.h"
#include "lt2015_fixture.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

#include "sync_waits.h"   // [flaky-1]

#include <libtorrent/read_resume_data.hpp>

using namespace bttest;

namespace {
constexpr int kPiece = 256 * 1024;

QStringList g_btLog;
QtMessageHandler g_prevHandler = nullptr;
void captureHandler(QtMsgType t, const QMessageLogContext &ctx, const QString &msg)
{
    if (ctx.category && qstrcmp(ctx.category, "mx.bt") == 0)
        g_btLog << msg;
    if (g_prevHandler)
        g_prevHandler(t, ctx, msg);
}

QSet<int> toSet(const QList<int> &l) { return QSet<int>(l.cbegin(), l.cend()); }

// [flaky-1] the pieces a resume file claims (-1: none, or not readable)
int savedPieces(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return -1;
    const QByteArray b = f.readAll();
    lt::error_code ec;
    const lt::add_torrent_params p = lt::read_resume_data(lt::span<char const>(b.constData(), b.size()), ec);
    return ec ? -1 : int(p.have_pieces.count());
}

// child mode: download until killed, print "t=<ms> have=<n>" once per second
int runChild(const QString &profile, const QString &torrentPath, const QString &dl, const QString &peer, int rateBps)
{
    // [flaky-1] from before the plugin starts its 30 s save timer (in create()): "t" is the time of that timer too
    // (it began after start() and the add, which took seconds on a busy machine, and the first save came before 26 s)
    QElapsedTimer el;
    el.start();
    Node n(profile, /*limitLan*/ true);
    n.create();
    if (!n.start())
        return 2;
    QString err;
    const QString id = n.be->addTorrent(torrentPath, {}, dl, false, {}, &err);
    if (id.isEmpty())
        return 3;
    n.ctl->setRateLimits(rateBps, 0);
    n.ctl->addPeer(id, peer);
    QTimer t;
    QObject::connect(&t, &QTimer::timeout, [&] {
        std::printf("t=%lld have=%d\n", el.elapsed(), int(n.done[id].size()));
        std::fflush(stdout);
    });
    t.start(1000);
    return QCoreApplication::exec();
}
} // namespace

class TstBtRestart : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        mx::registerMetaTypes();
        g_prevHandler = qInstallMessageHandler(captureHandler);
    }
    void stopMidDownloadAndRestore();
    void crashLosesAtMostOneSaveInterval();
    void updateFromLibtorrent2015();
    void restoredSeedSyncsNoPayload();
    void midCheckSaveSyncsOnce();
};

void TstBtRestart::stopMidDownloadAndRestore()
{
    const QString root = freshDir(QStringLiteral("restart1"));
    const QString src = root + QStringLiteral("/share/big.bin");
    makeFile(src, 40 * 1024 * 1024 + 555, 31);
    const QByteArray tor = makeTorrent(src, kPiece);
    const QString id = infoHashOf(tor);
    const int numPieces = int((QFileInfo(src).size() + kPiece - 1) / kPiece);
    // a second torrent that stays paused, with its own save path and priority
    makeFile(root + QStringLiteral("/share2/other.bin"), 300 * 1024, 32);
    const QByteArray tor2 = makeTorrent(root + QStringLiteral("/share2/other.bin"), 64 * 1024);
    const QString id2 = infoHashOf(tor2);

    Node a(root + QStringLiteral("/a"));
    a.create();
    QVERIFY(a.start());
    QString err;
    QCOMPARE(a.be->addTorrent(QString(), tor, root + QStringLiteral("/share"), false, {}, &err), id);
    QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 30000));

    const QString bProfile = root + QStringLiteral("/b");
    const QString dl = root + QStringLiteral("/b-dl"), dl2 = root + QStringLiteral("/b-dl2");
    QList<int> reserved;
    for (int i = numPieces - 10; i < numPieces; ++i)
        reserved << i;
    int haveAtStop = 0;
    QSet<int> doneBefore;
    {
        Node b(bProfile, /*limitLan*/ true);
        b.create();
        QVERIFY(b.start());
        b.ctl->setRateLimits(4 * 1024 * 1024, 0);
        QCOMPARE(b.be->addTorrent(QString(), tor, dl, false, {}, &err), id);
        QCOMPARE(b.be->addTorrent(QString(), tor2, dl2, true, {}, &err), id2);
        b.be->setTorrentPriority(id2, 1);
        b.be->reservePieces(id, reserved, true);
        b.ctl->addPeer(id, a.endpoint());
        QVERIFY(QTest::qWaitFor([&] { return b.done[id].size() >= numPieces * 4 / 10; }, 60000));
        QVERIFY(b.finished.isEmpty());
        // [flaky-1] stop() waits for its synced writes as long as the disk takes ([safe-1]); on a busy machine
        // that alone was up to 14 s. The 4 s hold for the rest of it (sync_waits.h)
        const syncwaits::Count syncsBefore = syncwaits::now();
        QElapsedTimer el;
        el.start();
        b.plugin->stop();   // saves resume data of every torrent + session state
        const qint64 stopMs = el.elapsed(), diskMs = syncwaits::mostOneThreadMs(syncsBefore, syncwaits::now());
        qInfo("stop() took %lld ms, %lld ms of it waiting for the disk to confirm synced writes", stopMs, diskMs);
        QVERIFY2(stopMs - diskMs < 4000, qPrintable(QStringLiteral("%1 ms, %2 ms of it in syncs").arg(QString::number(stopMs), QString::number(diskMs))));
        doneBefore = toSet(b.done[id]);
        haveAtStop = doneBefore.size();
        for (int p : reserved)
            QVERIFY(!doneBefore.contains(p));
        el.restart();
        b.destroy();
        qInfo("destroy took %lld ms; %d of %d pieces verified at stop", el.elapsed(), haveAtStop, numPieces);
    }
    QVERIFY(QFileInfo::exists(bProfile + QStringLiteral("/bt/session.dat")));
    QVERIFY(QFileInfo::exists(bProfile + QStringLiteral("/bt/torrents/%1.fastresume").arg(id)));
    QVERIFY(QFileInfo::exists(bProfile + QStringLiteral("/bt/torrents/%1.torrent").arg(id)));

    // [flaky-1] stop() returned with the resume data on the disk: the pieces it says are there before the restore
    // reads them (once in about 30 runs on a busy machine the restore came up with none; this tells which side)
    const QString resumeOfId = bProfile + QStringLiteral("/bt/torrents/%1.fastresume").arg(id);
    const int savedBefore = savedPieces(resumeOfId);
    QVERIFY2(savedBefore >= haveAtStop, qPrintable(QStringLiteral("%1 pieces verified at stop, the resume data on the disk holds %2")
                                                       .arg(QString::number(haveAtStop), QString::number(savedBefore))));

    g_btLog.clear();
    Node b2(bProfile, true);
    b2.create();   // init only: state must be there before start()
    QCOMPARE(QSet<QString>(b2.be->torrents().cbegin(), b2.be->torrents().cend()), (QSet<QString>{id, id2}));
    const mx::TorrentSnapshot r1 = b2.snap(id);
    QVERIFY(r1.hasMetadata);
    QCOMPARE(r1.savePath, dl);
    // pieces still in flight at stop() may complete before the session is torn down; they are
    // saved too, so the restored set is a superset of what was signalled before stop()
    QVERIFY2(r1.have.count(true) >= haveAtStop,
             qPrintable(QStringLiteral("%1 pieces verified at stop, %2 in the resume data before the restore, %3 after it, %4 restored")
                            .arg(QString::number(haveAtStop), QString::number(savedBefore), QString::number(savedPieces(resumeOfId)),
                                 QString::number(r1.have.count(true)))));
    for (int p : doneBefore)
        QVERIFY(r1.have.testBit(p));
    QSet<int> restoredSet;
    for (int i = 0; i < r1.numPieces; ++i)
        if (r1.have.testBit(i))
            restoredSet.insert(i);
    haveAtStop = restoredSet.size();
    doneBefore = restoredSet;
    QVERIFY(!r1.paused);
    const mx::TorrentSnapshot r2 = b2.snap(id2);
    QVERIFY(r2.paused);
    // the resume data of a restored torrent is read in the background: on a busy disk the first
    // snapshot can still show it as being checked; it must settle as paused without being started
    if (r2.state != mx::TransferState::Paused)
        qInfo() << "restored paused torrent first seen as" << int(r2.state) << r2.statusText;
    QTRY_COMPARE_WITH_TIMEOUT(b2.snap(id2).state, mx::TransferState::Paused, 15000);
    QCOMPARE(r2.savePath, dl2);
    QCOMPARE(b2.be->pieceHash(id, 3), a.be->pieceHash(id, 3));

    QVERIFY(b2.start());
    b2.ctl->addPeer(id, a.endpoint());
    QVERIFY2(QTest::qWaitFor([&] { return b2.finished.contains(id); }, 60000), qPrintable(b2.snap(id).statusText));
    QTest::qWait(1200);
    qInfo("seeder uploaded %lld bytes in total (torrent %lld)", a.snap(id).uploadedBytes, QFileInfo(src).size());
    // nothing verified before the restart was transferred again (slack: blocks in flight at stop)
    QVERIFY(a.snap(id).uploadedBytes <= QFileInfo(src).size() + 12 * kPiece);
    const QSet<int> doneAfter = toSet(b2.done[id]);
    qInfo("after restart: downloaded %d more pieces, %d were restored", int(doneAfter.size()), haveAtStop);
    QVERIFY(!doneAfter.intersects(doneBefore));               // nothing verified was downloaded again
    QCOMPARE(int(doneAfter.size()) + haveAtStop, numPieces);
    for (int p : reserved)
        QVERIFY(doneAfter.contains(p));                       // reservations were cleared by the restart
    QCOMPARE(sha1File(dl + QStringLiteral("/big.bin")), sha1File(src));
    for (const QString &m : std::as_const(g_btLog))
        QVERIFY2(!m.contains(QLatin1String("fastresume")) && !m.contains(QLatin1String("rejected")), qPrintable(m));
    // paused torrent is still paused once online
    QTest::qWait(1500);
    QVERIFY(b2.snap(id2).paused);
    QCOMPARE(b2.snap(id2).totalDone, 0);
}

void TstBtRestart::crashLosesAtMostOneSaveInterval()
{
    const QString root = freshDir(QStringLiteral("restart2"));
    const QString src = root + QStringLiteral("/share/crash.bin");
    makeFile(src, 40 * 1024 * 1024 + 99, 41);
    const QByteArray tor = makeTorrent(src, kPiece);
    const QString id = infoHashOf(tor);
    const QString tpath = root + QStringLiteral("/crash.torrent");
    {
        QFile f(tpath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(tor);
    }
    Node a(root + QStringLiteral("/a"));
    a.create();
    QVERIFY(a.start());
    QString err;
    QCOMPARE(a.be->addTorrent(QString(), tor, root + QStringLiteral("/share"), false, {}, &err), id);
    QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 30000));

    const QString profile = root + QStringLiteral("/c"), dl = root + QStringLiteral("/c-dl");
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    child.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("--child"), profile, tpath, dl, a.endpoint(), QString::number(600 * 1024)});
    QVERIFY(child.waitForStarted(10000));
    QList<QPair<qint64, int>> samples;
    QElapsedTimer el;
    el.start();
    const auto readSamples = [&] {
        child.waitForReadyRead(500);
        while (child.canReadLine()) {
            const QString line = QString::fromLatin1(child.readLine()).trimmed();
            const QStringList kv = line.split(QLatin1Char(' '));
            if (kv.size() == 2)
                samples.append({kv[0].mid(2).toLongLong(), kv[1].mid(5).toInt()});
        }
    };
    const auto have26 = [&] {
        int h = 0;
        for (const auto &s : std::as_const(samples))
            if (s.first <= 26000)
                h = s.second;
        return h;
    };
    while (el.elapsed() < 37000 && child.state() == QProcess::Running)
        readSamples();
    // [flaky-1] the kill comes after the periodic save of 30 s is on the disk, not 7 s after it was asked for: on a busy
    // machine its synced writes took longer (0 pieces restored, 55 expected). The child runs on until its resume data
    // holds what it had at 26 s (one more save interval and the disk's time at the most), and one sample longer (the
    // last sample is not older than what the save holds)
    const QString resumePath = profile + QStringLiteral("/bt/torrents/") + id + QStringLiteral(".fastresume");
    while (child.state() == QProcess::Running && el.elapsed() < 100000 && (have26() == 0 || savedPieces(resumePath) < have26()))
        readSamples();
    const qsizetype sampled = samples.size();
    while (child.state() == QProcess::Running && el.elapsed() < 110000 && samples.size() == sampled)
        readSamples();
    const int savedAtKill = savedPieces(resumePath);
    qInfo("the resume data held %d pieces %lld ms after the child started", savedAtKill, el.elapsed());
    QCOMPARE(child.state(), QProcess::Running);
    child.kill();   // SIGKILL: no shutdown code runs
    QVERIFY(child.waitForFinished(10000));
    QVERIFY(!samples.isEmpty());
    const int haveAtKill = samples.last().second;
    const int haveAt26 = have26();
    qInfo("child killed at t=%lld ms with %d pieces; %d pieces at t<=26 s", samples.last().first, haveAtKill, haveAt26);
    QVERIFY(haveAt26 > 0);

    Node r(profile, true);
    r.create();
    QVERIFY(r.be->torrents().contains(id));
    const int restored = r.snap(id).have.count(true);
    qInfo("restored after kill -9: %d pieces (lost %d pieces ≈ %.1f s at 600 KiB/s)", restored, haveAtKill - restored,
          (haveAtKill - restored) * double(kPiece) / (600 * 1024));
    QVERIFY(restored >= haveAt26);           // the periodic save (every 30 s) made it to disk
    QVERIFY(restored <= haveAtKill);
    QVERIFY((haveAtKill - restored) * double(kPiece) / (600 * 1024) <= 60.0);
    // and it completes from there, after the recheck-free restore. No snapshot on the way shows less than what was
    // restored (libtorrent names no piece until it has looked at the resume data: shown as 0 % for a moment)
    int least = restored;
    QString when;
    const auto look = [&] {
        const mx::TorrentSnapshot sn = r.snap(id);
        if (const int n = int(sn.have.count(true)); n < least) {
            least = n;
            when = QStringLiteral("%1 pieces in all, %2").arg(sn.numPieces).arg(sn.statusText);
        }
    };
    QVERIFY(r.start());
    QElapsedTimer first;
    first.start();
    while (first.elapsed() < 3000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        look();
        QThread::msleep(1);
    }
    QVERIFY2(least >= restored, qPrintable(QStringLiteral("%1 pieces restored, %2 shown for a moment (%3)").arg(QString::number(restored), QString::number(least), when)));
    r.ctl->addPeer(id, a.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return r.finished.contains(id); }, 60000));
    QCOMPARE(sha1File(dl + QStringLiteral("/crash.bin")), sha1File(src));
}

// [lt-1] an update from a version with libtorrent 2.0.15: its resume data, .torrent and part file are read,
// nothing is fetched again
void TstBtRestart::updateFromLibtorrent2015()
{
    auto unpack = [](const char *b64) { return qUncompress(QByteArray::fromBase64(b64)); };
    auto write = [](const QString &path, const QByteArray &d) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(d) == d.size();
    };
    const qint64 size = 100000;
    QByteArray all(2 * size, Qt::Uninitialized);
    for (qint64 i = 0; i < all.size(); ++i)
        all[i] = char((i * 31 + (i >> 8)) & 0xff);
    const QString root = freshDir(QStringLiteral("update2015"));
    const QString id = QStringLiteral("7453d85856ae7a61c5a322143737e9e652edbeb0");
    const QByteArray torrent = unpack(lt2015::kTorrent);
    QCOMPARE(infoHashOf(torrent), id);

    // the profile and the data as the old version left them
    const QString dl = root + QStringLiteral("/dl"), tor = root + QStringLiteral("/b/bt/torrents/") + id;
    QVERIFY(write(dl + QStringLiteral("/old/a.bin"), all.left(size)));
    QVERIFY(write(dl + QLatin1Char('/') + QString::fromLatin1(lt2015::kPartsName), unpack(lt2015::kParts)));
    QVERIFY(write(tor + QStringLiteral(".torrent"), torrent));
    QVERIFY(write(tor + QStringLiteral(".fastresume"), unpack(lt2015::kResume)));
    QJsonObject rec;
    rec.insert(QStringLiteral("id"), id);
    rec.insert(QStringLiteral("savePath"), dl);
    rec.insert(QStringLiteral("name"), QStringLiteral("old"));
    rec.insert(QStringLiteral("added"), QStringLiteral("2026-11-01T10:00:00.000Z"));
    QVERIFY(write(tor + QStringLiteral(".json"), QJsonDocument(rec).toJson()));

    Node b(root + QStringLiteral("/b"));
    b.create();
    QVERIFY(b.start());
    // [flaky-1] the resume data of a restored torrent is read in the background (see stopMidDownloadAndRestore): waited
    // for until its pieces are there, not 1.5 s (on a busy machine it had none yet). A wrong state still fails below
    (void)QTest::qWaitFor([&] { return b.snap(id).hasMetadata && b.haveCount(id) >= 4 && b.snap(id).files.size() == 2; }, 30000);
    const mx::TorrentSnapshot s = b.snap(id);
    QVERIFY(s.hasMetadata);
    QVERIFY(s.paused);
    QCOMPARE(b.haveCount(id), 4);
    QCOMPARE(s.files.size(), 2);
    QCOMPARE(s.files.at(0).priority, 4);
    QCOMPARE(s.files.at(0).done, size);
    QCOMPARE(s.files.at(1).priority, 0);
    QVERIFY2(s.errorText.isEmpty(), qPrintable(s.errorText));

    // the second file is wanted now: what the old version kept in the part file is used, only the rest is fetched
    Node a(root + QStringLiteral("/a"));
    a.create();
    QVERIFY(a.start());
    QVERIFY(write(root + QStringLiteral("/share/old/a.bin"), all.left(size)));
    QVERIFY(write(root + QStringLiteral("/share/old/b.bin"), all.mid(size)));
    QString err;
    QCOMPARE(a.be->addTorrent(QString(), torrent, root + QStringLiteral("/share"), false, {}, &err), id);
    QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 30000));
    b.be->setWantedFiles(id, {0, 1});
    b.be->resumeTorrent(id);
    b.ctl->addPeer(id, a.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return b.haveCount(id) == 7 && b.snap(id).finished; }, 60000));
    for (int p = 0; p < 4; ++p)
        QVERIFY2(!b.done.value(id).contains(p), qPrintable(QStringLiteral("piece %1 was fetched again").arg(p)));
    b.destroy();   // everything is written
    QFile f(dl + QStringLiteral("/old/b.bin"));
    QVERIFY(f.open(QIODevice::ReadOnly));
    QVERIFY(f.readAll() == all.mid(size));
}

// [eng-1] a torrent restored from resume data that libtorrent accepts: its start and its quit do not sync every file
// of it. The check that libtorrent does at the add marked every file for a sync at the next save, which ran on the
// session's thread: with a restored torrent of 400 or 2,000 files a test's start found no listening port in 10 s
// on a busy disk, and a quit's save took as long. The resume data claims only synced pieces ([safe-1]); without
// it (deleted here) every file is synced, as before
void TstBtRestart::restoredSeedSyncsNoPayload()
{
#ifndef Q_OS_LINUX
    QSKIP("the syncs are counted on Linux (sync_waits.h)");
#else
    // MX_TEST_RESTART_FILES: more files, to measure how long the session's thread waits (the review of eng-1: 2,000)
    const int kFiles = qMax(300, qEnvironmentVariableIntValue("MX_TEST_RESTART_FILES"));
    constexpr int kSmallPiece = 16 * 1024;
    const QString root = freshDir(QStringLiteral("restart-many"));
    const QString dir = root + QStringLiteral("/share/many");
    for (int i = 0; i < kFiles; ++i)
        makeFile(dir + QStringLiteral("/f%1.bin").arg(i, 4, 10, QLatin1Char('0')), kSmallPiece + 7 * i, quint32(700 + i));
    const QByteArray tor = makeTorrent(dir, kSmallPiece);
    const QString id = infoHashOf(tor);
    QVERIFY(!id.isEmpty());
    const QString profile = root + QStringLiteral("/a");
    const QString resumePath = profile + QStringLiteral("/bt/torrents/") + id + QStringLiteral(".fastresume");
    qint64 freshAdd = 0;
    {
        const qint64 before = syncwaits::calls();
        Node a(profile);
        a.create();
        QVERIFY(a.start());
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, root + QStringLiteral("/share"), false, {}, &err), id);
        QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 120000));
        a.plugin->stop();   // its resume data, written after its files were synced
        freshAdd = syncwaits::calls() - before;
        qInfo("added over its files, checked and stopped: %lld syncs (%d files)", freshAdd, kFiles);
    }
    QVERIFY(QFileInfo::exists(resumePath));
    // a start, the check at the add, a quit: the records and the resume data are synced, not the payload. Each part
    // says how many syncs ran and how long the thread that waited most (the session's) waited for them
    const auto restart = [&](const char *what, qint64 *syncs) {
        const qint64 before = syncwaits::calls();
        const syncwaits::Count w0 = syncwaits::now();
        QElapsedTimer el;
        el.start();
        {
            Node b(profile);
            b.create();
            // without resume data the save asked for at the add syncs every file on the session's thread, before
            // it sees its listening sockets (300 syncs took more than 10 s here): the bound only catches a hang
            QVERIFY(b.start(180000));
            const qint64 portMs = el.elapsed();
            QVERIFY(QTest::qWaitFor([&] { return b.snap(id).finished; }, 120000));
            const qint64 finishedMs = el.elapsed();
            QTest::qWait(2000);   // the save asked for at the add
            const qint64 startSyncs = syncwaits::calls() - before;
            const syncwaits::Count w1 = syncwaits::now();
            QElapsedTimer q;
            q.start();
            b.plugin->stop();
            qInfo("%s, %d files: port after %lld ms, finished after %lld ms; start: %lld syncs, %lld ms waited; quit: %lld ms, "
                  "%lld syncs, %lld ms waited",
                  what, kFiles, portMs, finishedMs, startSyncs, syncwaits::mostOneThreadMs(w0, w1), q.elapsed(),
                  syncwaits::calls() - before - startSyncs, syncwaits::mostOneThreadMs(w1, syncwaits::now()));
        }
        *syncs = syncwaits::calls() - before;
    };
    // [eng-1] the resume data of this version carries the mark "octomx-synced" (bencoded: the key, then i1e)
    const QByteArray mark("13:octomx-syncedi1e");
    const auto resumeBytes = [&] {
        QFile f(resumePath);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    QVERIFY(resumeBytes().contains(mark));
    qint64 trusted = 0;
    restart("with its resume data", &trusted);
    if (QTest::currentTestFailed()) return;
    // resume data of an older version (5.2 to 5.5 synced nothing before they wrote it): the same without the mark,
    // not trusted, every file synced once; what this version writes then is trusted again
    {
        QByteArray old = resumeBytes();
        QVERIFY(old.contains(mark));
        old.replace(mark, QByteArray());
        QFile f(resumePath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(f.write(old), qint64(old.size()));
    }
    qint64 olderVersion = 0;
    restart("with resume data of an older version", &olderVersion);
    if (QTest::currentTestFailed()) return;
    QVERIFY(resumeBytes().contains(mark));
    qint64 afterOlder = 0;
    restart("with its resume data again", &afterOlder);
    if (QTest::currentTestFailed()) return;
    qint64 noResume = 0;
    QVERIFY(QFile::remove(resumePath));
    restart("without resume data", &noResume);
    if (QTest::currentTestFailed()) return;
    QVERIFY2(trusted < kFiles / 4, qPrintable(QString::number(trusted)));
    // [eng-1] the add over its files syncs every file once (the save at the add claimed nothing yet), not twice
    QVERIFY2(freshAdd >= kFiles && freshAdd < kFiles + kFiles / 4, qPrintable(QString::number(freshAdd)));
    QVERIFY2(olderVersion >= kFiles, qPrintable(QString::number(olderVersion)));
    QVERIFY2(afterOlder < kFiles / 4, qPrintable(QString::number(afterOlder)));
    QVERIFY2(noResume >= kFiles, qPrintable(QString::number(noResume)));   // the counter sees them: they are not lost
#endif
}

// [eng-1] the save asked for at the add, taken by libtorrent in the middle of the check (a busy machine; forced by the
// seam MX_TEST_RESUME_MID_CHECK): it claims the pieces checked so far. Every file is synced once all the same, not again
// after the check; the resume data written then is the whole one, with the mark
void TstBtRestart::midCheckSaveSyncsOnce()
{
#ifndef Q_OS_LINUX
    QSKIP("the syncs are counted on Linux (sync_waits.h)");
#else
    constexpr int kFiles = 300, kSmallPiece = 16 * 1024;
    const QString root = freshDir(QStringLiteral("restart-midcheck"));
    const QString dir = root + QStringLiteral("/share/many");
    for (int i = 0; i < kFiles; ++i)
        makeFile(dir + QStringLiteral("/f%1.bin").arg(i, 4, 10, QLatin1Char('0')), kSmallPiece + 7 * i, quint32(900 + i));
    const QByteArray tor = makeTorrent(dir, kSmallPiece);
    const QString id = infoHashOf(tor);
    QVERIFY(!id.isEmpty());
    const QString profile = root + QStringLiteral("/a");
    qputenv("MX_TEST_RESUME_MID_CHECK", "3");
    struct Unset { ~Unset() { qunsetenv("MX_TEST_RESUME_MID_CHECK"); } } unset;
    const qint64 before = syncwaits::calls();
    {
        Node a(profile);
        a.create();
        QVERIFY(a.start());
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, root + QStringLiteral("/share"), false, {}, &err), id);
        QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 120000));
        a.plugin->stop();
    }
    const qint64 syncs = syncwaits::calls() - before;
    qInfo("added over its files, a save in the middle of the check, checked and stopped: %lld syncs (%d files)", syncs, kFiles);
    QVERIFY2(syncs >= kFiles && syncs < kFiles + kFiles / 4, qPrintable(QString::number(syncs)));
    QFile f(profile + QStringLiteral("/bt/torrents/") + id + QStringLiteral(".fastresume"));
    QVERIFY(f.open(QIODevice::ReadOnly));
    QVERIFY(f.readAll().contains(QByteArray("13:octomx-syncedi1e")));
#endif
}

int main(int argc, char **argv)
{
    if (argc >= 7 && std::strcmp(argv[1], "--child") == 0) {
        QCoreApplication app(argc, argv);
        mx::registerMetaTypes();
        return runChild(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]), QString::fromLocal8Bit(argv[4]),
                        QString::fromLocal8Bit(argv[5]), std::atoi(argv[6]));
    }
    QCoreApplication app(argc, argv);
    TstBtRestart tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "tst_bt_restart.moc"

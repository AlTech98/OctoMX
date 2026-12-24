// SPDX-License-Identifier: GPL-3.0-or-later
// [hash-1] Hashing the shared folders must not be felt (issues #10, #20) and never reads an unchanged
// file twice (#16): background priority, the disk cache of others, pause, speed limit, giving way to
// downloads, and who may overtake. Nothing here depends on the speed of the machine: a paused gate
// holds a file exactly where the test wants it.
#include <QtTest/QSignalSpy>
#include <QtTest/QtTest>

#include "mx/background.h"
#include "core/dao.h"
#include "core/database.h"
#include "mx/hash_gate.h"
#include "core/library.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"

#include <QtCore/QRandomGenerator>
#include <QtCore/QTemporaryDir>

#include <thread>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace mx;

namespace {
constexpr qint64 MB = 1 << 20;

QByteArray randomBytes(qint64 n, quint32 seed)
{
    QByteArray b(n, Qt::Uninitialized);
    QRandomGenerator g(seed);
    g.fillRange(reinterpret_cast<quint32 *>(b.data()), int(n / 4));
    return b;
}

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QCOMPARE(f.write(data), qint64(data.size()));
    f.flush();
    // long ago: nothing writes these files now
    QVERIFY(f.setFileTime(QDateTime::currentDateTime().addDays(-10), QFileDevice::FileModificationTime));
}

// A library over <dir>/share with its own database
struct Lib {
    QTemporaryDir dir;
    SimpleSettings settings;
    Database db;
    std::unique_ptr<Library> lib;
    QString share;

    Lib()
    {
        share = QDir::cleanPath(dir.path()) + QStringLiteral("/Share");
        QDir().mkpath(share);
        settings.setValue(keys::library::WatchFolders, false);
        settings.setValue(keys::transfers::ShareCompleted, false);
        db.open(dir.filePath(QStringLiteral("octomx.db")));
        lib = std::make_unique<Library>(&settings, &db);
    }
    ~Lib()
    {
        if (lib) lib->stop();
        lib.reset();
        db.close();
    }
    QString file(const QString &name) const { return share + QLatin1Char('/') + name; }
    void start()
    {
        lib->addFolder(share, true);
        lib->start();
    }
    void pause(bool on) { settings.setValue(keys::library::HashPaused, on); }
    // the folder was looked through (hashing may stand still)
    bool waitScanned(int files) { return QTest::qWaitFor([&] { return lib->fileCount() == files && lib->isScanning(); }, 30000); }
};
} // namespace

class TestHashing : public QObject {
    Q_OBJECT
private slots:
    // ------------------------------------------------------------------ the gate
    void restRules()
    {
        using L = HashGate::Load;
        // nothing else runs: the disk is free as long as the read kept it
        QCOMPARE(HashGate::restUs(L::None, 30000, 8000), qint64(8000));
        QCOMPARE(HashGate::restUs(L::None, 30000, 0), qint64(0));
        // downloads: a quarter of the time; a check: a tenth
        QCOMPARE(HashGate::restUs(L::Downloads, 30000, 8000), qint64(90000));
        QCOMPARE(HashGate::restUs(L::Check, 30000, 8000), qint64(270000));
        // never for ever, however slow the disk is
        QCOMPARE(HashGate::restUs(L::Check, 60000000, 60000000), qint64(5000000));
        // the main thread: at most 1 % for the networks, scans a tenth of the time
        QCOMPARE(Library::pushIntervalMs(0), 2000);
        QCOMPARE(Library::pushIntervalMs(500), 50000);
        QCOMPARE(Library::pushIntervalMs(100000), 300000);
        QCOMPARE(Library::rescanDelayMs(20), 3000);
        QCOMPARE(Library::rescanDelayMs(6000), 60000);
    }

    void gatePausesAndCancels()
    {
        HashGate g;
        HashGate::Job bulk, prompt;
        prompt.prompt = true;
        g.setPaused(true);
        QVERIFY(g.mustWait(bulk));
        QVERIFY(!g.mustWait(prompt));      // a finished download does not wait for the user's pause
        std::atomic<int> result{-1};
        std::thread t([&] { result = g.wait(bulk) ? 1 : 0; });
        QTest::qSleep(30);
        QCOMPARE(result.load(), -1);
        g.setPaused(false);
        t.join();
        QCOMPARE(result.load(), 1);
        // held while a prompt file is read, released by becoming prompt itself
        g.setPromptJobs(1);
        QVERIFY(g.mustWait(bulk));
        g.promote(bulk);
        QVERIFY(!g.mustWait(bulk));
        g.setPromptJobs(0);
        HashGate::Job other;
        g.setPaused(true);
        std::thread c([&] { result = g.wait(other) ? 1 : 0; });
        g.cancel();
        c.join();
        QCOMPARE(result.load(), 0);
        QVERIFY(!g.pace(other, MB, 0, 0));
    }

    void gateSpeedLimit()
    {
        HashGate g;
        HashGate::Job job;
        g.setLimit(10 * MB);
        QElapsedTimer t;
        t.start();
        for (int i = 0; i < 3; ++i) QVERIFY(g.pace(job, MB, 0, 0));
        QVERIFY2(t.elapsed() >= 290, qPrintable(QString::number(t.elapsed())));   // 3 MB at 10 MB/s
        // a file somebody waits for is not held
        HashGate::Job prompt;
        prompt.prompt = true;
        g.setLimit(1);
        QVERIFY(g.pace(prompt, MB, 1000, 1000));
        // the limit taken away ends a running rest
        std::atomic<bool> ended{false};
        std::thread w([&] { g.pace(job, MB, 0, 0); ended = true; });
        QTest::qSleep(20);
        QVERIFY(!ended);
        g.setLimit(0);
        w.join();
        QVERIFY(ended);
    }

    // ------------------------------------------------------------------ priority and the disk cache
    void threadPriority()
    {
        const QString own = background::threadPriorityText();
        QString low, idle;
        bool ok = false;
        std::thread a([&] { background::lowerThread(background::Level::Low); low = background::threadPriorityText(); });
        a.join();
        std::thread b([&] { ok = background::lowerThread(background::Level::Idle); idle = background::threadPriorityText(); });
        b.join();
        qInfo().noquote() << "this thread:" << own << "| low:" << low << "| idle:" << idle;
        QVERIFY(ok);
        QCOMPARE(background::threadPriorityText(), own);   // the thread only, not the program
#ifdef Q_OS_LINUX
        QCOMPARE(idle, QStringLiteral("nice 19, io idle"));
        QCOMPARE(low, QStringLiteral("nice 10, io class 2 level 7"));
#endif
    }

    void readerLeavesTheCacheAlone()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("cache.bin"));
        const QByteArray data = randomBytes(9 * MB + 4096, 5);
        writeFile(path, data);
        auto readAll = [&] {
            QByteArray all, buf(2 * MB, Qt::Uninitialized);
            background::Reader r(2 * MB);
            if (!r.open(path)) return all;
            for (int i = 0;; ++i) {
                if (i == 2) {   // a pause: closed and opened again at the same place
                    const qint64 at = r.offset();
                    r.close();
                    if (!r.open(path, at)) return QByteArray();
                }
                const qint64 n = r.read(buf.data());
                if (n <= 0) break;
                all += QByteArrayView(buf.constData(), n);
            }
            return all;
        };
        QCOMPARE(readAll(), data);
#ifdef Q_OS_LINUX
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QCOMPARE(fsync(f.handle()), 0);
        posix_fadvise(f.handle(), 0, 0, POSIX_FADV_DONTNEED);
        if (background::cachedShare(path) > 0.01) QSKIP("this file system keeps the pages (tmpfs)");
        QCOMPARE(readAll(), data);
        QVERIFY2(background::cachedShare(path) < 0.01, qPrintable(QString::number(background::cachedShare(path))));
        // what was there before stays there
        QCOMPARE(f.readAll(), data);
        QVERIFY(background::cachedShare(path) > 0.99);
        QCOMPARE(readAll(), data);
        QVERIFY(background::cachedShare(path) > 0.99);
#endif
    }

    // [flaky-1] a pause right after a block was read: the next block is being read ahead at that moment, and the pages
    // still on their way were not dropped (before the fix about half of these pauses left up to a whole block in the
    // cache; readerLeavesTheCacheAlone above pauses once and failed now and then)
    void readerPausedDuringTheReadAhead()
    {
#ifdef Q_OS_LINUX
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("ahead.bin"));
        writeFile(path, randomBytes(8 * MB, 6));
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QCOMPARE(fsync(f.handle()), 0);
        QByteArray buf(2 * MB, Qt::Uninitialized);
        int left = 0;
        double most = 0;
        for (int i = 0; i < 40; ++i) {
            posix_fadvise(f.handle(), 0, 0, POSIX_FADV_DONTNEED);
            if (background::cachedShare(path) > 0.01) QSKIP("this file system keeps the pages (tmpfs)");
            background::Reader r(2 * MB);
            QVERIFY(r.open(path));
            QCOMPARE(r.read(buf.data()), qint64(2 * MB));   // the second block is asked for now
            r.close();                                         // and the reader pauses at once
            const double share = background::cachedShare(path);
            if (share > 0) ++left;
            most = qMax(most, share);
        }
        qInfo("pauses right after a read: %d of 40 left pages in the cache, at most %.3f of the file", left, most);
        QCOMPARE(left, 0);
#else
        QSKIP("the read ahead is a Linux matter (posix_fadvise)");
#endif
    }

    // ------------------------------------------------------------------ the library
    void pauseAndResume()
    {
        Lib t;
        for (int i = 0; i < 3; ++i) writeFile(t.file(QStringLiteral("f%1.bin").arg(i)), randomBytes(3 * MB, 10 + i));
        t.pause(true);
        t.start();
        QVERIFY(t.waitScanned(3));
        QCOMPARE(t.lib->hashRuns(), 0);
        QCOMPARE(t.lib->hashingNote(), QStringLiteral("paused"));
        QCOMPARE(t.lib->scanStatus(), QStringLiteral("Hashing paused at 0 of 3"));
        // a finished download is hashed all the same, at once
        QSignalSpy hashed(t.lib.get(), &Library::fileHashed);
        const QString done = t.dir.filePath(QStringLiteral("done.bin"));
        writeFile(done, randomBytes(MB, 20));
        t.lib->requestHash(done);
        QTRY_COMPARE_WITH_TIMEOUT(hashed.count(), 1, 30000);
        QVERIFY(hashed.at(0).at(0).value<SharedFile>().hashed);
        QCOMPARE(t.lib->hashRuns(), 1);
        // and so is a waiting file of the shares, when somebody asks for it
        t.lib->requestHash(t.file(QStringLiteral("f1.bin")));
        QTRY_COMPARE_WITH_TIMEOUT(hashed.count(), 2, 30000);
        QCOMPARE(t.lib->hashRuns(), 2);
        t.pause(false);
        QVERIFY(t.lib->waitIdle(60000));
        QCOMPARE(t.lib->hashRuns(), 4);
        QCOMPARE(t.lib->sharedFiles().size(), 3);
        QVERIFY(t.lib->hashingNote().isEmpty());
    }

    void givesWayToDownloads()
    {
        Lib t;
        for (int i = 0; i < 2; ++i) writeFile(t.file(QStringLiteral("f%1.bin").arg(i)), randomBytes(MB, 30 + i));
        t.lib->setEngineLoad(HashGate::Load::Downloads);
        t.pause(true);
        t.start();
        QVERIFY(t.waitScanned(2));
        QCOMPARE(t.lib->hashingNote(), QStringLiteral("paused"));
        // never starved: it ends while the downloads go on
        t.settings.setValue(keys::library::HashLimit, 1);   // long enough to see the note
        t.pause(false);
        QCOMPARE(t.lib->hashingNote(), QStringLiteral("slower while downloads run"));
        const HashGate::Job torrents(true);   // [lt-1] made of the shares once the library has read them all
        QVERIFY(t.lib->hashGate()->mustWait(torrents));
        t.lib->setEngineLoad(HashGate::Load::Check);
        QCOMPARE(t.lib->hashingNote(), QStringLiteral("slower while a download is checked"));
        t.settings.setValue(keys::library::HashGiveWay, false);
        QVERIFY(t.lib->hashingNote().isEmpty());
        t.settings.setValue(keys::library::HashGiveWay, true);
        t.settings.setValue(keys::library::HashLimit, 0);
        QVERIFY(t.lib->waitIdle(60000));
        QCOMPARE(t.lib->sharedFiles().size(), 2);
        QVERIFY(!t.lib->hashGate()->mustWait(torrents));
    }

    // ------------------------------------------------------------------ issue #16: never twice
    // asked for while it is read, scanned again while it is read: one read
    void requestedWhileRead()
    {
        Lib t;
        writeFile(t.file(QStringLiteral("big.bin")), randomBytes(8 * MB, 40));
        t.settings.setValue(keys::library::HashLimit, 1);   // in the middle of it for seconds
        QSignalSpy hashed(t.lib.get(), &Library::fileHashed);
        t.start();
        QTRY_COMPARE_WITH_TIMEOUT(t.lib->hashRuns(), 1, 30000);
        QSignalSpy progress(t.lib.get(), &Library::filesChanged);
        t.lib->rescan();
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 30000);
        QTest::qWait(100);
        QCOMPARE(hashed.count(), 0);
        t.lib->requestHash(t.file(QStringLiteral("big.bin")));   // now at full speed
        QVERIFY(t.lib->waitIdle(60000));
        QCOMPARE(t.lib->hashRuns(), 1);
        QCOMPARE(hashed.count(), 1);
        QVERIFY(hashed.at(0).at(0).value<SharedFile>().hashed);
    }

    // a torrent is added for files the hashing has not reached yet: they are not read while it holds
    // them (the result was thrown away), and read once when it lets them go
    void busyFilesWait()
    {
        Lib t;
        const QString path = t.file(QStringLiteral("wait.bin"));
        writeFile(path, randomBytes(3 * MB, 50));
        t.pause(true);
        t.start();
        QVERIFY(t.waitScanned(1));
        t.lib->setBusyPaths({path});
        t.pause(false);
        QVERIFY(t.lib->waitIdle(60000));
        QCOMPARE(t.lib->hashRuns(), 0);
        t.lib->setBusyPaths({});
        t.lib->requestHash(path);          // the download engine, on completion
        QVERIFY(t.lib->waitIdle(60000));
        t.lib->rescan();
        QVERIFY(t.lib->waitIdle(60000));
        QCOMPARE(t.lib->hashRuns(), 1);
        QCOMPARE(t.lib->sharedFiles().size(), 1);
    }

    // the torrent comes while the file is read: the hashes of the unchanged file are kept
    void busyWhileRead()
    {
        Lib t;
        const QString path = t.file(QStringLiteral("mid.bin"));
        writeFile(path, randomBytes(6 * MB, 60));
        t.settings.setValue(keys::library::HashLimit, 1);
        t.start();
        QTRY_COMPARE_WITH_TIMEOUT(t.lib->hashRuns(), 1, 30000);
        t.lib->setBusyPaths({path});
        t.settings.setValue(keys::library::HashLimit, 0);
        QVERIFY(t.lib->waitIdle(60000));
        QCOMPARE(t.lib->sharedFiles().size(), 0);    // not offered while a download holds it
        t.lib->setBusyPaths({});
        QSignalSpy hashed(t.lib.get(), &Library::fileHashed);
        t.lib->requestHash(path);
        QTRY_COMPARE_WITH_TIMEOUT(hashed.count(), 1, 30000);
        QCOMPARE(t.lib->hashRuns(), 1);
        QVERIFY(t.lib->waitIdle(60000));
        QCOMPARE(t.lib->sharedFiles().size(), 1);
    }

    // another spelling of a shared file (a link to the folder; another case on Windows)
    void anotherSpelling()
    {
        Lib t;
        const QByteArray data = randomBytes(2 * MB, 70);
        writeFile(t.file(QStringLiteral("Big_Buck_Bunny.mkv")), data);
        t.start();
        QVERIFY(t.lib->waitIdle(60000));
        QCOMPARE(t.lib->hashRuns(), 1);
#ifdef Q_OS_WIN
        const QString other = QDir::cleanPath(t.dir.path()) + QStringLiteral("/SHARE/big_buck_bunny.MKV");
#else
        QVERIFY(QFile::link(t.share, t.dir.filePath(QStringLiteral("link"))));
        const QString other = t.dir.filePath(QStringLiteral("link/Big_Buck_Bunny.mkv"));
#endif
        QSignalSpy hashed(t.lib.get(), &Library::fileHashed);
        t.lib->requestHash(other);
        QTRY_COMPARE_WITH_TIMEOUT(hashed.count(), 2, 30000);   // under both names
        QStringList paths;
        for (const auto &h : hashed) {
            const SharedFile f = h.at(0).value<SharedFile>();
            QVERIFY(f.hashed && !f.hashes.ed2k.isEmpty());
            paths << f.path;
        }
        QVERIFY2(paths.contains(QDir::cleanPath(other)), qPrintable(paths.join(QLatin1Char(' '))));
        QCOMPARE(t.lib->hashRuns(), 1);
        QCOMPARE(t.lib->fileCount(), 1);                       // not shared twice
        // a download that writes it through the link: not offered
        t.lib->setBusyPaths({other});
        QCOMPARE(t.lib->sharedFiles().size(), 0);
        t.lib->setBusyPaths({});
        // [mine-614i] offered again once the look at it (size and time, off the main thread) has answered: a few ms
        QTRY_COMPARE_WITH_TIMEOUT(t.lib->sharedFiles().size(), 1, 2000);
    }

    // a file that really changed is hashed again, also when it changes while it is read
    void changedFileIsHashedAgain()
    {
        Lib t;
        const QString path = t.file(QStringLiteral("edit.bin"));
        writeFile(path, randomBytes(6 * MB, 80));
        t.settings.setValue(keys::library::HashLimit, 1);
        t.start();
        QTRY_COMPARE_WITH_TIMEOUT(t.lib->hashRuns(), 1, 30000);
        const QByteArray other = randomBytes(6 * MB, 81);      // the same size
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::ReadWrite));
            f.write(other);
        }
        QSignalSpy scanned(t.lib.get(), &Library::filesChanged);
        t.lib->rescan();
        QTRY_VERIFY_WITH_TIMEOUT(!scanned.isEmpty(), 30000);
        t.settings.setValue(keys::library::HashLimit, 0);
        QVERIFY(t.lib->waitIdle(60000));
        t.lib->rescan();
        QVERIFY(t.lib->waitIdle(60000));
        QCOMPARE(t.lib->sharedFiles().size(), 1);
        QCOMPARE(t.lib->sharedFiles().first().hashes.sha1, QCryptographicHash::hash(other, QCryptographicHash::Sha1));
        QCOMPARE(t.lib->hashRuns(), 2);
    }

    // [net-612] a file that changes while it is read, with no scan after (a folder watch does not see a file written
    // in place): it stayed unhashed and unshared until the next scan. Now read again once it has been still for a
    // while (here a "minute" of 600 ms: still for 100 ms, asked again after 300 ms, then 600 ms, ...)
    void changedWhileReadIsQueuedAgain()
    {
        qputenv("MX_TEST_MINUTE_MS", "600");
        const auto back = qScopeGuard([] { qunsetenv("MX_TEST_MINUTE_MS"); });
        Lib t;
        const QString path = t.file(QStringLiteral("grows.bin"));
        writeFile(path, randomBytes(6 * MB, 90));
        t.settings.setValue(keys::library::HashLimit, 1);
        t.start();
        QTRY_COMPARE_WITH_TIMEOUT(t.lib->hashRuns(), 1, 30000);
        const QByteArray more = randomBytes(MB, 91);
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::Append));
            f.write(more);
        }
        t.settings.setValue(keys::library::HashLimit, 0);
        QTRY_VERIFY_WITH_TIMEOUT(t.lib->hashRuns() >= 2 && t.lib->sharedFiles().size() == 1, 20000);
        QVERIFY(t.lib->waitIdle(60000));
        QCOMPARE(t.lib->sharedFiles().first().size, 7 * MB);
        QCOMPARE(t.lib->sharedFiles().first().hashes.sha1, QCryptographicHash::hash(randomBytes(6 * MB, 90) + more, QCryptographicHash::Sha1));
        QCOMPARE(t.lib->hashRuns(), 2);
    }
};

QTEST_GUILESS_MAIN(TestHashing)
#include "tst_hashing.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
// [freeze-611] the main thread never waits for the disk to save the settings or the state record: they are written by
// one thread of their own (mx/disk_writer.h), in order, the newest content of a file winning, with the same syncs as
// before, and sync() still waits where a caller relies on the file being on the disk.
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QTemporaryDir>
#include <QtCore/QTimer>
#include <QtTest/QtTest>

#include <atomic>
#include <thread>

#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "core/json_settings.h"
#include "core/log.h"
#include "core/memory_watch.h"
#include "mx/disk_writer.h"
#include "mx/settings_keys.h"

using namespace mx;

namespace {
constexpr int kSlowSyncMs = 2000;   // every sync of the test takes 2 s (durable_file.cpp's seam: a busy disk)

QByteArray readAll(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// the longest time the event loop of this thread did not run while `ms` passed (a 20 ms timer ticks meanwhile)
qint64 longestStall(int ms)
{
    QElapsedTimer clock, gap;
    clock.start();
    gap.start();
    qint64 longest = 0;
    QTimer tick;
    QObject::connect(&tick, &QTimer::timeout, [&] {
        longest = qMax(longest, gap.restart());
    });
    tick.start(20);
    while (clock.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    return qMax(longest, gap.elapsed());
}
} // namespace

class TestDiskWriter : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        // before the first sync of the process: the seam is read once
        qputenv("MX_TEST_SLOW_SYNC_MS", QByteArray::number(kSlowSyncMs));
    }

    // the debounced save of a setting on a disk whose sync takes 2 s: the main thread goes on (it waited 2 s and more
    // before: 0.3 to 0.9 s each on a busy disk, measured), the file is complete afterwards
    void settingsSaveDoesNotHoldTheMainThread()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("settings.json"));
        JsonSettings s(path);
        s.setSaveDelay(50);
        s.load();
        s.setValue(keys::search::MaxResults, 777);
        const qint64 stall = longestStall(1500);   // the save starts after 50 ms and its sync takes 2 s
        QVERIFY2(stall < 500, qPrintable(QStringLiteral("the main thread stood still for %1 ms").arg(stall)));
        QElapsedTimer t;
        t.start();
        s.sync();   // waits for the write that runs: on the disk when it returns
        QVERIFY2(t.elapsed() >= 200, qPrintable(QStringLiteral("sync() returned after %1 ms").arg(t.elapsed())));
        QCOMPARE(QJsonDocument::fromJson(readAll(path)).object().value(QString(keys::search::MaxResults)).toInt(), 777);
    }

    // the order, the newest content of one file, pending(), flush() of one file and of all
    void orderAndNewestWins()
    {
        QTemporaryDir dir;
        const QString a = dir.filePath(QStringLiteral("a/a.txt")), b = dir.filePath(QStringLiteral("b.txt"));
        diskwriter::setWriteDelayForTest(300);
        QObject ctx;
        QStringList done;
        const auto note = [&](const QString &what) { return [&done, what](bool ok, const QString &) { done << what + (ok ? "" : " failed"); }; };
        diskwriter::replace(a, "a1", 0, &ctx, note(QStringLiteral("a1")));
        QTest::qWait(100);   // a1 is being written (300 ms): a later content of a does not replace it
        QElapsedTimer t;
        t.start();
        diskwriter::replace(b, "b1", 0, &ctx, note(QStringLiteral("b1")));
        diskwriter::replace(a, "a2", 0, &ctx, note(QStringLiteral("a2")));
        diskwriter::replace(a, "a3", 0, &ctx, note(QStringLiteral("a3")));   // replaces a2, which has not started
        QVERIFY2(t.elapsed() < 100, "replace() waited");
        QByteArray seen;
        QVERIFY(diskwriter::pending(a, &seen));
        QCOMPARE(seen, QByteArray("a3"));
        QVERIFY(diskwriter::flush(b, 5000));
        QCOMPARE(readAll(b), QByteArray("b1"));
        QVERIFY(diskwriter::flush(QString(), 5000));
        QCOMPARE(readAll(a), QByteArray("a3"));
        QVERIFY(!diskwriter::pending(a));
        diskwriter::setWriteDelayForTest(0);
        QTRY_VERIFY2(done.size() >= 3, qPrintable(done.join(QLatin1Char(','))));
        QCOMPARE(done, (QStringList{QStringLiteral("a1"), QStringLiteral("b1"), QStringLiteral("a3")}));   // a2 never written
    }

    // an error is told to the one who asked, on its thread; the settings count as changed again
    void errorIsTold()
    {
        QTemporaryDir dir;
        QFile blocker(dir.filePath(QStringLiteral("file")));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        const QString path = dir.filePath(QStringLiteral("file/settings.json"));   // a folder that is a file
        QObject ctx;
        bool told = false, ok = true;
        diskwriter::replace(path, "x", 0, &ctx, [&](bool o, const QString &) { told = true; ok = o; });
        QVERIFY(diskwriter::flush(path, 5000));
        QTRY_VERIFY(told);
        QVERIFY(!ok);
        JsonSettings s(path);
        s.setValue(keys::search::MaxResults, 600);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("cannot save")));
        s.save();
        QVERIFY(diskwriter::flush(path, 5000));
        QCoreApplication::processEvents();   // the error is told here
        const int before = diskwriter::writesDone();
        s.save();   // the settings count as changed again: tried again
        QVERIFY(diskwriter::flush(path, 5000));
        QCOMPARE(diskwriter::writesDone(), before + 1);
    }

    // the state record of a session, read right after it was asked for: the newest one, also before it is written
    void stateRecordReadBack()
    {
        QTemporaryDir dir;
        diskwriter::setWriteDelayForTest(2000);   // a write that waited would take 2 s at least
        {
            MemoryWatch w(dir.path());
            QElapsedTimer t;
            t.start();
            w.writeRecord(QStringLiteral("first"));
            w.writeRecord(QStringLiteral("closing"));
            QVERIFY2(t.elapsed() < 1000, qPrintable(QStringLiteral("writeRecord() waited: %1 ms").arg(t.elapsed())));
            QVERIFY(MemoryWatch::readRecord(dir.path()).contains(QStringLiteral("(closing)")));
        }
        QVERIFY(diskwriter::flush(QString(), 15000));
        diskwriter::setWriteDelayForTest(0);
        QVERIFY(readAll(MemoryWatch::recordPath(dir.path())).contains("(closing)"));
    }

    // [freeze-611] a log line never waits for the disk on the thread that logs: here the log is a pipe that nobody
    // reads, so a write of the log's thread stands still once 64 KB are in it
    void logLineDoesNotWaitForTheDisk()
    {
#ifdef Q_OS_LINUX
        QTemporaryDir dir;
        const QString profile = dir.filePath(QStringLiteral("logpipe"));
        QVERIFY(QDir().mkpath(profile + QStringLiteral("/logs")));
        const QByteArray fifo = QFile::encodeName(profile + QStringLiteral("/logs/octomx.log"));
        QCOMPARE(::mkfifo(fifo.constData(), 0600), 0);
        const int reader = ::open(fifo.constData(), O_RDONLY | O_NONBLOCK);   // so that the log can open it
        QVERIFY(reader >= 0);
        // the reader: from when the lines are logged, or after 3 s (a log that waits on the thread that logs would
        // stand still here for ever: it fails with the time it waited instead)
        std::atomic<bool> logged{false};
        QByteArray got;
        std::thread drain([&] {
            QElapsedTimer t;
            t.start();
            while (!logged && t.elapsed() < 3000) QThread::msleep(5);
            char buf[65536];
            while (!got.contains("pipe line 1999 ") && t.elapsed() < 25000) {
                const ssize_t n = ::read(reader, buf, sizeof buf);
                if (n > 0) got.append(buf, n);
                else QThread::msleep(5);
            }
        });
        installLogHandler(profile, 64 * 1024 * 1024, 2, false, 1);
        const QByteArray filler(200, 'q');
        qint64 longest = 0;
        for (int i = 0; i < 2000; ++i) {   // 400 KB of lines: six times what the pipe holds
            QElapsedTimer one;
            one.start();
            qCInfo(lcCore, "pipe line %d %s", i, filler.constData());
            longest = qMax(longest, one.elapsed());
        }
        const QString shown = logFilePath();   // does not wait for the stuck write
        logged = true;
        drain.join();
        flushLog();
        uninstallLogHandler();
        ::close(reader);
        qInfo("the longest log line took %lld ms", longest);
        QVERIFY2(longest < 200, qPrintable(QStringLiteral("a log line waited %1 ms").arg(longest)));
        QCOMPARE(shown, profile + QStringLiteral("/logs/octomx.log"));
        QVERIFY(got.contains("pipe line 0 ") && got.contains("pipe line 1999 "));
        QVERIFY(got.indexOf("pipe line 999 ") < got.indexOf("pipe line 1000 "));
#else
        QSKIP("a pipe as the log file: Linux");
#endif
    }
};

QTEST_GUILESS_MAIN(TestDiskWriter)
#include "tst_disk_writer.moc"

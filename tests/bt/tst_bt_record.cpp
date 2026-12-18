// SPDX-License-Identifier: GPL-3.0-or-later
// [small-611] A record, resume data or .torrent whose write fails (on Windows a scanner or an indexer that holds the file
// makes the replace fail) is written again: 1 s later, 5 s after that, then every 30 s, and once more at the close (at most
// 1 s for all). Always the newest state; a removed torrent gets nothing back; the log says it once per torrent and once
// when it worked. The failures come from a seam (bt::failWritesForTest) and, in heldByReader, from a reader that holds
// the file open (a failure on Windows, nothing on Linux and macOS). Generated files with invented names, 127.0.0.1 only.
#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QMutex>

#include "bt_test_util.h"
#include "bt_common.h"

using namespace bttest;
namespace bt = mx::bt;

namespace {

QMutex g_logMutex;
QStringList g_log;
QtMessageHandler g_previous = nullptr;
QElapsedTimer g_clock;              // [drop3-612] since the start of the test case
qint64 g_firstUnwrittenMs = -1;     // when the first "cannot write the" came (g_clock), -1: not yet

void keepLog(QtMsgType type, const QMessageLogContext &ctx, const QString &msg)
{
    {
        QMutexLocker l(&g_logMutex);
        g_log << msg;
        if (g_firstUnwrittenMs < 0 && msg.contains(QLatin1String("cannot write the"))) g_firstUnwrittenMs = g_clock.elapsed();
    }
    if (g_previous)
        g_previous(type, ctx, msg);
}

int logCount(const QString &part)
{
    QMutexLocker l(&g_logMutex);
    int n = 0;
    for (const QString &s : std::as_const(g_log))
        n += s.contains(part) ? 1 : 0;
    return n;
}

} // namespace

class TstBtRecord : public QObject {
    Q_OBJECT

    // one node with one paused torrent of a generated file; its record is on the disk
    struct Rig {
        std::unique_ptr<Node> n;
        QString id, record;
    };
    static void rig(Rig &r, const QString &name, bool waitRecord = true)
    {
        const QString root = freshDir(name);
        makeFile(root + QStringLiteral("/data/Quiet Harbour.bin"), 300 * 1024, 77);
        const QByteArray tor = makeTorrent(root + QStringLiteral("/data/Quiet Harbour.bin"), 16 * 1024);
        r.n = std::make_unique<Node>(root + QStringLiteral("/a"));
        r.n->create();
        QVERIFY(r.n->start());
        QString err;
        r.id = r.n->be->addTorrent(QString(), tor, root + QStringLiteral("/data"), true, {}, &err);
        QVERIFY2(!r.id.isEmpty(), qPrintable(err));
        r.record = r.n->profile + QStringLiteral("/bt/torrents/") + r.id + QStringLiteral(".json");
        if (waitRecord)
            QVERIFY(QTest::qWaitFor([&] { return QFileInfo::exists(r.record); }, 10000));
    }
    // read only when it is not written (a reader makes the write fail on Windows)
    static int priorityIn(const QString &record)
    {
        return QJsonDocument::fromJson(bt::readFile(record)).object().value(QStringLiteral("priority")).toInt();
    }

private slots:
    void initTestCase()
    {
        g_clock.start();
        g_previous = qInstallMessageHandler(keepLog);
    }
    void init()
    {
        bt::failWritesForTest(QString(), 0);
        QMutexLocker l(&g_logMutex);
        g_log.clear();
        g_firstUnwrittenMs = -1;
    }
    void cleanup() { bt::failWritesForTest(QString(), 0); }

    // the record of a new torrent cannot be written: said once, tried at 1 s and 6 s, written when it can be
    void addWrittenLater()
    {
        bt::failWritesForTest(QStringLiteral(".json"), 1000);
        Rig r;
        rig(r, QStringLiteral("record-add"), false);
        // [drop3-612] counted from the first try that failed, not from the return of the add: on a busy machine the add
        // returned 2.5 s after that try, and the try at 6 s came 3.5 s after the return ("t.elapsed() >= 4000" failed)
        QVERIFY(QTest::qWaitFor([&] { QMutexLocker l(&g_logMutex); return g_firstUnwrittenMs >= 0; }, 10000));
        const qint64 first = [] { QMutexLocker l(&g_logMutex); return g_firstUnwrittenMs; }();
        QTest::qWait(int(qMax<qint64>(0, first + 3000 - g_clock.elapsed())));   // the first try and the one at 1 s failed
        QVERIFY2(g_clock.elapsed() - first < 5500, "the test looked too late (the try at 6 s may have come)");
        QVERIFY(!QFileInfo::exists(r.record));
        QCOMPARE(logCount(QStringLiteral("cannot write the record of \"%1\"").arg(r.id)), 1);   // once, though every write failed
        bt::failWritesForTest(QString(), 0);
        QVERIFY(QTest::qWaitFor([&] { return QFileInfo::exists(r.record); }, 10000));
        const qint64 after = g_clock.elapsed() - first;
        qInfo("written %lld ms after the first try", after);
        QVERIFY(after >= 5000);   // at the try 6 s after the first, not at once
        QVERIFY(QTest::qWaitFor([&] { return logCount(QStringLiteral("is written now")) == 1; }, 2000));
        QCOMPARE(logCount(QStringLiteral("cannot write the record")), 1);
    }

    // two changes while it cannot be written: the newest is written, never the one before
    void newestState()
    {
        Rig r;
        rig(r, QStringLiteral("record-newest"));
        bt::failWritesForTest(QStringLiteral(".json"), 1000);
        r.n->be->setTorrentPriority(r.id, 1);
        QTest::qWait(300);
        r.n->be->setTorrentPriority(r.id, -1);
        // the failed write is said once; on a busy machine the first try came after a fixed 1.5 s (seen: the line 0 times)
        QVERIFY(QTest::qWaitFor([&] { return logCount(QStringLiteral("cannot write the record")) >= 1; }, 15000));
        QTest::qWait(1500);
        QCOMPARE(logCount(QStringLiteral("cannot write the record")), 1);
        bt::failWritesForTest(QString(), 0);
        QVERIFY(QTest::qWaitFor([&] { return logCount(QStringLiteral("is written now")) == 1; }, 10000));
        QCOMPARE(priorityIn(r.record), -1);
    }

    // removed while its record waits: the record does not come back
    void removedGetsNothingBack()
    {
        Rig r;
        rig(r, QStringLiteral("record-removed"));
        bt::failWritesForTest(QStringLiteral(".json"), 1000);
        r.n->be->setTorrentPriority(r.id, 1);
        QVERIFY(QTest::qWaitFor([&] { return logCount(QStringLiteral("cannot write the record")) == 1; }, 5000));
        r.n->be->removeTorrent(r.id, false);
        QVERIFY(QTest::qWaitFor([&] { return !QFileInfo::exists(r.record); }, 5000));
        bt::failWritesForTest(QString(), 0);
        QVERIFY(QTest::qWaitFor([&] { return logCount(QStringLiteral("is gone: what could not be written")) == 1; }, 10000));
        QTest::qWait(1000);
        QVERIFY(!QFileInfo::exists(r.record));
        QCOMPARE(logCount(QStringLiteral("is written now")), 0);
        r.n->destroy();
        QVERIFY(!QFileInfo::exists(r.record));
    }

    // a change whose write failed just before the close: the close writes it
    void closeWritesIt()
    {
        Rig r;
        rig(r, QStringLiteral("record-close"));
        bt::failWritesForTest(QStringLiteral(".json"), 1);
        r.n->be->setTorrentPriority(r.id, -1);
        QVERIFY(QTest::qWaitFor([&] { return logCount(QStringLiteral("cannot write the record")) == 1; }, 5000));
        r.n->destroy();
        QCOMPARE(logCount(QStringLiteral("is written now")), 1);
        QCOMPARE(priorityIn(r.record), -1);
    }

    // it cannot be written at the close either: the close gives up after 1 s and says so
    void closeGivesUp()
    {
        Rig r;
        rig(r, QStringLiteral("record-giveup"));
        bt::failWritesForTest(QStringLiteral(".json"), 100000);
        r.n->be->setTorrentPriority(r.id, -1);
        QVERIFY(QTest::qWaitFor([&] { return logCount(QStringLiteral("cannot write the record")) == 1; }, 5000));
        QElapsedTimer t;
        t.start();
        r.n->destroy();
        qInfo("closed in %lld ms", t.elapsed());
        QCOMPARE(logCount(QStringLiteral("torrents could not be written in 1 s")), 1);
        bt::failWritesForTest(QString(), 0);
        QCOMPARE(priorityIn(r.record), 0);   // as it was
    }

    // the resume data taken at the close cannot be written at once: the close writes it
    void resumeAtTheClose()
    {
        Rig r;
        rig(r, QStringLiteral("record-resume"));
        const QString resume = r.n->profile + QStringLiteral("/bt/torrents/") + r.id + QStringLiteral(".fastresume");
        QVERIFY(QTest::qWaitFor([&] { return QFileInfo::exists(resume); }, 15000));
        QTest::qWait(500);
        bt::failWritesForTest(QStringLiteral(".fastresume"), 1);
        r.n->destroy();
        QCOMPARE(logCount(QStringLiteral("cannot write the resume data")), 1);
        QCOMPARE(logCount(QStringLiteral("is written now")), 1);
        QVERIFY(QFileInfo(resume).size() > 0);
    }

    // a reader holds the record open while it changes: on Windows the write fails and is done after the reader let go
    void heldByReader()
    {
        Rig r;
        rig(r, QStringLiteral("record-reader"));
        {
            QFile reader(r.record);
            QVERIFY(reader.open(QIODevice::ReadOnly));
            r.n->be->setTorrentPriority(r.id, -1);
            QTest::qWait(2500);
#ifdef Q_OS_WIN
            QCOMPARE(logCount(QStringLiteral("cannot write the record")), 1);
#endif
        }
#ifdef Q_OS_WIN
        QVERIFY(QTest::qWaitFor([&] { return logCount(QStringLiteral("is written now")) == 1; }, 10000));
#else
        QCOMPARE(logCount(QStringLiteral("cannot write the record")), 0);   // replaced under the reader
#endif
        QCOMPARE(priorityIn(r.record), -1);
    }
};

QTEST_GUILESS_MAIN(TstBtRecord)
#include "tst_bt_record.moc"

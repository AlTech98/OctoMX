// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-11] the memory line in the log, the state file written every minute and when heavy work starts,
// and what the problem report shows of it after an unexpected stop.
#include <QtCore/QElapsedTimer>
#include <QtTest/QtTest>
#include <QtTest/QSignalSpy>

#include "core/memory_watch.h"
#include "mx/disk_writer.h"
#include "mx/problem_report.h"
#include "mx/services.h"

#include <QtCore/QProcess>
#include <QtCore/QTemporaryDir>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#if defined(Q_OS_LINUX) && defined(__GLIBC__)
#include <malloc.h>
#include <stdio.h>
#endif

#include "mx/child_process.h"
#include "mx/net_policy.h"

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

using namespace mx;

class TstMemoryWatch : public QObject {
    Q_OBJECT

    static void shutdownAndDelete(Core *core)
    {
        QSignalSpy done(core, &Core::shutdownFinished);
        core->shutdown();
        QVERIFY(done.count() == 1 || done.wait(5000));
        delete core;
    }

#if defined(Q_OS_LINUX) && defined(__GLIBC__)
    static int allocatorArenas()   // the pools malloc_info() lists
    {
        char *buf = nullptr;
        size_t len = 0;
        FILE *f = open_memstream(&buf, &len);
        if (!f) return -1;
        malloc_info(0, f);
        fclose(f);
        const int n = int(QByteArray(buf, int(len)).count("<heap nr="));
        free(buf);
        return n;
    }
#endif

private slots:
#if defined(Q_OS_LINUX) && defined(__GLIBC__)
    // [freeze-611] first, before other functions start threads: 16 threads that allocate at the same time
    // share the pools allowed (one pool per thread would be 16 more, each keeping what is freed in it)
    void allocatorArenasLimited()
    {
        if (qEnvironmentVariableIsSet("MALLOC_ARENA_MAX") || qgetenv("GLIBC_TUNABLES").contains("arena_max"))
            QSKIP("the environment sets the pools");
        const int before = allocatorArenas();
        QVERIFY(before >= 1);
        QCOMPARE(ProcessMemory::limitAllocatorArenas(), ProcessMemory::kMallocArenas);
        constexpr int kThreads = 16;
        std::mutex m;
        std::condition_variable cv;
        int holding = 0;
        bool release = false;
        std::vector<std::thread> threads;
        for (int i = 0; i < kThreads; ++i)
            threads.emplace_back([&] {
                std::vector<void *> blocks;
                for (int k = 0; k < 64; ++k) blocks.push_back(malloc(16 * 1024));
                std::unique_lock<std::mutex> l(m);
                ++holding;
                cv.notify_all();
                cv.wait(l, [&] { return release; });
                l.unlock();
                for (void *b : blocks) free(b);
            });
        int during = -1;
        {
            std::unique_lock<std::mutex> l(m);
            cv.wait(l, [&] { return holding == kThreads; });
            during = allocatorArenas();
            release = true;
        }
        cv.notify_all();
        for (std::thread &t : threads) t.join();
        QVERIFY2(during <= qMax(before, int(ProcessMemory::kMallocArenas)),
                 qPrintable(QStringLiteral("%1 pools with %2 threads (before: %3)").arg(during).arg(kThreads).arg(before)));
    }
#endif

    void processNumbers()
    {
        const ProcessMemory m = ProcessMemory::now();
        QVERIFY2(m.inUse > 1024 * 1024, qPrintable(QString::number(m.inUse)));
        QVERIFY(m.peak >= m.inUse / 2);
        QVERIFY(m.machineTotal > m.inUse);
        QVERIFY(m.machineFree > 0 && m.machineFree <= m.machineTotal);
#ifdef Q_OS_WIN
        QVERIFY(m.openFiles != 0);   // the handle count (-1 where the system does not tell, as wine)
        QVERIFY(m.privateBytes > 0 || GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version"));   // [iss-11] L3 (wine: 0)
#else
        QVERIFY(m.openFiles > 0);
        QVERIFY(m.fileLimit > m.openFiles || m.fileLimit == -1);   // [iss-11] #37
#endif
        QVERIFY(m.threads >= 1);
#ifdef Q_OS_LINUX
        // [iss-11] #37 what systemd-oomd decides on (where the kernel has PSI and cgroup v2)
        if (QFile::exists(QStringLiteral("/proc/pressure/memory")))
            QVERIFY2(m.pressure.startsWith(QStringLiteral("some ")) && m.pressure.contains(QStringLiteral(", full ")), qPrintable(m.pressure));
        if (!m.cgroup.isEmpty()) QVERIFY(m.cgroupCurrent > 0);
        qInfo("pressure %s; cgroup %s %lld", qPrintable(m.pressure), qPrintable(m.cgroup), m.cgroupCurrent);
#endif
    }

    // [iss-11] #37 a program this one started (as the I2P router) is in the line, by name, with its memory
    void childInTheLine()
    {
        QProcess child;
#ifdef Q_OS_WIN
        child.start(QStringLiteral("cmd.exe"), {QStringLiteral("/c"), QStringLiteral("ping -n 30 127.0.0.1 >nul")});
        const QString name = QStringLiteral("cmd.exe");
#else
        child.start(QStringLiteral("sleep"), {QStringLiteral("30")});
        const QString name = QStringLiteral("sleep");
#endif
        QVERIFY(child.waitForStarted(10000));
        QTest::qWait(300);
        const ProcessMemory m = ProcessMemory::now();
        bool found = false;
        for (const ChildProcess &c : m.children) found = found || (c.name == name && c.inUse > 0);
        QVERIFY2(found, qPrintable(QString::number(m.children.size())));
        QTemporaryDir dir;
        MemoryWatch w(dir.path());
        const QString l = w.line();
        // (wine lists its explorer.exe as a child too)
        const QRegularExpression named(QStringLiteral("programs it started: (.*, )?") + QRegularExpression::escape(name) + QStringLiteral(" \\d"));
        QVERIFY2(named.match(l).hasMatch(), qPrintable(l));
        QVERIFY(named.match(MemoryWatch::readRecord(dir.path())).hasMatch());
        child.kill();
        child.waitForFinished(5000);
    }

    // [iss-11] #37 with few descriptors allowed: the limit is raised at the start to what the system allows;
    // near the limit the log says so; at the limit the program goes on (the memory line, the state file) and a
    // listener that could not take a connection says why and takes it once descriptors are free again
    void lowFileLimit()
    {
#ifdef Q_OS_WIN
        QSKIP("Windows has no open file limit");
#else
        rlimit old = {};
        QVERIFY(getrlimit(RLIMIT_NOFILE, &old) == 0);
        rlimit low = old;
        low.rlim_cur = 256;
        QVERIFY(setrlimit(RLIMIT_NOFILE, &low) == 0);
        if (old.rlim_max > 256) {
            const QString raised = ProcessMemory::raiseFileLimit();
            QVERIFY2(raised.startsWith(QStringLiteral("open file limit raised from 256 to ")), qPrintable(raised));
            const int now = ProcessMemory::now().fileLimit;
            QVERIFY(now > 256 && now <= ProcessMemory::kMaxFileLimit);   // [iss-11] L-a bounded
            // L-a a program it starts gets the limit it was started with; without the helper it would inherit ours
            auto childLimit = [](bool prepared) {
                QProcess p;
                if (prepared) child::prepare(&p);
                p.start(QStringLiteral("sh"), {QStringLiteral("-c"), QStringLiteral("ulimit -Sn")});
                p.waitForFinished(10000);
                return QString::fromLatin1(p.readAllStandardOutput()).trimmed();
            };
            QCOMPARE(childLimit(true), QStringLiteral("256"));
            QCOMPARE(childLimit(false), QString::number(now));
            // and detached
            const QString out = QDir(QDir::tempPath()).filePath(QStringLiteral("mx-child-limit-%1.txt").arg(QCoreApplication::applicationPid()));
            QVERIFY(child::startDetached(QStringLiteral("sh"), {QStringLiteral("-c"), QStringLiteral("ulimit -Sn > '%1'").arg(out)}));
            QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(out).size() > 0, 10000);
            QFile f(out);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(QString::fromLatin1(f.readAll()).trimmed(), QStringLiteral("256"));
            f.remove();
        }
        QTemporaryDir dir;
        MemoryWatch w(dir.path());
        QTcpServer srv;
        QVERIFY(srv.listen(QHostAddress::LocalHost));
        QStringList said;
        netpolicy::keepAccepting(&srv, QStringLiteral("test listener"), [&](const QString &t) { said << t; });
        int accepted = 0;
        connect(&srv, &QTcpServer::newConnection, this, [&] { while (QTcpSocket *s = srv.nextPendingConnection()) { ++accepted; s->deleteLater(); } });

        const int inUse = ProcessMemory::now().openFiles;
        low.rlim_cur = rlim_t(inUse + 64);
        QVERIFY(setrlimit(RLIMIT_NOFILE, &low) == 0);
        std::vector<int> fds;
        while (int(fds.size()) < 58) fds.push_back(::open("/dev/null", O_RDONLY | O_CLOEXEC));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("^open files: \\d+ of the limit \\d+; at the limit")));
        QVERIFY(w.line().contains(QStringLiteral(" open files (limit %1)").arg(inUse + 64)));
        // [freeze-611] the record that line() asked for is written by the writer's thread: written before the last
        // descriptors are taken, or it takes the one the client needs
        QVERIFY(diskwriter::flush(QString(), 10000));
        // every descriptor taken
        for (int fd; (fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC)) >= 0;) fds.push_back(fd);
        ::close(fds.back());
        fds.pop_back();
        QTcpSocket client;   // the last free one
        client.connectToHost(QHostAddress::LocalHost, srv.serverPort());
        QTRY_VERIFY_WITH_TIMEOUT(!said.isEmpty(), 5000);
        QVERIFY2(said.first().startsWith(QStringLiteral("test listener: incoming connections paused for 5 s: ")), qPrintable(said.first()));
        QCOMPARE(accepted, 0);
        w.line();                                  // goes on (reads what it can)
        w.writeRecord(QStringLiteral("no files"));
        for (int fd : fds) ::close(fd);
#ifdef Q_OS_DARWIN
        // [iss-14] macOS takes the waiting connection off the queue before it looks for a descriptor and, finding
        // none, closes it (xnu accept_nocancel: "Drop the socket"): it is lost there. The listener is taken up
        // again: a new connection is accepted
        QTcpSocket again;
        again.connectToHost(QHostAddress::LocalHost, srv.serverPort());
        QTRY_COMPARE_WITH_TIMEOUT(accepted, 1, 10000);   // taken up again
#else
        QTRY_COMPARE_WITH_TIMEOUT(accepted, 1, 10000);   // taken up again, the waiting connection with it
#endif
        QVERIFY(setrlimit(RLIMIT_NOFILE, &old) == 0);
#endif
    }

    // [iss-14] any other accept error (macOS: ECONNABORTED, a connection reset before it was taken) pauses the
    // listener too (Qt); it is taken up again at once, not after the 5 s of a descriptor shortage, and the log
    // does not blame the open files. The error is made as Qt makes it: pauseAccepting, then acceptError.
    void otherAcceptErrorResumesAtOnce()
    {
        QTcpServer srv;
        QVERIFY(srv.listen(QHostAddress::LocalHost));
        QStringList said;
        netpolicy::keepAccepting(&srv, QStringLiteral("test listener"), [&](const QString &t) { said << t; });
        int accepted = 0;
        connect(&srv, &QTcpServer::newConnection, this, [&] { while (QTcpSocket *s = srv.nextPendingConnection()) { ++accepted; s->deleteLater(); } });
        srv.pauseAccepting();
        emit srv.acceptError(QAbstractSocket::NetworkError);
        QCOMPARE(said.size(), 1);
        QVERIFY2(said.first().startsWith(QStringLiteral("test listener: an incoming connection could not be taken: ")), qPrintable(said.first()));
        QVERIFY(!said.first().contains(QStringLiteral("open files")));
        QTcpSocket client;   // waits in the queue while the listener is paused
        client.connectToHost(QHostAddress::LocalHost, srv.serverPort());
        QVERIFY(client.waitForConnected(5000));
        QElapsedTimer t;
        t.start();
        QTRY_COMPARE_WITH_TIMEOUT(accepted, 1, 2000);   // the 5 s pause would miss this
        QVERIFY2(t.elapsed() < 2000, qPrintable(QString::number(t.elapsed())));
        // a second error within the minute is not said again, and resumes again
        srv.pauseAccepting();
        emit srv.acceptError(QAbstractSocket::NetworkError);
        QCOMPARE(said.size(), 1);
        QTcpSocket second;
        second.connectToHost(QHostAddress::LocalHost, srv.serverPort());
        QTRY_COMPARE_WITH_TIMEOUT(accepted, 2, 2000);
    }

    // the line names the largest tables first, with counts and estimates
    void lineNamesTheLargest()
    {
        QTemporaryDir dir;
        MemoryWatch w(dir.path());
        w.addSource([] { return QList<MemoryUse>{{QStringLiteral("small table"), 10, 1000}, {QStringLiteral("empty table"), 0, 0}}; });
        w.addSource([] { return QList<MemoryUse>{{QStringLiteral("big table"), 250000, 300LL * 1024 * 1024}}; });
        const QString l = w.line();
        QVERIFY2(l.startsWith(QStringLiteral("memory: ")), qPrintable(l));
#ifdef Q_OS_WIN
        QVERIFY2(l.contains(QStringLiteral(" in use (working set, peak ")), qPrintable(l));
#else
        QVERIFY(l.contains(QStringLiteral(" in use (peak ")));
#endif
        QVERIFY(l.contains(QStringLiteral(" free of ")));
#ifdef Q_OS_WIN
        QVERIFY2(l.contains(QStringLiteral(" handles, ")) && l.contains(QStringLiteral("(working set, peak ")) && l.contains(QStringLiteral("), private ")), qPrintable(l));
#else
        QVERIFY2(l.contains(QStringLiteral(" open files (limit ")), qPrintable(l));
#endif
        QVERIFY2(l.contains(QStringLiteral("largest: big table 250000 (300 MB), small table 10 (1 KB)")), qPrintable(l));
        QVERIFY(!l.contains(QStringLiteral("empty table")));
        QCOMPARE(w.lastLines().size(), 1);
        // the state file has the numbers and the line
        const QString rec = MemoryWatch::readRecord(dir.path());
        QVERIFY2(rec.contains(QStringLiteral("memory: ")) && rec.contains(QStringLiteral(" threads\n")), qPrintable(rec));
        QVERIFY(rec.contains(QStringLiteral("log: ")) && rec.contains(QStringLiteral("big table")));
    }

    // grown by a clear step: a line at the next minute check, not only every five minutes
    void growthGivesALineAtOnce()
    {
        QTemporaryDir dir;
        MemoryWatch w(dir.path());
        w.setStep(16 * 1024 * 1024);
        w.start(3600 * 1000, 50);
        QCOMPARE(w.lastLines().size(), 1);
        std::vector<char> grow(96 * 1024 * 1024, 1);   // touched: resident
        QTRY_COMPARE_WITH_TIMEOUT(w.lastLines().size(), 2, 3000);
        QVERIFY(grow[grow.size() - 1] == 1);
        w.stop();
    }

    void heavyWorkWritesTheRecord()
    {
        QTemporaryDir dir;
        MemoryWatch w(dir.path());
        w.setWork([] { return QStringLiteral("verifying 2, 5 waiting to verify"); });
        MemoryWatch::note(QStringLiteral("Verify File (1 running)"));
        const QString rec = MemoryWatch::readRecord(dir.path());
        QVERIFY2(rec.contains(QStringLiteral("running: verifying 2, 5 waiting to verify")), qPrintable(rec));
        QVERIFY(rec.contains(QStringLiteral("last heavy work started: Verify File (1 running)")));
        QVERIFY(rec.contains(QStringLiteral("written: ")) && rec.contains(QStringLiteral("(Verify File (1 running))")));
    }

    // a session that ends without the safe quit: the next one shows what it wrote under "Last stop"
    void lastStopInTheProblemReport()
    {
        QTemporaryDir dir;
        const QString profile = dir.filePath(QStringLiteral("p"));
        Core *c1 = createRealCore(profile, {});
        c1->start();
        QVERIFY(diskwriter::flush(MemoryWatch::recordPath(profile), 10000));   // [freeze-611] written by the writer's thread
        QVERIFY(QFile::exists(MemoryWatch::recordPath(profile)));
        QVERIFY(MemoryWatch::readRecord(profile).contains(QStringLiteral("log: ")));
        // what the system ending it leaves: the running mark (the destructor closes properly, so the
        // mark is put back as tst_set1_core does)
        const QString mark = profile + QStringLiteral("/octomx.running"), kept = dir.filePath(QStringLiteral("kept"));
        QVERIFY(QFile::copy(mark, kept));
        delete c1;
        QVERIFY(QFile::rename(kept, mark));

        Core *c2 = createRealCore(profile, {});
        c2->start();
        QVERIFY(c2->lastStopWasUnclean());
        const QString rec = c2->lastStopRecord();
        QVERIFY2(rec.contains(QStringLiteral("memory: ")) && rec.contains(QStringLiteral("downloads")), qPrintable(rec));
        const QString report = report::text(c2, QString(), true);
        QVERIFY(report.contains(QStringLiteral("--- Last stop ---")));
        QVERIFY2(report.contains(QStringLiteral("What it wrote about itself shortly before:\nwritten: ")), qPrintable(report));
        QVERIFY(report.contains(QStringLiteral("log: ")));
        shutdownAndDelete(c2);
        QVERIFY(MemoryWatch::readRecord(profile).contains(QStringLiteral("(closing)")));

        Core *c3 = createRealCore(profile, {});
        c3->start();
        QVERIFY(!c3->lastStopWasUnclean());
        QVERIFY(!report::text(c3, QString(), false).contains(QStringLiteral("What it wrote about itself")));
        shutdownAndDelete(c3);
    }
};

QTEST_GUILESS_MAIN(TstMemoryWatch)
#include "tst_memory_watch.moc"

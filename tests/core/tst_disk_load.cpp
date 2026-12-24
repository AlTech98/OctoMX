// SPDX-License-Identifier: GPL-3.0-or-later
// [hash-612] Hashing that adapts by itself (issue #60): the controller of one disk (mx::DiskLoad) driven by a
// fake disk and a fake clock, and the gate (mx::HashGate) with a fake system: others come and go, memory short,
// no counters, counters that jump or wrap, the disk taken away, two disks, the computer asleep, the user's
// limit changed while it runs, downloads and uploads of our own, a disk that is always a little busy. Nothing
// here depends on the speed of the machine, except the gate's waits, which are measured with wide margins.
#include "core/engine/verify_job.h"
#include "mx/background.h"
#include "mx/disk_load.h"
#include "mx/hash_gate.h"
#include "mxhash/hasher.h"

#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QRandomGenerator>
#include <QtCore/QTemporaryDir>
#include <QtCore/QThreadPool>
#include <QtTest/QtTest>

#if defined(Q_OS_LINUX)
#include <fcntl.h>
#include <unistd.h>
#endif
#if defined(Q_OS_WIN)
#include <qt_windows.h>
#endif

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

using namespace mx;

namespace {
constexpr double MiB = 1024.0 * 1024.0;
using State = DiskLoad::State;

// One disk with a speed, the others' traffic on it, and our own: what the system's counters would say.
// Every step is half a second of the fake clock; hashing reads what the controller allows (no limit: the disk's
// speed less the others' share of it).
struct FakeDisk {
    double speed = 450 * MiB;                         // what it reads alone
    double othersRead = 0, othersWrite = 0, othersOps = 0;
    double ownUploads = 0;                            // our other reads (uploads, a torrent check), a second
    double ownDownloads = 0;                          // our writes, a second: written back `writebackSteps` later
    int writebackSteps = 20;                          // 10 s
    double opSize = 512 * 1024;                       // of our large reads
    bool counters = true;
    bool ownKnown = true;
    bool memoryShort = false;
    bool reading = true;                              // hashing reads at all
    double usPerMiB = 2200;                           // our read time per MiB (the fallback's signal)
    double ahead = 0;                                 // read ahead: the disk counts it a step before the gate
    double follower = 0;                              // [hash-612c] another program reads this much per byte we read,
                                                      // in step with us (a virus scanner)

    qint64 nowMs = 1000000;
    DiskCounters c;
    quint64 ownRead = 0, ownWritten = 0, hashed = 0;
    std::deque<double> dirty;
    double hashedLast = 0;                            // bytes a second hashing read in the last step
    double heldLast = 0;                              // [hash-612c] the part of the last step a probe held

    DiskLoad::Window step(const DiskLoad &load, qint64 ms = DiskLoad::StepMs)
    {
        const double secs = double(ms) / 1000.0;
        nowMs += ms;
        double rate = load.rate() > 0 ? double(load.rate()) : 1e18;
        rate = std::min(rate, std::max(0.0, speed - othersRead - ownUploads) / (1 + follower));
        if (!reading) rate = 0;
        // [hash-612c] a probe holds every read of the gate from this disk
        const qint64 hold = load.holdUntilMs() - (nowMs - ms);
        heldLast = hold > 0 ? std::min(1.0, double(hold) / double(ms)) : 0.0;
        rate *= 1.0 - heldLast;
        hashedLast = rate;
        const double r = rate * secs;
        hashed += quint64(r);
        ownRead += quint64(r + ownUploads * secs);
        ownWritten += quint64(ownDownloads * secs);
        dirty.push_back(ownDownloads * secs);
        double writtenBack = 0;
        if (int(dirty.size()) > writebackSteps) {
            writtenBack = dirty.front();
            dirty.pop_front();
        }
        // a block read ahead lands in this step on the disk, in the next one in the gate (every other step)
        const double early = ahead > 0 && r > 0 ? ((nowMs / ms) % 2 ? ahead : -ahead) : 0;
        c.readBytes += quint64(r + early + (othersRead + ownUploads) * secs + follower * r);
        c.readOps += quint64(r / opSize + (othersOps + ownUploads / opSize) * secs + follower * r / (256 * 1024));
        c.writeBytes += quint64(othersWrite * secs + writtenBack);
        c.writeOps += quint64(othersWrite * secs / (64 * 1024) + writtenBack / (512 * 1024));
        DiskLoad::Window w;
        w.nowMs = nowMs;
        w.counters = counters;
        w.disk = c;
        w.ownKnown = ownKnown;
        w.ownRead = ownRead;
        w.ownWritten = ownWritten;
        w.hashed = hashed;
        if (reading && r >= MiB) w.usPerMiB.assign(std::max(1, int(r / (2 * MiB))), usPerMiB);
        w.memoryShort = memoryShort;
        return w;
    }
    // steps until `done` or `max` steps; the number of steps taken, -1 = never
    template<class F>
    int run(DiskLoad &load, int max, F done)
    {
        for (int i = 1; i <= max; ++i) {
            load.step(step(load));
            if (done()) return i;
        }
        return -1;
    }
};

// For the gate: files under "<dir>/A" lie on disk A, under "<dir>/B" on disk B; the clock is the test's
struct FakeSystem final : DiskSystem {
    std::mutex m;
    QString root;
    std::map<QString, DiskCounters> disks;
    std::map<QString, bool> gone;
    qint64 now = 1000000;
    bool memShort = false;
    int calls = 0;   // counters, ownBytes, memoryShort: what a step costs
    int finds = 0;   // [hash-612c] diskOf
    int clock = 0;   // [hash-612c] nowMs
    int own = 0;     // ownBytes: 0 cannot be read, 1 read but all 0 (a system that only pretends), 2 real counts
    quint64 ownRead = 0;

    Disk diskOf(const QString &path) override
    {
        {
            std::lock_guard<std::mutex> l(m);
            ++finds;
        }
        Disk d;
        d.key = QFileInfo(path).absolutePath().startsWith(root + QStringLiteral("/B")) ? QStringLiteral("B") : QStringLiteral("A");
        d.kind = QStringLiteral("ssd");
        d.scheduler = QStringLiteral("none");
        d.counters = true;
        return d;
    }
    bool counters(const Disk &d, DiskCounters *out) override
    {
        std::lock_guard<std::mutex> l(m);
        ++calls;
        if (gone[d.key]) return false;
        *out = disks[d.key];
        return true;
    }
    bool ownBytes(quint64 *r, quint64 *w) override
    {
        std::lock_guard<std::mutex> l(m);
        ++calls;
        *r = own == 2 ? ownRead : 0;
        *w = 0;
        return own > 0;
    }
    bool memoryShort() override
    {
        std::lock_guard<std::mutex> l(m);
        ++calls;
        return memShort;
    }
    qint64 nowMs() override
    {
        std::lock_guard<std::mutex> l(m);
        ++clock;
        return now;
    }
    void others(const QString &key, double readBytes)
    {
        std::lock_guard<std::mutex> l(m);
        disks[key].readBytes += quint64(readBytes);
        disks[key].readOps += quint64(readBytes / (256 * 1024));
    }
    void ours(const QString &key, double bytes)   // what the disk did for our reads
    {
        std::lock_guard<std::mutex> l(m);
        disks[key].readBytes += quint64(bytes);
        disks[key].readOps += quint64(bytes / (512 * 1024));
    }
    void advance(qint64 ms)
    {
        std::lock_guard<std::mutex> l(m);
        now += ms;
    }
};

// [hash-612d] how much longer than asked a wait on a condition variable takes here (the most of three): a macOS
// runner oversleeps timed waits by tens of milliseconds, an arm64 one by about 100 ms
qint64 oversleepMs(qint64 ms)
{
    std::mutex m;
    std::condition_variable c;
    qint64 most = 0;
    for (int i = 0; i < 3; ++i) {
        std::unique_lock<std::mutex> l(m);
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) c.wait_for(l, std::chrono::milliseconds(ms - t.elapsed()));
        most = std::max(most, t.elapsed() - ms);
    }
    return most;
}

QStringList g_log;
QtMessageHandler g_prev = nullptr;
#if defined(Q_OS_WIN)
bool g_pdhAtStart = false;   // [hash-613] pdh.dll was in the process before any test ran
#endif
void catchLog(QtMsgType t, const QMessageLogContext &ctx, const QString &msg)
{
    if (ctx.category && QByteArray(ctx.category) == "mx.hash") g_log << msg;
    else if (g_prev) g_prev(t, ctx, msg);
}
} // namespace

class TstDiskLoad : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
#if defined(Q_OS_WIN)
        g_pdhAtStart = GetModuleHandleW(L"pdh.dll") != nullptr;
#endif
    }

    // ------------------------------------------------------------------ the controller, one disk
    void quietGoesToFullSpeed()
    {
        DiskLoad load(QStringLiteral("ssd"));
        FakeDisk disk;
        QCOMPARE(load.rate(), qint64(load.share()));   // a start nobody notices
        const int steps = disk.run(load, 40, [&] { return load.rate() == 0; });
        QVERIFY2(steps > 0 && steps <= 12, qPrintable(QString::number(steps)));   // within 6 s
        QCOMPARE(load.state(), State::Free);
        QVERIFY(load.capacity() >= 400 * MiB);
    }

    void othersComeAndGo()
    {
        DiskLoad load(QStringLiteral("ssd"));
        FakeDisk disk;
        disk.run(load, 40, [&] { return load.rate() == 0; });
        QCOMPARE(load.rate(), qint64(0));
        // another program reads 200 MB/s: one step later hashing has a tenth of the disk
        disk.othersRead = 200 * MiB;
        disk.othersOps = 200;
        QVERIFY(load.step(disk.step(load)));
        QCOMPARE(load.state(), State::Others);
        QCOMPARE(load.rate(), qint64(load.share()));
        QVERIFY(load.share() >= 40 * MiB && load.share() <= 50 * MiB);   // learnt: 450 MB/s here
        for (int i = 0; i < 20; ++i) load.step(disk.step(load));
        QCOMPARE(load.state(), State::Others);
        QCOMPARE(load.rate(), qint64(load.share()));
        // it stops: back to full speed within 6 s
        disk.othersRead = disk.othersOps = 0;
        const int steps = disk.run(load, 40, [&] { return load.rate() == 0; });
        QVERIFY2(steps > 0 && steps <= 12, qPrintable(QString::number(steps)));
        QCOMPARE(load.state(), State::Free);
    }

    void othersOnlySmallReads()   // a desktop: many small reads, few bytes (a SATA disk: 900 of our reads a second)
    {
        DiskLoad load(QStringLiteral("ssd"));
        FakeDisk disk;
        disk.run(load, 40, [&] { return load.rate() == 0; });
        for (int i = 0; i < 10; ++i) load.step(disk.step(load));   // our operation size is learnt
        disk.othersOps = 400;
        disk.othersRead = 400 * 4096;
        load.step(disk.step(load));
        QCOMPARE(load.state(), State::Others);
        // and our own reads alone, at any speed, are never taken for others
        disk.othersOps = disk.othersRead = 0;
        for (int i = 0; i < 40; ++i) {
            load.step(disk.step(load));
            QVERIFY2(load.othersOps() < 100, qPrintable(QString::number(load.othersOps())));
        }
        QCOMPARE(load.state(), State::Free);
    }

    void readAheadIsOurs()
    {
        // the block asked for ahead reaches the disk before the gate counts it: not others' (two hashing threads)
        DiskLoad load(QStringLiteral("ssd"));
        FakeDisk disk;
        disk.ahead = 3 * MiB;
        for (int i = 0; i < 60; ++i) {
            load.step(disk.step(load));
            QVERIFY2(load.state() == State::Free, qPrintable(QString::number(load.othersRead() / MiB)));
        }
    }

    void memoryShortHalvesToTheFloor()
    {
        DiskLoad load(QStringLiteral("ssd"));
        FakeDisk disk;
        disk.run(load, 40, [&] { return load.rate() == 0; });
        disk.memoryShort = true;
        load.step(disk.step(load));
        QCOMPARE(load.state(), State::Memory);
        const qint64 first = load.rate();
        QVERIFY(first > 0 && first <= qint64(disk.speed / 2) + 1);
        for (int i = 0; i < 40; ++i) {
            load.step(disk.step(load));
            QVERIFY(load.rate() >= qint64(DiskLoad::Floor));   // never stopped
        }
        QCOMPARE(load.rate(), qint64(DiskLoad::Floor));
        disk.memoryShort = false;
        const int steps = disk.run(load, 60, [&] { return load.rate() == 0; });
        QVERIFY2(steps > 0 && steps <= 30, qPrintable(QString::number(steps)));
    }

    void memoryThenOthersDoesNotStayAtTheFloor()
    {
        // memory short brought hashing to 2 MB/s; then memory is fine but others always use the disk: back to
        // the share at once, not 2 MB/s for days
        DiskLoad load(QStringLiteral("hdd"));
        FakeDisk disk;
        disk.speed = 150 * MiB;
        disk.memoryShort = true;
        for (int i = 0; i < 30; ++i) load.step(disk.step(load));
        QCOMPARE(load.rate(), qint64(DiskLoad::Floor));
        disk.memoryShort = false;
        disk.othersWrite = 10 * MiB;
        load.step(disk.step(load));
        QCOMPARE(load.state(), State::Others);
        QCOMPARE(load.rate(), qint64(load.share()));
        QVERIFY(load.rate() > qint64(DiskLoad::Floor));
    }

    void alwaysALittleBusy_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<double>("speed");
        QTest::addColumn<double>("others");
        QTest::newRow("hdd 150 MB/s, others write 6 MB/s") << QStringLiteral("hdd") << 150 * MiB << 6 * MiB;
        QTest::newRow("ssd 450 MB/s, others write 6 MB/s") << QStringLiteral("ssd") << 450 * MiB << 6 * MiB;
        QTest::newRow("nvme 2000 MB/s, others write 6 MB/s") << QStringLiteral("nvme") << 2000 * MiB << 6 * MiB;
        QTest::newRow("usb 40 MB/s, others write 6 MB/s") << QStringLiteral("usb") << 40 * MiB << 6 * MiB;
        QTest::newRow("ssd, others write 3 MB/s (below the line)") << QStringLiteral("ssd") << 450 * MiB << 3 * MiB;
    }
    void alwaysALittleBusy()
    {
        // something always writes a little (a browser, a build, a log): hashing keeps its share, never the floor
        QFETCH(QString, kind);
        QFETCH(double, speed);
        QFETCH(double, others);
        DiskLoad load(kind);
        FakeDisk disk;
        disk.speed = speed;
        disk.othersWrite = others;
        double sum = 0;
        const int steps = 2 * 3600 * 2;   // two hours
        for (int i = 0; i < steps; ++i) {
            load.step(disk.step(load));
            sum += disk.hashedLast;
            if (i > 0 && disk.heldLast == 0) QVERIFY(disk.hashedLast >= DiskLoad::MinShare);
        }
        const double avg = sum / steps;
        const double tbHours = 1e12 / avg / 3600;
        qInfo("%s: %s, hashing %.0f MB/s on average, 1 TB in %.1f h", qPrintable(kind), diskLoadStateName(load.state()), avg / MiB, tbHours);
        QVERIFY(avg >= DiskLoad::MinShare);
        QVERIFY(tbHours < 72);   // never days at the floor
        if (others < DiskLoad::OthersBytes) QCOMPARE(load.state(), State::Free);
    }

    void noCountersUsesTheReadTime()
    {
        DiskLoad load(QStringLiteral("network"));
        FakeDisk disk;
        disk.counters = false;
        disk.speed = 100 * MiB;
        for (int i = 0; i < 20; ++i) load.step(disk.step(load));
        QCOMPARE(load.state(), State::Free);
        // the disk answers three times slower: others (unseen) use it
        disk.usPerMiB = 6600;
        load.step(disk.step(load));
        QCOMPARE(load.state(), State::Slow);
        QCOMPARE(load.rate(), qint64(load.share()));
        disk.usPerMiB = 2300;
        load.step(disk.step(load));
        QCOMPARE(load.state(), State::Free);
        // a disk that became slower for good is the new quiet within some minutes (1 % a minute, up to 2x)
        disk.usPerMiB = 5000;
        int slowSteps = 0;
        for (int i = 0; i < 2 * 60 * 90; ++i) {
            load.step(disk.step(load));
            if (load.state() == State::Slow) ++slowSteps;
            else break;
        }
        QVERIFY(slowSteps > 0);
        QVERIFY2(slowSteps < 2 * 60 * 90, "slow forever");
        qInfo("a disk 2.3x slower for good: the new quiet after %.0f minutes", slowSteps / 120.0);
    }

    void nothingReadNoChange()
    {
        DiskLoad load(QStringLiteral("ssd"));
        FakeDisk disk;
        for (int i = 0; i < 4; ++i) load.step(disk.step(load));
        const qint64 rate = load.rate();
        const State state = load.state();
        disk.reading = false;
        disk.othersRead = 300 * MiB;
        disk.memoryShort = true;
        for (int i = 0; i < 20; ++i) QVERIFY(!load.step(disk.step(load)));
        QCOMPARE(load.rate(), rate);
        QCOMPARE(load.state(), state);
    }

    void countersThatJumpOrWrap()
    {
        DiskLoad load(QStringLiteral("ssd"));
        FakeDisk disk;
        disk.run(load, 40, [&] { return load.rate() == 0; });
        // a counter that jumps by a petabyte (another disk under its number): not believed
        auto w = disk.step(load);
        w.disk.readBytes += quint64(1) << 50;
        QVERIFY(!load.step(w));
        QCOMPARE(load.state(), State::Free);
        disk.c.readBytes += quint64(1) << 50;   // stays so from now on
        for (int i = 0; i < 4; ++i) load.step(disk.step(load));
        QCOMPARE(load.state(), State::Free);
        // 32-bit counters wrap: they go back, skipped, then compared again
        disk.c.readBytes = (quint64(1) << 32) - 3 * quint64(MiB);   // (each counter wraps on its own)
        QVERIFY(!load.step(disk.step(load)));
        for (int i = 0; i < 2; ++i) load.step(disk.step(load));
        QCOMPARE(load.state(), State::Free);
        disk.c.readBytes -= quint64(1) << 32;
        QVERIFY(!load.step(disk.step(load)));
        QCOMPARE(load.state(), State::Free);
        for (int i = 0; i < 4; ++i) load.step(disk.step(load));
        QCOMPARE(load.state(), State::Free);
        disk.othersRead = 100 * MiB;
        load.step(disk.step(load));
        QCOMPARE(load.state(), State::Others);
    }

    void diskTakenAway()
    {
        DiskLoad load(QStringLiteral("usb"));
        FakeDisk disk;
        disk.speed = 40 * MiB;
        disk.othersRead = 20 * MiB;
        for (int i = 0; i < 4; ++i) load.step(disk.step(load));
        QCOMPARE(load.state(), State::Others);
        // gone: no counters any more; what is read (nothing: the file cannot be read) changes nothing
        disk.counters = false;
        disk.reading = false;
        for (int i = 0; i < 10; ++i) QVERIFY(!load.step(disk.step(load)));
        // back (another disk in its place, counters from zero): compared again from the next step
        disk.counters = true;
        disk.reading = true;
        disk.othersRead = 0;
        disk.c = DiskCounters();
        load.step(disk.step(load));
        const int steps = disk.run(load, 40, [&] { return load.rate() == 0; });
        QVERIFY(steps > 0);
    }

    void asleepAndAwake()
    {
        DiskLoad load(QStringLiteral("ssd"));
        FakeDisk disk;
        for (int i = 0; i < 6; ++i) load.step(disk.step(load));
        const qint64 rate = load.rate();
        // half an hour asleep (or paused): the counters moved meanwhile (others), nothing is compared over it
        disk.c.readBytes += quint64(50) << 30;
        QVERIFY(!load.step(disk.step(load, 30 * 60 * 1000)));
        QCOMPARE(load.rate(), rate);
        QCOMPARE(load.state(), State::Free);
        load.step(disk.step(load));
        QCOMPARE(load.state(), State::Free);
        QVERIFY(load.rate() == 0 || load.rate() > rate);
        // the clock goes back (a broken one): nothing
        disk.nowMs -= 10000;
        QVERIFY(!load.step(disk.step(load)));
    }

    void ownDownloadsAndUploadsAreOurs()
    {
        // downloads write 60 MB/s (written back 10 s later, in bursts), uploads read 30 MB/s: all ours, hashing
        // is not held back by them here (the gate's "slower while downloads run" does that, see gateRestAndRate)
        DiskLoad load(QStringLiteral("ssd"));
        FakeDisk disk;
        disk.ownDownloads = 60 * MiB;
        disk.ownUploads = 30 * MiB;
        for (int i = 0; i < 200; ++i) {
            load.step(disk.step(load));
            QVERIFY2(load.state() == State::Free, qPrintable(QStringLiteral("step %1: %2 MB/s written by others")
                                                                  .arg(i).arg(load.othersWritten() / MiB)));
        }
        QCOMPARE(load.rate(), qint64(0));
        // where the system does not count our traffic (no ownBytes): our writes are taken for others', as before
        // this change hashing then has its share, never less
        DiskLoad blind(QStringLiteral("ssd"));
        FakeDisk d2;
        d2.ownKnown = false;
        d2.ownDownloads = 60 * MiB;
        for (int i = 0; i < 60; ++i) {
            blind.step(d2.step(blind));
            QVERIFY(blind.rate() == 0 || blind.rate() >= qint64(blind.share()));
        }
    }

    // [hash-612c] a virus scanner reads what we read, in step with us, for hours (Windows Defender reads each file a
    // program opens): without the probe the controller held hashing at a tenth of the disk for the whole library
    void followerIsNotAReasonToSlowDown_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<double>("speed");
        QTest::addColumn<double>("follower");
        QTest::newRow("hdd 150 MB/s, all of it read along") << QStringLiteral("hdd") << 150 * MiB << 1.0;
        QTest::newRow("hdd 150 MB/s, a third read along") << QStringLiteral("hdd") << 150 * MiB << 0.33;
        QTest::newRow("ssd 450 MB/s, all of it read along") << QStringLiteral("ssd") << 450 * MiB << 1.0;
        QTest::newRow("usb 40 MB/s, all of it read along") << QStringLiteral("usb") << 40 * MiB << 1.0;
    }
    void followerIsNotAReasonToSlowDown()
    {
        QFETCH(QString, kind);
        QFETCH(double, speed);
        QFETCH(double, follower);
        DiskLoad load(kind);
        FakeDisk disk;
        disk.speed = speed;
        disk.follower = follower;
        double sum = 0;
        int others = 0;
        const int steps = 2 * 3600 * 2;   // two hours
        for (int i = 0; i < steps; ++i) {
            load.step(disk.step(load));
            sum += disk.hashedLast;
            if (load.state() == State::Others) ++others;
        }
        const double avg = sum / steps;
        const double room = speed / (1 + follower);   // what the disk leaves to hashing beside the follower
        qInfo("%s, %.0f %% read along: hashing %.0f MB/s on average, %.0f %% of the room the follower leaves; "
              "others seen %.2f %% of the time; 1 TB in %.1f h",
              qPrintable(kind), follower * 100, avg / MiB, 100 * avg / room, 100.0 * others / steps, 1e12 / avg / 3600);
        QVERIFY2(avg >= 0.9 * room, qPrintable(QString::number(avg / MiB)));
        QVERIFY(load.follow() > 0.8 * follower && load.follow() < 1.2 * follower);
        QCOMPARE(load.state(), State::Free);
    }

    // ... and another program that starts while the follower is known is still seen: at once when it reads more than
    // half the follower's share, else at the next probe (30 s at most); hashing keeps its share while it runs
    void followerThenAProgram_data()
    {
        QTest::addColumn<double>("program");
        QTest::addColumn<int>("withinSteps");
        QTest::newRow("a program reading 100 MB/s: at once") << 100 * MiB << 2;
        QTest::newRow("a program reading 20 MB/s: at the next probe") << 20 * MiB << 2 * 31;
        QTest::newRow("a program writing 20 MB/s: at once") << -20 * MiB << 2;
    }
    void followerThenAProgram()
    {
        QFETCH(double, program);
        QFETCH(int, withinSteps);
        DiskLoad load(QStringLiteral("hdd"));
        FakeDisk disk;
        disk.speed = 150 * MiB;
        disk.follower = 1.0;
        disk.run(load, 2 * 120, [] { return false; });   // two minutes: the follower is learnt
        QVERIFY(load.follow() > 0.8);
        QCOMPARE(load.state(), State::Free);
        if (program > 0) disk.othersRead = program;
        else disk.othersWrite = -program;
        const int n = disk.run(load, withinSteps, [&] { return load.state() == State::Others; });
        QVERIFY2(n > 0, "the program was not seen");
        qInfo("seen after %.1f s", n / 2.0);
        // while it runs: hashing at its share, the probes keep seeing it
        int free = 0;
        for (int i = 0; i < 2 * 300; ++i) {
            load.step(disk.step(load));
            if (load.state() != State::Others) ++free;
            QVERIFY(disk.hashedLast <= load.share() * 1.01 || load.state() != State::Others);
        }
        QVERIFY2(free <= 4, qPrintable(QString::number(free)));
        // it ends: full speed again
        disk.othersRead = disk.othersWrite = 0;
        QVERIFY(disk.run(load, 2 * 31, [&] { return load.state() == State::Free; }) > 0);
    }

    // the probe looks at others that are really there, too: they stay a reason (the cost: one second in thirty)
    void probeSeesAProgramThatStays()
    {
        DiskLoad load(QStringLiteral("ssd"));
        FakeDisk disk;
        disk.othersRead = 100 * MiB;
        int probes = 0;
        for (int i = 0; i < 2 * 600; ++i) {   // ten minutes
            load.step(disk.step(load));
            if (load.holdUntilMs() > disk.nowMs) ++probes;
            if (i > 2) QCOMPARE(load.state(), State::Others);
        }
        QCOMPARE(load.follow(), 0.0);
        qInfo("%d steps held in ten minutes", probes);
        QVERIFY(probes >= 18 && probes <= 2 * 22);   // one probe of 1 s about every 30 s
    }

    // ------------------------------------------------------------------ the gate with a fake system
    void gateTwoDisksAndTheLog()
    {
        QTemporaryDir dir;
        auto sys = std::make_shared<FakeSystem>();
        sys->root = dir.path();
        HashGate g;
        g.setSystem(sys);
        g.setByDisk(true);   // [hash-612c] off by default
        HashGate::Job a, b;
        g_log.clear();
        g_prev = qInstallMessageHandler(catchLog);
        g.onFile(a, dir.path() + QStringLiteral("/A/secret-name.bin"));
        g.onFile(b, dir.path() + QStringLiteral("/B/other.bin"));
        QVERIFY(a.disk != b.disk);
        QCOMPARE(g_log.size(), 0);   // a disk found but not read yet says nothing
        const qint64 block = 1 << 20;
        auto round = [&](double othersOnA) {
            sys->advance(DiskLoad::StepMs);
            sys->ours(QStringLiteral("A"), double(block));
            sys->ours(QStringLiteral("B"), double(block));
            sys->others(QStringLiteral("A"), othersOnA);
            QVERIFY(g.pace(a, block, 0, 0));
            QVERIFY(g.pace(b, block, 0, 0));
        };
        round(0);
        QCOMPARE(g_log.size(), 2);   // one line per disk at its first step
        for (int i = 0; i < 2; ++i) round(0);
        round(100 * MiB);   // 200 MB/s of others on A only
        QCOMPARE(g.diskState(a), State::Others);
        QCOMPARE(g.diskState(b), State::Free);
        QVERIFY(g.diskBusy());
        QVERIFY(g.diskRate(a) > 0 && g.diskRate(a) <= qint64(50 * MiB));
        QVERIFY(g.diskRate(b) == 0 || g.diskRate(b) > g.diskRate(a));
        // back and forth within 30 s: one line, then the next one says how many changes it covers
        for (int i = 0; i < 10; ++i) round(i % 2 ? 100 * MiB : 0);
        int lines = 0;
        for (const QString &l : std::as_const(g_log)) {
            if (l.contains(QLatin1String("hashing on a disk"))) ++lines;
            QVERIFY2(!l.contains(dir.path()) && !l.contains(QLatin1String("secret")), qPrintable(l));   // no paths
            QVERIFY2(l.contains(QLatin1String("ssd")) && l.contains(QLatin1String("scheduler none")), qPrintable(l));
        }
        QCOMPARE(lines, 1);
        sys->advance(31000);
        round(0);   // after a gap nothing is compared ...
        round(0);   // ... then free again: a line, with the changes it covers
        qInstallMessageHandler(g_prev);
        QVERIFY2(g_log.last().contains(QLatin1String("free again")), qPrintable(g_log.join(QLatin1Char('\n'))));
        // a disk not read for 3 s is not busy any more (the hashing note)
        round(100 * MiB);
        QVERIFY(g.diskBusy());
        sys->advance(4000);
        QVERIFY(!g.diskBusy());
    }

    // [hash-612b] the first line of a disk says whether its counters and our own byte counts are there; the line of
    // "others" says what was seen of them and what hashing read, so that a disk that counts our reads more than once
    // (or in other units) can be told from the log: "others" then stay as long as hashing reads
    void gateFirstLineSaysWhatIsRead_data()
    {
        QTest::addColumn<bool>("counters");
        QTest::addColumn<int>("own");
        QTest::addColumn<int>("counted");   // how many times the disk's counters show our reads
        QTest::addColumn<QString>("expected");
        QTest::newRow("both") << true << 2 << 1 << QStringLiteral("disk counters yes, own byte counts yes, other programs are seen in them");
        QTest::newRow("own counts all 0") << true << 1 << 1 << QStringLiteral("disk counters yes, own byte counts no");
        QTest::newRow("own counts not read") << true << 0 << 1 << QStringLiteral("disk counters yes, own byte counts no");
        QTest::newRow("no disk counters") << false << 2 << 1 << QStringLiteral("disk counters no, own byte counts yes, judged by its own read time");
        QTest::newRow("our reads counted 3 times") << true << 2 << 3 << QStringLiteral("disk counters yes, own byte counts yes");
    }
    void gateFirstLineSaysWhatIsRead()
    {
        QFETCH(bool, counters);
        QFETCH(int, own);
        QFETCH(int, counted);
        QFETCH(QString, expected);
        QTemporaryDir dir;
        auto sys = std::make_shared<FakeSystem>();
        sys->root = dir.path();
        sys->own = own;
        sys->ownRead = 64 * 1024;   // what the program read at its start
        sys->gone[QStringLiteral("A")] = !counters;
        HashGate g;
        g.setSystem(sys);
        g.setByDisk(true);   // [hash-612c] off by default
        HashGate::Job a;
        g_log.clear();
        g_prev = qInstallMessageHandler(catchLog);
        g.onFile(a, dir.path() + QStringLiteral("/A/x.bin"));
        const qint64 block = 1 << 20;
        for (int i = 0; i < 4; ++i) {   // 8 MB/s of hashing, nothing else on the disk
            sys->advance(DiskLoad::StepMs);
            {
                std::lock_guard<std::mutex> l(sys->m);
                sys->ownRead += quint64(4 * block);
            }
            sys->ours(QStringLiteral("A"), double(counted * 4 * block));
            for (int k = 0; k < 4; ++k) QVERIFY(g.pace(a, block, 0, 0));
        }
        qInstallMessageHandler(g_prev);
        const QString all = g_log.join(QLatin1Char('\n'));
        QVERIFY2(!g_log.isEmpty() && g_log.first().startsWith(QLatin1String("hashing reads a disk (ssd, scheduler none): ")), qPrintable(all));
        QVERIFY2(g_log.first().contains(expected), qPrintable(all));
        QCOMPARE(g_log.filter(QLatin1String("hashing reads a disk")).size(), 1);
        QVERIFY2(!all.contains(dir.path()), qPrintable(all));
        const QStringList o = g_log.filter(QLatin1String("other programs use the disk"));
        if (counted > 1) {
            // 12 MiB a step on the disk, 4 ours, 2 the read-ahead slack: 12 MB/s "others" beside 8 MB/s of hashing
            QVERIFY2(o.size() == 1 && o.first().contains(QLatin1String("(others read 12 MB/s, write 0 MB/s, 0 operations/s; hashing read 8 MB/s)")),
                     qPrintable(all));
        } else {
            QVERIFY2(o.isEmpty(), qPrintable(all));   // our own reads are never another program's, counts or not
        }
    }

    // [hash-612c] off (the default): no controller is made and the system is asked nothing, also while others use
    // the disk; hashing is paced as in 6.11 and Verify File is held by nothing
    void gateOffAsksNothing()
    {
        QTemporaryDir dir;
        auto sys = std::make_shared<FakeSystem>();
        sys->root = dir.path();
        HashGate g;
        g.setSystem(sys);
        QVERIFY(!g.byDisk());
        HashGate::Job a, v(false, true);
        g.onFile(a, dir.path() + QStringLiteral("/A/x.bin"));
        g.onFile(v, dir.path() + QStringLiteral("/A/v.bin"));
        QElapsedTimer t;
        t.start();
        for (int i = 0; i < 40; ++i) {
            sys->advance(DiskLoad::StepMs);
            sys->others(QStringLiteral("A"), 100 * MiB);
            sys->ours(QStringLiteral("A"), 2 * MiB);
            QVERIFY(g.pace(a, 1 << 20, 0, 0));
            QVERIFY(g.pace(v, 1 << 20, 0, 0));
        }
        QVERIFY(t.elapsed() < 1000);
        QVERIFY(!g.diskBusy());
        QCOMPARE(g.diskCount(), 0);
        QCOMPARE(a.disk.load(), -1);
        QCOMPARE(v.disk.load(), -1);
        QCOMPARE(sys->finds, 0);
        QCOMPARE(sys->calls, 0);
        QCOMPARE(sys->clock, 0);
    }

    // switched while a file is read, both ways
    void gateSwitchWhileReading()
    {
        QTemporaryDir dir;
        auto sys = std::make_shared<FakeSystem>();
        sys->root = dir.path();
        HashGate g;
        g.setSystem(sys);
        HashGate::Job a;
        g.onFile(a, dir.path() + QStringLiteral("/A/x.bin"));
        auto round = [&](double others) {
            sys->advance(DiskLoad::StepMs);
            sys->others(QStringLiteral("A"), others);
            sys->ours(QStringLiteral("A"), double(1 << 20));
            return g.pace(a, 1 << 20, 0, 0);
        };
        QVERIFY(round(0));
        QCOMPARE(sys->finds, 0);
        // on: the file being read finds its disk at its next block
        g.setByDisk(true);
        for (int i = 0; i < 4; ++i) QVERIFY(round(100 * MiB));
        QCOMPARE(sys->finds, 1);
        QCOMPARE(g.diskCount(), 1);
        QCOMPARE(g.diskState(a), State::Others);
        QVERIFY(g.diskBusy());
        const qint64 rate = g.diskRate(a);
        QVERIFY(rate > 0 && rate <= qint64(50 * MiB));
        // off: a block that waits for its disk (64 MiB at the share: more than a second) goes on at once
        std::thread off([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            g.setByDisk(false);
        });
        QElapsedTimer t;
        t.start();
        QVERIFY(g.pace(a, 64 << 20, 0, 0));
        off.join();
        QVERIFY2(t.elapsed() < 900, qPrintable(QString::number(t.elapsed())));
        QVERIFY(!g.diskBusy());
        const int asked = sys->calls + sys->finds;
        for (int i = 0; i < 4; ++i) QVERIFY(round(100 * MiB));
        QCOMPARE(sys->calls + sys->finds, asked);   // off again: nothing asked
        // and on again: the same disk goes on (a gap of more than 5 s: nothing compared across it)
        g.setByDisk(true);
        sys->advance(6000);
        for (int i = 0; i < 4; ++i) QVERIFY(round(100 * MiB));
        QVERIFY(sys->calls > asked);
        QCOMPARE(g.diskCount(), 1);
        QCOMPARE(g.diskState(a), State::Others);
    }

    void gateNoWorkWhileNothingIsRead()
    {
        QTemporaryDir dir;
        auto sys = std::make_shared<FakeSystem>();
        sys->root = dir.path();
        HashGate g;
        g.setSystem(sys);
        g.setByDisk(true);   // [hash-612c] off by default
        HashGate::Job a;
        g.onFile(a, dir.path() + QStringLiteral("/A/x"));
        QCOMPARE(sys->calls, 0);   // finding the disk does not read its counters
        // many blocks within one half second: one step
        for (int i = 0; i < 50; ++i) QVERIFY(g.pace(a, 64 * 1024, 0, 0));
        QCOMPARE(sys->calls, 3);
        // nothing read: no step, whatever time passes (there is no thread and no timer)
        sys->advance(60000);
        QTest::qWait(50);
        QCOMPARE(sys->calls, 3);
        QVERIFY(!g.diskBusy());
        // the files-a-second limit (0 bytes) is no read either
        QVERIFY(g.pace(a, 0, 0, 0));
        QCOMPARE(sys->calls, 3);
    }

    void gateDiskTakenAway()
    {
        QTemporaryDir dir;
        auto sys = std::make_shared<FakeSystem>();
        sys->root = dir.path();
        HashGate g;
        g.setSystem(sys);
        g.setByDisk(true);   // [hash-612c] off by default
        HashGate::Job a;
        g.onFile(a, dir.path() + QStringLiteral("/A/x"));
        for (int i = 0; i < 3; ++i) {
            sys->advance(DiskLoad::StepMs);
            sys->ours(QStringLiteral("A"), MiB);
            QVERIFY(g.pace(a, 1 << 20, 0, 0));
        }
        sys->gone[QStringLiteral("A")] = true;
        for (int i = 0; i < 6; ++i) {
            sys->advance(DiskLoad::StepMs);
            QVERIFY(g.pace(a, 1 << 20, 0, 2000));   // goes on; the read time decides
        }
        QCOMPARE(g.diskState(a), State::Free);
    }

    void gateRestAndRateDoNotAddUp()
    {
        // downloads run (rest 3x the work) and the disk allows its share: a block waits the later of the two, not
        // their sum (both are deadlines from the block's start)
        QTemporaryDir dir;
        auto sys = std::make_shared<FakeSystem>();
        sys->root = dir.path();
        HashGate g;
        g.setSystem(sys);
        g.setByDisk(true);   // [hash-612c] off by default
        g.setLoad(HashGate::Load::Downloads);
        HashGate::Job a;
        g.onFile(a, dir.path() + QStringLiteral("/A/x"));
        sys->advance(DiskLoad::StepMs);
        QVERIFY(g.pace(a, 1, 0, 0));   // the first step: a baseline
        sys->advance(DiskLoad::StepMs);
        sys->others(QStringLiteral("A"), 100 * MiB);
        QVERIFY(g.pace(a, 1, 0, 0));
        QCOMPARE(g.diskState(a), State::Others);
        const qint64 rate = g.diskRate(a);
        QVERIFY(rate > 0);
        // [hash-612d] the block's 50 ms of work come after the last block was let go, as when hashing reads it (the
        // disk's deadline counts from the later of the two: without this pause it was 200 ms, the rest 150 ms)
        QThread::msleep(80);
        // how long this machine oversleeps a wait of 150 ms: a macOS arm64 runner took about 100 ms more
        const qint64 over = oversleepMs(150);
        // a block of 200 ms at the disk's rate, 50 ms of it spent working already, and a rest of 3 x 50 ms: both
        // end 150 ms after the block
        const qint64 bytes = rate / 5;
        QElapsedTimer t;
        t.start();
        QVERIFY(g.pace(a, bytes, 50000, 0));
        const qint64 ms = t.elapsed();
        const HashGate::Waited w = g.lastWait();
        qInfo("rate %lld (the gate's %lld), %lld bytes; deadlines from the block's start: rest %lld us, limit %lld us, "
              "disk %lld us, hold %lld us; it waited for %lld us and took %lld us in %d wait(s), %lld ms on the test's "
              "clock; a wait of 150 ms takes %lld ms more on this machine",
              rate, w.diskRate, bytes, w.restUs, w.limitUs, w.diskUs, w.holdUs, w.untilUs, w.tookUs, w.waits, ms, over);
        // [hash-613] the deadlines themselves, exact and free of the clock: the later of the two, not their sum
        QCOMPARE(w.diskRate, rate);
        QCOMPARE(w.limitUs, qint64(0));
        QCOMPARE(w.holdUs, qint64(0));
        QCOMPARE(w.restUs, qint64(150000));
        QVERIFY2(w.diskUs >= 149000 && w.diskUs <= 150000, qPrintable(QString::number(w.diskUs)));
        QCOMPARE(w.untilUs, qMax(w.restUs, w.diskUs));   // the sum would be 300 ms
        QVERIFY(w.tookUs >= w.untilUs);
        // on the wall clock: not before the deadline, and not later than the deadline plus what this machine
        // oversleeps such a wait plus 120 ms (the sum would take 150 ms more, and oversleep as well)
        QVERIFY2(ms >= 149 && ms < 150 + over + 120, qPrintable(QStringLiteral("%1 ms, oversleep %2 ms").arg(ms).arg(over)));
    }

    void gateAskedJobs()
    {
        // Verify File: no pause, no rest, not the hashing limit; the disk's rate holds it back
        QTemporaryDir dir;
        auto sys = std::make_shared<FakeSystem>();
        sys->root = dir.path();
        HashGate g;
        g.setSystem(sys);
        g.setByDisk(true);   // [hash-612c] off by default
        g.setPaused(true);
        g.setLimit(1024);   // 1 KB/s: would take hours
        g.setLoad(HashGate::Load::Check);
        HashGate::Job asked(false, true), bulk;
        QVERIFY(!g.mustWait(asked));
        QVERIFY(g.mustWait(bulk));
        g.onFile(asked, dir.path() + QStringLiteral("/A/x"));
        QElapsedTimer t;
        t.start();
        for (int i = 0; i < 20; ++i) QVERIFY(g.pace(asked, 1 << 20, 10000, 10000));
        QVERIFY2(t.elapsed() < 2000, qPrintable(QString::number(t.elapsed())));   // the start rate (40 MB/s) only
        // cancelled while it waits for the disk: returns at once
        sys->advance(DiskLoad::StepMs);
        sys->others(QStringLiteral("A"), 200 * MiB);
        QVERIFY(g.pace(asked, 1, 0, 0));
        QCOMPARE(g.diskState(asked), State::Others);
        std::thread stopper([&] {
            QThread::msleep(100);
            g.cancel(asked);
        });
        t.restart();
        QVERIFY(!g.pace(asked, qint64(200 * MiB), 0, 0));   // 4 s at the share
        stopper.join();
        QVERIFY2(t.elapsed() < 1500, qPrintable(QString::number(t.elapsed())));
    }

    void gateHoldStopsReadersNotTheirPace()
    {
        // [hash-614b] a rename's hold: a job that reads there stands still (it closes its file, pace lets it go at once
        // to do so); Verify File's reads never stand still, and under a hold they keep the disk's pace (they went
        // unthrottled before: pace returned at once for them too)
        QTemporaryDir dir;
        auto sys = std::make_shared<FakeSystem>();
        sys->root = dir.path();
        HashGate g;
        g.setSystem(sys);
        g.setByDisk(true);
        HashGate::Job asked(false, true), bulk;
        g.onFile(asked, dir.path() + QStringLiteral("/A/x"));
        g.onFile(bulk, dir.path() + QStringLiteral("/A/y"));
        QVERIFY(g.pace(asked, 1, 0, 0));
        sys->advance(DiskLoad::StepMs);
        sys->others(QStringLiteral("A"), 200 * MiB);
        QVERIFY(g.pace(asked, 1, 0, 0));
        QCOMPARE(g.diskState(asked), State::Others);
        const qint64 rate = g.diskRate(asked);
        QVERIFY(rate > 0);
        const quint64 token = g.hold(dir.path() + QStringLiteral("/A"));
        QVERIFY(g.mustWait(bulk));
        QVERIFY(g.mustWait(asked));   // what the hold says; Verify File does not ask
        QElapsedTimer t;
        t.start();
        QVERIFY(g.pace(bulk, rate / 5, 0, 0));   // to close its file: at once
        QVERIFY2(t.elapsed() < 100, qPrintable(QString::number(t.elapsed())));
        QThread::msleep(250);   // what the bulk block paid for the disk is over
        t.restart();
        QVERIFY(g.pace(asked, rate / 5, 0, 0));   // 200 ms at the disk's rate
        const qint64 ms = t.elapsed();
        qInfo("an asked block of 200 ms at the disk's rate under a hold: %lld ms", ms);
        QVERIFY2(ms >= 150, qPrintable(QString::number(ms)));
        g.release(token);
        QVERIFY(!g.mustWait(bulk));
        // a job's path follows its file: setPath (a rename moved it), startFile keeps a path given before it began
        HashGate::Job fresh;
        g.setPath(fresh, dir.path() + QStringLiteral("/B/new"));
        QCOMPARE(g.startFile(fresh, dir.path() + QStringLiteral("/B/old")), dir.path() + QStringLiteral("/B/new"));
        QCOMPARE(g.pathOf(fresh), dir.path() + QStringLiteral("/B/new"));
    }

    void gateUserLimitWhileItRuns()
    {
        // the user's limit is the ceiling: below the disk's rate it decides; changed while it runs, at once
        QTemporaryDir dir;
        auto sys = std::make_shared<FakeSystem>();
        sys->root = dir.path();
        HashGate g;
        g.setSystem(sys);
        g.setByDisk(true);   // [hash-612c] off by default
        HashGate::Job a;
        g.onFile(a, dir.path() + QStringLiteral("/A/x"));
        QVERIFY(g.pace(a, 1, 0, 0));
        sys->advance(DiskLoad::StepMs);
        sys->others(QStringLiteral("A"), 100 * MiB);
        QVERIFY(g.pace(a, 1, 0, 0));
        QCOMPARE(g.diskState(a), State::Others);   // 40 MB/s
        g.setLimit(4 << 20);
        QElapsedTimer t;
        t.start();
        QVERIFY(g.pace(a, 1 << 20, 0, 0));
        const qint64 limited = t.elapsed();
        QVERIFY2(limited >= 200 && limited < 500, qPrintable(QString::number(limited)));   // 250 ms at 4 MB/s
        // raised while a block waits: it is let go at once, and the disk's rate decides from then on
        std::thread raise([&] {
            QThread::msleep(100);
            g.setLimit(0);
        });
        t.restart();
        QVERIFY(g.pace(a, 4 << 20, 0, 0));   // 1 s at 4 MB/s
        raise.join();
        QVERIFY2(t.elapsed() < 500, qPrintable(QString::number(t.elapsed())));
        t.restart();
        QVERIFY(g.pace(a, 4 << 20, 0, 0));   // 100 ms at the disk's 40 MB/s
        const qint64 disk = t.elapsed();
        QVERIFY2(disk >= 60 && disk < 300, qPrintable(QString::number(disk)));
        // and Verify File does not follow the user's limit, only the disk's rate
        g.setLimit(1 << 20);
        HashGate::Job asked(false, true);
        g.onFile(asked, dir.path() + QStringLiteral("/A/y"));
        t.restart();
        QVERIFY(g.pace(asked, 2 << 20, 0, 0));   // 2 s at the limit, 50 ms at the disk's rate
        QVERIFY2(t.elapsed() < 400, qPrintable(QString::number(t.elapsed())));
    }

    void gateUnknownJobsAsBefore()
    {
        // a job that never said which file it reads: no disk control (the gate as before this change)
        HashGate g;
        HashGate::Job j;
        QElapsedTimer t;
        t.start();
        for (int i = 0; i < 100; ++i) QVERIFY(g.pace(j, 1 << 20, 0, 0));
        QVERIFY(t.elapsed() < 1000);
        QVERIFY(!g.diskBusy());
        QCOMPARE(g.diskRate(j), qint64(0));
    }

    // ------------------------------------------------------------------ Verify File
    void verifyLeavesTheCacheAlone()
    {
#if !defined(Q_OS_LINUX)
        QSKIP("the page cache is looked at on Linux only");
#else
        // Verify File reads through background::Reader: what was not in the disk cache before is not after, and a
        // part is read to its end, not beyond (before: plain QFile reads, the whole file stayed in the cache)
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("verify.bin"));
        QByteArray data(48 * 1024 * 1024, Qt::Uninitialized);
        QRandomGenerator rng(612);
        for (qsizetype i = 0; i + 4 <= data.size(); i += 4) {
            const quint32 v = rng.generate();
            memcpy(data.data() + i, &v, 4);
        }
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(data), data.size());
            f.flush();
            fdatasync(f.handle());
            posix_fadvise(f.handle(), 0, 0, POSIX_FADV_DONTNEED);
        }
        const double before = background::cachedShare(path);
        if (before < 0 || before > 0.05) QSKIP("the cache of this file system cannot be emptied here");
        auto gate = std::make_shared<HashGate>();
        QThreadPool pool;
        {
            engine::VerifyJob job(&pool, path);
            job.setGate(gate);
            engine::VerifyJob::Block b;
            b.start = 9728000;   // the second eD2k part
            b.end = 2 * 9728000;
            b.kind = engine::VerifyJob::Md4;
            b.expect = hash::Md4::hash(data.mid(b.start, b.end - b.start));
            bool ok = false, readable = false;
            connect(&job, &engine::VerifyJob::blockChecked, this, [&](qint64, qint64, bool o, bool r) { ok = o; readable = r; });
            QSignalSpy done(&job, &engine::VerifyJob::finished);
            job.checkBlocks({b}, 0);
            QVERIFY(done.wait(20000));
            QVERIFY(readable && ok);
            const double part = background::cachedShare(path);
            qInfo("cache after one part: %.1f %%", part * 100);
            QVERIFY2(part < 0.05, qPrintable(QString::number(part)));
        }
        {
            engine::VerifyJob job(&pool, path);
            job.setGate(gate);
            engine::VerifyJob::Whole w;
            connect(&job, &engine::VerifyJob::wholeChecked, this, [&](const engine::VerifyJob::Whole &r) { w = r; });
            QSignalSpy done(&job, &engine::VerifyJob::finished);
            job.checkWhole(FileHashes(), 0);
            QVERIFY(done.wait(20000));
            QVERIFY(w.readable);
            QCOMPARE(w.hashes.md5, QCryptographicHash::hash(data, QCryptographicHash::Md5));
            const double after = background::cachedShare(path);
            qInfo("cache after the whole file: %.1f %%", after * 100);
            QVERIFY2(after < 0.05, qPrintable(QString::number(after)));
        }
#endif
    }

    // ------------------------------------------------------------------ the real system (where it runs)
    void pdhLoadedAtFirstUseOnly()
    {
        // [hash-613] pdh.dll was a load-time import: every start loaded it (and a Windows without it would not have
        // started the program). Now it is loaded when the disk's counters are first asked for, which only hashing
        // by the disk does.
#if !defined(Q_OS_WIN)
        QSKIP("Windows only");
#elif !defined(MX_DISK_TEST_HOOKS)
        QSKIP("needs MX_TEST_HOOKS");
#else
        QVERIFY2(!g_pdhAtStart, "pdh.dll was loaded before the first test: an import of the program");
        QVERIFY(GetModuleHandleW(L"pdh.dll") == nullptr);   // no test before this one asks the real system
        DiskSystem::Disk d;   // a disk with a number, as diskOf gives it where the volume is on one disk
        d.key = QStringLiteral("0");
        d.kind = QStringLiteral("ssd");
        d.counters = true;
        DiskCounters c;
        // a library that is not there: no counters (the read time decides), asked again: the same, no crash
        const auto none = DiskSystem::realForTest(L"mx-no-such-pdh.dll");
        QVERIFY(!none->counters(d, &c));
        QVERIFY(!none->counters(d, &c));
        quint64 r = 0, w = 0;
        none->ownBytes(&r, &w);   // the rest of the system still answers
        none->memoryShort();
        QVERIFY(GetModuleHandleW(L"pdh.dll") == nullptr);
        // the real name: loaded at this first use (whether the counters answer depends on the Windows: under wine
        // the PhysicalDisk object is missing)
        const auto real = DiskSystem::realForTest(L"pdh.dll");
        const bool answered = real->counters(d, &c);
        qInfo("pdh.dll loaded at first use: %s; disk 0's counters answered: %s", GetModuleHandleW(L"pdh.dll") ? "yes" : "no",
              answered ? "yes" : "no");
        QVERIFY(GetModuleHandleW(L"pdh.dll") != nullptr);
#endif
    }

    void realSystemCostAndPrivacy()
    {
        QTemporaryDir dir;
        QFile f(dir.filePath(QStringLiteral("probe.bin")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArray(4096, 'x'));
        f.close();
        const auto sys = DiskSystem::real();
        const DiskSystem::Disk d = sys->diskOf(f.fileName());
        qInfo("this disk: kind %s, scheduler %s, counters %s", qPrintable(d.kind), qPrintable(d.scheduler.isEmpty() ? QStringLiteral("-") : d.scheduler),
              d.counters ? "yes" : "no");
        QVERIFY(!d.key.isEmpty());
        QVERIFY(!d.kind.contains(QLatin1Char('/')) && !d.scheduler.contains(QLatin1Char('/')));
        // what a step asks the system, measured: a step every half second while hashing runs
        DiskCounters c;
        quint64 r = 0, w = 0;
        QElapsedTimer t;
        t.start();
        const int n = 200;
        for (int i = 0; i < n; ++i) {
            sys->counters(d, &c);
            sys->ownBytes(&r, &w);
            sys->memoryShort();
        }
        const double us = double(t.nsecsElapsed()) / 1000.0 / n;
        // [hash-613] whether the counters answered (with "counters yes" above: no, the read time decides)
        qInfo("the disk's counters answered: %s", sys->counters(d, &c) ? "yes" : "no");
        qInfo("one step asks the system in %.0f us: %.4f %% of one core at two steps a second", us, us * 2 / 1e6 * 100);
        QVERIFY2(us < 5000, qPrintable(QString::number(us)));
#if defined(Q_OS_LINUX)
        QVERIFY(sys->ownBytes(&r, &w) || !QFile::exists(QStringLiteral("/proc/self/io")));
        // a file system without a disk below (tmpfs): no counters, the read time decides
        if (QFileInfo(QStringLiteral("/dev/shm")).isDir()) {
            const DiskSystem::Disk shm = sys->diskOf(QStringLiteral("/dev/shm"));
            qInfo("/dev/shm: kind %s, counters %s", qPrintable(shm.kind), shm.counters ? "yes" : "no");
            QVERIFY(!shm.counters);
            QVERIFY(!sys->counters(shm, &c));
        }
#endif
    }
};

QTEST_GUILESS_MAIN(TstDiskLoad)
#include "tst_disk_load.moc"

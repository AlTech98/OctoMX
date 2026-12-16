// SPDX-License-Identifier: GPL-3.0-or-later
// [audit-611] What the profile keeps is kept only while it means something (core/profile_sweep.h, the library's hash
// cache, the logs, the UPnP routers). profileOf610: a profile of 6.10 with something in every store, opened by this
// code: what is dead goes, what is alive stays, hash by hash; stopped in the middle and opened again; the main thread
// never held long. With MX_PROFILE610_MAKER (tests/core/profile610.sh) the profile is made, and checked after, by 6.10
// itself; MX_PROFILE_HEAVY=1: 20,000 files, 5,000 rows, 1,000,000 sources.
#include <QtTest/QtTest>

#include "core/dao.h"
#include "core/database.h"
#include "core/diag/port_mapper.h"
#include "core/library.h"
#include "core/log.h"
#include "core/profile_sweep.h"
#include "mx/profile_clock.h"
#include "mx/settings_keys.h"
#include "mx/services.h"
#include "mx/simple_settings.h"
#include "profile610_maker.h"
#include "../bt/sync_waits.h"

#include <QtCore/QProcess>
#include <limits>
#ifdef Q_OS_LINUX
#include <dlfcn.h>
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <thread>
#endif
#include <QtCore/QTemporaryDir>
#include <QtSql/QSqlQuery>

using namespace mx;

namespace {

// a connection of the test's own to the profile's database (read only)
struct Look {
    QString conn;
    QSqlDatabase db;
    explicit Look(const QString &path)
        : conn(QStringLiteral("look-") + QString::number(QRandomGenerator::global()->generate()))
    {
        db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
        db.setDatabaseName(path);
        db.open();
    }
    ~Look()
    {
        db.close();
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase(conn);
    }
    qint64 one(const QString &sql, const QVariantList &b = {})
    {
        QSqlQuery q(db);
        q.prepare(sql);
        for (const QVariant &v : b) q.addBindValue(v);
        return q.exec() && q.next() ? q.value(0).toLongLong() : -1;
    }
    QSet<QString> set(const QString &sql, const QVariantList &b = {})
    {
        QSet<QString> out;
        QSqlQuery q(db);
        q.prepare(sql);
        for (const QVariant &v : b) q.addBindValue(v);
        if (q.exec())
            while (q.next()) out.insert(q.value(0).toString());
        return out;
    }
};

QStringList strings(const QJsonObject &o, const char *key)
{
    QStringList out;
    for (const QJsonValue &v : o.value(QLatin1String(key)).toArray()) out << v.toString();
    return out;
}

#ifdef Q_OS_LINUX
// MX_STALL_STACKS=1: while the main thread is away from its loop over 40 ms, its stack is taken every 20 ms and
// printed as file+offset (addr2line -f -C -e <file> <offset>): to tell what held it
struct StallStacks {
    static inline std::atomic<qint64> lastTick{0};
    static inline void *frames[64];
    static inline std::atomic<int> depth{-1};
    static void onSignal(int) { depth = backtrace(frames, 64); }
    std::thread watch;
    std::atomic<bool> quit{false};
    pthread_t main = pthread_self();
    QElapsedTimer clock;
    StallStacks()
    {
        clock.start();
        signal(SIGUSR2, &StallStacks::onSignal);
        watch = std::thread([this] {
            while (!quit) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                const qint64 away = clock.elapsed() - lastTick.load();
                if (lastTick.load() == 0 || away < 40) continue;
                depth = -1;
                pthread_kill(main, SIGUSR2);
                for (int i = 0; i < 100 && depth.load() < 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                QByteArray out = "STALL " + QByteArray::number(away) + " ms:";
                for (int i = 0; i < depth.load(); ++i) {
                    Dl_info info{};
                    if (dladdr(frames[i], &info) && info.dli_fname)
                        out += ' ' + QByteArray(info.dli_fname).split('/').last() + '+' + QByteArray::number(quintptr(frames[i]) - quintptr(info.dli_fbase) - 1, 16);
                }
                std::fprintf(stderr, "%s\n", out.constData());
            }
        });
    }
    ~StallStacks()
    {
        quit = true;
        watch.join();
    }
    void tick() { lastTick = clock.elapsed(); }
};
#endif

// the longest time the main thread did not come back to its event loop, from now on. Not counted: time it spent
// waiting for the disk to confirm a synced write (sync_waits.h: the program syncs its settings and records on the main
// thread ([safe-1]), the clean-up writes no file there; on a machine whose disk other programs keep busy one such sync
// took 200 ms, strace: a settings file written at the start), and on Linux time it was ready to run while the
// processors ran other programs (/proc/thread-self/schedstat; beside the builds of other checkouts a gap of 97 ms
// held 37 ms of the sweep's steps of 1 ms). Time it slept on a lock of the database counts. All are printed.
qint64 runDelayMs()
{
#ifdef Q_OS_LINUX
    QFile f(QStringLiteral("/proc/thread-self/schedstat"));
    if (f.open(QIODevice::ReadOnly)) return f.readAll().split(' ').value(1).toLongLong() / 1000000;
#endif
    return 0;
}
// the main thread's time on a processor (ms) and its major page faults (pages read from the disk): printed with a gap,
// to tell work of the program from a wait for the disk
QPair<qint64, qint64> cpuAndFaults()
{
#ifdef Q_OS_LINUX
    QFile f(QStringLiteral("/proc/thread-self/schedstat"));
    QFile st(QStringLiteral("/proc/thread-self/stat"));
    const qint64 cpu = f.open(QIODevice::ReadOnly) ? f.readAll().split(' ').value(0).toLongLong() / 1000000 : 0;
    qint64 maj = 0;
    if (st.open(QIODevice::ReadOnly)) {
        const QByteArray b = st.readAll();
        maj = b.mid(b.lastIndexOf(')') + 2).split(' ').value(9).toLongLong();   // field 12, majflt
    }
    return {cpu, maj};
#else
    return {0, 0};
#endif
}
struct StallMeter {
    QTimer timer;
    QElapsedTimer clock;
    qint64 last = 0, worst = 0, worstWithDisk = 0, diskMs = 0, lastDelay = 0, delayMs = 0;
    qint64 worstCpu = 0;   // the longest time on a processor between two turns of the loop (Linux; elsewhere 0)
    QPair<qint64, qint64> lastCpu;
    syncwaits::Count disk;
    Qt::HANDLE main = QThread::currentThreadId();
#ifdef Q_OS_LINUX
    std::unique_ptr<StallStacks> stacks;
#endif
    StallMeter()
    {
        timer.setInterval(5);
        QObject::connect(&timer, &QTimer::timeout, &timer, [this] {
#ifdef Q_OS_LINUX
            if (stacks) stacks->tick();
#endif
            const qint64 now = clock.elapsed();
            const syncwaits::Count d = syncwaits::now();
            const qint64 delay = runDelayMs();
            const qint64 gap = now - last - 5, waited = syncwaits::threadMs(disk, d, main), ready = delay - lastDelay;
            const QPair<qint64, qint64> cpu = cpuAndFaults();
            if (gap > 50)
                qInfo("the main thread was away %lld ms, %lld of them waiting for synced writes, %lld ready while other programs ran,"
                      " %lld on a processor, %lld pages read from the disk (at %lld ms)",
                      gap, waited, ready, cpu.first - lastCpu.first, cpu.second - lastCpu.second, now);
            worstCpu = qMax(worstCpu, cpu.first - lastCpu.first);
            lastCpu = cpu;
            worstWithDisk = qMax(worstWithDisk, gap);
            worst = qMax(worst, gap - waited - ready);
            diskMs += waited;
            delayMs += ready;
            lastDelay = delay;
            last = now;
            disk = d;
        });
    }
    void start()
    {
#ifdef Q_OS_LINUX
        if (qEnvironmentVariableIntValue("MX_STALL_STACKS") == 1 && !stacks) stacks = std::make_unique<StallStacks>();
#endif
        clock.start();
        last = 0;
        worst = worstWithDisk = diskMs = delayMs = worstCpu = 0;
        disk = syncwaits::now();
        lastDelay = runDelayMs();
        lastCpu = cpuAndFaults();
        timer.start();
    }
};


void shutdownAndDelete(Core *core)
{
    QSignalSpy done(core, &Core::shutdownFinished);
    core->shutdown();
    QVERIFY(done.count() == 1 || done.wait(120000));
    delete core;
}

} // namespace

class TestProfileSweep : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;

    QString dbOf(const QString &root) const { return QDir(root).filePath(QStringLiteral("profile/octomx.db")); }

    // what is alive and what is dead after the first complete pass (after91: 91 days later, again)
    void checkAfter(const QString &root, bool after91)
    {
        const QJsonObject man = profile610::manifestOf(root);
        Look l(dbOf(root));
        QVERIFY(l.db.isOpen());
        const QSet<QString> files = l.set(QStringLiteral("SELECT hex(ed2k) FROM library_files"));
        auto has = [&files](const QString &h) { return files.contains(h.toUpper()); };
        for (const QString &h : strings(man, "filesShared")) QVERIFY2(has(h), qPrintable(QStringLiteral("shared file lost ") + h));
        for (const QString &h : strings(man, "filesAway")) QVERIFY2(has(h), qPrintable(QStringLiteral("away file lost ") + h));
        // deleted below the shares: 90 days, as a drive mounted inside a shared folder that is not there now
        for (const QString &h : strings(man, "filesDead")) QVERIFY2(has(h) == !after91, qPrintable(QStringLiteral("deleted file ") + h));
        for (const QString &h : strings(man, "filesOutside") + strings(man, "filesGoneOutside"))
            QVERIFY2(has(h) == !after91, qPrintable(QStringLiteral("file outside the shares ") + h));
        // the rows, and their sources: a finished row its 2 BitTorrent ones and the 20 newest others
        const QSet<QString> rows = l.set(QStringLiteral("SELECT id FROM downloads"));
        for (const QString &id : strings(man, "rowsFinished")) {
            QVERIFY2(rows.contains(id), qPrintable(id));
            QCOMPARE(l.one(QStringLiteral("SELECT COUNT(*) FROM download_sources WHERE download_id=? AND net=1"), {id}), 2);
            QCOMPARE(l.one(QStringLiteral("SELECT COUNT(*) FROM download_sources WHERE download_id=? AND net<>1"), {id}), qint64(sweep::kFinishedSourcesKept));
            // the newest ones: no kept source was seen before a dropped one could have been
            QVERIFY(l.one(QStringLiteral("SELECT MIN(last_seen) FROM download_sources WHERE download_id=? AND net<>1"), {id}) > 0);
        }
        for (const QString &id : strings(man, "rowsRunning")) {
            QVERIFY2(rows.contains(id), qPrintable(id));
            QVERIFY(l.one(QStringLiteral("SELECT COUNT(*) FROM download_sources WHERE download_id=?"), {id}) <= sweep::kRunningSourcesCap + 2);
        }
        const QSet<QString> links = l.set(QStringLiteral("SELECT hex(ed2k) FROM hash_links"));
        for (const QString &h : strings(man, "linksAlive")) QVERIFY2(links.contains(h.toUpper()), qPrintable(QStringLiteral("hash link lost ") + h));
        for (const QString &h : strings(man, "linksDead")) QVERIFY2(!links.contains(h.toUpper()), qPrintable(QStringLiteral("hash link kept ") + h));
        const QSet<QString> ups = l.set(QStringLiteral("SELECT key FROM kv WHERE ns='fileUploads'"));
        for (const QString &k : strings(man, "uploadsAlive")) QVERIFY2(ups.contains(k), qPrintable(QStringLiteral("upload total lost ") + k));
        for (const QString &k : strings(man, "uploadsDead")) QVERIFY2(!ups.contains(k), qPrintable(QStringLiteral("upload total kept ") + k));
        QCOMPARE(l.one(QStringLiteral("SELECT COUNT(*) FROM kv WHERE ns='audit611'")), qint64(5));
        const QDir prof(QDir(root).filePath(QStringLiteral("profile")));
        for (const QString &n : strings(man, "packagesAlive")) QVERIFY2(QFileInfo::exists(prof.filePath(QStringLiteral("updates/") + n)), qPrintable(n));
        for (const QString &n : strings(man, "packagesDead")) QVERIFY2(!QFileInfo::exists(prof.filePath(QStringLiteral("updates/") + n)), qPrintable(n));
        for (const QString &n : strings(man, "logsAlive")) QVERIFY2(QFileInfo::exists(prof.filePath(QStringLiteral("logs/") + n)), qPrintable(n));
        for (const QString &n : strings(man, "logsDead")) QVERIFY2(!QFileInfo::exists(prof.filePath(QStringLiteral("logs/") + n)), qPrintable(n));
        {
            JsonSettings s(prof.filePath(QStringLiteral("settings.json")));
            s.load();
            const QVariantMap igd = s.value(QStringLiteral("diag/igdCache")).toMap();
            QCOMPARE(igd.size(), diag::PortMapper::kMaxCachedRouters);
        }
        // the restriction stays
        const QSet<QString> excl = l.set(QStringLiteral("SELECT path FROM library_excluded"));
        for (const QString &p : strings(man, "excludedAlive")) QVERIFY2(excl.contains(p), qPrintable(p));
        // the stores of the other workers: their own sweeps. A worker whose sweep is merged is in kMerged: its
        // entries must be gone; the others are named (MX_SWEEP_ALL_WORKERS=1: every one strict)
        static const QStringList kMerged = {QStringLiteral("net-611")};   // next: del-611, then seed-611, frag-611
        const bool all = qEnvironmentVariableIntValue("MX_SWEEP_ALL_WORKERS") == 1;
        QStringList pending, failed;
        auto left = [&](const QString &worker, const QString &what) {
            ((all || kMerged.contains(worker)) ? failed : pending) << QStringLiteral("%1 (%2)").arg(what, worker);
        };
        for (const QString &p : strings(man, "excludedDead"))
            if (excl.contains(p)) left(QStringLiteral("net-611"), QStringLiteral("library_excluded of a deleted folder"));
        for (const QString &n : strings(man, "btStrayDead"))
            if (QFileInfo::exists(prof.filePath(QStringLiteral("bt/torrents/") + n))) left(QStringLiteral("seed-611"), QStringLiteral("a stray .fastresume"));
        {
            QFile f(prof.filePath(QStringLiteral("withheld-files.json")));
            const QByteArray w = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
            for (const QString &p : strings(man, "withheldDead"))
                if (w.contains(QJsonDocument(QJsonArray{p}).toJson(QJsonDocument::Compact).mid(2).chopped(2)))
                    left(QStringLiteral("del-611"), QStringLiteral("a withheld file of a deleted folder"));
        }
        {
            QFile f(prof.filePath(QStringLiteral("torrent-origins.json")));
            const QByteArray o = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
            for (const QString &b : strings(man, "originsDead"))
                if (o.contains(b.toLatin1())) left(QStringLiteral("frag-611"), QStringLiteral("the origin of a deleted torrent"));
        }
        for (const QString &p : std::as_const(pending)) qInfo("not yet cleaned, waits for its worker: %s", qPrintable(p));
        QVERIFY2(failed.isEmpty(), qPrintable(QStringLiteral("not cleaned: ") + failed.join(QStringLiteral(", "))));
    }

    // one run of the real core on the profile: until every store has its mark (or `stopAfterMs` after the first
    // slice of the sources: closed in the middle). The worst time the main thread was away from its loop.
    struct Run {
        bool done = false;
        qint64 worst = -1;      // the main thread away from its loop (waits for synced writes not counted)
        qint64 worstCpu = -1;   // ... of it on a processor (Linux; elsewhere: worst)
        qint64 sweepOwn = -1;   // the longest step of the sweep itself on the main thread
    };
    // stopAfterMs: -1 until the clean-up is done, >= 0 closed that long after the first sources went, -2 only measured
    // for timeoutMs (a start without the sweep)
    Run runCore(const QString &root, int stopAfterMs, int timeoutMs, bool waitStamps = false)
    {
        const QString prof = QDir(root).filePath(QStringLiteral("profile"));
        Core *core = createRealCore(prof, {});
        auto *lib = dynamic_cast<Library *>(core->library());
        StallMeter meter;
        bool scanned = false;
        connect(lib, &Library::scanFinished, &meter.timer, [&] {
            if (!scanned) meter.start();   // what the start itself costs is not the sweep's
            scanned = true;
        });
        const qint64 sourcesBefore = Look(dbOf(root)).one(QStringLiteral("SELECT COUNT(*) FROM download_sources"));
        core->start();
        QElapsedTimer t;
        t.start();
        Look l(dbOf(root));
        bool done = false;
        while (t.elapsed() < timeoutMs) {
            QTest::qWait(50);
            if (stopAfterMs == -2) {
                done = true;
                continue;
            }
            if (stopAfterMs >= 0) {
                if (l.one(QStringLiteral("SELECT COUNT(*) FROM download_sources")) < sourcesBefore) {
                    if (stopAfterMs > 0) QTest::qWait(stopAfterMs);
                    done = true;
                    break;
                }
                continue;
            }
            if (l.one(QStringLiteral("SELECT COUNT(*) FROM kv WHERE ns='audit611'")) == 5
                && (!waitStamps || l.one(QStringLiteral("SELECT COUNT(*) FROM library_unshared")) == 0)) {
                done = true;
                break;
            }
        }
        Run run;
        if (auto *sw = core->findChild<ProfileSweep *>()) {
            run.sweepOwn = sw->mostMainThreadMs();
            qInfo("the sweep's own steps on the main thread: at most %lld ms", run.sweepOwn);
        }
        run.worst = meter.worst;
#ifdef Q_OS_LINUX
        run.worstCpu = meter.worstCpu;
#else
        run.worstCpu = meter.worst;
#endif
        qInfo("the main thread: away at most %lld ms, %lld ms without its waits for synced writes and for a processor"
              " (%lld and %lld ms of those in all)", meter.worstWithDisk, meter.worst, meter.diskMs, meter.delayMs);
        meter.timer.stop();
#ifdef Q_OS_LINUX
        meter.stacks.reset();
#endif
        shutdownAndDelete(core);
        if (!done) qWarning("the sweep did not get there in %d ms", timeoutMs);
        run.done = done;
        return run;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        ProfileSweep::setDelaysForTest(300, 0);
        sweep::setPauseMsForTest(1);
    }

    // A: a running row keeps at most kRunningSourcesCap sources in the database, besides those that always stay: its
    // BitTorrent swarm, HTTP mirrors, the sources a link named (review: they went with the oldest)
    void sourcesCapWhileRunning()
    {
        Database db;
        QVERIFY(db.open(m_dir.filePath(QStringLiteral("cap.db"))));
        DownloadsDao dao(&db);
        DownloadRecord r;
        r.id = QStringLiteral("r1");
        r.uri = QStringLiteral("ed2k://|file|wren-song.mp3|1000|0123456789ABCDEF0123456789ABCDEF|/");
        QVERIFY(dao.upsert(r));
        {
            QList<SearchSource> given;
            SearchSource s;
            s.net = Net::ED2K;
            s.user.id = QStringLiteral("198.51.100.7:4662");
            s.uri = r.uri;   // the link's |sources|
            given << s;
            s.net = Net::Http;
            s.user.id.clear();
            s.uri = QStringLiteral("https://mirror.example/wren-song.mp3");
            given << s;
            s.net = Net::BitTorrent;
            s.uri = QStringLiteral("magnet:?xt=urn:btih:00112233445566778899aabbccddeeff00112233");
            given << s;
            QVERIFY(dao.addSources(r.id, given));
        }
        for (int k = 0; k < 2300; k += 100) {
            QList<SearchSource> l;
            for (int i = k; i < k + 100; ++i) {
                SearchSource s;
                s.net = Net::ED2K;
                s.user.id = QString::number(i);
                s.uri = QStringLiteral("ed2k-peer://10.0.%1.%2:1").arg(i / 250).arg(i % 250);
                l << s;
            }
            QVERIFY(dao.addSources(r.id, l));
        }
        {
            QSqlQuery q = db.exec(QStringLiteral("SELECT COUNT(*) FROM download_sources"));
            QVERIFY(q.next());
            QVERIFY2(q.value(0).toInt() <= sweep::kRunningSourcesCap + 3, qPrintable(q.value(0).toString()));
            QVERIFY(q.value(0).toInt() >= sweep::kRunningSourcesCap - 100);
            QSqlQuery g = db.exec(QStringLiteral("SELECT COUNT(*) FROM download_sources WHERE uri NOT LIKE 'ed2k-peer:%'"));
            QVERIFY(g.next());
            QCOMPARE(g.value(0).toInt(), 3);   // the link's source, the mirror, the swarm
            // the newest ones stay
            QSqlQuery n = db.exec(QStringLiteral("SELECT SUM(user_id='2299'), SUM(user_id='0') FROM download_sources"));
            QVERIFY(n.next());
            QCOMPARE(n.value(0).toInt(), 1);
            QCOMPARE(n.value(1).toInt(), 0);
        }
        db.close();
    }

    // C: a scan that could not read a folder forgets nothing below it (the file outside the shares is noted: its 90
    // days run); the files of a shared folder that is empty now are noted too (missingBelowTheShares)
    void incompleteScanForgetsNothing()
    {
#ifdef Q_OS_WIN
        QSKIP("[small-611] a folder cannot be made unreadable this way on Windows (QFile::setPermissions sets the read-only attribute)");
#endif
        const QString root = m_dir.filePath(QStringLiteral("incomplete"));
        const QString share = root + QStringLiteral("/share"), outside = root + QStringLiteral("/outside");
        Database db;
        QVERIFY(db.open(root + QStringLiteral("/p/octomx.db")));
        {
            LibraryDao dao(&db);
            dao.addFolder(share, true);
            profile610::cacheFile(dao, share + QStringLiteral("/locked/a.mp3"), QStringLiteral("locked-a"));
            profile610::cacheFile(dao, share + QStringLiteral("/b.mp3"), QStringLiteral("open-b"));
            profile610::cacheFile(dao, outside + QStringLiteral("/c.mp3"), QStringLiteral("outside-c"));
            db.flush();
        }
        QFile::setPermissions(share + QStringLiteral("/locked"), QFileDevice::Permissions());
        auto restore = qScopeGuard([&] { QFile::setPermissions(share + QStringLiteral("/locked"), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner); });
        SimpleSettings settings;
        {
            Library lib(&settings, &db);
            lib.start();
            QVERIFY(lib.waitIdle(30000));
            QVERIFY(!lib.lastScanComplete());
            QVERIFY(lib.lastScanGap().contains(QLatin1String("could not be read")));
            lib.stop();
        }
        db.flush();
        {
            QSqlQuery q = db.exec(QStringLiteral("SELECT COUNT(*) FROM library_files"));
            QVERIFY(q.next());
            QCOMPARE(q.value(0).toInt(), 3);   // the file below the locked folder and the one outside stay
            QSqlQuery u = db.exec(QStringLiteral("SELECT path FROM library_unshared"));
            QStringList noted;
            while (u.next()) noted << u.value(0).toString();
            QCOMPARE(noted, QStringList{QDir::cleanPath(outside + QStringLiteral("/c.mp3"))});   // not the one below the locked folder
        }
        restore.dismiss();
        QFile::setPermissions(share + QStringLiteral("/locked"), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        // every file of the folder gone: complete, the rows stay their 90 days
        QDir(share).removeRecursively();
        QDir().mkpath(share);
        {
            Library lib(&settings, &db);
            lib.start();
            QVERIFY(lib.waitIdle(30000));
            QVERIFY2(lib.lastScanComplete(), qPrintable(lib.lastScanGap()));
            lib.stop();
        }
        db.flush();
        {
            QSqlQuery q = db.exec(QStringLiteral("SELECT COUNT(*) FROM library_files"));
            QVERIFY(q.next());
            QCOMPARE(q.value(0).toInt(), 3);
        }
        db.close();
    }

    // 1. A file missing below a shared folder that is there is not taken as deleted at once: a drive may be mounted
    // inside the folder and not be there now (an empty mount point), which a scan cannot tell from a deletion. Its row,
    // its upload total and its ed3k tree (awayFiles) stay 90 days; then they go. Rows: the whole shared folder empty,
    // an empty mount point inside it (the rest there: the review's nestedMountPointEmpty), a folder gone as a whole
    void missingBelowTheShares_data()
    {
        QTest::addColumn<QString>("kase");
        QTest::newRow("the shared folder empty") << QStringLiteral("empty");
        QTest::newRow("an empty mount point inside") << QStringLiteral("mount");
        QTest::newRow("a folder gone as a whole") << QStringLiteral("gone");
    }
    void missingBelowTheShares()
    {
        QFETCH(QString, kase);
        QTemporaryDir dir;
        const QString share = QDir::cleanPath(dir.filePath(QStringLiteral("share"))), prof = dir.filePath(QStringLiteral("p"));
        const QString below = share + QStringLiteral("/disk2"), song = below + QStringLiteral("/song.mp3");
        Database db;
        QVERIFY(db.open(prof + QStringLiteral("/octomx.db")));
        LibraryDao dao(&db);
        dao.addFolder(share, true);
        if (kase != QLatin1String("empty")) profile610::cacheFile(dao, share + QStringLiteral("/stays.mp3"), QStringLiteral("missing-stays"));
        profile610::cacheFile(dao, song, QStringLiteral("missing-song"));
        engine::UploadTotals totals(&db);
        totals.load();
        totals.add(profile610::hashesOf(QStringLiteral("missing-song")), 123456789, song);
        totals.add(profile610::hashesOf(QStringLiteral("missing-nopath")), 5);   // of nothing: goes at once
        totals.flush();
        db.flush();
        if (kase == QLatin1String("gone")) QVERIFY(QDir(below).removeRecursively());
        else QVERIFY(QFile::remove(song));
        const QString kSong = QStringLiteral("t") + profile610::hex(profile610::hashesOf(QStringLiteral("missing-song")).tth);
        const QString kNone = QStringLiteral("t") + profile610::hex(profile610::hashesOf(QStringLiteral("missing-nopath")).tth);
        auto count = [&](const QString &sql) {
            db.flush();
            QSqlQuery q = db.exec(sql);
            return q.next() ? q.value(0).toInt() : -1;
        };
        auto keys = [&] {
            QSet<QString> k;
            QSqlQuery q = db.exec(QStringLiteral("SELECT key FROM kv WHERE ns='fileUploads'"));
            while (q.next()) k.insert(q.value(0).toString());
            return k;
        };
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        auto pass = [&](bool kept) {
            Library lib(&settings, &db);
            lib.start();
            QVERIFY(lib.waitIdle(30000));
            QVERIFY2(lib.lastScanComplete(), qPrintable(lib.lastScanGap()));
            bool away = false;
            for (const SharedFile &f : lib.awayFiles()) away |= f.path == song && !f.hashes.sha1.isEmpty();
            QCOMPARE(away, kept);
            ProfileSweep sweep(&db, &lib, nullptr, nullptr, prof);
            sweep.setRowsForTest([] { return QList<engine::TrafficRow>(); }, &totals);
            QSignalSpy done(&sweep, &ProfileSweep::passFinished);
            sweep.start();
            sweep.runNowForTest();
            QVERIFY(done.wait(30000));
            sweep.stop();
            lib.stop();
            QCOMPARE(count(QStringLiteral("SELECT COUNT(*) FROM library_files WHERE path LIKE '%/disk2/%'")), kept ? 1 : 0);
            QCOMPARE(keys().contains(kSong), kept);
            QVERIFY(!keys().contains(kNone));
        };
        pass(true);
        if (QTest::currentTestFailed()) return;
        pass(true);   // a restart changes nothing
        if (QTest::currentTestFailed()) return;
        sweep::setClockShiftForTest(91LL * 86400000);
        auto back = qScopeGuard([] { sweep::setClockShiftForTest(0); });
        pass(false);
        if (kase != QLatin1String("empty"))
            QCOMPARE(count(QStringLiteral("SELECT COUNT(*) FROM library_files WHERE path LIKE '%/stays.mp3'")), 1);
        db.close();
    }

    // shared folders inside each other (both in the list, either order), the same folder twice (once through a link),
    // the outer one not recursive: the scan is complete, each folder's drive is noted (review: the outer walk took the
    // inner folder's files, the inner one counted as emptied: never complete, its drive never noted)
    void nestedSharedFolders_data()
    {
        QTest::addColumn<QString>("kase");
        QTest::newRow("outer first") << QStringLiteral("outer");
        QTest::newRow("inner first") << QStringLiteral("inner");
        QTest::newRow("the same folder through a link") << QStringLiteral("link");
        QTest::newRow("the outer one not recursive") << QStringLiteral("flat");
    }
    void nestedSharedFolders()
    {
        QFETCH(QString, kase);
        QTemporaryDir dir;
        const QString outer = QDir::cleanPath(dir.filePath(QStringLiteral("music"))), inner = outer + QStringLiteral("/rock");
        const QString link = QDir::cleanPath(dir.filePath(QStringLiteral("music-link")));
        Database db;
        QVERIFY(db.open(dir.filePath(QStringLiteral("p/octomx.db"))));
        LibraryDao dao(&db);
        profile610::cacheFile(dao, outer + QStringLiteral("/a.mp3"), QStringLiteral("outer-a"));
        profile610::cacheFile(dao, inner + QStringLiteral("/b.mp3"), QStringLiteral("inner-b"));
        QStringList folders;
        if (kase == QLatin1String("link")) {
#ifdef Q_OS_WIN
            QSKIP("[small-611] QFile::link makes a shortcut on Windows, no link the file system follows");
#endif
            QVERIFY(QFile::link(outer, link));
            dao.addFolder(outer, true);
            dao.addFolder(link, true);
            folders = {outer, link};
        } else {
            if (kase == QLatin1String("inner")) dao.addFolder(inner, true);
            dao.addFolder(outer, kase != QLatin1String("flat"));
            if (kase != QLatin1String("inner")) dao.addFolder(inner, true);
            folders = {outer, inner};
        }
        db.flush();
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        for (int restart = 0; restart < 2; ++restart) {
            Library lib(&settings, &db);
            lib.start();
            QVERIFY(lib.waitIdle(30000));
            QVERIFY2(lib.lastScanComplete(), qPrintable(lib.lastScanGap()));
            lib.stop();
        }
        db.flush();
        QSqlQuery q = db.exec(QStringLiteral("SELECT COUNT(*) FROM library_files"));
        QVERIFY(q.next());
        QVERIFY(q.value(0).toInt() >= 2);
        for (const QString &f : std::as_const(folders))
            if (!mx::storageRootOf(f).isEmpty())
                QVERIFY2(!KvStore(&db).get(QStringLiteral("folderDrives"), f).isEmpty(), qPrintable(QStringLiteral("no drive noted for ") + f));
        db.close();
    }

    // review (rev2-611 wallSessions): sessions with the wall clock wrong, the profile's clock entry damaged or zero, a
    // profile carried between two computers whose clocks differ: no file missing for minutes loses its hashes
    void wallSessions_data()
    {
        QTest::addColumn<QList<int>>("wallDays");   // the wall clock's error of each session, in days
        QTest::addColumn<QList<int>>("damage");      // 1: the kv entry "profileClock" made unreadable before it
        QTest::addColumn<bool>("mayLose");
        QTest::newRow("behind a year, then right") << QList<int>{0, -365, 0, 0, 0} << QList<int>{0, 0, 0, 0, 0} << false;
        QTest::newRow("ahead a year, then right") << QList<int>{0, 365, 0, 0, 0} << QList<int>{0, 0, 0, 0, 0} << false;
        QTest::newRow("entry damaged, clock right") << QList<int>{0, 0, 0} << QList<int>{0, 0, 1} << false;
        // a profile whose clock lags the wall clock (first start with the wall clock 100 days behind; or a computer
        // started once a month), then its entry is damaged: the clock jumps to the wall clock
        QTest::newRow("lagging 100 days, entry damaged") << QList<int>{-100, 0, 0} << QList<int>{0, 0, 1} << false;
        {   // a profile carried between two computers (a portable install): one has the right clock, the other's is
            // 10 days ahead; minutes between the sessions
            QList<int> w, d;
            for (int k = 0; k < 28; ++k) {
                w << (k % 2 ? 10 : 0);
                d << 0;
            }
            QTest::newRow("two computers, one 10 days ahead, 14 round trips") << w << d << false;
        }
        QTest::newRow("lagging 100 days, entry zero") << QList<int>{-100, 0, 0} << QList<int>{0, 0, 2} << false;
    }
    void wallSessions()
    {
        QFETCH(QList<int>, wallDays);
        QFETCH(QList<int>, damage);
        QTemporaryDir tmp;
        const QString root = tmp.path(), share = root + "/share", outside = root + "/outside", dbFile = root + "/p/octomx.db";
        auto back = qScopeGuard([] { ProfileClock::setWallShiftForTest(0); });
        {
            Database db;
            QVERIFY(db.open(dbFile));
            LibraryDao dao(&db);
            dao.addFolder(share, true);
            profile610::cacheFile(dao, share + "/stays.mp3", "stays");
            profile610::cacheFile(dao, share + "/disk2/song.mp3", "on-disk2");
            profile610::cacheFile(dao, outside + "/kept.mp3", "outside-kept");
            db.flush();
            db.close();
        }
        auto rawExec = [&](const QString &sql, const QVariant &bind) {
            int n = -1;
            {
                QSqlDatabase raw = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("raw"));
                raw.setDatabaseName(dbFile);
                if (raw.open()) {
                    QSqlQuery q(raw);
                    q.prepare(sql);
                    if (bind.isValid()) q.addBindValue(bind);
                    if (q.exec()) n = q.numRowsAffected();
                    q.finish();
                }
                raw.close();
            }
            QSqlDatabase::removeDatabase(QStringLiteral("raw"));
            return n;
        };
        QCOMPARE(rawExec(QStringLiteral("DELETE FROM kv WHERE ns='profileClock'"), QVariant()), 1);   // as 6.10 left it
        QVERIFY(QFile::remove(share + "/disk2/song.mp3"));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        int disk2 = -1, out = -1;
        for (int i = 0; i < wallDays.size(); ++i) {
            if (damage.value(i)) {
                QCOMPARE(rawExec(QStringLiteral("UPDATE kv SET value=? WHERE ns='profileClock'"),
                                 damage.value(i) == 1 ? QByteArray("\\x01\\x02") : QByteArray("0 0")), 1);
            }
            ProfileClock::setWallShiftForTest(qint64(wallDays.at(i)) * 86400000LL);
            Database db;
            QVERIFY(db.open(dbFile));
            qInfo() << "session" << i << "wall error days" << wallDays.at(i) << "profile clock - wall (days)"
                    << (db.clock().now() - QDateTime::currentMSecsSinceEpoch()) / 86400000.0;
            {
                Library lib(&settings, &db);
                lib.start();
                QVERIFY(lib.waitIdle(30000));
                lib.stop();
            }
            db.flush();
            auto count = [&](const QString &like) {
                QSqlQuery q = db.exec(QStringLiteral("SELECT COUNT(*) FROM library_files WHERE path LIKE ?"), {like});
                return q.next() ? q.value(0).toInt() : -1;
            };
            disk2 = count("%/disk2/%");
            out = count("%/outside/%");
            qInfo() << "  rows: missing below the share" << disk2 << "outside the shares" << out;
            db.close();
        }
        QVERIFY2(disk2 == 1, "a file missing for minutes lost its hashes");
        QVERIFY2(out == 1, "a file outside the shares lost its hashes after minutes");
    }

    // the wall clock wrong: a year ahead, a year behind (the review's clockBehindThenRight: one start behind stamped
    // everything again, two later all of it ended), both in turn, then right: nothing outside the shares or missing
    // below them ends early, the profile's clock (mx/profile_clock.h) moved at most 7 days a start. Then 91 days of it
    // later: they end
    void wrongWallClock()
    {
        QTemporaryDir dir;
        const QString share = QDir::cleanPath(dir.filePath(QStringLiteral("share"))), outside = QDir::cleanPath(dir.filePath(QStringLiteral("outside")));
        const QString path = dir.filePath(QStringLiteral("p/octomx.db"));
        Database db;
        QVERIFY(db.open(path));
        LibraryDao dao(&db);
        dao.addFolder(share, true);
        profile610::cacheFile(dao, share + QStringLiteral("/s.mp3"), QStringLiteral("clock-shared"));
        profile610::cacheFile(dao, share + QStringLiteral("/gone.mp3"), QStringLiteral("clock-gone"));
        profile610::cacheFile(dao, outside + QStringLiteral("/o.mp3"), QStringLiteral("clock-outside"));
        db.flush();
        QVERIFY(QFile::remove(share + QStringLiteral("/gone.mp3")));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        auto back = qScopeGuard([] {
            ProfileClock::setWallShiftForTest(0);
            sweep::setClockShiftForTest(0);
        });
        qint64 first = 0;
        auto session = [&](qint64 wallDays) {
            db.close();
            ProfileClock::setWallShiftForTest(wallDays * 86400000LL);
            QVERIFY(db.open(path));
            if (!first) first = db.clock().now();
            Library lib(&settings, &db);
            lib.start();
            QVERIFY(lib.waitIdle(30000));
            lib.stop();
            db.flush();
        };
        auto rows = [&](const QString &like) {
            QSqlQuery q = db.exec(QStringLiteral("SELECT COUNT(*) FROM library_files WHERE path LIKE '%") + like + QStringLiteral("'"));
            return q.next() ? q.value(0).toInt() : -1;
        };
        auto since = [&](const QString &like) {
            QSqlQuery q = db.exec(QStringLiteral("SELECT since FROM library_unshared WHERE path LIKE '%") + like + QStringLiteral("'"));
            return q.next() ? q.value(0).toLongLong() : -1;
        };
        session(0);   // stamped
        const qint64 stampOutside = since(QStringLiteral("/o.mp3")), stampGone = since(QStringLiteral("/gone.mp3"));
        QVERIFY(stampOutside > 0 && stampGone > 0);
        const qint64 walls[] = {365, -365, -365, 0, 0, 365, -365, 0, 0};
        int n = 1;
        for (qint64 w : walls) {
            session(w);
            ++n;
            QCOMPARE(rows(QStringLiteral("/o.mp3")), 1);
            QCOMPARE(rows(QStringLiteral("/gone.mp3")), 1);
            QCOMPARE(since(QStringLiteral("/o.mp3")), stampOutside);   // never stamped again
            QCOMPARE(since(QStringLiteral("/gone.mp3")), stampGone);
        }
        QVERIFY2(db.clock().now() - first <= n * (ProfileClock::kMaxStepMs + 60000),
                 qPrintable(QString::number((db.clock().now() - first) / 86400000)));
        sweep::setClockShiftForTest(91LL * 86400000);   // 91 days of the profile's clock: they end
        session(0);
        QCOMPARE(rows(QStringLiteral("/o.mp3")), 0);
        QCOMPARE(rows(QStringLiteral("/gone.mp3")), 0);
        QCOMPARE(rows(QStringLiteral("/s.mp3")), 1);
        db.close();
    }

    // 2. One folder that cannot be read holds only what may be below it: sources and old packages go at once, the hash
    // cache rows below it and the totals with a path below it stay; hash links and totals that cannot be told by a
    // place wait 90 days from when the folder became so
    void unreadableFolderHoldsOnlyItsOwn()
    {
#ifdef Q_OS_WIN
        QSKIP("[small-611] a folder cannot be made unreadable this way on Windows (QFile::setPermissions sets the read-only attribute)");
#endif
        QTemporaryDir dir;
        const QString share = QDir::cleanPath(dir.filePath(QStringLiteral("share"))), locked = share + QStringLiteral("/locked");
        const QString prof = dir.filePath(QStringLiteral("p"));
        Database db;
        QVERIFY(db.open(prof + QStringLiteral("/octomx.db")));
        LibraryDao dao(&db);
        dao.addFolder(share, true);
        profile610::cacheFile(dao, locked + QStringLiteral("/in.mp3"), QStringLiteral("held-in"));
        profile610::cacheFile(dao, share + QStringLiteral("/open.mp3"), QStringLiteral("held-open"));
        HashLinksDao links(&db);
        FileHashes deadLink = profile610::hashesOf(QStringLiteral("held-dead-link"));
        deadLink.btih = profile610::fake("btih", QStringLiteral("held-dead-link"), 20);
        links.upsert(deadLink, -1, QString(), QStringLiteral("library"));
        DownloadsDao dl(&db);
        DownloadRecord rec;
        rec.id = QStringLiteral("held-row");
        rec.state = int(TransferState::Completed);
        QVERIFY(dl.upsert(rec));
        QList<SearchSource> src;
        for (int k = 0; k < 60; ++k) {
            SearchSource x;
            x.net = Net::ED2K;
            x.user.id = QString::number(k);
            x.uri = QStringLiteral("ed2k-peer://10.0.0.%1:1").arg(k);
            src << x;
        }
        QVERIFY(dl.addSources(rec.id, src));
        engine::UploadTotals totals(&db);
        totals.load();
        totals.add(profile610::hashesOf(QStringLiteral("held-nopath")), 100);
        totals.add(profile610::hashesOf(QStringLiteral("held-below")), 100, locked + QStringLiteral("/gone.mp3"));
        totals.add(profile610::hashesOf(QStringLiteral("held-elsewhere")), 100, QDir::cleanPath(dir.filePath(QStringLiteral("x/gone.mp3"))));
        totals.flush();
        db.flush();
        profile610::writeBytes(prof + QStringLiteral("/updates/OctoMX-5.15-linux-x86_64.tar.xz"), "old");
        QFile::setPermissions(locked, QFileDevice::Permissions());
        auto restore = qScopeGuard([&] { QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner); });
        auto count = [&](const QString &sql) {
            db.flush();
            QSqlQuery q = db.exec(sql);
            return q.next() ? q.value(0).toInt() : -1;
        };
        auto keys = [&] {
            QSet<QString> k;
            QSqlQuery q = db.exec(QStringLiteral("SELECT key FROM kv WHERE ns='fileUploads'"));
            while (q.next()) k.insert(q.value(0).toString());
            return k;
        };
        const QString kNoPath = QStringLiteral("t") + profile610::hex(profile610::hashesOf(QStringLiteral("held-nopath")).tth);
        const QString kBelow = QStringLiteral("t") + profile610::hex(profile610::hashesOf(QStringLiteral("held-below")).tth);
        const QString kElse = QStringLiteral("t") + profile610::hex(profile610::hashesOf(QStringLiteral("held-elsewhere")).tth);
        QVERIFY(keys().contains(kNoPath) && keys().contains(kBelow) && keys().contains(kElse));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        auto pass = [&] {
            Library lib(&settings, &db);
            lib.start();
            QVERIFY(lib.waitIdle(30000));
            QVERIFY(lib.lastScanWalked());
            QVERIFY(!lib.lastScanComplete());
            ProfileSweep sweep(&db, &lib, nullptr, nullptr, prof);
            sweep.setRowsForTest([] { return QList<engine::TrafficRow>(); }, &totals);
            QSignalSpy done(&sweep, &ProfileSweep::passFinished);
            sweep.start();
            sweep.runNowForTest();
            QVERIFY(done.wait(30000));
            sweep.stop();
            lib.stop();
        };
        // two starts on one day: why the clean-up waits is said once (the library's reason, the sweep's line)
        installLogHandler(prof, 5 * 1024 * 1024, 3, true, 1);
        auto unlog = qScopeGuard([] { uninstallLogHandler(); });
        pass();
        pass();
        unlog.dismiss();
        uninstallLogHandler();
        {
            QFile f(prof + QStringLiteral("/logs/octomx.log"));
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QByteArray log = f.readAll();
            QCOMPARE(log.count("the scan was not complete: 1 folders could not be read"), 1);
            QCOMPARE(log.count("the clean-up of what older versions left in the profile waits for 1 folders"), 1);
            QCOMPARE(log.count("the clean-up of what older versions left in the profile is done"), 0);
        }
        QCOMPARE(count(QStringLiteral("SELECT COUNT(*) FROM download_sources")), sweep::kFinishedSourcesKept);   // at once
        QVERIFY(!QFileInfo::exists(prof + QStringLiteral("/updates/OctoMX-5.15-linux-x86_64.tar.xz")));
        QCOMPARE(count(QStringLiteral("SELECT COUNT(*) FROM library_files")), 2);    // below the folder: kept
        QCOMPARE(count(QStringLiteral("SELECT COUNT(*) FROM hash_links")), 1);       // cannot be told: waits
        QVERIFY(keys().contains(kNoPath));                                             // waits
        QVERIFY(keys().contains(kBelow));                                              // below the folder
        QVERIFY(!keys().contains(kElse));                                              // elsewhere: gone
        // 91 days later, the folder still unreadable: what cannot be told goes; what is below it stays
        sweep::setClockShiftForTest(91LL * 86400000);
        auto back = qScopeGuard([] { sweep::setClockShiftForTest(0); });
        pass();
        QCOMPARE(count(QStringLiteral("SELECT COUNT(*) FROM hash_links")), 0);
        QVERIFY(!keys().contains(kNoPath));
        QVERIFY(keys().contains(kBelow));
        QCOMPARE(count(QStringLiteral("SELECT COUNT(*) FROM library_files")), 2);
        db.close();
    }

    // [review rev2-611, side note] a hash link written while a pass runs (after it began taking its copies) stays that
    // pass, also when the wall clock steps back a day meanwhile: the link's time and the pass's are times of the
    // profile's clock, which only moves forward. The next pass takes it (nothing refers to it)
    void writtenDuringThePass()
    {
        constexpr qint64 kDayMs = 24LL * 3600 * 1000;
        QTemporaryDir dir;
        const QString share = QDir::cleanPath(dir.filePath(QStringLiteral("share"))), prof = dir.filePath(QStringLiteral("p"));
        QVERIFY(QDir().mkpath(share));
        profile610::writeBytes(share + QStringLiteral("/here.mp3"), "here");
        Database db;
        QVERIFY(db.open(prof + QStringLiteral("/octomx.db")));
        LibraryDao(&db).addFolder(share, true);
        HashLinksDao links(&db);
        const auto linkOf = [](const QString &seed) {
            FileHashes h = profile610::hashesOf(seed);
            h.btih = profile610::fake("btih", seed, 20);
            return h;
        };
        links.upsert(linkOf(QStringLiteral("during-old")), -1, QString(), QStringLiteral("library"));
        db.flush();
        engine::UploadTotals totals(&db);
        totals.load();
        auto count = [&](const QString &seed) {
            db.flush();
            return int(links.find(linkOf(seed)).size());
        };
        auto back = qScopeGuard([] { ProfileClock::setWallShiftForTest(0); });
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        auto pass = [&](bool writeDuring) {
            Library lib(&settings, &db);
            lib.start();
            QVERIFY(lib.waitIdle(30000));
            QVERIFY(lib.lastScanComplete());
            ProfileSweep sweep(&db, &lib, nullptr, nullptr, prof);
            sweep.setRowsForTest([&, writeDuring] {
                if (writeDuring) {   // (called while the pass takes its copies: what is written here is new to it)
                    ProfileClock::setWallShiftForTest(-kDayMs);
                    links.upsert(linkOf(QStringLiteral("during-new")), -1, QString(), QStringLiteral("library"));
                }
                return QList<engine::TrafficRow>();
            }, &totals);
            QSignalSpy done(&sweep, &ProfileSweep::passFinished);
            sweep.start();
            sweep.runNowForTest();
            QVERIFY(done.wait(30000));
            sweep.stop();
            lib.stop();
        };
        pass(true);
        if (QTest::currentTestFailed()) return;
        QCOMPARE(count(QStringLiteral("during-old")), 0);
        QVERIFY2(count(QStringLiteral("during-new")) == 1, "a link written during the pass went (the wall clock stepped back)");
        ProfileClock::setWallShiftForTest(0);
        pass(false);
        QCOMPARE(count(QStringLiteral("during-new")), 0);
        db.close();
    }

    // I: logs above the number kept go
    void logsAboveKeep()
    {
        const QString prof = m_dir.filePath(QStringLiteral("logs-profile"));
        for (int i = 1; i <= 9; ++i) profile610::writeBytes(QStringLiteral("%1/logs/octomx.%2.log").arg(prof).arg(i), "x\n");
        profile610::writeBytes(prof + QStringLiteral("/logs/octomx.notes.log"), "mine\n");
        installLogHandler(prof, 5 * 1024 * 1024, 3, true, 1);
        for (int i = 1; i <= 9; ++i) QCOMPARE(QFileInfo::exists(QStringLiteral("%1/logs/octomx.%2.log").arg(prof).arg(i)), i <= 3);
        QVERIFY(QFileInfo::exists(prof + QStringLiteral("/logs/octomx.notes.log")));
        setLogLimits(5 * 1024 * 1024, 2);
        QVERIFY(!QFileInfo::exists(prof + QStringLiteral("/logs/octomx.3.log")));
        uninstallLogHandler();
    }

    // the program installs the log before the settings are read: no old log goes until the user's number is known, also
    // when the log is turned over in that moment
    void logsKeptUntilTheNumberIsKnown_data()
    {
        QTest::addColumn<bool>("full");
        QTest::newRow("start") << false;
        QTest::newRow("turned over at the start") << true;
    }
    void logsKeptUntilTheNumberIsKnown()
    {
        QFETCH(bool, full);
        const QString prof = m_dir.filePath(full ? QStringLiteral("logs-full") : QStringLiteral("logs-start"));
        auto old = [&](int i) { return QStringLiteral("%1/logs/octomx.%2.log").arg(prof).arg(i); };
        for (int i = 1; i <= 9; ++i) profile610::writeBytes(old(i), QByteArray::number(i));
        if (full) profile610::writeBytes(prof + QStringLiteral("/logs/octomx.log"), QByteArray(6 * 1024 * 1024, 'x'));
        auto done = qScopeGuard([] { uninstallLogHandler(); });
        installLogHandler(prof);
        setLogLimits(5 * 1024 * 1024, 10);
        for (int i = 1; i <= 9; ++i) {
            QFile f(old(full ? i + 1 : i));
            QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(f.fileName()));
            QCOMPARE(f.readAll(), QByteArray::number(i));
        }
    }

    // G: the UPnP routers
    void routerCache()
    {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QVariantMap c;
        for (int i = 0; i < 12; ++i) c.insert(QStringLiteral("10.0.%1.1").arg(i), QVariantMap{{QStringLiteral("location"), QStringLiteral("x")}});
        c.insert(QStringLiteral("10.9.9.1"), QVariantMap{{QStringLiteral("location"), QStringLiteral("old")}, {QStringLiteral("seen"), now - 91LL * 86400000}});
        c.insert(QStringLiteral("10.9.9.2"), QVariantMap{{QStringLiteral("location"), QStringLiteral("new")}, {QStringLiteral("seen"), now + 1000}});
        const QVariantMap p = diag::PortMapper::prunedCache(c, now);
        QCOMPARE(p.size(), diag::PortMapper::kMaxCachedRouters);
        QVERIFY(!p.contains(QStringLiteral("10.9.9.1")));
        QVERIFY(p.contains(QStringLiteral("10.9.9.2")));   // the one found last stays
        for (const QVariant &v : p) QVERIFY(v.toMap().value(QStringLiteral("seen")).toLongLong() > 0);
    }

    // The whole of it on a profile of 6.10 (made here, or by 6.10 itself with MX_PROFILE610_MAKER)
    void profileOf610()
    {
        const bool heavy = qEnvironmentVariableIntValue("MX_PROFILE_HEAVY") == 1;
        const QString maker = qEnvironmentVariable("MX_PROFILE610_MAKER");
        const QString root = m_dir.filePath(heavy ? QStringLiteral("heavy610") : QStringLiteral("p610"));
        QElapsedTimer t;
        t.start();
        const QString ready = qEnvironmentVariable("MX_PROFILE610_COPY");   // a profile made before (to measure again)
        if (!ready.isEmpty()) {
            QProcess cp;
            cp.start(QStringLiteral("cp"), {QStringLiteral("-a"), ready, root});
            QVERIFY(cp.waitForFinished(600000) && cp.exitCode() == 0);
            qInfo("a copy of the profile made before in %s", qPrintable(ready));
        } else if (!maker.isEmpty()) {
            QProcess p;
            p.start(maker, heavy ? QStringList{QStringLiteral("make"), root, QStringLiteral("heavy")} : QStringList{QStringLiteral("make"), root});
            QVERIFY(p.waitForFinished(1800000));
            QVERIFY2(p.exitCode() == 0, p.readAll().constData());
            qInfo("the profile was made by 6.10 (%s) in %lld ms", qPrintable(maker), t.elapsed());
        } else {
            QVERIFY(profile610::makeProfile(root, heavy ? profile610::heavyScale() : profile610::Scale()));
            qInfo("the profile was made by this tree's code (MX_PROFILE610_MAKER not set) in %lld ms", t.elapsed());
        }
        const qint64 dbBefore = QFileInfo(dbOf(root)).size();
        {
            JsonSettings s(QDir(root).filePath(QStringLiteral("profile/settings.json")));
            s.load();
            QCOMPARE(s.value(QStringLiteral("diag/igdCache")).toMap().size(), 12);   // (the maker)
        }
        // as the program starts: its log, with the number of old files kept that the profile has (5)
        installLogHandler(QDir(root).filePath(QStringLiteral("profile")), 5 * 1024 * 1024, 5, true, 1);
        auto unlog = qScopeGuard([] { uninstallLogHandler(); });
        // 0. MX_PROFILE_BASELINE=1: the same start without the sweep, for what the rest of the program holds the
        // main thread on this profile
        if (qEnvironmentVariableIntValue("MX_PROFILE_BASELINE") == 1) {
            ProfileSweep::setDelaysForTest(std::numeric_limits<int>::max() / 2, 0);
            const Run b = runCore(root, -2, 45000);
            qInfo("without the sweep: the main thread held at most %lld ms from the first scan to 45 s after the start (the rest of the program)", b.worst);
            ProfileSweep::setDelaysForTest(300, 0);
        }
        // 1. closed in the middle: the sweep goes on at the next start
        sweep::setPauseMsForTest(heavy ? 50 : 300);
        QVERIFY(runCore(root, 0, heavy ? 1800000 : 120000).done);
        {
            Look l(dbOf(root));
            QVERIFY2(l.one(QStringLiteral("SELECT COUNT(*) FROM kv WHERE ns='audit611' AND key='sources'")) == 0, "the sources were done before the stop: no stop in the middle was tried");
            qInfo("closed in the middle: %lld sources left, %lld marks", l.one(QStringLiteral("SELECT COUNT(*) FROM download_sources")),
                  l.one(QStringLiteral("SELECT COUNT(*) FROM kv WHERE ns='audit611'")));
        }
        // 2. opened again: everything done; the main thread was never held long
        sweep::setPauseMsForTest(heavy ? 10 : 1);
        t.restart();
        const Run run = runCore(root, -1, heavy ? 3600000 : 120000);
        QVERIFY(run.done);
        qInfo("clean-up done in %lld ms, the main thread was held at most %lld ms, by the sweep's own steps at most %lld ms;"
              " database %lld KB before, %lld KB now (free pages are reused)",
              t.elapsed(), run.worst, run.sweepOwn, dbBefore / 1024, QFileInfo(dbOf(root)).size() / 1024);
        QVERIFY2(run.sweepOwn >= 0 && run.sweepOwn <= 50, qPrintable(QString::number(run.sweepOwn)));
        // the light profile: nothing else of the program holds the thread that long. The heavy one: 6.10's own work
        // on 5,000 rows does (MX_PROFILE_BASELINE=1 measures it without the sweep): only the sweep's steps count
        // Only its time on a processor counts: a disk or a processor that other programs keep busy can hold the
        // thread longer (3 of 20 light runs at a load of 15 to 18: 67 to 729 ms away, not on a processor)
        // Elsewhere than on Linux the time on a processor is not known (worstCpu is the time away, a busy machine's too:
        // 85 ms on a Mac runner with 1 ms in the sweep's own steps): there the steps' limit above counts
#ifdef Q_OS_LINUX
        const bool cpuKnown = true;
#else
        const bool cpuKnown = false;
#endif
        if (!heavy && cpuKnown) QVERIFY2(run.worstCpu <= 50, qPrintable(QStringLiteral("%1 ms on a processor (%2 ms away)").arg(run.worstCpu).arg(run.worst)));
        unlog.dismiss();
        uninstallLogHandler();   // (written out)
        {
            // one line at the end, with counts and bytes, without a name of anything
            QFile f(QDir(root).filePath(QStringLiteral("profile/logs/octomx.log")));
            QVERIFY(f.open(QIODevice::ReadOnly));
            QList<QByteArray> ends;
            for (const QByteArray &line : f.readAll().split('\n'))
                if (line.contains("the clean-up of what older versions left in the profile is done")) ends << line;
            QCOMPARE(ends.size(), 1);
            QVERIFY2(!ends.first().contains('/') && ends.first().contains("KB freed"), ends.first().constData());
        }
        checkAfter(root, false);
        if (QTest::currentTestFailed()) return;
        // 3. 91 days later (of the profile's clock): the files outside the shares that were not found again go, and
        // those missing below them
        sweep::setClockShiftForTest(91LL * 86400000);
        auto back = qScopeGuard([] { sweep::setClockShiftForTest(0); });
        QVERIFY(runCore(root, -1, heavy ? 1800000 : 120000, true).done);
        checkAfter(root, true);
        if (QTest::currentTestFailed()) return;
        // 4. 6.10 opens the cleaned profile and has everything that stays
        if (!maker.isEmpty()) {
            QProcess p;
            p.start(maker, {QStringLiteral("check"), root});
            QVERIFY(p.waitForFinished(1800000));
            const QByteArray out = p.readAll();
            QVERIFY2(p.exitCode() == 0, out.constData());
            qInfo("6.10 opened the cleaned profile: %s", out.trimmed().constData());
        } else {
            const QStringList bad = profile610::checkProfile(root);
            QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
        }
    }
};

// the heavy profile takes longer than QtTest's 5 minutes for one function on a loaded machine (making it 3.5 minutes,
// each start of 6.10's rows 15 to 60 s): set before QtTest reads it
static void heavyTimeout()
{
    if (qEnvironmentVariableIntValue("MX_PROFILE_HEAVY") == 1 && !qEnvironmentVariableIsSet("QTEST_FUNCTION_TIMEOUT"))
        qputenv("QTEST_FUNCTION_TIMEOUT", "7200000");
}
QTEST_MAIN_WRAPPER(TestProfileSweep, heavyTimeout(); QTEST_MAIN_SETUP())
#include "tst_profile_sweep.moc"

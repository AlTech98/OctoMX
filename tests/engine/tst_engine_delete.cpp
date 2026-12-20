// SPDX-License-Identifier: GPL-3.0-or-later
// [del-1] Deleting a young torrent of many files (Transfers > delete, list and files): nothing that the download made
// stays on the disk, and the window is not held while its files go. The real BitTorrent plugin on 127.0.0.1: node A
// seeds a generated folder torrent (400 small files in nested folders and one sparse file of 2 GiB, invented names),
// the engine (node B) downloads it from A at a low rate and the test deletes it 2, 5 or 30 s after the add. Measured:
// what is left in the incoming folder, how many files the delete took ([del-611] for good, file by file: nothing goes
// to the trash any more), the longest time the main thread did not come back to its event loop during the add and during
// the delete (wall and on the processor).
#include <QtTest/QTest>

#include <atomic>
#include <functional>

#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QDirIterator>
#include <QtCore/QJsonDocument>
#include <QtCore/QSysInfo>
#include <QtCore/QScopeGuard>
#include <QtCore/QSet>
#include <QtCore/QElapsedTimer>
#include <QtCore/QThread>
#include <QtCore/QTimer>
#include <QtTest/QSignalSpy>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/torrent_info.hpp>

#include <cstdio>
#include <ctime>
#ifdef Q_OS_WIN   // [win-604] CreateHardLinkW; no user attributes made there
#include <windows.h>
#else
#include <sys/xattr.h>
#include <unistd.h>
#endif

#include "bt_node.h"
#include "core/engine/disposer.h"
#include "engine_env.h"
#include "mx/file_fate.h"
#include "mx/trash.h"
#include "mx/file_identity.h"
#include "torrent_files.h"

using namespace mx;
using namespace mx::etest;

namespace {

// [win-604] a new file put over an existing one, as a copy program does: std::rename refuses an existing target on
// Windows, MoveFileEx replaces it (also one libtorrent holds open: it shares delete)
unsigned long g_renameError = 0;   // Windows: GetLastError() of the last renameOver that failed
bool renameOver(const QString &from, const QString &to)
{
#ifdef Q_OS_WIN
    if (MoveFileExW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(from).utf16()),
                    reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(to).utf16()), MOVEFILE_REPLACE_EXISTING))
        return true;
    g_renameError = GetLastError();
    return false;
#else
    return std::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0;
#endif
}


const QString kName = QStringLiteral("Sample Show Archive");
constexpr int kDiscs = 8, kParts = 5, kPerPart = 10;   // 400 small files
constexpr qint64 kBig = 2LL * 1024 * 1024 * 1024;       // one sparse file of 2 GiB
constexpr int kPiece = 1024 * 1024;

double threadCpuMs()
{
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return double(ts.tv_sec) * 1000.0 + double(ts.tv_nsec) / 1e6;
}

// the main thread's watchdog: a 5 ms timer; a gap between two ticks is a time the thread did not come back to its
// event loop (what the user sees as a frozen window); its processor time tells work from a machine that was busy
struct Watchdog : QObject {
    struct Tick { qint64 at; double cpu; };
    QTimer timer;
    QElapsedTimer clock;
    QList<Tick> ticks;
    Watchdog()
    {
        timer.setTimerType(Qt::PreciseTimer);
        timer.setInterval(5);
        connect(&timer, &QTimer::timeout, this, [this] { ticks << Tick{clock.elapsed(), threadCpuMs()}; });
        clock.start();
        timer.start();
    }
    qint64 now() const { return clock.elapsed(); }
    // the longest gap that ended within [from, to): wall ms, its processor ms
    QPair<qint64, double> longest(qint64 from, qint64 to) const
    {
        QPair<qint64, double> best{0, 0};
        for (int i = 1; i < ticks.size(); ++i) {
            if (ticks.at(i).at < from || ticks.at(i).at >= to) continue;
            const qint64 g = ticks.at(i).at - ticks.at(i - 1).at;
            if (g > best.first) best = {g, ticks.at(i).cpu - ticks.at(i - 1).cpu};
        }
        return best;
    }
    double longestCpu(qint64 from, qint64 to) const
    {
        double best = 0;
        for (int i = 1; i < ticks.size(); ++i)
            if (ticks.at(i).at >= from && ticks.at(i).at < to) best = qMax(best, ticks.at(i).cpu - ticks.at(i - 1).cpu);
        return best;
    }
};

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(data);
}

// every entry under dir, relative ("/" after a folder)
QStringList entriesUnder(const QString &dir)
{
    QStringList out;
    QDirIterator it(dir, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = it.next();
        out << QDir(dir).relativeFilePath(p) + (QFileInfo(p).isDir() ? QStringLiteral("/") : QString());
    }
    out.sort();
    return out;
}

struct Fixture {
    QString seed;     // the folder that holds the torrent's folder
    QByteArray tor;
    QString tid;
    int files = 0;
};

// made once a build tree (the piece hashes of 2 GiB of zeros take a few seconds)
Fixture fixture()
{
    static Fixture f;
    if (!f.tid.isEmpty()) return f;
    const QString base = testRoot() + QStringLiteral("/del-fixture-v1");
    f.seed = base + QStringLiteral("/seed");
    const QString torPath = base + QStringLiteral("/archive.torrent");
    const QString top = f.seed + QLatin1Char('/') + kName;
    if (!QFileInfo::exists(torPath)) {
        QDir(base).removeRecursively();
        quint32 seed = 4200;
        for (int d = 1; d <= kDiscs; ++d)
            for (int p = 1; p <= kParts; ++p)
                for (int k = 1; k <= kPerPart; ++k) {
                    const qint64 size = 8 * 1024 + qint64((d * 131 + p * 17 + k * 7919) % (112 * 1024));
                    writeFile(QStringLiteral("%1/Disc %2/Part %3/Sample Show %2x%3 note %4.txt").arg(top).arg(d, 2, 10, QLatin1Char('0')).arg(p).arg(k, 2, 10, QLatin1Char('0')),
                              randomBytes(size, ++seed));
                }
        QFile big(top + QStringLiteral("/Big Buck Bunny master 2160p.bin"));
        if (!big.open(QIODevice::WriteOnly) || !big.resize(kBig)) qFatal("cannot make the sparse file");
        big.close();
        lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(top).toStdString()), kPiece, lt::create_torrent::v1_only);
        lt::set_piece_hashes(ct, QDir::toNativeSeparators(f.seed).toStdString());
        std::vector<char> out;
        lt::bencode(std::back_inserter(out), ct.generate());
        writeFile(torPath, QByteArray(out.data(), int(out.size())));
    }
    f.tor = readFile(torPath);
    lt::error_code ec;
    const lt::add_torrent_params atp = lt::load_torrent_buffer(lt::span<char const>(f.tor.constData(), f.tor.size()), ec, lt::load_torrent_limits{});
    if (ec || !atp.ti) qFatal("cannot read the test torrent");
    f.tid = QString::fromLatin1(QByteArray(atp.ti->info_hashes().v1.data(), 20).toHex());
    f.files = atp.ti->num_files();
    return f;
}

QString seamEntries()
{
    return QDir(trash::seamDir()).filePath(QStringLiteral("files"));
}

void setMtime(const QString &path, qint64 ms)
{
    QFile f(path);
    if (f.open(QIODevice::ReadWrite)) f.setFileTime(QDateTime::fromMSecsSinceEpoch(ms), QFileDevice::FileModificationTime);
}

QStringList filesOnly(const QStringList &entries)
{
    QStringList out;
    for (const QString &e : entries)
        if (!e.endsWith(QLatin1Char('/'))) out << e;
    return out;
}

int trashOps()
{
    return int(QDir(seamEntries()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).size());
}

// A seeds the torrent, the engine downloads it through B (the real plugin) from A at a low rate
struct Rig {
    explicit Rig(const QString &name, bool library = false)
        : f(fixture()), env(name, library), a(env.root + QStringLiteral("/nodeA")), b(env.root + QStringLiteral("/nodeB")),
          inc(env.root + QStringLiteral("/incoming")), top(inc + QLatin1Char('/') + kName)
    {
    }
    bool up(int downBps)
    {
        if (!a.start() || !b.start()) return false;
        QString err;
        a.be->addTorrent(QString(), f.tor, f.seed, false, {}, &err);
        if (!QTest::qWaitFor([&] { return a.be->snapshot(f.tid).finished; }, 120000)) {
            qWarning("the seed did not check its data");
            return false;
        }
        b.ctl->setRateLimits(downBps, 0);
        env.engineUp(b.be, b.plugin.get());
        QDir(seamEntries()).removeRecursively();
        return true;
    }
    // the magnet link (its metadata comes from A, as the owner's link); then `afterMs`, or until its file list came (0)
    bool add(int afterMs)
    {
        id = env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Sample%20Show%20Archive").arg(f.tid));
        if (id.isEmpty() || !QTest::qWaitFor([&] { return b.be->torrents().contains(f.tid); }, 30000)) return false;
        b.ctl->addPeer(f.tid, a.endpoint());
        if (afterMs > 0) {
            QTest::qWait(afterMs);
            return true;
        }
        return QTest::qWaitFor([&] { return env.engine->transfer(id).files.size() == f.files; }, 60000);
    }
    // the engine up again on the same profile (a new start of the program)
    void restart()
    {
        env.engineDown(true);
        env.engineUp(b.be, b.plugin.get());
    }
    QString file(int disc, int part, int k) const
    {
        return QStringLiteral("%1/Disc %2/Part %3/Sample Show %2x%3 note %4.txt").arg(top).arg(disc, 2, 10, QLatin1Char('0')).arg(part).arg(k, 2, 10, QLatin1Char('0'));
    }
    // [own2-612] a file libtorrent has written into by now (the backend's count): "libtorrent's late file" of a test is
    // one of those (a file it makes it writes into: TorrentBackend::leftWord)
    QString writtenFile() const
    {
        const TorrentBackend::FileOrigins fo = b.be->fileOrigins(f.tid);
        const TorrentSnapshot sn = b.be->snapshot(f.tid);
        for (int i = int(fo.written.size()) - 1; i >= 0; --i)
            if (fo.written.at(i) > 0 && i < sn.files.size()) return QDir(sn.savePath).filePath(sn.files.at(i).path);
        return {};
    }
    bool waitLeft(int ms)   // the torrent left B's session
    {
        return QTest::qWaitFor([&] { return !b.be->torrents().contains(f.tid); }, ms);
    }

    Fixture f;
    Env env;
    BtNode a, b;
    QString inc, top, id;
};

// the longest time the main thread was away from its event loop: below this on the processor while a delete is done
// and while a torrent is added (measured: a few ms on Linux, at most 100 ms under wine; 590 to 710 ms under wine
// before [del-1], when 401 files went one by one on this thread)
// [mac-611] macOS: calls to the file system take far more processor time there (the delete that takes 13 to 37 ms on Linux
// took 44 to 458 ms on an Intel Mac runner, from run to run). The strict limit holds the same code on Linux and Windows
#ifdef Q_OS_MACOS
constexpr double kBlockCpuMs = 1000;
#else
constexpr double kBlockCpuMs = 250;
#endif

} // namespace

class TstEngineDelete : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        registerMetaTypes();
        QVERIFY2(trash::redirected(), "MX_OS_ROOT must be set: the trash seam, never the real trash");
        QElapsedTimer t;
        t.start();
        const Fixture f = fixture();
        qInfo("fixture: %d files, torrent %s, ready in %lld ms", f.files, qPrintable(f.tid.left(8)), t.elapsed());
    }

    // nothing of a young many-file torrent stays after "delete the file", and the main thread is not held
    void youngTorrentLeavesNothing_data()
    {
        QTest::addColumn<int>("afterMs");
        QTest::newRow("at its file list") << 0;
        QTest::newRow("2 s") << 2000;
        QTest::newRow("5 s") << 5000;
        QTest::newRow("30 s") << 30000;
    }
    void youngTorrentLeavesNothing()
    {
        QFETCH(int, afterMs);
        Rig r(QStringLiteral("del-young-%1").arg(afterMs));
        QVERIFY(r.up(2 * 1000 * 1000));
        Watchdog dog;
        const qint64 addAt = dog.now();
        QVERIFY2(r.add(afterMs), "no file list in 60 s");
        const QStringList atClick = filesOnly(entriesUnder(r.inc));
        // what the question of the Transfers page asks the engine first (Download::diskInfo, on the main thread)
        QElapsedTimer q;
        q.start();
        const DownloadDiskInfo asked = r.env.engine->diskInfo(r.id);
        const qint64 askMs = q.elapsed();
        qInfo("the question's look at the disk: %lld paths, %lld ms", qint64(asked.paths.size()), askMs);
        // the backend's word that the torrent left the session: before the engine hears of it (connected first)
        QStringList atRemoved;
        bool removed = false;
        qint64 removedAt = -1;
        QObject::connect(r.b.ev, &TorrentEvents::torrentRemoved, &dog, [&](const QString &t) {
            if (t != r.f.tid || removed) return;
            removed = true;
            removedAt = dog.now();
            atRemoved = filesOnly(entriesUnder(r.inc));
        });
        const qint64 clickAt = dog.now();
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QElapsedTimer t;
        t.start();
        const bool came = QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 120000);
        const qint64 doneMs = came ? t.elapsed() : -1;
        QTest::qWait(3000);   // anything late: libtorrent, the backend, a second look
        // when libtorrent took longer than the fallback timer, the second look comes when it has let the torrent go
        const QString journal = r.env.root + QStringLiteral("/pending-deletes.json");
        const bool settled = QTest::qWaitFor([&] { return removed && !QFileInfo::exists(journal); }, 120000);
        QTest::qWait(500);
        const qint64 endAt = dog.now();
        const auto add = dog.longest(addAt, clickAt);
        const auto del = dog.longest(clickAt, endAt);
        const double addCpu = dog.longestCpu(addAt, clickAt), delCpu = dog.longestCpu(clickAt, endAt);
        const QStringList left = entriesUnder(r.inc);
        const QSet<QString> before(atClick.cbegin(), atClick.cend());
        QStringList madeLater;
        for (const QString &e : std::as_const(atRemoved))
            if (!before.contains(e)) madeLater << e;
        const QStringList gone = came ? deleted.first().at(3).toStringList() : QStringList();   // [del-611] deleted for good
        const QStringList failed = came ? deleted.first().at(4).toStringList() : QStringList();
        qInfo("torrent left the session %lld ms after the click", removedAt - clickAt);
        qInfo("deleted %lld ms after the add with %lld files on the disk, %lld more when the torrent had left the session (%s); "
              "outcome after %lld ms: %lld deleted, %lld failed, %d trash operations; left: %lld entries %s; longest block during "
              "the add %lld ms (%.0f on the processor), during the delete %lld ms (%.0f on the processor)",
              clickAt - addAt, qint64(atClick.size()), qint64(madeLater.size()), removed ? "seen" : "not seen", doneMs,
              qint64(gone.size()), qint64(failed.size()), trashOps(), qint64(left.size()),
              qPrintable(left.mid(0, 8).join(QStringLiteral(", "))), add.first, addCpu, del.first, delCpu);
        QVERIFY2(came, "no outcome of the delete");
        QVERIFY2(settled, removed ? "the delete is still written down as not done" : "the torrent did not leave the session in 2 minutes");
        QCOMPARE(deleted.size(), 1);
        QVERIFY2(left.isEmpty(), qPrintable(QStringLiteral("left in the incoming folder: ") + left.join(QStringLiteral(", "))));
        QVERIFY2(failed.isEmpty(), qPrintable(failed.join(QStringLiteral(", "))));
        // [del-611] for good, file by file (never the folder as one), nothing to the trash
        QCOMPARE(trashOps(), 0);
        for (const QString &x : gone) QVERIFY2(!QFileInfo(x).isDir(), qPrintable(x));
        if (!atClick.isEmpty()) QVERIFY(!gone.isEmpty());
        QVERIFY2(addCpu < kBlockCpuMs, qPrintable(QStringLiteral("the add held the main thread %1 ms").arg(addCpu)));
        QVERIFY2(delCpu < kBlockCpuMs, qPrintable(QStringLiteral("the delete held the main thread %1 ms").arg(delCpu)));
    }

    // the fallback timer before the torrent's removal (the test seam hears of it 4 s later): what is there goes at once,
    // and what is made after that (a file planted here, as libtorrent's last writes would: one it was writing) goes when
    // it has left
    void fallbackFirstThenLookAgain()
    {
        Rig r(QStringLiteral("del-fallback"));
        r.env.tuning.removeFallbackMs = 1;
        r.env.tuning.removeEventDelayMs = 4000;
        QVERIFY(r.up(2 * 1000 * 1000));
        QVERIFY(r.add(0));   // its file list (without it, it has no file a later look could take)
        QTest::qWait(1000);
        const QString late = r.writtenFile();   // [own2-612]
        QVERIFY2(!late.isEmpty(), "nothing written yet");
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 30000), "no outcome of the first delete");
        QVERIFY2(r.waitLeft(10000), "the torrent did not leave the session");
        writeFile(late, "made after the first delete");
        QVERIFY(QFileInfo::exists(late));
        // [del2] waits for the delete to be done, not by listing the folder: on Windows a folder being listed cannot
        // be moved (under wine the second look's move failed while this loop listed it)
        const QString journal = r.env.root + QStringLiteral("/pending-deletes.json");
        QVERIFY(QTest::qWaitFor([&] { return !QFileInfo::exists(late) && !QFileInfo::exists(journal); }, 15000));
        QVERIFY2(entriesUnder(r.inc).isEmpty(), qPrintable(QStringLiteral("left: ") + entriesUnder(r.inc).join(QStringLiteral(", "))));
        QTest::qWait(500);
        QCOMPARE(deleted.size(), 1);   // the second look is not a second outcome
        QVERIFY(!QFileInfo::exists(r.env.root + QStringLiteral("/pending-deletes.json")));
    }

    // until its files are gone, the library neither hashes nor offers what the delete may remove (the incoming folder is
    // shared): here the engine hears of the torrent's removal 3 s late (the test seam)
    void hiddenFromLibraryUntilGone()
    {
        Rig r(QStringLiteral("del-library"), true);
        r.env.tuning.removeEventDelayMs = 3000;
        QVERIFY(r.up(2 * 1000 * 1000));
        QVERIFY(r.add(0));
        QVERIFY(QTest::qWaitFor([&] { return !filesOnly(entriesUnder(r.inc)).isEmpty(); }, 10000));
        const QString one = r.inc + QLatin1Char('/') + filesOnly(entriesUnder(r.inc)).first();
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(r.env.library->isBusy(one), "offered to the library at the click");
        QVERIFY(r.waitLeft(10000));
        QElapsedTimer t;
        t.start();
        bool busy = true;
        while (deleted.isEmpty() && t.elapsed() < 10000) {
            busy = busy && (r.env.library->isBusy(one) || !QFileInfo::exists(one));
            QTest::qWait(50);
        }
        QVERIFY2(!deleted.isEmpty(), "no outcome");
        QVERIFY2(busy, "the library saw a file of the delete before it was gone");
        QVERIFY(entriesUnder(r.inc).isEmpty());
    }

    // quitting before the torrent left the session: the delete is written down, the next start finishes it
    void quitBeforeTorrentLeft()
    {
        Rig r(QStringLiteral("del-quit"));
        r.env.tuning.removeEventDelayMs = 60000;   // the engine hears of the removal only after the quit
        QVERIFY(r.up(2 * 1000 * 1000));
        QVERIFY(r.add(0));
        QVERIFY(QTest::qWaitFor([&] { return !filesOnly(entriesUnder(r.inc)).isEmpty(); }, 10000));
        bool removed = false;   // libtorrent's word (torrent_removed_alert), which the engine hears only after the quit
        QObject::connect(r.b.ev, &TorrentEvents::torrentRemoved, r.b.ev, [&](const QString &t) {
            if (t == r.f.tid) removed = true;
        });
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY(r.waitLeft(10000));
        r.env.engineDown(true);
        const QString journal = r.env.root + QStringLiteral("/pending-deletes.json");
        QVERIFY2(QFileInfo::exists(journal), "the delete was not written down");
        QVERIFY2(!entriesUnder(r.inc).isEmpty(), "deleted before the quit: the test did not test the quit");
        // the next start comes after the session of this one has ended (here the session goes on: until libtorrent let
        // the torrent go, as when the program ends)
        QVERIFY(QTest::qWaitFor([&] { return removed; }, 30000));
        r.b.plugin->stop();   // the session ends with the program (under wine a handle of it stayed open until then)
        QVERIFY(r.b.start());
        r.env.tuning.removeEventDelayMs = 0;
        r.env.engineUp(r.b.be, r.b.plugin.get());
        // [del2] the delete's end, not a listing of the folder (on Windows a folder being listed cannot be moved)
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(journal); }, 15000), "still written down");
        QTest::qWait(300);
        QVERIFY2(entriesUnder(r.inc).isEmpty(), qPrintable(QStringLiteral("left: ") + entriesUnder(r.inc).join(QStringLiteral(", "))));
        QVERIFY(r.env.engine->downloads().isEmpty());
    }

    // [own3-613] the look at the records of files that may be gone (sweepRecords) at the start leaves out the files the
    // delete of the last session is taking: it listed their folders while the delete removed them, and a folder being
    // listed cannot go on Windows (under wine 6.12's gate kept "Disc 01" so). As quitBeforeTorrentLeft
    void sweepLeavesTheDelete()
    {
        Rig r(QStringLiteral("del-sweep"));
        r.env.tuning.removeEventDelayMs = 60000;
        QVERIFY(r.up(2 * 1000 * 1000));
        QVERIFY(r.add(0));
        QVERIFY(QTest::qWaitFor([&] { return !filesOnly(entriesUnder(r.inc)).isEmpty(); }, 10000));
        bool removed = false;
        QObject::connect(r.b.ev, &TorrentEvents::torrentRemoved, r.b.ev, [&](const QString &t) {
            if (t == r.f.tid) removed = true;
        });
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY(r.waitLeft(10000));
        r.env.engineDown(true);
        const QString journal = r.env.root + QStringLiteral("/pending-deletes.json");
        QVERIFY2(QFileInfo::exists(journal), "the delete was not written down");
        QVERIFY(QTest::qWaitFor([&] { return removed; }, 30000));
        r.b.plugin->stop();
        QVERIFY(r.b.start());
        r.env.tuning.removeEventDelayMs = 0;
        int sweeps = 0;
        QStringList askedWhileDeleting;
        engine::g_recordSweepHook = [&](const QStringList &paths) {
            ++sweeps;
            if (QFileInfo::exists(journal)) askedWhileDeleting << paths;
        };
        const auto unhook = qScopeGuard([] { engine::g_recordSweepHook = nullptr; });
        r.env.engineUp(r.b.be, r.b.plugin.get());
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(journal); }, 15000), "still written down");
        QTest::qWait(300);
        qInfo("looks at the records: %d; files of the delete asked about while it ran: %lld", sweeps, qint64(askedWhileDeleting.size()));
        QVERIFY(sweeps >= 1);
        QVERIFY2(askedWhileDeleting.isEmpty(), qPrintable(QStringLiteral("asked about while the delete ran: ") + askedWhileDeleting.mid(0, 3).join(QStringLiteral(", "))));
        QVERIFY2(entriesUnder(r.inc).isEmpty(), qPrintable(QStringLiteral("left: ") + entriesUnder(r.inc).join(QStringLiteral(", "))));
    }

    // quitting in the moment between the torrent's removal and the delete (the engine's 300 ms for the disk thread)
    void quitBeforeDelete()
    {
        Rig r(QStringLiteral("del-quit2"));
        QVERIFY(r.up(2 * 1000 * 1000));
        QVERIFY(r.add(0));
        QVERIFY(QTest::qWaitFor([&] { return !filesOnly(entriesUnder(r.inc)).isEmpty(); }, 10000));
        bool removed = false;
        QObject::connect(r.b.ev, &TorrentEvents::torrentRemoved, r.env.engine.get(), [&](const QString &t) {
            if (t == r.f.tid) removed = true;
        });
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        // the bound only catches a hang: libtorrent took 20 s once on Linux, more than 10 s under wine beside a load
        QVERIFY(QTest::qWaitFor([&] { return removed; }, 60000));
        r.env.engine->closeNow();
        r.env.engineDown(true);
        const QString journal = r.env.root + QStringLiteral("/pending-deletes.json");
        QVERIFY2(QFileInfo::exists(journal), "the delete was not written down");
        QVERIFY(!entriesUnder(r.inc).isEmpty());
        r.env.engineUp(r.b.be, r.b.plugin.get());
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(journal); }, 15000), "still written down");
        QTest::qWait(300);
        QVERIFY2(entriesUnder(r.inc).isEmpty(), qPrintable(QStringLiteral("left: ") + entriesUnder(r.inc).join(QStringLiteral(", "))));
    }

    // the kept-file rules are those of before: a file of the torrent that was on the disk before stays, and so does
    // the folder that was there and whatever else is in it; every other file of the download goes (one by one, on the
    // disposer's thread), and the main thread is not held by them
    void preexistingStays()
    {
        Rig r(QStringLiteral("del-pre"));
        const QString mine = r.file(1, 1, 1);
        const QString other = r.top + QStringLiteral("/notes of mine.txt");
        writeFile(mine, "on the disk before the download");
        writeFile(other, "not of the torrent");
        QVERIFY(r.up(2 * 1000 * 1000));
        Watchdog dog;
        // [small-612] until the download has made at least 300 files beside the two that were there (before: 5 s, and on
        // a loaded machine the file list had not come in that time: nothing was there to delete, and the test failed)
        QVERIFY(r.add(0));
        QVERIFY2(QTest::qWaitFor([&] { return filesOnly(entriesUnder(r.inc)).size() >= 302; }, 180000),
                 qPrintable(QStringLiteral("%1 files after 180 s").arg(filesOnly(entriesUnder(r.inc)).size())));
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        const qint64 clickAt = dog.now();
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 60000));
        const qint64 doneAt = dog.now();
        QTest::qWait(1000);
        const auto del = dog.longest(clickAt, doneAt + 1000);
        const double delCpu = dog.longestCpu(clickAt, doneAt + 1000);
        const QStringList left = filesOnly(entriesUnder(r.inc));
        qInfo("deleted %lld, %d trash operations; left %s; longest block during the delete %lld ms (%.0f on the processor)",
              qint64(deleted.first().at(3).toStringList().size()), trashOps(), qPrintable(left.join(QStringLiteral(", "))), del.first, delCpu);
        QVERIFY(deleted.first().at(4).toStringList().isEmpty());
        QStringList expected{QDir(r.inc).relativeFilePath(mine), QDir(r.inc).relativeFilePath(other)};
        expected.sort();
        QCOMPARE(left, expected);
        QVERIFY(deleted.first().at(3).toStringList().size() >= 300);   // file by file: the folder was there before
        QCOMPARE(trashOps(), 0);   // [del-611] nothing to the trash
        QVERIFY2(delCpu < kBlockCpuMs, qPrintable(QStringLiteral("the delete held the main thread %1 ms").arg(delCpu)));
    }

    // [frag-611] blocks libtorrent wrote of pieces it does not have: they count only for the file libtorrent made (its
    // origin, compared on the open descriptor), and only those ranges may hold data besides the had pieces
    void writtenBlocks_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("goes");
        QTest::newRow("goes") << QStringLiteral("goes") << true;
        QTest::newRow("onlyBlocks") << QStringLiteral("onlyBlocks") << true;
        QTest::newRow("noOrigin") << QStringLiteral("noOrigin") << false;
        QTest::newRow("otherFile") << QStringLiteral("otherFile") << false;
        QTest::newRow("dataOutside") << QStringLiteral("dataOutside") << false;
        QTest::newRow("hadChanged") << QStringLiteral("hadChanged") << false;
        QTest::newRow("noBirth") << QStringLiteral("noBirth") << false;   // [frag-611] a file system without birth times
        QTest::newRow("noChangeTime") << QStringLiteral("noChangeTime") << false;   // [frag-611] FAT, exFAT, a network or FUSE file system
    }
    void writtenBlocks()
    {
        QFETCH(QString, mode);
        QFETCH(bool, goes);
        auto is = [&](const char *m) { return mode == QLatin1String(m); };
#ifdef Q_OS_WIN
        if (is("noBirth")) QSKIP("Windows: the volume and the file ID are the identity, no birth time needed");
#endif
        const QString save = testRoot() + QStringLiteral("/frag611-blocks/") + mode;
        QDir(save).removeRecursively();
        QVERIFY(QDir().mkpath(save + QStringLiteral("/Sample Show")));
        const QString path = save + QStringLiteral("/Sample Show/Sample Show 1x02.bin");
        // 8 pieces of 64 KiB: piece 1 had (its hash), blocks 2 to 5 of piece 4 written (16 KiB each), the rest holes
        const qint64 kP = 65536, kB = 16384, size = 8 * kP;
        QByteArray data(int(size), 0);
        for (int i = int(kP); i < int(2 * kP); ++i) data[i] = char(i * 7 + 1);
        for (int i = int(4 * kP + 2 * kB); i < int(4 * kP + 6 * kB) && i < int(5 * kP); ++i) data[i] = char(i * 5 + 3);
        engine::ContentRule rule;
        rule.maxSize = size;
        if (!is("onlyBlocks")) rule.parts << engine::ContentPart{kP, kP, QCryptographicHash::hash(data.mid(int(kP), int(kP)), QCryptographicHash::Sha1), {}, false};
        else data.replace(int(kP), int(kP), QByteArray(int(kP), 0));
        rule.parts << engine::ContentPart{4 * kP + 2 * kB, 2 * kB, {}, {}, true};   // blocks 2 and 3 ...
        rule.parts << engine::ContentPart{4 * kP + 4 * kB, 2 * kB, {}, {}, true};   // ... and 4, 5 (a part spills to piece 5)
        QByteArray onDisk = data;
        if (is("dataOutside")) onDisk[int(6 * kP)] = 'x';
        if (is("hadChanged")) onDisk[int(kP + 9)] = char(onDisk.at(int(kP + 9)) ^ 1);
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QVERIFY(f.resize(onDisk.size()));
            for (qint64 at = 0; at < onDisk.size(); at += 4096) {
                const QByteArray block = onDisk.mid(int(at), 4096);
                if (block.count('\0') == block.size()) continue;
                f.seek(at);
                f.write(block);
            }
        }
        if (is("noBirth")) mx::setTestNoBirthTimes(true);   // the inode number alone: it may be used again
        if (!is("noOrigin")) rule.origin = mx::fileIdentityOf(path);   // when libtorrent had made it
        if (is("noBirth")) {
            const mx::FileIdentity stored = mx::FileIdentity::fromVariant(rule.origin.toVariant());
            QVERIFY(rule.origin.known && !rule.origin.proves());
            QVERIFY2(!stored.known, "an identity without a birth time was stored as an origin");
        }
        if (is("otherFile")) {   // the same bytes in another file renamed over it (a copy): another identity
            const QString tmp = path + QStringLiteral(".copy");
            QVERIFY(QFile::copy(path, tmp));
            QVERIFY(renameOver(tmp, path));
        }
        QVERIFY(engine::takeIdentity(path, &rule));   // when libtorrent closed it (after the rename: that check passes)
        rule.takenMs -= 3000;
        std::atomic<bool> stop{false};
        {   // through the reader as Windows reads it (removeIfProven compares the origin there itself)
            QFile rf(path);
            QVERIFY(rf.open(QIODevice::ReadOnly));
            QString whyR;
            engine::ContentRule rr = rule;
            rr.changeSince = 1;   // [frag-611] as removeIfProven found it on the handle: nobody wrote after libtorrent
            const bool fits = engine::contentFits([&](qint64 at, char *buf, qint64 n) { return rf.seek(at) && rf.read(buf, n) == n; },
                                                  rf.size(), rr, &stop, &whyR);
            QCOMPARE(fits, goes || is("otherFile") || is("noChangeTime"));   // the reader does not see the identity nor the file system
        }
        QString why;
        if (is("noChangeTime")) mx::setTestUntrustedChangeTimes(true);
        const engine::ContentVerdict v = engine::deleteByContent(save, path, rule, &stop, &why);   // noBirth: still without
        mx::setTestNoBirthTimes(false);
        mx::setTestUntrustedChangeTimes(false);
        if (is("noChangeTime")) QCOMPARE(why, QStringLiteral("its file system keeps no change time"));
        qInfo("%s: %s", qPrintable(mode), v == engine::ContentVerdict::Deleted ? "deleted" : qPrintable(QStringLiteral("stays: ") + why));
        if (is("noBirth")) QCOMPARE(why, QStringLiteral("its ranges are not known"));   // the same file: only proves() keeps it
        QCOMPARE(v == engine::ContentVerdict::Deleted, goes);
        QCOMPARE(QFileInfo::exists(path), !goes);
        if (!goes) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), onDisk);
        }
    }

    // [frag-611] the user's own data written over a file libtorrent made, in place (the identity stays): the review's
    // rows (rev-611 G). Blocks libtorrent wrote count only while the file's change time is not later than the one the
    // worker noted after libtorrent's last write; the modification time proves nothing (cp -p, touch -r set an old one)
    //   written [from, to) KiB of a 1 MiB file, the user's data at `at` KiB (`len` KiB; -1: the whole file rewritten)
    void userDataOverOrigin_data()
    {
        QTest::addColumn<int>("from");
        QTest::addColumn<int>("to");
        QTest::addColumn<int>("at");
        QTest::addColumn<int>("len");
        QTest::addColumn<QString>("how");   // write, cpKeepTime (cp -p: the old modification time set again), touchR, none, noNote
        QTest::addColumn<bool>("goes");
        QTest::newRow("edit inside libtorrent's blocks") << 256 << 512 << 300 << 10 << QStringLiteral("write") << false;
        QTest::newRow("edit outside them") << 256 << 512 << 600 << 10 << QStringLiteral("write") << false;
        QTest::newRow("second half replaced") << 256 << 512 << 512 << 512 << QStringLiteral("write") << false;
        QTest::newRow("cp over a file that lies wholly in written blocks") << 0 << 1024 << -1 << 0 << QStringLiteral("write") << false;
        QTest::newRow("cp over, blocks cover the first half only") << 0 << 512 << -1 << 0 << QStringLiteral("write") << false;
        QTest::newRow("cp -p over it") << 0 << 1024 << -1 << 0 << QStringLiteral("cpKeepTime") << false;
        QTest::newRow("edit inside, the old time set again") << 256 << 512 << 300 << 10 << QStringLiteral("cpKeepTime") << false;
        QTest::newRow("touch -r") << 0 << 1024 << 0 << 0 << QStringLiteral("touchR") << false;
        QTest::newRow("libtorrent's own") << 0 << 1024 << 0 << 0 << QStringLiteral("none") << true;
        QTest::newRow("no change time noted") << 0 << 1024 << 0 << 0 << QStringLiteral("noNote") << false;
    }
    void userDataOverOrigin()
    {
        QFETCH(int, from);
        QFETCH(int, to);
        QFETCH(int, at);
        QFETCH(int, len);
        QFETCH(QString, how);
        QFETCH(bool, goes);
        const QString save = testRoot() + QStringLiteral("/frag611-userdata/%1-%2-%3-%4-%5").arg(from).arg(to).arg(at).arg(len).arg(how);
        QDir(save).removeRecursively();
        QVERIFY(QDir().mkpath(save + QStringLiteral("/Sample Show")));
        const QString path = save + QStringLiteral("/Sample Show/Sample Show 1x03.srt");
        const qint64 size = 1024 * 1024;
        {   // libtorrent makes the file and writes blocks of a piece it does not have
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QVERIFY(f.resize(size));
            f.seek(qint64(from) * 1024);
            f.write(randomBytes((to - from) * 1024, 9));
        }
        engine::ContentRule rule;
        rule.origin = mx::fileIdentityOf(path);   // the worker's last look after libtorrent's writes (with the change time)
        QVERIFY(rule.origin.changed != 0);
        if (how == QLatin1String("noNote")) rule.origin = mx::FileIdentity::fromVariant([&] {
            QVariantMap m = rule.origin.toVariant();
            m.remove(QStringLiteral("changed"));
            return m;
        }());
        rule.maxSize = size;
        rule.parts << engine::ContentPart{qint64(from) * 1024, qint64(to - from) * 1024, {}, {}, true};
        const QDateTime oldTime = QFileInfo(path).lastModified(QTimeZone::UTC).addSecs(-3600);
        QTest::qWait(50);   // later than the note by more than the file system's step of time
        if (how == QLatin1String("write") || how == QLatin1String("cpKeepTime")) {   // the user's program writes in place
            const QByteArray mine = randomBytes(at < 0 ? size : qint64(len) * 1024, 77);
            QFile f(path);
            QVERIFY(f.open(at < 0 ? (QIODevice::WriteOnly | QIODevice::Truncate) : QIODevice::ReadWrite));
            if (at >= 0) f.seek(qint64(at) * 1024);
            f.write(mine);
            QVERIFY(f.flush());
            if (how == QLatin1String("cpKeepTime")) QVERIFY(f.setFileTime(oldTime, QFileDevice::FileModificationTime));
        } else if (how == QLatin1String("touchR")) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.setFileTime(oldTime, QFileDevice::FileModificationTime));
        }
        {   // the same file (volume and file ID: wine gives the inode's change time as the creation time)
            const mx::FileIdentity now = mx::fileIdentityOf(path);
            QVERIFY(rule.origin.known ? now.volume == rule.origin.volume && now.id == rule.origin.id : how == QLatin1String("noNote"));
        }
        const QByteArray before = readFile(path);
        QVERIFY(engine::takeIdentity(path, &rule));   // the release (after the user's write)
        rule.takenMs -= 3000;
        QString why;
        const engine::ContentVerdict v = engine::deleteByContent(save, path, rule, nullptr, &why);
        qInfo("%s: %s", qPrintable(QString::fromLatin1(QTest::currentDataTag())), v == engine::ContentVerdict::Deleted ? "deleted" : qPrintable(QStringLiteral("stays: ") + why));
        QCOMPARE(v == engine::ContentVerdict::Deleted, goes);
        if (!goes) QCOMPARE(readFile(path), before);
    }

    // [after2] the content rule on its own (engine::deleteByContent): a fragment of had pieces and holes goes; the user's
    // file, a byte changed, data where the torrent has none, nothing verified, a link on the way, a file replaced or open
    // elsewhere or written while it is read, a stop: it stays, byte for byte
    void contentRule_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("goes");
        QTest::newRow("fragment") << QStringLiteral("fragment") << true;
        QTest::newRow("edgeBytes") << QStringLiteral("edgeBytes") << true;
        QTest::newRow("emptyOk") << QStringLiteral("emptyOk") << true;
        QTest::newRow("userFile") << QStringLiteral("userFile") << false;
        QTest::newRow("byteInPiece") << QStringLiteral("byteInPiece") << false;
        QTest::newRow("dataInHole") << QStringLiteral("dataInHole") << false;
        QTest::newRow("edgeOther") << QStringLiteral("edgeOther") << false;
        QTest::newRow("nothingVerified") << QStringLiteral("nothingVerified") << false;
        QTest::newRow("shorter") << QStringLiteral("shorter") << false;
        QTest::newRow("larger") << QStringLiteral("larger") << false;
        QTest::newRow("emptyNotOk") << QStringLiteral("emptyNotOk") << false;
        QTest::newRow("linkOnTheWay") << QStringLiteral("linkOnTheWay") << false;
        QTest::newRow("replaced") << QStringLiteral("replaced") << false;
        QTest::newRow("replacedByte") << QStringLiteral("replacedByte") << false;   // [win-604] the same, one byte other
        QTest::newRow("openElsewhere") << QStringLiteral("openElsewhere") << false;
        QTest::newRow("writtenWhileRead") << QStringLiteral("writtenWhileRead") << false;
        QTest::newRow("stopped") << QStringLiteral("stopped") << false;
        QTest::newRow("hardLink") << QStringLiteral("hardLink") << false;
        QTest::newRow("userAttribute") << QStringLiteral("userAttribute") << false;
    }
    void contentRule()
    {
        QFETCH(QString, mode);
        QFETCH(bool, goes);
        auto is = [&](const char *m) { return mode == QLatin1String(m); };
#ifdef Q_OS_WIN
        // [win-604] the Windows half: the identity taken at the release compares the size only (a known limit: no File ID,
        // volume or ChangeTime is kept), so a file with exactly the torrent's bytes put over the
        // fragment goes; the content is the guard (replacedByte stays). removeIfProven reads with share mode 0: nobody can
        // write while it reads (the hook's open must fail), so writtenWhileRead goes rightly
        if (is("replaced") || is("writtenWhileRead")) goes = true;
#elif defined(Q_OS_MACOS)
        // no write lease there: a fragment another program only reads goes like any other (its content is the torrent's own)
        if (is("openElsewhere")) goes = true;
#endif
        const QString save = testRoot() + QStringLiteral("/after2-content/") + mode;
        QDir(save).removeRecursively();
        QVERIFY(QDir().mkpath(save + QStringLiteral("/Sample Show")));
        const QString path = save + QStringLiteral("/Sample Show/Sample Show 1x01.bin");
        // the fragment: 8 pieces of 16 KiB, pieces 1 and 2 had (hashes), the last 4000 bytes an edge slice (bytes), the
        // rest holes (a sparse file)
        const qint64 kP = 16384, size = 8 * kP;
        QByteArray data(int(size), 0);
        for (int i = int(kP); i < int(3 * kP); ++i) data[i] = char(i * 7 + 1);
        for (int i = int(size - 4000); i < int(size); ++i) data[i] = char(i * 3 + 2);
        engine::ContentRule rule;
        rule.maxSize = size;
        for (int p : {1, 2})
            rule.parts << engine::ContentPart{p * kP, kP, QCryptographicHash::hash(data.mid(int(p * kP), int(kP)), QCryptographicHash::Sha1), {}};
        rule.parts << engine::ContentPart{size - 4000, 4000, {}, data.mid(int(size - 4000))};
        QByteArray onDisk = data;
        if (is("edgeBytes")) rule.parts.removeAt(1);   // piece 2 not had: must be zero then
        if (is("edgeBytes")) onDisk.replace(int(2 * kP), int(kP), QByteArray(int(kP), 0));
        if (is("userFile")) {
            onDisk = QByteArray(int(size), 0);
            for (int i = 0; i < int(size); ++i) onDisk[i] = char(i * 13 + 5);
        }
        if (is("byteInPiece")) onDisk[int(kP + 100)] = char(onDisk.at(int(kP + 100)) ^ 1);
        if (is("dataInHole")) onDisk[int(5 * kP)] = 'x';
        if (is("edgeOther")) onDisk[int(size - 10)] = char(onDisk.at(int(size - 10)) ^ 1);
        if (is("nothingVerified")) {
            rule.parts.clear();
            onDisk = QByteArray(int(size), 0);
        }
        if (is("shorter")) onDisk.truncate(int(kP / 2));
        if (is("larger")) onDisk.append('y');
        if (is("emptyOk") || is("emptyNotOk")) {
            onDisk.clear();
            rule.parts.clear();
            rule.emptyOk = is("emptyOk");
        }
        {   // written as a sparse file: the holes are not written
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QVERIFY(f.resize(onDisk.size()));
            for (qint64 at = 0; at < onDisk.size(); at += 4096) {
                const QByteArray block = onDisk.mid(int(at), 4096);
                if (block.count('\0') == block.size()) continue;
                f.seek(at);
                f.write(block);
            }
        }
        QVERIFY(engine::takeIdentity(path, &rule));
        rule.takenMs -= 3000;   // taken long enough before (the 2 s are tested by the engine's rows)
        std::atomic<bool> stop{false};
        QFile other(path);
        if (is("linkOnTheWay")) {   // the folder became a link to another folder holding the same file
#ifdef Q_OS_WIN
            QSKIP("Windows: QFile::link makes a shortcut (.lnk), not a link the path goes through; junctions are checked on real Windows");
#endif
            QVERIFY(QDir().rename(save + QStringLiteral("/Sample Show"), save + QStringLiteral("/elsewhere")));
            QVERIFY(QFile::link(save + QStringLiteral("/elsewhere"), save + QStringLiteral("/Sample Show")));
        }
        if (is("replaced") || is("replacedByte")) {   // another file with the same bytes and time renamed over it (cp -p, then mv)
            const QString tmp = path + QStringLiteral(".new");
            QVERIFY(QFile::copy(path, tmp));
            QFile t(tmp);
            QVERIFY(t.open(QIODevice::ReadWrite));
            if (is("replacedByte")) {   // one byte of a piece the torrent had is other
                const qint64 at = kP + 100;
                QVERIFY(t.seek(at));
                const char c = char(onDisk.at(int(at)) ^ 0x01);
                QVERIFY(t.write(&c, 1) == 1);
                onDisk[int(at)] = c;
            }
            QVERIFY(t.setFileTime(QFileInfo(path).lastModified(), QFileDevice::FileModificationTime));
            t.close();
            QVERIFY2(renameOver(tmp, path), qPrintable(QStringLiteral("error %1").arg(g_renameError)));
        }
        if (is("openElsewhere")) QVERIFY(other.open(QIODevice::ReadOnly));
#ifdef Q_OS_WIN
        if (is("hardLink"))
            QVERIFY(CreateHardLinkW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(save + QStringLiteral("/second name.bin")).utf16()),
                                    reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()), nullptr));
#else
        if (is("hardLink")) QVERIFY(::link(QFile::encodeName(path).constData(), QFile::encodeName(save + QStringLiteral("/second name.bin")).constData()) == 0);
#endif
        if (is("userAttribute")) {   // data the content check does not see
#if defined(Q_OS_WIN)
            QSKIP("user attributes: Linux and macOS (no alternate data stream is made here)");
#elif defined(Q_OS_MACOS)
            if (::setxattr(QFile::encodeName(path).constData(), "user.sample", "x", 1, 0, 0) != 0) QSKIP("no user attributes on this file system");
#else
            if (::setxattr(QFile::encodeName(path).constData(), "user.sample", "x", 1, 0) != 0) QSKIP("no user attributes on this file system");
#endif
        }
        if (is("hardLink") || is("userAttribute")) QVERIFY(engine::takeIdentity(path, &rule));   // its ctime moved
        if (is("hardLink") || is("userAttribute")) rule.takenMs -= 3000;
        bool hookCalled = false, hookOpened = false;
        if (is("writtenWhileRead"))
            engine::g_contentReadHook = [&](const QString &) {
                hookCalled = true;
                QFile w(path);
                if (w.open(QIODevice::ReadWrite)) {
                    hookOpened = true;
                    const QByteArray b = w.read(1);
                    w.seek(0);
                    w.write(b);
                }
            };
        if (is("stopped")) engine::g_contentReadHook = [&](const QString &) { stop = true; };
        // the same rule through a reader, as Windows reads it (removeIfProven): the same verdict on the content
        const bool contentOnly = !is("linkOnTheWay") && !is("replaced") && !is("replacedByte") && !is("openElsewhere") && !is("writtenWhileRead")
                                 && !is("hardLink") && !is("userAttribute");
        if (contentOnly) {
            QFile rf(path);
            QVERIFY(rf.open(QIODevice::ReadOnly));
            std::atomic<bool> stopR{false};
            if (is("stopped")) engine::g_contentReadHook = [&](const QString &) { stopR = true; };
            QString whyR;
            const bool fits = engine::contentFits([&](qint64 at, char *buf, qint64 n) { return rf.seek(at) && rf.read(buf, n) == n; },
                                                  rf.size(), rule, &stopR, &whyR);
            engine::g_contentReadHook = nullptr;
            if (is("stopped")) engine::g_contentReadHook = [&](const QString &) { stop = true; };
            qInfo("%s (reader): %s", qPrintable(mode), fits ? "fits" : qPrintable(QStringLiteral("stays: ") + whyR));
            QCOMPARE(fits, goes);
        }
        QString why;
        const engine::ContentVerdict v = engine::deleteByContent(save, path, rule, &stop, &why);
        engine::g_contentReadHook = nullptr;
        qInfo("%s: %s", qPrintable(mode), v == engine::ContentVerdict::Deleted ? "deleted" : qPrintable(QStringLiteral("stays: ") + why));
#ifdef Q_OS_WIN
        if (is("writtenWhileRead")) {
            QVERIFY2(hookCalled, "the read did not start");
            QVERIFY2(!hookOpened, "another program could open the file for writing while it was read");
        }
#endif
        QCOMPARE(v == engine::ContentVerdict::Deleted, goes);
        QCOMPARE(QFileInfo::exists(path), !goes);
        if (!goes && !is("writtenWhileRead")) {   // the bytes, every one
            QFile f(path);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), onDisk);
        }
    }

    // the disposer on its own (EngineHost::disposeFiles, for files of a download that is not removed): paths deleted
    // ([del-611] for good), the folders left empty, what could not go, the outcome on the main thread, one job after the other
    void disposerOnItsOwn()
    {
        const QString dir = testRoot() + QStringLiteral("/del-disposer");
        QDir(dir).removeRecursively();
        QDir(seamEntries()).removeRecursively();
        writeFile(dir + QStringLiteral("/Sample Show/a/one.txt"), "1");
        writeFile(dir + QStringLiteral("/Sample Show/a/two.txt"), "2");
        writeFile(dir + QStringLiteral("/Sample Show/b/three.txt"), "3");
        writeFile(dir + QStringLiteral("/Sample Show/b/mine.txt"), "stays");
        engine::Disposer disposer;
        QObject context;
        QList<engine::DisposeDone> outcomes;
        QList<QThread *> threads;
        engine::DisposeJob job;
        job.paths = {dir + QStringLiteral("/Sample Show/a/one.txt"), dir + QStringLiteral("/Sample Show/a/two.txt"),
                     dir + QStringLiteral("/Sample Show/b/three.txt"), QStringLiteral("relative.txt")};
        job.pruneDirs = {dir + QStringLiteral("/Sample Show/a"), dir + QStringLiteral("/Sample Show/b"), dir + QStringLiteral("/Sample Show")};
        disposer.submit(job, &context, [&](const engine::DisposeJob &, const engine::DisposeDone &d) {
            outcomes << d;
            threads << QThread::currentThread();
        });
        engine::DisposeJob second;   // after the first
        second.paths = {dir + QStringLiteral("/Sample Show/b/mine.txt")};
        disposer.submit(second, &context, [&](const engine::DisposeJob &, const engine::DisposeDone &d) {
            outcomes << d;
            threads << QThread::currentThread();
        });
        QVERIFY(QTest::qWaitFor([&] { return outcomes.size() == 2; }, 10000));
        QCOMPARE(threads.at(0), QThread::currentThread());
        QCOMPARE(outcomes.at(0).result.deleted.size(), 3);
        QCOMPARE(outcomes.at(0).result.failed, QStringList{QStringLiteral("relative.txt")});
        QCOMPARE(outcomes.at(0).result.errors.size(), 1);
        QCOMPARE(outcomes.at(0).pruned, QStringList{dir + QStringLiteral("/Sample Show/a")});   // b still held mine.txt
        QCOMPARE(outcomes.at(1).result.deleted.size(), 1);
        QVERIFY(!QFileInfo::exists(dir + QStringLiteral("/Sample Show/b/mine.txt")));
        QCOMPARE(trashOps(), 0);   // [del-611]
        QCOMPARE(disposer.pending(), 0);
    }

    // ---------------------------------------------------------------- [del2] when in doubt, the file stays

    // one path of a plan that is empty, absolute or leaves the save folder: the whole plan is refused, nothing is
    // touched (the save folder, a file outside it, the download's own file)
    void badPathRefused_data()
    {
        QTest::addColumn<QString>("rel");
        QStringList rels{QString(), QStringLiteral("../../outside.txt"), QStringLiteral("Sample Show/../../outside.txt"),
                               QStringLiteral("/outside.txt"), QStringLiteral("./own.txt"), QStringLiteral(".."),
                               QStringLiteral("Sample Show//own.txt"), QStringLiteral("..\\..\\outside.txt"),
                               QStringLiteral("\\\\server\\share\\outside.txt")};
#ifdef Q_OS_WIN
        rels << QStringLiteral("C:/outside.txt") << QStringLiteral("C:outside.txt") << QStringLiteral("own.txt:stream");   // on Linux names
#endif
        int i = 0;
        for (const QString &rel : rels) {
            QTest::addRow("%d", i) << rel;
            ++i;
        }
    }
    void badPathRefused()
    {
        QFETCH(QString, rel);
        const QString dir = testRoot() + QStringLiteral("/del2-bad/") + QString::fromLatin1(QTest::currentDataTag()).replace(QLatin1Char(' '), QLatin1Char('_'));
        QDir(dir).removeRecursively();
        const QString save = dir + QStringLiteral("/a/b/incoming");
        const QByteArray outside = randomBytes(5000, 11), keep = randomBytes(3000, 12), own = randomBytes(2000, 13);
        writeFile(dir + QStringLiteral("/a/outside.txt"), outside);
        writeFile(dir + QStringLiteral("/outside.txt"), outside);
        writeFile(save + QStringLiteral("/keep.txt"), keep);
        writeFile(save + QStringLiteral("/Sample Show/own.txt"), own);
        engine::DiskPlan plan;
        plan.kind = engine::DiskPlan::Kind::Torrent;
        plan.save = save;
        plan.files = {QStringLiteral("Sample Show/own.txt"), rel};
        plan.done = {2000, 0};
        plan.ownKnown = true;
#ifndef MX_DEL2_OLD   // MX_DEL2_OLD: built against the code before [del2], to show what it did
        QVERIFY(!engine::planProblem(plan).isEmpty());
#endif
        engine::DisposeJob job;
        job.planned = true;
        job.plan = plan;
        const engine::DisposeDone done = engine::runDispose(job);
#ifndef MX_DEL2_OLD
        QVERIFY(!done.refused.isEmpty());
#endif
        QCOMPARE(readFile(dir + QStringLiteral("/a/outside.txt")), outside);
        QCOMPARE(readFile(dir + QStringLiteral("/outside.txt")), outside);
        QCOMPARE(readFile(save + QStringLiteral("/keep.txt")), keep);
        QCOMPARE(readFile(save + QStringLiteral("/Sample Show/own.txt")), own);
        QVERIFY(engine::listDisk(plan).paths.isEmpty());   // the question shows nothing to delete either
        QVERIFY(QFileInfo(save).isDir());
    }

    // a file path of the plan that is a folder on the disk (a name without "/", also the record's save path): never taken
    void folderAtFilePathStays()
    {
        for (const bool direct : {false, true}) {
            const QString save = testRoot() + QStringLiteral("/del2-folder/incoming");
            QDir(save).removeRecursively();
            const QByteArray mine = randomBytes(4000, 21);
            writeFile(save + QStringLiteral("/Sample Show/mine.txt"), mine);
            engine::DiskPlan plan;
            plan.kind = engine::DiskPlan::Kind::Torrent;
            plan.save = save;
            plan.files = {QStringLiteral("Sample Show")};
            plan.done = {0};
            plan.ownKnown = true;
            engine::DisposeJob job;
            job.planned = true;
            job.plan = plan;
            Q_UNUSED(direct)   // [del-611] every delete is for good: both passes are the same
            engine::runDispose(job);
            QCOMPARE(readFile(save + QStringLiteral("/Sample Show/mine.txt")), mine);
        }
    }

    // a symbolic link between the save folder and a file: the file is elsewhere and stays; the top folder as a link is
    // never taken; a link at a file's path goes, not what it points to
    void linksNotFollowed()
    {
#ifdef Q_OS_WIN
        QSKIP("Windows: QFile::link makes a shortcut, and wine makes no junctions; the rule is the same code (isSymLink, isJunction)");
#else
        for (const bool direct : {false, true}) {
            const QString dir = testRoot() + QStringLiteral("/del2-links");
            QDir(dir).removeRecursively();
            const QString save = dir + QStringLiteral("/incoming");
            const QByteArray a = randomBytes(3000, 31), b = randomBytes(3000, 32), c = randomBytes(3000, 33);
            writeFile(dir + QStringLiteral("/elsewhere/a.txt"), a);
            writeFile(dir + QStringLiteral("/elsewhere2/b.txt"), b);
            writeFile(dir + QStringLiteral("/userfile.txt"), c);
            QDir().mkpath(save + QStringLiteral("/Other"));
            QVERIFY(QFile::link(dir + QStringLiteral("/elsewhere"), save + QStringLiteral("/Sample Show")));
            QVERIFY(QFile::link(dir + QStringLiteral("/elsewhere2"), save + QStringLiteral("/Other/sub")));
            writeFile(save + QStringLiteral("/Other/own.txt"), "own");
            QVERIFY(QFile::link(dir + QStringLiteral("/userfile.txt"), save + QStringLiteral("/Other/link.txt")));
            engine::DiskPlan plan;
            plan.kind = engine::DiskPlan::Kind::Torrent;
            plan.save = save;
            plan.files = {QStringLiteral("Sample Show/a.txt")};
            plan.done = {0};
            plan.ownKnown = true;
            engine::DisposeJob job;
            job.planned = true;
            job.plan = plan;
            Q_UNUSED(direct)   // [del-611] every delete is for good: both passes are the same
            engine::runDispose(job);
            QCOMPARE(readFile(dir + QStringLiteral("/elsewhere/a.txt")), a);
            QVERIFY(QFileInfo(save + QStringLiteral("/Sample Show")).isSymLink());
            plan.files = {QStringLiteral("Other/own.txt"), QStringLiteral("Other/sub/b.txt"), QStringLiteral("Other/link.txt")};
            plan.done = {3, 0, 0};
            job.plan = plan;
            engine::runDispose(job);
            QCOMPARE(readFile(dir + QStringLiteral("/elsewhere2/b.txt")), b);
            QCOMPARE(readFile(dir + QStringLiteral("/userfile.txt")), c);
            QVERIFY(!QFileInfo::exists(save + QStringLiteral("/Other/own.txt")));
            QVERIFY(!QFileInfo(save + QStringLiteral("/Other/link.txt")).isSymLink());   // the link went
        }
#endif
    }

#ifndef MX_DEL2_OLD
    // what another download claims is never taken, and a folder that holds it does not go as one
    void claimsRespected()
    {
        const QString save = testRoot() + QStringLiteral("/del2-claims/incoming");
        QDir(save).removeRecursively();
        const QByteArray theirs = randomBytes(5000, 41);
        writeFile(save + QStringLiteral("/Sample Show/a.txt"), "ours");
        writeFile(save + QStringLiteral("/Sample Show/b.txt"), theirs);
        engine::DiskPlan plan;
        plan.kind = engine::DiskPlan::Kind::Torrent;
        plan.save = save;
        plan.files = {QStringLiteral("Sample Show/a.txt"), QStringLiteral("Sample Show/b.txt")};
        plan.done = {4, 5000};
        plan.ownKnown = true;
        engine::DisposeJob job;
        job.planned = true;
        job.plan = plan;
        job.limits.claims = {save + QStringLiteral("/Sample Show/b.txt")};
        engine::runDispose(job);
        QVERIFY(!QFileInfo::exists(save + QStringLiteral("/Sample Show/a.txt")));
        QCOMPARE(readFile(save + QStringLiteral("/Sample Show/b.txt")), theirs);
    }

    // [del2] claims without case: "B.TXT" claimed keeps "b.txt" (one file on macOS, FAT, SMB)
    void claimsAnyCase()
    {
        const QString save = testRoot() + QStringLiteral("/del2-claimcase/incoming");
        QDir(save).removeRecursively();
        const QByteArray theirs = randomBytes(5000, 42);
        writeFile(save + QStringLiteral("/Sample Show/a.txt"), "ours");
        writeFile(save + QStringLiteral("/Sample Show/b.txt"), theirs);
        engine::DiskPlan plan;
        plan.kind = engine::DiskPlan::Kind::Torrent;
        plan.save = save;
        plan.files = {QStringLiteral("Sample Show/a.txt"), QStringLiteral("Sample Show/b.txt")};
        plan.done = {4, 5000};
        plan.ownKnown = true;
        for (const QString &claim : {QStringLiteral("/Sample Show/B.TXT"), QStringLiteral("/SAMPLE SHOW")}) {
            engine::DisposeJob job;
            job.planned = true;
            job.plan = plan;
            job.limits.claims = {save + claim};

            engine::runDispose(job);
            QCOMPARE(readFile(save + QStringLiteral("/Sample Show/b.txt")), theirs);
        }
    }

    // [del2] an empty folder that is not one of the torrent's stays: the top folder does not go as one with it, and a
    // later try (by its stamps) does not prune it
    void foreignEmptyFolderStays()
    {
        const QString save = testRoot() + QStringLiteral("/del2-foreign/incoming");
        QDir(save).removeRecursively();
        engine::DiskPlan plan;
        plan.kind = engine::DiskPlan::Kind::Torrent;
        plan.save = save;
        plan.files = {QStringLiteral("Sample Show/a.txt"), QStringLiteral("Sample Show/d/b.txt")};
        plan.done = {1, 1};
        plan.ownKnown = true;
        // before the look
        writeFile(save + QStringLiteral("/Sample Show/a.txt"), "a");
        writeFile(save + QStringLiteral("/Sample Show/d/b.txt"), "b");
        QDir().mkpath(save + QStringLiteral("/Sample Show/mine"));
        engine::DisposeJob job;
        job.planned = true;
        job.plan = plan;
        engine::runDispose(job);
        QVERIFY(QFileInfo(save + QStringLiteral("/Sample Show/mine")).isDir());
        QVERIFY(!QFileInfo::exists(save + QStringLiteral("/Sample Show/a.txt")));
        // after the look: the user's empty folder made between the look and the removal
        QDir(save).removeRecursively();
        writeFile(save + QStringLiteral("/Sample Show/a.txt"), "a");
        writeFile(save + QStringLiteral("/Sample Show/d/b.txt"), "b");
        engine::DisposeJob look = job;
        look.listOnly = true;
        const engine::DisposeDone seen = engine::runDispose(look);
        // [del-611] file by file, never the folder as one
        QCOMPARE(seen.paths, (QStringList{save + QStringLiteral("/Sample Show/a.txt"), save + QStringLiteral("/Sample Show/d/b.txt")}));
        QDir().mkpath(save + QStringLiteral("/Sample Show/d/mine"));
        writeFile(save + QStringLiteral("/Sample Show/a.txt"), "changed by the user");
        engine::DisposeJob later;
        later.paths = seen.paths;
        later.pruneDirs = seen.pruneDirs;
        later.stamps = seen.stamps;
        later.save = save;
        engine::runDispose(later);
        QVERIFY(QFileInfo(save + QStringLiteral("/Sample Show/d/mine")).isDir());
        QVERIFY(!QFileInfo::exists(save + QStringLiteral("/Sample Show/d/b.txt")));
        QCOMPARE(readFile(save + QStringLiteral("/Sample Show/a.txt")), QByteArray("changed by the user"));
    }

    // the time rule: a file modified after the limit stays (and its folder does not go as one)
    void newerFileStays()
    {
        const QString save = testRoot() + QStringLiteral("/del2-time/incoming");
        QDir(save).removeRecursively();
        const QByteArray mine = randomBytes(5000, 51);
        writeFile(save + QStringLiteral("/Sample Show/old.txt"), "old");
        const qint64 limit = QDateTime::currentMSecsSinceEpoch() + 50;
        QTest::qWait(1200);
        // [del2] made after the limit, with an old modification time (cp -p): new by its change and birth time
        writeFile(save + QStringLiteral("/Sample Show/new.txt"), mine);
        setMtime(save + QStringLiteral("/Sample Show/new.txt"), limit - 3600 * 1000);
        engine::DiskPlan plan;
        plan.kind = engine::DiskPlan::Kind::Torrent;
        plan.save = save;
        plan.files = {QStringLiteral("Sample Show/old.txt"), QStringLiteral("Sample Show/new.txt")};
        plan.done = {3, 5000};
        plan.ownKnown = true;
        engine::DisposeJob job;
        job.planned = true;
        job.plan = plan;
        job.limits.notAfterMs = limit;
        engine::runDispose(job);
        QVERIFY(!QFileInfo::exists(save + QStringLiteral("/Sample Show/old.txt")));
        QCOMPARE(readFile(save + QStringLiteral("/Sample Show/new.txt")), mine);
    }

    // looked at, then changed: only what is still as it was goes (a folder: its files that are, one by one)
    void stampsOnly()
    {
        const QString save = testRoot() + QStringLiteral("/del2-stamps/incoming");
        QDir(save).removeRecursively();
        writeFile(save + QStringLiteral("/Sample Show/a.txt"), "a");
        writeFile(save + QStringLiteral("/Sample Show/d/b.txt"), "b");
        engine::DiskPlan plan;
        plan.kind = engine::DiskPlan::Kind::Torrent;
        plan.save = save;
        plan.files = {QStringLiteral("Sample Show/a.txt"), QStringLiteral("Sample Show/d/b.txt")};
        plan.done = {1, 1};
        plan.ownKnown = true;
        engine::DisposeJob look;
        look.planned = true;
        look.plan = plan;
        look.listOnly = true;
        const engine::DisposeDone seen = engine::runDispose(look);
        // [del-611] file by file, never the folder as one
        QCOMPARE(seen.paths, (QStringList{save + QStringLiteral("/Sample Show/a.txt"), save + QStringLiteral("/Sample Show/d/b.txt")}));
        QCOMPARE(seen.stamps.size(), 2);
        QVERIFY(QFileInfo::exists(save + QStringLiteral("/Sample Show/a.txt")));   // the look takes nothing
        // the user's file of the same name in place of b.txt
        const QByteArray mine = randomBytes(7000, 61);
        QFile::remove(save + QStringLiteral("/Sample Show/d/b.txt"));
        writeFile(save + QStringLiteral("/Sample Show/d/b.txt"), mine);
        for (const bool direct : {false, true}) {
            engine::DisposeJob job;
            job.paths = seen.paths;
            job.pruneDirs = seen.pruneDirs;
            job.stamps = seen.stamps;
            job.save = save;
            Q_UNUSED(direct)   // [del-611] both passes are the same
            const engine::DisposeDone done = engine::runDispose(job);
            QCOMPARE(readFile(save + QStringLiteral("/Sample Show/d/b.txt")), mine);
            QVERIFY(!QFileInfo::exists(save + QStringLiteral("/Sample Show/a.txt")));
            if (!direct) QVERIFY(done.skipped > 0);   // the second pass finds only what stayed
        }
    }
#endif

    // the next start: an entry of pending-deletes.json is finished only on this computer, within 7 days, undamaged,
    // and only with files not modified after it was written (listed: exactly as they were)
    // [del-611] (review) over a restart a file is deleted only when it can be told from any other file at its place: an
    // entry with no drive noted that was not looked at yet, and a stamp without an identity (or one whose birth time is
    // not known), are not carried out: the file stays, the user is told once where it is
    void resumeUnproven_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::newRow("not looked at, no drive noted") << QStringLiteral("nodrive");
        QTest::newRow("looked at, a stamp without identity") << QStringLiteral("noid");
        QTest::newRow("looked at, an identity without birth time") << QStringLiteral("nobirth");
    }
    void resumeUnproven()
    {
        QFETCH(QString, kind);
        const QString machine = QString::fromLatin1(QSysInfo::machineUniqueId().toHex());
        if (machine.isEmpty()) QSKIP("this computer has no machine ID: every entry is dropped");
#ifdef Q_OS_WIN
        if (kind == QLatin1String("nobirth")) QSKIP("Windows: the file ID proves the file (NTFS and ReFS never give one out twice)");
#endif
        Env env(QStringLiteral("del611-unproven-") + kind);
        const QString save = env.root + QStringLiteral("/incoming");
        const QString file = save + QStringLiteral("/Sample Show/note 01.txt");
        writeFile(file, randomBytes(6000, 73));
        setMtime(file, QDateTime::currentMSecsSinceEpoch() - 3600 * 1000);
        engine::DiskPlan plan;
        plan.kind = engine::DiskPlan::Kind::Torrent;
        plan.save = save;
        plan.files = {QStringLiteral("Sample Show/note 01.txt")};
        plan.done = {10};   // not finished
        plan.ownKnown = true;
        QVariantMap e{{QStringLiteral("id"), QStringLiteral("d0123456789abcdef")}, {QStringLiteral("name"), QStringLiteral("Sample Show")},
                      {QStringLiteral("torrent"), QString()}, {QStringLiteral("direct"), true},
                      {QStringLiteral("plan"), plan.toVariant()}, {QStringLiteral("at"), QDateTime::currentMSecsSinceEpoch()},
                      {QStringLiteral("machine"), machine}, {QStringLiteral("canon"), QFileInfo(save).canonicalFilePath()}};
        if (kind != QLatin1String("nodrive")) {
            e.insert(QStringLiteral("drive"), storageRootOf(save + QStringLiteral("/.")));
            engine::FileStamp st = engine::stampOf(file);
            if (kind == QLatin1String("noid")) st.id = FileIdentity{};
            else st.id.birth = 0;
            engine::Stamps sts;
            sts.insert(file, st);
            e.insert(QStringLiteral("listed"), true);
            e.insert(QStringLiteral("paths"), QStringList{file});
            e.insert(QStringLiteral("prune"), QStringList{save + QStringLiteral("/Sample Show")});
            e.insert(QStringLiteral("stamps"), engine::stampsToVariant(sts));
        }
        const QString journal = env.root + QStringLiteral("/pending-deletes.json");
        writeFile(journal, QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 2}, {QStringLiteral("deletes"), QVariantList{e}}})
                               .toJson(QJsonDocument::Compact));
        env.engineUp();
        QSignalSpy told(env.engine.get(), &TransferService::downloadFilesLeft);
        QSignalSpy failed(env.engine.get(), &TransferService::downloadFilesDeleted);
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(journal) && !told.isEmpty(); }, 15000), "not done, or not told");
        QVERIFY(QFileInfo::exists(file));
        const QString reason = told.first().at(3).toString();
        QVERIFY2(reason.contains(QStringLiteral("it is not certain any more that they are the same files")), qPrintable(reason));
        QCOMPARE(told.first().at(2).toStringList(), QStringList{save + QStringLiteral("/Sample Show")});
        QVERIFY(failed.isEmpty());   // left on purpose: not reported as a failed delete
        QVERIFY(QFileInfo(env.root + QStringLiteral("/withheld-files.json")).size() > 0);   // not shared: it was not finished
        QVERIFY(QString::fromUtf8(readFile(env.root + QStringLiteral("/withheld-files.json"))).contains(QStringLiteral("note 01.txt")));
    }

    // [del-611] (review) the question's size counts libtorrent's .parts file too (it goes with the files; not a file of
    // the question's count)
    void questionCountsParts()
    {
        Env env(QStringLiteral("del611-parts"));
        const QString save = env.root + QStringLiteral("/incoming");
        writeFile(save + QStringLiteral("/Sample Show/note 01.txt"), randomBytes(5000, 75));
        const QString parts = save + QStringLiteral("/.0123456789abcdef0123456789abcdef01234567.parts");
        writeFile(parts, randomBytes(300 * 1024, 76));
        engine::DiskPlan plan;
        plan.kind = engine::DiskPlan::Kind::Torrent;
        plan.save = save;
        plan.files = {QStringLiteral("Sample Show/note 01.txt")};
        plan.done = {10};
        plan.ownKnown = true;
        plan.parts = parts;
        const DownloadDiskInfo di = engine::listDisk(plan);
        QVERIFY(di.paths.contains(parts));
        QCOMPARE(di.bytes, trash::allocatedSize(save + QStringLiteral("/Sample Show/note 01.txt")) + trash::allocatedSize(parts));
        QVERIFY(di.bytes >= 300 * 1024);
    }

    // [del-611] (review) a claim matches a name in either normal form (NFC, NFD) and either case: one torrent's delete
    // never takes a file another download claims under another spelling of its name (macOS takes them for one file)
    void claimsFoldNormalForm()
    {
        Env env(QStringLiteral("del611-nfd"));
        const QString save = env.root + QStringLiteral("/incoming");
        const QString nfc = QStringLiteral("Sample Caf\u00e9/Cr\u00e8me 01.bin");
        const QString nfd = QString(nfc).normalized(QString::NormalizationForm_D);
        QVERIFY(nfc != nfd);
        writeFile(save + QLatin1Char('/') + nfc, randomBytes(4000, 77));
        engine::DiskPlan plan;
        plan.kind = engine::DiskPlan::Kind::Torrent;
        plan.save = save;
        plan.files = {nfc};
        plan.done = {10};
        plan.ownKnown = true;
        QCOMPARE(engine::listDisk(plan).paths.size(), 1);
        engine::ListLimits limits;
        limits.claims = {save + QLatin1Char('/') + nfd};
        QVERIFY(engine::listDisk(plan, nullptr, engine::ListMode::Full, limits).paths.isEmpty());
        limits.claims = {(save + QLatin1Char('/') + nfd).toUpper()};
        QVERIFY(engine::listDisk(plan, nullptr, engine::ListMode::Full, limits).paths.isEmpty());
        limits.claims = {save + QLatin1Char('/') + QString(nfd).section(QLatin1Char('/'), 0, 0)};   // its folder, decomposed
        QVERIFY(engine::listDisk(plan, nullptr, engine::ListMode::Full, limits).paths.isEmpty());
    }

    // [del-611] (review) a file without read permission has an identity (it is not opened for it): its delete over a
    // restart is not held back for want of one
    void identityWithoutReadPermission()
    {
#ifdef Q_OS_WIN
        QSKIP("read permission is not taken away this way on Windows");
#else
        Env env(QStringLiteral("del611-noread"));
        const QString file = env.root + QStringLiteral("/incoming/Sample Show/note 01.txt");
        writeFile(file, randomBytes(3000, 78));
        const FileIdentity before = fileIdentityOf(file);
        QVERIFY(before.known);
        {   // by the path and by a descriptor: the same in every part (the change time is what an unticked file goes by)
            QFile f(file);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const FileIdentity fd = fileIdentityOfFd(f.handle());
            QVERIFY(before.changed > 0);
            QVERIFY(fd.known && fd.volume == before.volume && fd.id == before.id && fd.birth == before.birth
                    && fd.size == before.size && fd.changed == before.changed);
        }
        QVERIFY(QFile::setPermissions(file, QFileDevice::WriteOwner));
        auto back = qScopeGuard([&] { QFile::setPermissions(file, QFileDevice::ReadOwner | QFileDevice::WriteOwner); });
        const FileIdentity now = fileIdentityOf(file);
        QVERIFY(now.known && now.sameFile(before));
        const engine::FileStamp st = engine::stampOf(file);
        QVERIFY(st.id.known);
#endif
    }

    // [del-611] (review) pending-deletes.json of a newer OctoMX ("v" above 2): nothing is carried out, the file stays as it
    // is (also when this session writes deletes of its own), and the incomplete files its entries name are not shared.
    // [own2-612] 6.12 writes "v" 3 (unproven files: 6.11 does this with it), so "newer" is above 3 here
    void resumeNewerVersion()
    {
        const QString machine = QString::fromLatin1(QSysInfo::machineUniqueId().toHex());
        Env env(QStringLiteral("del611-newer"));
        const QString save = env.root + QStringLiteral("/incoming");
        const QString file = save + QStringLiteral("/Sample Show/note 01.txt");
        writeFile(file, randomBytes(6000, 74));
        engine::DiskPlan plan;
        plan.kind = engine::DiskPlan::Kind::Torrent;
        plan.save = save;
        plan.files = {QStringLiteral("Sample Show/note 01.txt")};
        plan.done = {10};
        plan.ownKnown = true;
        QVariantMap e{{QStringLiteral("id"), QStringLiteral("d0123456789abcdef")}, {QStringLiteral("name"), QStringLiteral("Sample Show")},
                      {QStringLiteral("torrent"), QString()}, {QStringLiteral("direct"), true},
                      {QStringLiteral("plan"), plan.toVariant()}, {QStringLiteral("at"), QDateTime::currentMSecsSinceEpoch()},
                      {QStringLiteral("machine"), machine}, {QStringLiteral("canon"), QFileInfo(save).canonicalFilePath()},
                      {QStringLiteral("drive"), storageRootOf(save + QStringLiteral("/."))},
                      {QStringLiteral("something new"), QStringLiteral("a rule of a later version")}};
        const QString journal = env.root + QStringLiteral("/pending-deletes.json");
        const QByteArray written = QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 4}, {QStringLiteral("deletes"), QVariantList{e}}})
                                       .toJson(QJsonDocument::Compact);
        writeFile(journal, written);
        env.engineUp();
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(env.root + QStringLiteral("/withheld-files.json")).size() > 0, 10000);
        QVERIFY(QString::fromUtf8(readFile(env.root + QStringLiteral("/withheld-files.json"))).contains(QStringLiteral("note 01.txt")));
        QTest::qWait(1500);
        QVERIFY(QFileInfo::exists(file));
        QCOMPARE(readFile(journal), written);   // left as it is
        env.engineDown(true);
        QCOMPARE(readFile(journal), written);
        QVERIFY(QFileInfo::exists(file));
    }

    // [del-611] an unfinished delete of the last session whose folder is not there: on a drive that is away (#47) it
    // waits written down (tried at a later start within its 7 days); deleted with its folder (the drive is there) it
    // ends. Told apart off the main thread; nothing is deleted either way
    void pendingDeleteAway_data()
    {
        QTest::addColumn<bool>("away");
        QTest::addColumn<bool>("direct");
        QTest::addRow("drive away") << true << true;
        QTest::addRow("drive away, 6.10 trash") << true << false;
        QTest::addRow("folder deleted") << false << true;
        QTest::addRow("folder deleted, 6.10 trash") << false << false;
    }
    void pendingDeleteAway()
    {
        QFETCH(bool, away);
        QFETCH(bool, direct);
        const QString machine = QString::fromLatin1(QSysInfo::machineUniqueId().toHex());
        if (machine.isEmpty()) QSKIP("this computer has no machine ID: every entry is dropped");
        Env env(QStringLiteral("del611-away-") + QString::number(int(away) * 2 + int(direct)));
#ifdef Q_OS_WIN
        const QString awaySave = QStringLiteral("Q:/OctoMX/incoming");   // a drive letter the machine does not have
#else
        const QString awaySave = QStringLiteral("/media/nonexistent-drive-611/OctoMX/incoming");
#endif
        const QString save = away ? awaySave : env.root + QStringLiteral("/gone/incoming");
        QVERIFY(!QFileInfo::exists(save));
        QDir().mkpath(env.root + QStringLiteral("/gone"));   // the folder above it is there, "incoming" was deleted
        writeFile(env.root + QStringLiteral("/gone/other.txt"), "the user's");
        engine::DiskPlan plan;
        plan.kind = engine::DiskPlan::Kind::Torrent;
        plan.save = save;
        plan.files = {QStringLiteral("Sample Show/note 01.txt")};
        plan.done = {10};
        plan.ownKnown = true;
        const QVariantMap e{{QStringLiteral("id"), QStringLiteral("d0123456789abcdef")}, {QStringLiteral("name"), QStringLiteral("Sample Show")},
                            {QStringLiteral("torrent"), QString()}, {QStringLiteral("forGood"), true}, {QStringLiteral("direct"), direct},
                            {QStringLiteral("plan"), plan.toVariant()}, {QStringLiteral("at"), QDateTime::currentMSecsSinceEpoch() - 3600 * 1000},
                            {QStringLiteral("machine"), machine}, {QStringLiteral("canon"), save}};
        const QString journal = env.root + QStringLiteral("/pending-deletes.json");
        writeFile(journal, QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 2}, {QStringLiteral("deletes"), QVariantList{e}}})
                               .toJson(QJsonDocument::Compact));
        static std::atomic<bool> waits{false}, ends{false};
        static QtMessageHandler previous = nullptr;
        waits = false;
        ends = false;
        previous = qInstallMessageHandler([](QtMsgType t, const QMessageLogContext &c, const QString &m) {
            if (m.contains(QLatin1String("waits: its folder and its drive are not there"))) waits = true;
            if (m.contains(QLatin1String("of the last session ends: its folder is gone"))) ends = true;
            if (previous) previous(t, c, m);
        });
        const auto restore = qScopeGuard([] { qInstallMessageHandler(previous); });
        env.engineUp();
        if (away) {
            QVERIFY2(QTest::qWaitFor([&] { return waits.load(); }, 10000), "it was not told to wait");
            const QVariantList l = QJsonDocument::fromJson(readFile(journal)).toVariant().toMap().value(QStringLiteral("deletes")).toList();
            QCOMPARE(l.size(), 1);
            QCOMPARE(l.first().toMap().value(QStringLiteral("at")).toLongLong(), e.value(QStringLiteral("at")).toLongLong());   // its 7 days
            QCOMPARE(l.first().toMap().value(QStringLiteral("direct")).toBool(), direct);
            // the next start: the same
            env.engineDown(true);
            waits = false;
            env.engineUp();
            QVERIFY(QTest::qWaitFor([&] { return waits.load(); }, 10000));
            QVERIFY(QFileInfo::exists(journal));
            QVERIFY(!ends.load());
        } else {
            QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(journal); }, 10000), "the entry is still written down");
            QVERIFY(ends.load());
            QVERIFY(!waits.load());
        }
        QCOMPARE(readFile(env.root + QStringLiteral("/gone/other.txt")), QByteArray("the user's"));
    }

    void resumeRules_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<bool>("direct");
        QTest::addColumn<bool>("goes");
        // [del-611] an entry without "direct" was written by 6.10 and promised the trash: it is never carried out
        for (const bool direct : {false, true}) {
            const char *how = direct ? "for good" : "6.10 trash";
            QTest::addRow("user's new file, %s", how) << QStringLiteral("newfile") << direct << false;
            QTest::addRow("user's new folder, %s", how) << QStringLiteral("newfolder") << direct << false;
            QTest::addRow("another computer, %s", how) << QStringLiteral("machine") << direct << false;
            QTest::addRow("older than 7 days, %s", how) << QStringLiteral("old") << direct << false;
            QTest::addRow("damaged, %s", how) << QStringLiteral("damaged") << direct << false;
            QTest::addRow("listed then changed, %s", how) << QStringLiteral("changed") << direct << false;
            QTest::addRow("as it was, %s", how) << QStringLiteral("valid") << direct << direct;
            QTest::addRow("listed as it was, %s", how) << QStringLiteral("listedvalid") << direct << direct;
            // [del2] a copy with an old modification time (cp -p, an archive, a backup): new by its change and birth time
            QTest::addRow("old copy, %s", how) << QStringLiteral("oldcopy") << direct << false;
#ifndef Q_OS_WIN
            QTest::addRow("folder now a link elsewhere, %s", how) << QStringLiteral("relinked") << direct << false;
#endif
        }
    }
    void resumeRules()
    {
        QFETCH(QString, kind);
        QFETCH(bool, direct);
        QFETCH(bool, goes);
        const QString machine = QString::fromLatin1(QSysInfo::machineUniqueId().toHex());
        if (machine.isEmpty()) QSKIP("this computer has no machine ID: every entry is dropped");
        Env env(QStringLiteral("del2-resume-") + kind + (direct ? QStringLiteral("-good") : QString()));
        const QString save = env.root + QStringLiteral("/incoming");
        QString canon;   // where the folder was when the entry was written
        if (kind == QLatin1String("relinked")) {
            // written while "incoming" pointed to A; at the start it points to B, with files of the same names
            QDir().mkpath(env.root + QStringLiteral("/A"));
            QDir().mkpath(env.root + QStringLiteral("/B"));
            canon = QFileInfo(env.root + QStringLiteral("/A")).canonicalFilePath();
            QVERIFY(QFile::link(env.root + QStringLiteral("/B"), save));
        }
        const QString file = save + QStringLiteral("/Sample Show/Disc 01/note 01.txt");
        const QString theirs = save + QStringLiteral("/Sample Show/Disc 01/note 02.txt");   // the download's own (newfolder)
        const QByteArray data = randomBytes(6000, 71);
        // "at": when the entry was written. The rows of a rule of its own write it after the files (they are older); the
        // rows of the time rule before them
        qint64 at = 0;
        if (kind == QLatin1String("newfile") || kind == QLatin1String("oldcopy")) {
            at = QDateTime::currentMSecsSinceEpoch() - 3600 * 1000;
            writeFile(file, data);
            if (kind == QLatin1String("oldcopy")) setMtime(file, at - 60000);
        } else if (kind == QLatin1String("newfolder")) {
            writeFile(theirs, "of the download");
            at = QDateTime::currentMSecsSinceEpoch();
            QTest::qWait(int(engine::kWriteAllowanceMs) + 1000);   // the user's file comes later than "at" + 5 s
            writeFile(file, data);
        } else {
            writeFile(file, data);
            setMtime(file, QDateTime::currentMSecsSinceEpoch() - 3600 * 1000);
            at = QDateTime::currentMSecsSinceEpoch();
            if (kind == QLatin1String("old")) at -= 8LL * 24 * 3600 * 1000;   // (the time rule keeps these files too)
        }
        if (canon.isEmpty()) canon = QFileInfo(save).canonicalFilePath();
        engine::DiskPlan plan;
        plan.kind = engine::DiskPlan::Kind::Torrent;
        plan.save = save;
        plan.files = {QStringLiteral("Sample Show/Disc 01/note 01.txt"), QStringLiteral("Sample Show/Disc 01/note 02.txt")};
        plan.done = {6000, 15};
        plan.ownKnown = true;
        QVariantMap e{{QStringLiteral("id"), QStringLiteral("d0123456789abcdef")}, {QStringLiteral("name"), QStringLiteral("Sample Show")},
                      {QStringLiteral("torrent"), QString()}, {QStringLiteral("forGood"), true}, {QStringLiteral("direct"), direct},
                      {QStringLiteral("plan"), plan.toVariant()}, {QStringLiteral("at"), at},
                      {QStringLiteral("machine"), kind == QLatin1String("machine") ? QStringLiteral("00ff00ff") : machine},
                      {QStringLiteral("canon"), canon}};
        if (kind == QLatin1String("damaged")) e.remove(QStringLiteral("at"));
#ifndef MX_DEL611_OLD
        if (direct) e.insert(QStringLiteral("drive"), storageRootOf(save + QStringLiteral("/.")));   // [del-611] 6.11 notes the drive
#endif
        if (kind == QLatin1String("changed") || kind == QLatin1String("listedvalid")) {
#ifdef MX_DEL2_OLD
            QSKIP("no listed entries before [del2]");
#else
            engine::Stamps st;
            st.insert(file, engine::stampOf(file));
            e.insert(QStringLiteral("listed"), true);
            e.insert(QStringLiteral("paths"), QStringList{file});
            e.insert(QStringLiteral("prune"), QStringList{save + QStringLiteral("/Sample Show/Disc 01"), save + QStringLiteral("/Sample Show")});
            e.insert(QStringLiteral("stamps"), engine::stampsToVariant(st));
            if (kind == QLatin1String("changed")) {
                QFile f(file);
                QVERIFY(f.open(QIODevice::Append));
                f.write("the user's");
                f.close();
            }
#endif
        }
        const QByteArray expect = readFile(file);
        const QString journal = env.root + QStringLiteral("/pending-deletes.json");
        writeFile(journal, QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 2}, {QStringLiteral("deletes"), QVariantList{e}}})
                               .toJson(QJsonDocument::Compact));
        env.engineUp();
        QSignalSpy told(env.engine.get(), &TransferService::downloadFilesLeft);
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(journal); }, 15000), "the entry is still written down");
        QTest::qWait(300);
        if (goes) {
            QVERIFY(!QFileInfo::exists(file));
        } else {
            QCOMPARE(readFile(file), expect);
            if (kind == QLatin1String("newfolder") && direct) QVERIFY(!QFileInfo::exists(theirs));   // the download's own file went
        }
        // [del-611] a 6.10 trash promise that would have been carried out: nothing deleted, the files withheld, the user told
        // where they are
        const bool promise = !direct && (kind == QLatin1String("valid") || kind == QLatin1String("listedvalid") || kind == QLatin1String("changed")
                                         || kind == QLatin1String("newfile") || kind == QLatin1String("oldcopy") || kind == QLatin1String("newfolder"));
        if (promise) {
            if (kind == QLatin1String("newfolder")) QVERIFY(QFileInfo::exists(theirs));
            QVERIFY2(QTest::qWaitFor([&] { return !told.isEmpty(); }, 5000), "the user was not told");
            QCOMPARE(told.first().at(2).toStringList(), QStringList{save + QStringLiteral("/Sample Show")});
            QVERIFY2(told.first().at(3).toString().contains(QLatin1String("no longer uses")), qPrintable(told.first().at(3).toString()));
            const QByteArray withheld = readFile(env.root + QStringLiteral("/withheld-files.json"));
            if (kind != QLatin1String("changed"))   // (changed: its stamp is the user's file now, withheld as it is)
                QVERIFY2(withheld.contains("note 01.txt"), withheld.constData());
        } else if (!direct) {
            QVERIFY(told.isEmpty());
        }
        env.engineDown(true);
    }

    // [del2] the second look (the fallback came before the torrent left): a file modified after the torrent left the
    // session (more than the allowance) stays; libtorrent's late file goes as before
    void secondLookTakesNothingNewer()
    {
        Rig r(QStringLiteral("del2-second"));
        r.env.tuning.removeFallbackMs = 1;
        r.env.tuning.removeEventDelayMs = 4000;
        QVERIFY(r.up(2 * 1000 * 1000));
        QVERIFY(r.add(0));
        QTest::qWait(1000);
        const QString late = r.writtenFile();   // [own2-612]
        QVERIFY2(!late.isEmpty(), "nothing written yet");
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 30000), "no outcome of the first delete");
        QVERIFY2(r.waitLeft(10000), "the torrent did not leave the session");
        writeFile(late, "made after the first delete");
        const QString mine = late == r.file(8, 5, 9) ? r.file(8, 5, 8) : r.file(8, 5, 9);
        const QByteArray data = randomBytes(9000, 81);
        writeFile(mine, data);
        setMtime(mine, QDateTime::currentMSecsSinceEpoch() + 120000);
        const QString journal = r.env.root + QStringLiteral("/pending-deletes.json");
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(late); }, 15000), "the late file of the download stayed");
        QVERIFY(QTest::qWaitFor([&] { return !QFileInfo::exists(journal); }, 15000));
        QTest::qWait(300);
        QCOMPARE(readFile(mine), data);
    }

    // [del2] another download with the same names in the same folder while the second look of a deleted one waits:
    // its data stays
    void otherDownloadKeepsItsData()
    {
        const QString base = testRoot() + QStringLiteral("/del2-fixture-b");
        const QString seed = base + QStringLiteral("/seed"), top = seed + QLatin1Char('/') + kName;
        const QString rel1 = QStringLiteral("Disc 01/Part 1/Sample Show 01x1 note 01.txt"), rel2 = QStringLiteral("Disc 01/Part 1/Sample Show 01x1 note 02.txt");
        const QByteArray b1 = randomBytes(20000, 9001), b2 = randomBytes(30000, 9002);
        const QString torPath = base + QStringLiteral("/b.torrent");
        if (!QFileInfo::exists(torPath)) {
            QDir(base).removeRecursively();
            writeFile(top + QLatin1Char('/') + rel1, b1);
            writeFile(top + QLatin1Char('/') + rel2, b2);
            QFile big(top + QStringLiteral("/B extra.bin"));
            QVERIFY(big.open(QIODevice::WriteOnly) && big.resize(8 * 1024 * 1024));
            big.close();
            lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(top).toStdString()), 256 * 1024, lt::create_torrent::v1_only);
            lt::set_piece_hashes(ct, QDir::toNativeSeparators(seed).toStdString());
            std::vector<char> out;
            lt::bencode(std::back_inserter(out), ct.generate());
            writeFile(torPath, QByteArray(out.data(), int(out.size())));
        }
        const QByteArray torB = readFile(torPath);
        lt::error_code ec;
        const lt::add_torrent_params atp = lt::load_torrent_buffer(lt::span<char const>(torB.constData(), torB.size()), ec, lt::load_torrent_limits{});
        QVERIFY(!ec && atp.ti);
        const QString tidB = QString::fromLatin1(QByteArray(atp.ti->info_hashes().v1.data(), 20).toHex());

        Rig r(QStringLiteral("del2-other"));
        r.env.tuning.removeFallbackMs = 1;
        r.env.tuning.removeEventDelayMs = 25000;
        QVERIFY(r.up(2 * 1000 * 1000));
        QString err;
        r.a.be->addTorrent(QString(), torB, seed, false, {}, &err);
        QVERIFY(QTest::qWaitFor([&] { return r.a.be->snapshot(tidB).finished; }, 60000));
        QVERIFY(r.add(0));
        QTest::qWait(1000);
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 30000), "no outcome of the first delete");
        QVERIFY(r.waitLeft(10000));
        // B: the same names in the same folder
        const QString idB = r.env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Sample%20Show%20Archive").arg(tidB));
        QVERIFY(!idB.isEmpty());
        QVERIFY(QTest::qWaitFor([&] { return r.b.be->torrents().contains(tidB); }, 30000));
        r.b.ctl->addPeer(tidB, r.a.endpoint());
        const QString f1 = r.inc + QLatin1Char('/') + kName + QLatin1Char('/') + rel1, f2 = r.inc + QLatin1Char('/') + kName + QLatin1Char('/') + rel2;
        QVERIFY2(QTest::qWaitFor([&] { return readFile(f1) == b1 && readFile(f2) == b2; }, 20000), "B's files did not come before A's second look");
        const QString journal = r.env.root + QStringLiteral("/pending-deletes.json");
        QVERIFY2(QFileInfo::exists(journal), "A's second look came before B's files: the test proves nothing");
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(journal); }, 60000), "A's second look did not come");
        QTest::qWait(500);
        QCOMPARE(readFile(f1), b1);
        QCOMPARE(readFile(f2), b2);
        r.env.engine->removeDownload(idB, FileRemoval::Keep);
    }

    // [del2] the retry after a failed try takes only what failed, and only as it was looked at: the user's file put in
    // place of one of the download's in between stays
    void retryTakesOnlyWhatFailed()
    {
        Rig r(QStringLiteral("del2-retry"));
        QVERIFY(r.up(2 * 1000 * 1000));
        QVERIFY(r.add(0));
        QVERIFY(QTest::qWaitFor([&] { return QFileInfo::exists(r.file(1, 1, 1)) && QFileInfo::exists(r.file(2, 2, 2)); }, 20000));
        // [del-611] every file of the download held (the test seam of a file in use), so every delete of the first try fails
        static std::atomic<bool> holding{true};
        holding = true;
        const QString top = r.top;
        trash::g_seamHeld = [top](const QString &p) { return holding.load() && p.startsWith(top) ? QStringLiteral("in use (test)") : QString(); };
        const auto unhold = qScopeGuard([] { trash::g_seamHeld = nullptr; });
        static std::atomic<bool> retrying{false};
        static QtMessageHandler previous = nullptr;
        retrying = false;
        previous = qInstallMessageHandler([](QtMsgType t, const QMessageLogContext &c, const QString &m) {
            if (m.contains(QLatin1String("tried again in 2 s"))) retrying = true;
            if (previous) previous(t, c, m);
        });
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        const bool came = QTest::qWaitFor([&] { return retrying.load(); }, 30000);
        qInstallMessageHandler(previous);
        QVERIFY2(came, "the first try did not fail");
        const QString mine = r.file(1, 1, 1);
        const QByteArray data = randomBytes(12000, 91);
        QFile::remove(mine);
        writeFile(mine, data);
        holding = false;
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 15000), "no outcome");
        QTest::qWait(300);
        QCOMPARE(readFile(mine), data);
        QVERIFY(!QFileInfo::exists(r.file(2, 2, 2)));
    }

    // [flush-1] a complete torrent is not announced (completed, hashed, offered) before the backend said that it wrote
    // everything: its answer late (20 s), never, or only to the second ask (the test seam MX_BT_TEST_FLUSH_ANSWER)
    void flushAnswer_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::newRow("late 20 s") << QStringLiteral("late:20000");
        QTest::newRow("second ask") << QStringLiteral("second");
        QTest::newRow("never") << QStringLiteral("never");
    }
    void flushAnswer()
    {
        QFETCH(QString, mode);
        const QString base = testRoot() + QStringLiteral("/flush-fixture");
        const QString seed = base + QStringLiteral("/seed"), top = seed + QStringLiteral("/Sample Show Notes");
        const QString torPath = base + QStringLiteral("/c.torrent");
        if (!QFileInfo::exists(torPath)) {
            QDir(base).removeRecursively();
            writeFile(top + QStringLiteral("/a.txt"), randomBytes(30000, 7001));
            writeFile(top + QStringLiteral("/b.bin"), randomBytes(3 * 1024 * 1024, 7002));
            lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(top).toStdString()), 256 * 1024, lt::create_torrent::v1_only);
            lt::set_piece_hashes(ct, QDir::toNativeSeparators(seed).toStdString());
            std::vector<char> out;
            lt::bencode(std::back_inserter(out), ct.generate());
            writeFile(torPath, QByteArray(out.data(), int(out.size())));
        }
        const QByteArray tor = readFile(torPath);
        lt::error_code ec;
        const lt::add_torrent_params atp = lt::load_torrent_buffer(lt::span<char const>(tor.constData(), tor.size()), ec, lt::load_torrent_limits{});
        QVERIFY(!ec && atp.ti);
        const QString tid = QString::fromLatin1(QByteArray(atp.ti->info_hashes().v1.data(), 20).toHex());

        qputenv("MX_BT_TEST_FLUSH_ANSWER", mode.toLatin1());
        const auto unset = qScopeGuard([] { qunsetenv("MX_BT_TEST_FLUSH_ANSWER"); });
        static std::atomic<int> asked{0}, checked{0}, unclean{0};
        static QtMessageHandler previous = nullptr;
        asked = 0;
        checked = 0;
        unclean = 0;
        previous = qInstallMessageHandler([](QtMsgType t, const QMessageLogContext &c, const QString &m) {
            if (m.contains(QLatin1String("asked again"))) ++asked;
            if (m.contains(QLatin1String("checked again before it is announced"))) ++checked;
            if (m.contains(QLatin1String("unclean stop"))) ++unclean;   // [small-611] there was none
            if (previous) previous(t, c, m);
        });
        const auto restore = qScopeGuard([] { qInstallMessageHandler(previous); });
        Rig r(QStringLiteral("flush-") + QString(mode).replace(QLatin1Char(':'), QLatin1Char('-')));
#ifndef MX_FLUSH_OLD
        r.env.tuning.flushAskAgainMs = 1000;
        r.env.tuning.flushGiveUpMs = 8000;
        if (mode.startsWith(QLatin1String("late"))) r.env.tuning.flushGiveUpMs = 120000;
#endif
        QVERIFY(r.up(50 * 1000 * 1000));
        QString err;
        r.a.be->addTorrent(QString(), tor, seed, false, {}, &err);
        QVERIFY(QTest::qWaitFor([&] { return r.a.be->snapshot(tid).finished; }, 60000));
        const QString id = r.env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Sample%20Show%20Notes").arg(tid));
        QVERIFY(!id.isEmpty());
        QVERIFY(QTest::qWaitFor([&] { return r.b.be->torrents().contains(tid); }, 30000));
        r.b.ctl->addPeer(tid, r.a.endpoint());
        QVERIFY2(QTest::qWaitFor([&] { return r.b.be->snapshot(tid).finished; }, 60000), "the torrent did not finish in the backend");
        QElapsedTimer t;
        t.start();
        const auto announced = [&] { return r.env.engine->transfer(id).state == TransferState::Completed; };
        QVERIFY2(QTest::qWaitFor(announced, 90000), "never announced");
        const qint64 at = t.elapsed();
        qInfo("announced %lld ms after the backend had the torrent complete; asked again %d times, checked again %d times", at,
              asked.load(), checked.load());
        if (mode.startsWith(QLatin1String("late"))) {
            QVERIFY2(at >= 17000, "announced before the backend's answer");   // [safe-1] went on after 15 s
        } else if (mode == QLatin1String("second")) {
            QVERIFY2(asked.load() >= 1, "not asked again");
            QVERIFY2(at < 10000, "the second answer was not taken");
        } else {
            QVERIFY2(checked.load() == 1, "announced without an answer and without a check of its files");
            QVERIFY2(unclean.load() == 0, "the check after no answer was logged as a check after an unclean stop");   // [small-611]
        }
        QCOMPARE(readFile(r.inc + QStringLiteral("/Sample Show Notes/b.bin")), readFile(top + QStringLiteral("/b.bin")));
    }
};

QTEST_GUILESS_MAIN(TstEngineDelete)
#include "tst_engine_delete.moc"

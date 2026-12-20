// SPDX-License-Identifier: GPL-3.0-or-later
// [del-611] A delete whose file is in use: a torrent of several files (generated, invented names) is downloaded from a
// seed on 127.0.0.1 through the real BitTorrent plugin, and deleted (for good: nothing goes to the trash any more) while
// one of its incomplete files is held open (on Linux through the hook trash::g_seamHeld, as a file open without
// FILE_SHARE_DELETE; on Windows the file is really open so). What is proven here:
//   * the delete does not give up after one more try: the other files go at once, the one in use when it is freed, the
//     folders when they are empty; a file the user put there meanwhile stays; the outcome comes once, when it is done;
//   * [own2-612] a folder of it that another program has open (so that it cannot go now) goes by a later try;
//     [own3-613] after the tries of a session, at the next start (at most 3 starts, never through a link);
//   * [own3-613] the look at the records of files that may be gone leaves out what a delete is taking while it runs,
//     and looks at what it gave up for now;
//   * when it is given up for now, the outcome says so, and the incomplete file is never hashed or offered: while the
//     delete waits, after the next start, and after the delete was dropped by the 7-day rule;
//   * the next start takes it without a word once it is free; a quit in the middle does not wait for the tries;
//   * a withheld incomplete file gets its stamp when the torrent has left the session (a write between the removal
//     and that moment does not let it be shared), with Keep and with a delete;
//   * the same torrent added again while the delete waits owns the files: the delete ends, the files are shared when
//     the new download completes them;
//   * the owner's course of events (removed with its files while it downloads, a delete that fails): the incomplete file
//     is never offered;
//   * what the question of the Transfers page is told: files only (never a folder), and what they take on the disk.
// MX_DEL611_OLD: built against the code before [del-611] with only the hook trash::g_seamHeld added (no tuning of its
// own; the minute check waited for as it is).
#include <QtTest/QTest>

#include <atomic>
#include <climits>

#include <QtCore/QDateTime>
#include <QtCore/QDirIterator>
#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonDocument>
#include <QtCore/QMutex>
#include <QtCore/QProcess>
#include <QtCore/QScopeGuard>
#include <QtCore/QSemaphore>
#include <QtCore/QThread>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtTest/QSignalSpy>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/torrent_info.hpp>

#ifdef Q_OS_LINUX
#include <sys/mount.h>   // [del-611] otherDriveSamePlace
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "bt_node.h"
#include "core/engine/disposer.h"
#include "core/library.h"
#include "engine_env.h"
#include "mx/trash.h"
#include "torrent_files.h"

using namespace mx;
using namespace mx::etest;

namespace {

const QString kName = QStringLiteral("Sample Lecture Pack");
constexpr int kNotes = 12;
constexpr qint64 kBig = 48LL * 1024 * 1024;   // two sparse files of 48 MiB
constexpr int kPiece = 256 * 1024;

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(data);
}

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

QStringList filesOnly(const QStringList &entries)
{
    QStringList out;
    for (const QString &e : entries)
        if (!e.endsWith(QLatin1Char('/'))) out << e;
    return out;
}

QString seamEntries() { return QDir(trash::seamDir()).filePath(QStringLiteral("files")); }
int trashOps() { return int(QDir(seamEntries()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).size()); }

struct Fixture {
    QString seed;
    QByteArray tor;
    QString tid;
    int files = 0;
};

Fixture fixture()
{
    static Fixture f;
    if (!f.tid.isEmpty()) return f;
    const QString base = testRoot() + QStringLiteral("/delwait-fixture-v1");
    f.seed = base + QStringLiteral("/seed");
    const QString torPath = base + QStringLiteral("/pack.torrent");
    const QString top = f.seed + QLatin1Char('/') + kName;
    if (!QFileInfo::exists(torPath)) {
        QDir(base).removeRecursively();
        for (int k = 1; k <= kNotes; ++k)
            writeFile(QStringLiteral("%1/notes/Sample Lecture note %2.txt").arg(top).arg(k, 2, 10, QLatin1Char('0')), randomBytes(24 * 1024 + k * 97, 6100 + k));
        for (int k = 1; k <= 2; ++k) {
            QFile big(QStringLiteral("%1/Sample Lecture %2.bin").arg(top).arg(k, 2, 10, QLatin1Char('0')));
            if (!big.open(QIODevice::WriteOnly) || !big.resize(kBig)) qFatal("cannot make the sparse file");
        }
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

// the log lines of this run (every thread), to wait for what the engine says it did
QMutex g_logMutex;
QStringList g_log;
QtMessageHandler g_previous = nullptr;
void logHandler(QtMsgType t, const QMessageLogContext &c, const QString &m)
{
    {
        QMutexLocker l(&g_logMutex);
        g_log << m;
    }
    if (g_previous) g_previous(t, c, m);
}
int seen(const QString &needle)
{
    QMutexLocker l(&g_logMutex);
    int n = 0;
    for (const QString &m : std::as_const(g_log))
        if (m.contains(needle)) ++n;
    return n;
}

// [own3-613] records of withheld files on made-up drives (a noted root that is a folder of the test): the look's seam
// (engine::g_recordLookHook) plays a drive that answers slowly. Half of the files are there
QStringList writeRecords(const QString &root, const QString &drive, int n, QVariantList *files)
{
    QStringList paths;
    const QString dir = root + QStringLiteral("/") + drive + QStringLiteral("/Sample Course");
    QDir().mkpath(dir);
    for (int i = 0; i < n; ++i) {
        const QString p = dir + QStringLiteral("/Sample Lecture %1.bin").arg(i, 2, 10, QLatin1Char('0'));
        if (i % 2 == 0) writeFile(p, QByteArray(10, 'z'));
        *files << QVariantMap{{QStringLiteral("path"), p}, {QStringLiteral("size"), 10}, {QStringLiteral("mtime"), 1000},
                              {QStringLiteral("owner"), QStringLiteral("d000000000000000%1").arg(i % 10)},
                              {QStringLiteral("torrent"), QString(40, QLatin1Char('a'))},
                              {QStringLiteral("root"), root + QStringLiteral("/") + drive}};
        paths << p;
    }
    return paths;
}
void writeWithheld(const QString &root, const QVariantList &files)
{
    writeFile(root + QStringLiteral("/withheld-files.json"),
              QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 1}, {QStringLiteral("files"), files}}).toJson());
}
struct Looks {
    QMutex m;
    QList<QPair<qint64, QString>> at;   // when (ms since the start), which file
    int sweep = 0;
    QList<int> sweepOf;                 // the look each one belongs to
    QElapsedTimer t;
    void add(const QString &p)
    {
        QMutexLocker l(&m);
        at << qMakePair(t.elapsed(), p);
        sweepOf << sweep;
    }
    int count(const QString &under, qint64 from = 0, qint64 to = LLONG_MAX)
    {
        QMutexLocker l(&m);
        int n = 0;
        for (const auto &x : std::as_const(at))
            if (x.second.startsWith(under) && x.first >= from && x.first < to) ++n;
        return n;
    }
};

// a file in use: the seam refuses to delete it and a folder that holds it (and on Windows the file is open without
// FILE_SHARE_DELETE, which the delete meets itself)
std::atomic<bool> g_holding{false};
QString g_held;
struct Hold {
#ifdef Q_OS_WIN
    HANDLE h = INVALID_HANDLE_VALUE;
#endif
    void start(const QString &file)
    {
        g_held = QDir::cleanPath(file);
#ifdef Q_OS_WIN
        h = CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(file).utf16()), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) qWarning("cannot hold the file open: %lu", GetLastError());
#endif
        g_holding = true;
    }
    // [own2-612] a folder open as a listing of it is under wine, or a command prompt's current folder (without
    // FILE_SHARE_DELETE: it cannot go while open); Linux: the seam
    bool startFolder(const QString &dir)
    {
        g_held = QDir::cleanPath(dir);
#ifdef Q_OS_WIN
        h = CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(dir).utf16()), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            qWarning("cannot hold the folder open: %lu", GetLastError());
            return false;
        }
#endif
        g_holding = true;
        return true;
    }
    void release()
    {
        g_holding = false;
#ifdef Q_OS_WIN
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
#endif
    }
    ~Hold() { release(); }
};
QString seamHeld(const QString &path)
{
    if (!g_holding.load()) return {};
    const QString k = QDir::cleanPath(path);
#ifdef Q_OS_WIN
    if (g_held.startsWith(k + QLatin1Char('/'), Qt::CaseInsensitive)) return QStringLiteral("a file in it is in use (test)");
#else
    if (k == g_held) return QStringLiteral("in use (test, as Windows error 32)");
    if (g_held.startsWith(k + QLatin1Char('/'))) return QStringLiteral("a file in it is in use (test)");
#endif
    return {};
}

// every 20 ms: the file must be busy for the library and not listed by it; the first time it was not
struct NeverOffered : QObject {
    QTimer timer;
    Library *lib = nullptr;
    QString path;
    QString broken;
    NeverOffered(Library *l, const QString &p) : lib(l), path(QFileInfo(p).absoluteFilePath())
    {
        connect(&timer, &QTimer::timeout, this, [this] { look(); });
        timer.start(20);
    }
    void look()
    {
        if (!broken.isEmpty() || !lib || !QFileInfo::exists(path)) return;
        if (!lib->isBusy(path)) broken = QStringLiteral("not busy for the library at %1").arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
        for (const SharedFile &f : lib->files())
            if (QFileInfo(f.path).absoluteFilePath() == path) broken = QStringLiteral("listed by the library");
    }
};

struct Rig {
    explicit Rig(const QString &name, bool library = true)
        : f(fixture()), env(name, library), a(env.root + QStringLiteral("/nodeA")), b(env.root + QStringLiteral("/nodeB")),
          inc(env.root + QStringLiteral("/incoming")), top(inc + QLatin1Char('/') + kName),
          big1(top + QStringLiteral("/Sample Lecture 01.bin")), journal(env.root + QStringLiteral("/pending-deletes.json")),
          withheldFile(env.root + QStringLiteral("/withheld-files.json"))
    {
        env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
    }
    bool up(int downBps)
    {
        if (!a.start() || !b.start()) return false;
        QString err;
        a.be->addTorrent(QString(), f.tor, f.seed, false, {}, &err);
        if (!QTest::qWaitFor([&] { return a.be->snapshot(f.tid).finished; }, 120000)) return false;
        b.ctl->setRateLimits(downBps, 0);
        env.engineUp(b.be, b.plugin.get());
        QDir(seamEntries()).removeRecursively();   // nothing may come there
        return true;
    }
    QString magnet() const { return QStringLiteral("magnet:?xt=urn:btih:%1&dn=Sample%20Lecture%20Pack").arg(f.tid); }
    // added, with its file list and the first file on the disk (incomplete: 48 MiB at 1 MB/s)
    bool add()
    {
        id = env.engine->downloadUri(magnet());
        if (id.isEmpty() || !QTest::qWaitFor([&] { return b.be->torrents().contains(f.tid); }, 30000)) return false;
        b.ctl->addPeer(f.tid, a.endpoint());
        return QTest::qWaitFor([&] { return env.engine->transfer(id).files.size() == f.files && QFileInfo(big1).size() > 0; }, 60000);
    }
    void restart()
    {
        env.engineDown(true);
        env.engineUp(b.be, b.plugin.get());
    }
    bool waitLeft(int ms)
    {
        return QTest::qWaitFor([&] { return !b.be->torrents().contains(f.tid); }, ms);
    }
    QString withheldText() const { return QString::fromUtf8(readFile(withheldFile)); }
    // the stamp of a withheld path (-2: not withheld)
    qint64 withheldSize(const QString &path) const
    {
        const QVariantList l = QJsonDocument::fromJson(readFile(withheldFile)).toVariant().toMap().value(QStringLiteral("files")).toList();
        for (const QVariant &v : l)
            if (QFileInfo(v.toMap().value(QStringLiteral("path")).toString()).absoluteFilePath() == QFileInfo(path).absoluteFilePath())
                return v.toMap().value(QStringLiteral("size")).toLongLong();
        return -2;
    }

    Fixture f;
    Env env;
    BtNode a, b;
    QString inc, top, big1, journal, withheldFile, id;
};

#ifndef MX_DEL611_OLD
void shortTries(Rig &r)   // given up within a second
{
    r.env.tuning.deleteRetryMs = {100, 100, 100};
    r.env.tuning.withheldCheckMs = 200;
}
#else
void shortTries(Rig &) {}
#endif

// [del-611] from the review (rev-611, tst_rev611.cpp): helpers of its tests
bool listedByLibrary(Library *lib, const QString &path)
{
    const QString a = QFileInfo(path).absoluteFilePath();
    for (const SharedFile &f : lib->files())
        if (QFileInfo(f.path).absoluteFilePath() == a) return true;
    return false;
}
[[maybe_unused]] void moveTo(Rig &r, const QString &inc)   // (the mount rows: Linux only)
{
    r.inc = inc;
    r.top = inc + QLatin1Char('/') + kName;
    r.big1 = r.top + QStringLiteral("/Sample Lecture 01.bin");
    r.env.settings.setValue(QString(keys::transfers::IncomingDir), inc);
}
[[maybe_unused]] int sh(const QString &cmd)
{
    return QProcess::execute(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), cmd});
}

} // namespace

class TstEngineDeleteWait : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        registerMetaTypes();
        QVERIFY2(trash::redirected(), "MX_OS_ROOT must be set: the trash seam, never the real trash");
        trash::g_seamHeld = seamHeld;   // (the old code's build gets this test seam alone)
        g_previous = qInstallMessageHandler(logHandler);
        const Fixture f = fixture();
        qInfo("fixture: %d files, torrent %s", f.files, qPrintable(f.tid.left(8)));
    }
    void cleanupTestCase() { qInstallMessageHandler(g_previous); }
    void init()
    {
        QMutexLocker l(&g_logMutex);
        g_log.clear();
        g_holding = false;
    }

    // the file in use goes when it is freed; every other file goes at once, the folders when they are empty; the outcome
    // comes once, at the end; nothing goes to the trash
    void heldFileGoesWhenFreed()
    {
        Rig r(QStringLiteral("delwait-freed"));
        QVERIFY(r.up(1000 * 1000));
        QVERIFY2(r.add(), "no file list or no file on the disk in 60 s");
        NeverOffered watch(r.env.library.get(), r.big1);
        Hold hold;
        hold.start(r.big1);
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        // old code: its outcome after one more try
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("tried again in")) >= 2 || !deleted.isEmpty(); }, 60000), "no try failed");
        QVERIFY2(deleted.isEmpty(), qPrintable(QStringLiteral("the outcome came while the file was in use: failed ")
                                               + (deleted.isEmpty() ? QString() : deleted.first().at(4).toStringList().join(QStringLiteral(", ")))));
        // every other file went at the first try, the one in use stays
        const QString heldName = QFileInfo(r.big1).fileName();
        QVERIFY2(QTest::qWaitFor([&] { return filesOnly(entriesUnder(r.top)) == QStringList{heldName}; }, 40000),
                 qPrintable(QStringLiteral("left: ") + entriesUnder(r.top).join(QStringLiteral(", "))));
        QVERIFY2(deleted.isEmpty(), "the outcome came while the file was in use");
        hold.release();
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 120000), "no outcome after the file was freed");
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(r.journal); }, 10000), "the delete is still written down");
        QTest::qWait(300);
        qInfo("tries that failed: %d; trash entries: %d", seen(QStringLiteral("tried again in")), trashOps());
        QCOMPARE(deleted.size(), 1);
        QVERIFY2(deleted.first().at(4).toStringList().isEmpty(), qPrintable(deleted.first().at(4).toStringList().join(QStringLiteral(", "))));
        QVERIFY(deleted.first().at(3).toStringList().contains(QDir::cleanPath(r.big1)));   // deleted for good, by itself
        QCOMPARE(trashOps(), 0);
        QVERIFY2(entriesUnder(r.inc).isEmpty(), qPrintable(QStringLiteral("left: ") + entriesUnder(r.inc).join(QStringLiteral(", "))));
        QVERIFY2(watch.broken.isEmpty(), qPrintable(watch.broken));
        QCOMPARE(r.withheldSize(r.big1), qint64(-2));   // gone: not withheld any more
    }

    // [own2-612] a folder of the delete that another program has open so that it cannot go now (wine: a listing of it,
    // also OctoMX's own look at withheld files, sweepRecords(); Windows: a command prompt in it): its files go at once,
    // the folder by a later try once it is freed, and the delete stays written down until then. Before, it stayed
    // without a word, and so did every folder above it (the gate's quitBeforeTorrentLeft under wine: 47 of 49)
    void heldFolderGoesWhenFreed()
    {
        Rig r(QStringLiteral("delwait-folder"));
        QVERIFY(r.up(1000 * 1000));
        QVERIFY2(r.add(), "no file list or no file on the disk in 60 s");
        Hold hold;
        QVERIFY(hold.startFolder(r.top));
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 60000), "no outcome");
        QTest::qWait(300);
        QVERIFY2(filesOnly(entriesUnder(r.top)).isEmpty(), qPrintable(QStringLiteral("left: ") + entriesUnder(r.top).join(QStringLiteral(", "))));
        QVERIFY(QFileInfo(r.top).isDir());   // held: it cannot go yet
        QVERIFY2(seen(QStringLiteral("removed later")) >= 1, "the folder that is open elsewhere is not tried again");
        QVERIFY2(QFileInfo::exists(r.journal), "the delete is not written down while its folder waits");
        hold.release();
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(r.journal); }, 30000), "the delete is still written down");
        QTest::qWait(300);
        QVERIFY2(entriesUnder(r.inc).isEmpty(), qPrintable(QStringLiteral("left: ") + entriesUnder(r.inc).join(QStringLiteral(", "))));
        QVERIFY(seen(QStringLiteral("removed the folders of")) >= 1);
        QCOMPARE(deleted.size(), 1);   // the outcome once, at the first pass (nothing failed)
        QVERIFY2(deleted.first().at(4).toStringList().isEmpty(), qPrintable(deleted.first().at(4).toStringList().join(QStringLiteral(", "))));
    }

    // [rev2 own3-613] review row: after the tries of the session a folder of the delete is still held; the folders-only
    // entry waits for the next start. A file the user puts into that folder meanwhile: is it shared?
    void rev2HeldFolderUserFile()
    {
        Rig r(QStringLiteral("delwait-rev2-userfile"));
        shortTries(r);
        QVERIFY(r.up(1000 * 1000));
        QVERIFY2(r.add(), "no file list or no file on the disk in 60 s");
        Hold hold;
        QVERIFY(hold.startFolder(r.top));
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("empty folders of it stay")) >= 1; }, 60000), "no outcome");
        QTest::qWait(500);
        const QString mine = r.top + QStringLiteral("/My Own Copy.bin");
        writeFile(mine, randomBytes(300 * 1000, 77));
        const QString abs = QFileInfo(mine).absoluteFilePath();
        QElapsedTimer t;
        t.start();
        bool listed = false;
        while (t.elapsed() < 20000 && !listed) {
            listed = listedByLibrary(r.env.library.get(), abs);
            QTest::qWait(100);
        }
        qInfo("the user's file in the held folder: busy %d, listed %d after %lld ms; journal %d", int(r.env.library->isBusy(abs)), int(listed),
              t.elapsed(), int(QFileInfo::exists(r.journal)));
        QVERIFY2(listed, "the user's file in the folder was not shared within 20 s");
        hold.release();
    }

    // [rev2 own3-613] review row: the folder of a folders-only entry, re-created by the user before the next start:
    // filled, it stays with its file; empty, it goes
    void rev2RecreatedFolder_data()
    {
        QTest::addColumn<bool>("filled");
        QTest::newRow("filled") << true;
        QTest::newRow("empty") << false;
    }
    void rev2RecreatedFolder()
    {
        QFETCH(bool, filled);
        Rig r(QStringLiteral("delwait-rev2-recreated-%1").arg(filled ? 1 : 0));
        shortTries(r);
        QVERIFY(r.up(1000 * 1000));
        QVERIFY2(r.add(), "no file list or no file on the disk in 60 s");
        Hold hold;
        QVERIFY(hold.startFolder(r.top));
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("tried again at the next start")) >= 1; }, 60000), "not put off");
        QTest::qWait(300);
        QVERIFY(QFileInfo::exists(r.journal));
        hold.release();
        r.env.engineDown(true);
        QVERIFY(QDir(r.top).removeRecursively());
        QVERIFY(QDir().mkpath(r.top));
        const QString mine = r.top + QStringLiteral("/Sample Lecture 01.bin");   // the same name as the torrent's first file
        if (filled) writeFile(mine, QByteArrayLiteral("the user's own notes"));
        r.env.engineUp(r.b.be, r.b.plugin.get());
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(r.journal); }, 30000), "still written down");
        QTest::qWait(500);
        qInfo("folder there %d, file there %d", int(QFileInfo(r.top).isDir()), int(QFileInfo::exists(mine)));
        if (filled) {
            QVERIFY(QFileInfo(r.top).isDir());
            QCOMPARE(readFile(mine), QByteArrayLiteral("the user's own notes"));
            // [own3-613] the user's file under a removed name does not keep the entry: one try at this start, nothing
            // said to be removed
            QCOMPARE(seen(QStringLiteral("trying again the empty folders of")), 1);
            QCOMPARE(seen(QStringLiteral("removed the folders of")), 0);
        } else {
            QVERIFY(!QFileInfo::exists(r.top));
        }
    }

    // [own3-613] a folder still held after the tries of the session stays written down: the next start removes it once
    // it is free. Before, the entry was dropped and the folder stayed for good
    void heldFolderNextStart()
    {
        Rig r(QStringLiteral("delwait-folder-start"));
        shortTries(r);
        QVERIFY(r.up(1000 * 1000));
        QVERIFY2(r.add(), "no file list or no file on the disk in 60 s");
        Hold hold;
        QVERIFY(hold.startFolder(r.top));
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("tried again at the next start")) >= 1
                                              || (!deleted.isEmpty() && !QFileInfo::exists(r.journal)); }, 60000), "no outcome");
        QTest::qWait(500);
        QVERIFY2(filesOnly(entriesUnder(r.top)).isEmpty(), qPrintable(QStringLiteral("left: ") + entriesUnder(r.top).join(QStringLiteral(", "))));
        QVERIFY(QFileInfo(r.top).isDir());
        QVERIFY2(QFileInfo::exists(r.journal), "not written down: the folder stays for good");
        hold.release();
        r.restart();
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(r.journal); }, 30000), "still written down");
        QTest::qWait(300);
        QVERIFY2(entriesUnder(r.inc).isEmpty(), qPrintable(QStringLiteral("left: ") + entriesUnder(r.inc).join(QStringLiteral(", "))));
        QVERIFY(seen(QStringLiteral("trying again the empty folders of")) >= 1);
        QCOMPARE(deleted.size(), 1);
    }

    // [own3-613] it ends: a folder held at every start is tried at 3 starts, then the entry goes with a line and the
    // folder stays (also once it is free)
    void heldFolderEnds()
    {
        Rig r(QStringLiteral("delwait-folder-ends"));
        shortTries(r);
        QVERIFY(r.up(1000 * 1000));
        QVERIFY2(r.add(), "no file list or no file on the disk in 60 s");
        Hold hold;
        QVERIFY(hold.startFolder(r.top));
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        const QString later = QStringLiteral("tried again at the next start");
        QVERIFY2(QTest::qWaitFor([&] { return seen(later) >= 1; }, 60000), "not put off to the next start");
        for (int start = 1; start <= 3; ++start) {
            QVERIFY2(QFileInfo::exists(r.journal), qPrintable(QStringLiteral("not written down before start %1").arg(start)));
            r.restart();
            QVERIFY2(QTest::qWaitFor([&] { return seen(later) >= start + 1; }, 30000), qPrintable(QStringLiteral("start %1 did not try").arg(start)));
            QTest::qWait(200);
        }
        QVERIFY(QFileInfo::exists(r.journal));
        r.restart();
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("still held after 3 starts")) >= 1; }, 30000), "it did not end");
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(r.journal); }, 10000), "still written down");
        hold.release();
        r.restart();
        QTest::qWait(1500);
        QVERIFY(QFileInfo(r.top).isDir());   // not tried again
        QCOMPARE(seen(QStringLiteral("trying again the empty folders of")), 3);
    }

    // [own3-613] the next start never removes a folder through a link: the download's folder was moved away and a link put
    // in its place, an empty folder of the same name is in the folder it points to
    void heldFolderNotThroughLink()
    {
#ifdef Q_OS_WIN
        QSKIP("QFile::link makes a shortcut on Windows, no folder link");
#else
        Rig r(QStringLiteral("delwait-folder-link"));
        shortTries(r);
        QVERIFY(r.up(1000 * 1000));
        QVERIFY2(r.add(), "no file list or no file on the disk in 60 s");
        const QString notes = r.top + QStringLiteral("/notes");
        QVERIFY(QTest::qWaitFor([&] { return QFileInfo(notes).isDir(); }, 30000));
        Hold hold;
        QVERIFY(hold.startFolder(notes));
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("tried again at the next start")) >= 1; }, 60000), "not put off to the next start");
        QTest::qWait(300);
        QVERIFY(QFileInfo::exists(r.journal));
        hold.release();
        r.env.engineDown(true);
        const QString elsewhere = r.env.root + QStringLiteral("/elsewhere/Sample Lecture Pack");
        QVERIFY(QDir().mkpath(QFileInfo(elsewhere).absolutePath()));
        QVERIFY(QDir().rename(r.top, elsewhere));
        QVERIFY(QFile::link(elsewhere, r.top));
        QVERIFY(QFileInfo(r.top + QStringLiteral("/notes")).isDir());   // through the link
        r.env.engineUp(r.b.be, r.b.plugin.get());
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(r.journal); }, 30000), "still written down");
        QTest::qWait(300);
        QVERIFY(seen(QStringLiteral("trying again the empty folders of")) >= 1);
        QVERIFY2(QFileInfo(elsewhere + QStringLiteral("/notes")).isDir(), "a folder was removed through the link");
        QVERIFY(QFileInfo(r.top).isSymLink());
#endif
    }

    // [own3-613] the look at the records of files that may be gone leaves out the files a delete is taking while it runs
    // and looks at the one it gave up for now
    void sweepAfterDeleteGivesUp()
    {
        Rig r(QStringLiteral("delwait-sweep"));
        r.env.tuning.deleteRetryMs = {1500, 1500};   // about 3 s of tries: the look comes every second meanwhile
        r.env.tuning.withheldCheckMs = 200;
        r.env.tuning.recordSweepMs = 300;
        QVERIFY(r.up(1000 * 1000));
        QVERIFY2(r.add(), "no file list or no file on the disk in 60 s");
        const QString gaveUp = QStringLiteral("they stay hidden and are tried again at the next start");
        int whileTrying = 0, after = 0;
        const QString held = QDir::cleanPath(r.big1);
        engine::g_recordSweepHook = [&](const QStringList &paths) {
            for (const QString &p : paths)
                if (QDir::cleanPath(p).compare(held, Qt::CaseInsensitive) == 0) ++(seen(gaveUp) > 0 ? after : whileTrying);
        };
        const auto unhook = qScopeGuard([] { engine::g_recordSweepHook = nullptr; });
        Hold hold;
        hold.start(r.big1);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return seen(gaveUp) >= 1; }, 60000), "not given up");
        QVERIFY2(QTest::qWaitFor([&] { return after >= 1; }, 10000), "the file given up for now is not looked at");
        qInfo("asked about the file in use: %d times while it was tried, %d after", whileTrying, after);
        QCOMPARE(whileTrying, 0);
        hold.release();
    }

    // [own3-613] a drive that answers slowly: the rest of its records waits (not looked at, nothing of them ends) while
    // the other drive's records are looked at in each look; it is asked again only after the back-off. Before, every
    // look asked each of its records (a share that is gone: one wait of the system per record, every 10 minutes)
    void sweepSlowDriveLeftForLater()
    {
        Env env(QStringLiteral("delwait-slowdrive"), true);
        QVariantList files;
        const QStringList slow = writeRecords(env.root, QStringLiteral("drive-slow"), 3, &files);
        const QStringList fast = writeRecords(env.root, QStringLiteral("drive-fast"), 4, &files);
        writeWithheld(env.root, files);
        env.tuning.recordSweepMs = 300;
        env.tuning.recordSlowMs = 400;
        env.tuning.recordBackoffMs = 5000;
        const QString slowDir = env.root + QStringLiteral("/drive-slow/");
        const QString fastDir = env.root + QStringLiteral("/drive-fast/");
        Looks looks;
        looks.t.start();
        engine::g_recordLookHook = [&](const QString &path) {
            looks.add(path);
            if (path.startsWith(slowDir)) QThread::msleep(1000);
        };
        const auto unhook = qScopeGuard([] { engine::g_recordLookHook = nullptr; });
        env.engineUp();
        QVERIFY2(QTest::qWaitFor([&] { return looks.count(slowDir) >= 1; }, 10000), "the slow drive is not looked at");
        qint64 first = 0;
        {
            QMutexLocker l(&looks.m);
            for (const auto &x : std::as_const(looks.at))
                if (x.second.startsWith(slowDir)) { first = x.first; break; }
        }
        QTest::qWait(int(first + 4000 - looks.t.elapsed()));   // inside the back-off (5 s from its answer)
        const int slowIn = looks.count(slowDir), fastIn = looks.count(fastDir);
        QVERIFY2(QTest::qWaitFor([&] { return looks.count(slowDir) >= 2; }, 10000), "the slow drive is not asked again after its back-off");
        qint64 second = 0;
        {
            QMutexLocker l(&looks.m);
            int k = 0;
            for (const auto &x : std::as_const(looks.at))
                if (x.second.startsWith(slowDir) && ++k == 2) { second = x.first; break; }
        }
        QTest::qWait(2000);
        const int slowAfter = looks.count(slowDir, second);
        engine::g_recordLookHook = nullptr;
        env.engineDown(true);
        qInfo("slow drive: asked %d times in the first 4 s, again after %lld ms (%d then); the other drive: %d looks",
              slowIn, second - first, slowAfter, fastIn);
        QCOMPARE(slowIn, 1);
        QVERIFY2(fastIn >= 2 * fast.size(), "the other drive's records were not looked at meanwhile");
        QVERIFY(second - first >= 5000);
        QCOMPARE(slowAfter, 1);
        QVERIFY(seen(QStringLiteral("a drive answered slowly")) >= 2);
        // nothing of the slow drive ended: every record is still there
        const QByteArray json = readFile(env.root + QStringLiteral("/withheld-files.json"));
        for (const QString &x : slow + fast) QVERIFY2(json.contains(x.toUtf8()), qPrintable(x));
    }

    // [own3-613] a look ends after its time budget; the next one starts with the records it did not reach, so that every
    // record is looked at in turn. Before, one look took them all, however long
    void sweepBudgetGoesOn()
    {
        Env env(QStringLiteral("delwait-budget"), true);
        QVariantList files;
        const QStringList all = writeRecords(env.root, QStringLiteral("drive-one"), 8, &files);
        writeWithheld(env.root, files);
        env.tuning.recordSweepMs = 300;
        env.tuning.recordSlowMs = 5000;    // no drive is slow here
        env.tuning.recordBudgetMs = 1000;  // four records of 300 ms
        Looks looks;
        looks.t.start();
        engine::g_recordSweepHook = [&](const QStringList &) {
            QMutexLocker l(&looks.m);
            ++looks.sweep;
        };
        engine::g_recordLookHook = [&](const QString &path) {
            looks.add(path);
            QThread::msleep(300);
        };
        const auto unhook = qScopeGuard([] {
            engine::g_recordLookHook = nullptr;
            engine::g_recordSweepHook = nullptr;
        });
        env.engineUp();
        QVERIFY2(QTest::qWaitFor([&] { QMutexLocker l(&looks.m); return looks.at.size() >= 16; }, 30000), "fewer looks than asked");
        engine::g_recordLookHook = nullptr;
        engine::g_recordSweepHook = nullptr;
        env.engineDown(true);
        QHash<int, int> perSweep;
        QStringList firstRound;
        for (int i = 0; i < looks.at.size(); ++i) {
            ++perSweep[looks.sweepOf.at(i)];
            if (firstRound.size() < all.size()) {
                QVERIFY2(!firstRound.contains(looks.at.at(i).second), "a record looked at twice before every other one was");
                firstRound << looks.at.at(i).second;
            }
        }
        int most = 0;
        for (int n : std::as_const(perSweep)) most = qMax(most, n);
        qInfo("%lld looks in %lld looks of the records, at most %d in one", qint64(looks.at.size()), qint64(perSweep.size()), most);
        QVERIFY2(most <= 5, "a look went on after its time budget");
        QCOMPARE(firstRound.size(), all.size());
        QVERIFY(seen(QStringLiteral("left for a later look")) >= 1);
    }

    // [own3-613] a look that waits for a drive that does not answer: the update's wait for the shared pool ends at once
    // (the look is not on it), and the end of the engine waits for it only briefly; the look ends later without harm and
    // its result goes nowhere. Before, the shared pool held the look: the update's wait ran into its limit
    void sweepBlockedQuitAndUpdate()
    {
        Env env(QStringLiteral("delwait-blocked"), true);
        QVariantList files;
        writeRecords(env.root, QStringLiteral("drive-gone"), 2, &files);
        writeRecords(env.root, QStringLiteral("drive-here"), 2, &files);
        writeWithheld(env.root, files);
        env.tuning.recordSweepMs = 300;
        const QString goneDir = env.root + QStringLiteral("/drive-gone/");
        QSemaphore release;
        std::atomic<int> in{0}, out{0};
        engine::g_recordLookHook = [&](const QString &path) {
            if (!path.startsWith(goneDir)) return;
            ++in;
            (void)release.tryAcquire(1, 60000);   // a share that answers after the system's wait
            ++out;
        };
        const auto unhook = qScopeGuard([&] {
            release.release(10);
            (void)QTest::qWaitFor([&] { return out.load() == in.load(); }, 60000);
            engine::g_recordLookHook = nullptr;
        });
        env.engineUp();
        QVERIFY2(QTest::qWaitFor([&] { return in.load() >= 1; }, 10000), "the look did not reach the drive");
        QElapsedTimer t;
        t.start();
        const bool poolFree = QThreadPool::globalInstance()->waitForDone(3000);   // as UpdateController::finishOnExit
        const qint64 poolMs = t.elapsed();
        t.restart();
        env.engineDown(true);
        const qint64 downMs = t.elapsed();
        t.restart();
        const bool poolFreeAfter = QThreadPool::globalInstance()->waitForDone(3000);
        qInfo("with a look waiting for a drive: the shared pool free %d in %lld ms, the engine ended in %lld ms, the pool free %d after",
              int(poolFree), poolMs, downMs, int(poolFreeAfter));
        QVERIFY2(poolFree, "the update's wait for the shared pool waits for the look");
        QVERIFY(poolFreeAfter);
        QVERIFY2(downMs < 5000, "the end of the engine waited for the look");
        QCOMPARE(seen(QStringLiteral("still waits for a drive")), 1);
        // the drive answers: the look stops before its next record, nothing reaches an engine
        release.release(10);
        QVERIFY(QTest::qWaitFor([&] { return out.load() == in.load(); }, 10000));
        QTest::qWait(500);
        QCOMPARE(in.load(), 1);
        // a new engine looks as before
        engine::g_recordLookHook = nullptr;
        int sweeps = 0;
        engine::g_recordSweepHook = [&](const QStringList &) { ++sweeps; };
        const auto unhook2 = qScopeGuard([] { engine::g_recordSweepHook = nullptr; });
        env.engineUp();
        QVERIFY(QTest::qWaitFor([&] { return sweeps >= 2; }, 10000));
        env.engineDown(true);
    }

    // a file the user puts into the folder while the delete waits stays (and its folder with it); the rest goes
    void userFileStays()
    {
        Rig r(QStringLiteral("delwait-user"));
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        Hold hold;
        hold.start(r.big1);
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("tried again in")) >= 1 || !deleted.isEmpty(); }, 60000), "no try failed");
        const QString mine = r.top + QStringLiteral("/my own notes.txt");
        const QByteArray data = randomBytes(5000, 77);
        writeFile(mine, data);
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("tried again in")) >= 2 || !deleted.isEmpty(); }, 60000), "no second try");
        QVERIFY2(deleted.isEmpty(), "the outcome came while the file was in use");
        hold.release();
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 120000), "no outcome after the file was freed");
        QVERIFY(QTest::qWaitFor([&] { return !QFileInfo::exists(r.journal); }, 10000));
        QTest::qWait(300);
        QVERIFY2(deleted.first().at(4).toStringList().isEmpty(), qPrintable(deleted.first().at(4).toStringList().join(QStringLiteral(", "))));
        QCOMPARE(readFile(mine), data);
        QCOMPARE(filesOnly(entriesUnder(r.inc)), QStringList{kName + QStringLiteral("/my own notes.txt")});
    }

    // given up for now: the outcome names the file and says that OctoMX tries again; the incomplete file is never
    // hashed or offered, also after a start that cannot take it either; the start after it was freed takes it quietly
    void givenUpThenNextStart()
    {
        Rig r(QStringLiteral("delwait-later"));
        shortTries(r);
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        auto watch = std::make_unique<NeverOffered>(r.env.library.get(), r.big1);
        Hold hold;
        hold.start(r.big1);
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 60000), "no outcome");
        const QStringList failed = deleted.first().at(4).toStringList(), errors = deleted.first().at(5).toStringList();
        qInfo("outcome: failed %s; %s", qPrintable(failed.join(QStringLiteral(", "))), qPrintable(errors.value(0)));
        QCOMPARE(failed, QStringList{QDir::cleanPath(r.big1)});
        QVERIFY2(errors.value(0).contains(QLatin1String("tries again")), qPrintable(errors.value(0)));
        QCOMPARE(filesOnly(entriesUnder(r.top)), QStringList{QFileInfo(r.big1).fileName()});
        QVERIFY2(QFileInfo::exists(r.journal), "not written down for the next start");
        QVERIFY2(r.withheldSize(r.big1) >= 0, qPrintable(r.withheldText()));
        QTest::qWait(1500);   // a window: the minute check (200 ms here) and the library's look must not offer it
        QVERIFY2(watch->broken.isEmpty(), qPrintable(watch->broken));
        // a start while it is still in use: tried again, given up again, without a word
        const int givenUp = seen(QStringLiteral("tried again at the next start"));
        r.restart();
        QSignalSpy deleted2(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("tried again at the next start")) > givenUp; }, 30000), "not tried at the start");
        QTest::qWait(1000);
        QVERIFY2(watch->broken.isEmpty(), qPrintable(watch->broken));
        QVERIFY(QFileInfo::exists(r.big1));
        QVERIFY(deleted2.isEmpty());
        // freed, then a start: it goes without a word, and the folder with it
        r.env.engineDown(true);
        hold.release();
        r.env.engineUp(r.b.be, r.b.plugin.get());
        QSignalSpy deleted3(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(r.journal) && !QFileInfo::exists(r.big1); }, 30000), "not taken at the start");
        QTest::qWait(300);
        QVERIFY(deleted3.isEmpty());
        QVERIFY2(entriesUnder(r.inc).isEmpty(), qPrintable(QStringLiteral("left: ") + entriesUnder(r.inc).join(QStringLiteral(", "))));
        QCOMPARE(r.withheldSize(r.big1), qint64(-2));
    }

    // the 7-day rule drops the delete: the incomplete file stays withheld (never hashed or offered)
    void droppedStaysWithheld()
    {
        Rig r(QStringLiteral("delwait-dropped"));
        shortTries(r);
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        NeverOffered watch(r.env.library.get(), r.big1);
        Hold hold;
        hold.start(r.big1);
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 60000), "no outcome");
        r.env.engineDown(true);
        hold.release();
        QVERIFY2(QFileInfo::exists(r.journal), "not written down");
        QVariantMap root = QJsonDocument::fromJson(readFile(r.journal)).toVariant().toMap();
        QVariantList l = root.value(QStringLiteral("deletes")).toList();
        QVERIFY(!l.isEmpty());
        for (QVariant &v : l) {
            QVariantMap m = v.toMap();
            m.insert(QStringLiteral("at"), QDateTime::currentMSecsSinceEpoch() - 8LL * 24 * 3600 * 1000);
            v = m;
        }
        root.insert(QStringLiteral("deletes"), l);
        writeFile(r.journal, QJsonDocument::fromVariant(root).toJson());
        r.env.engineUp(r.b.be, r.b.plugin.get());
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("older than 7 days")) > 0; }, 10000), "not dropped");
        QTest::qWait(1500);   // a window: the minute check (200 ms here) and the library's look must not offer it
        QVERIFY(QFileInfo::exists(r.big1));
        QVERIFY2(watch.broken.isEmpty(), qPrintable(watch.broken));
        QVERIFY2(r.withheldSize(r.big1) >= 0, qPrintable(r.withheldText()));
    }

    // a write between the removal and the torrent's leaving (libtorrent's last writes) does not let the file be shared:
    // its stamp is taken when the torrent has left. The engine hears of that 3 s late here (the test seam)
    void stampAfterLeave_data()
    {
        QTest::addColumn<bool>("keep");
        QTest::newRow("keep") << true;
        QTest::newRow("delete") << false;
    }
    void stampAfterLeave()
    {
        QFETCH(bool, keep);
        Rig r(QStringLiteral("delwait-stamp-%1").arg(keep ? 1 : 0));
        shortTries(r);
        r.env.tuning.removeEventDelayMs = 3000;
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        NeverOffered watch(r.env.library.get(), r.big1);
        Hold hold;
        if (!keep) hold.start(r.big1);
        r.env.engine->removeDownload(r.id, keep ? FileRemoval::Keep : FileRemoval::Delete);
        QVERIFY(r.waitLeft(10000));
        {   // what libtorrent's flush may do before its torrent_removed_alert
            QFile f(r.big1);
            QVERIFY(f.open(QIODevice::ReadWrite));
            f.seek(f.size());
            f.write(QByteArray(4096, 'x'));
        }
        const qint64 written = QFileInfo(r.big1).size();
#ifdef MX_DEL611_OLD
        (void)QTest::qWaitFor([&] { return seen(QStringLiteral("as it left the session")) > 0; }, 6000);   // the old code writes no such line
        QTest::qWait(65000);   // the old minute check
#else
        // [own3-613] the engine's word that the torrent left (3 s late here; under wine and load libtorrent's removal itself
        // may take seconds): waited for, not a fixed time
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("as it left the session")) > 0; }, 60000), "the torrent did not leave");
        QTest::qWait(1500);    // a window: the checks (200 ms here) must not let it be shared
#endif
        // [own3-613] the stamp is the file as libtorrent left it: its last writes may land after the test's (a block further
        // in makes it longer: wine), so not the size read above but the file now; and never one before the test's write
        const qint64 size = QFileInfo(r.big1).size();
        qInfo("after the test's write %lld bytes, when the torrent had left %lld", written, size);
        QVERIFY(size >= written);
        QVERIFY2(watch.broken.isEmpty(), qPrintable(watch.broken));
        QCOMPARE(r.withheldSize(r.big1), size);
        hold.release();
    }

    // the same torrent added again while its delete waits (in this session, after a restart): the new download owns
    // the files, the delete ends and takes nothing, and what the new download completes is shared
    void sameTorrentAgain_data()
    {
        QTest::addColumn<bool>("restart");
        QTest::newRow("this session") << false;
        QTest::newRow("after a restart") << true;
    }
    void sameTorrentAgain()
    {
        QFETCH(bool, restart);
        Rig r(QStringLiteral("delwait-again-%1").arg(restart ? 1 : 0));
        shortTries(r);
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        Hold hold;
        hold.start(r.big1);
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 60000), "no outcome");
        if (restart) r.restart();
        r.b.ctl->setRateLimits(0, 0);
        const QString id2 = r.env.engine->downloadUri(r.magnet());
        QVERIFY(!id2.isEmpty());
        QVERIFY(QTest::qWaitFor([&] { return r.b.be->torrents().contains(r.f.tid); }, 30000));
        r.b.ctl->addPeer(r.f.tid, r.a.endpoint());
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(r.journal); }, 30000), "the waiting delete did not end");
        hold.release();
        QVERIFY2(r.env.waitDone(id2, 180000), "the download did not complete");
        const QString big = QFileInfo(r.big1).absoluteFilePath();
        QVERIFY2(QTest::qWaitFor([&] {
                     if (r.env.library->isBusy(big)) return false;
                     for (const SharedFile &f : r.env.library->files())
                         if (QFileInfo(f.path).absoluteFilePath() == big) return true;
                     return false;
                 }, 120000),
                 "the completed file is not shared");
        QCOMPARE(r.withheldSize(r.big1), qint64(-2));
        QCOMPARE(QFileInfo(r.big1).size(), kBig);
    }

    // a quit while the tries go on is not held by them; the delete is written down and the incomplete file withheld;
    // the next start takes it
    void quitDuringTries()
    {
        Rig r(QStringLiteral("delwait-quit"));
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        Hold hold;
        hold.start(r.big1);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("tried again in")) >= 1; }, 60000), "no try failed");
        QElapsedTimer t;
        t.start();
        r.env.engineDown(true);
        const qint64 downMs = t.elapsed();
        qInfo("closed in %lld ms", downMs);
        QVERIFY2(downMs < 5000, "the quit waited for the tries");
        QVERIFY2(QFileInfo::exists(r.journal), "the delete was not written down");
        QVERIFY2(r.withheldSize(r.big1) != -2, qPrintable(QStringLiteral("the incomplete file is not withheld: ") + r.withheldText()));
        hold.release();
        r.env.engineUp(r.b.be, r.b.plugin.get());
        QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(r.journal) && !QFileInfo::exists(r.top); }, 30000),
                 qPrintable(QStringLiteral("left: ") + entriesUnder(r.inc).join(QStringLiteral(", "))));
        QCOMPARE(r.withheldSize(r.big1), qint64(-2));
    }

    // The owner's course of events (6.10, Windows 11): a torrent of large files removed with its files while it
    // downloads, into the shared incoming folder; its delete fails (6.10: the Recycle Bin refused the folder as too big,
    // "Unspecified error"; here a file of it stays in use through every try). 6.10 tried once more after 2 s, gave up, and
    // the library hashed and offered the incomplete files (25 s later in the owner's log). Now the incomplete file is
    // never offered: while the tries go on, when they are given up, and in the 30 s after
    void ownersCourse()
    {
        Rig r(QStringLiteral("delwait-owner"));
        shortTries(r);
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        NeverOffered watch(r.env.library.get(), r.big1);
        Hold hold;
        hold.start(r.big1);
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 60000), "no outcome");
        qInfo("outcome: failed %s; %s", qPrintable(deleted.first().at(4).toStringList().join(QStringLiteral(", "))),
              qPrintable(deleted.first().at(5).toStringList().value(0)));
        QTest::qWait(30000);   // the library's look and hashing
        QVERIFY(QFileInfo::exists(r.big1));
        QVERIFY2(watch.broken.isEmpty(), qPrintable(watch.broken));
        QVERIFY2(r.withheldSize(r.big1) >= 0, qPrintable(r.withheldText()));
        QCOMPARE(trashOps(), 0);
    }

    // what the question of the Transfers page is told before anything happens: the files one by one (never the
    // torrent's folder as one), and what they take on the disk
    void diskInfoForTheQuestion()
    {
        Rig r(QStringLiteral("delwait-info"));
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(r.id).done > 2 * 1024 * 1024; }, 60000), "nothing received");
        // [own2-612] the download goes on while it is looked at: what its files take grows between two looks, under wine
        // by many MiB at once (GetCompressedFileSizeW gives a file's length there, and a block written far into a file
        // makes it that long: the gate's 4 MiB failed so). Each look is compared with the files' sizes taken right
        // before and right after it
        // (and a file of the torrent can appear between two looks: on the x86_64 Mac of the 6.12 run the second list
        // was longer. A later look holds every path of an earlier one)
        const auto holdsAll = [](const QStringList &later, const QStringList &earlier) {
            for (const QString &p : earlier)
                if (!later.contains(p)) return false;
            return true;
        };
        const DownloadDiskInfo first = r.env.engine->diskInfo(r.id);
#ifndef MX_DEL611_OLD
        const auto allocatedNow = [](const QStringList &paths) {
            qint64 n = 0;
            for (const QString &p : paths) n += trash::allocatedSize(p);
            return n;
        };
        const qint64 beforeDi = allocatedNow(first.paths);
#endif
        const DownloadDiskInfo di = r.env.engine->diskInfo(r.id);
        qint64 apparent = 0;
        for (const QString &p : di.paths) apparent += QFileInfo(p).size();
        qInfo("%lld paths, %lld bytes, apparent %lld", qint64(di.paths.size()), di.bytes, apparent);
        QVERIFY(!di.paths.isEmpty());
        QVERIFY2(holdsAll(di.paths, first.paths), qPrintable(di.paths.join(QLatin1Char('\n'))));
        for (const QString &p : di.paths) QVERIFY2(!QFileInfo(p).isDir(), qPrintable(QStringLiteral("a folder: ") + p));
        QVERIFY(di.paths.contains(QDir::cleanPath(r.big1)));
#ifndef MX_DEL611_OLD
        const qint64 allocated = allocatedNow(di.paths);
        // what the files take now (a torrent's files are allocated in full when "preallocate" is on, the default; a
        // sparse file counts only what was written: tst_uij deleteHelpers)
        qInfo("what the files take: %lld before the look, %lld by the look, %lld after it", beforeDi, di.bytes, allocated);
        QVERIFY2(di.bytes > 0 && di.bytes >= beforeDi - 4 * 1024 * 1024 && di.bytes <= allocated + 4 * 1024 * 1024,
                 qPrintable(QString::number(di.bytes)));
        // the same look off the main thread (the question opens at once and fills in): the main thread is not held by
        // it, the answer is the same, one entry per id in their order (a gone id: nothing known)
        QObject context;
        QList<DownloadDiskInfo> later;
        bool called = false;
        qint64 afterLater = -1;   // [own2-612] taken as the answer comes
        const qint64 beforeLater = allocatedNow(di.paths);
        QElapsedTimer held;
        held.start();
        r.env.engine->diskInfoLater({QStringLiteral("no-such-download"), r.id}, &context, [&](const QList<DownloadDiskInfo> &l) {
            afterLater = allocatedNow(l.value(1).paths);   // its own list: a file may have appeared
            later = l;
            called = true;
        });
        const qint64 heldMs = held.elapsed();
        QVERIFY(!called);   // never from inside the call
        QVERIFY2(QTest::qWaitFor([&] { return called; }, 30000), "no answer");
        qInfo("the call held the main thread %lld ms; the answer came after %lld ms", heldMs, held.elapsed());
        QCOMPARE(later.size(), 2);
        QVERIFY(!later.at(0).known && later.at(0).paths.isEmpty());
        QVERIFY2(holdsAll(later.at(1).paths, di.paths), qPrintable(later.at(1).paths.join(QLatin1Char('\n'))));
        qInfo("what the files take: %lld before the call, %lld by the answer, %lld as it came", beforeLater, later.at(1).bytes, afterLater);
        QVERIFY(later.at(1).bytes >= beforeLater - 4 * 1024 * 1024 && later.at(1).bytes <= afterLater + 4 * 1024 * 1024);
        // a context that is gone first: no call
        bool calledGone = false;
        {
            QObject shortLived;
            r.env.engine->diskInfoLater({r.id}, &shortLived, [&](const QList<DownloadDiskInfo> &) { calledGone = true; });
        }
        QTest::qWait(1500);
        QVERIFY(!calledGone);
#endif
    }

    // Windows: a failed path names the file in use and the system's error code (the log and the message)
    void heldReasonNamesTheFile()
    {
#if !defined(Q_OS_WIN)
        QSKIP("Windows only (elsewhere a file in use does not keep it from being deleted)");
#elif defined(MX_DEL611_OLD)
        QSKIP("not in the old code");
#else
        const QString dir = testRoot() + QStringLiteral("/delwait-reason/Sample Lecture Pack");
        QDir(dir).removeRecursively();
        const QString file = dir + QStringLiteral("/Sample Lecture 01.bin");
        writeFile(file, randomBytes(4096, 5));
        writeFile(dir + QStringLiteral("/Sample Lecture note 01.txt"), "free");
        HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(file).utf16()), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(h != INVALID_HANDLE_VALUE);
        const QString onFile = trash::heldReason(file), onDir = trash::heldReason(dir);
        CloseHandle(h);
        const QString freed = trash::heldReason(file);
        qInfo("file: %s; folder: %s; freed: %s", qPrintable(onFile), qPrintable(onDir), qPrintable(freed));
        QVERIFY2(onFile.contains(QLatin1String("Windows error 32")), qPrintable(onFile));
        QVERIFY2(onDir.contains(QLatin1String("1 of its 2 files")) && onDir.contains(QLatin1String("Sample Lecture 01.bin")), qPrintable(onDir));
        QVERIFY2(!freed.contains(QLatin1String("error")), qPrintable(freed));
#endif
    }
    // [del-611] (review R) Restart Download of a torrent that is not in the session goes the one way every delete goes
    // (the disposer: the other downloads' claims, stamps, identity, drive). A finished torrent of two small files in the
    // pack's folder, out of the session, is restarted while the pack downloads into the same folder: every file of the
    // pack stays. (Two torrents with the same file path cannot be made through the engine: the second one's file is
    // renamed "(2)" when it is added. That a claimed file stays is namesAndFolders, row h, on the disposer itself)
    void restartKeepsAnotherTorrentsFile()
    {
        Rig r(QStringLiteral("delwait-restart-claims"));
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());   // the pack: its first file on the disk, incomplete
        const QStringList packBefore = filesOnly(entriesUnder(r.top));
        const QString src = r.env.root + QStringLiteral("/t2src");
        const QString srcTop = src + QLatin1Char('/') + kName;
        writeFile(srcTop + QStringLiteral("/Sample Lecture extra.txt"), randomBytes(5000, 77));
        writeFile(srcTop + QStringLiteral("/Sample Lecture extra 2.txt"), randomBytes(3000, 79));
        lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(srcTop).toStdString()), 16 * 1024, lt::create_torrent::v1_only);
        lt::set_piece_hashes(ct, QDir::toNativeSeparators(src).toStdString());
        std::vector<char> bytes;
        lt::bencode(std::back_inserter(bytes), ct.generate());
        const QByteArray tor2(bytes.data(), int(bytes.size()));
        const QString torPath = r.env.root + QStringLiteral("/second.torrent");
        writeFile(torPath, tor2);
        lt::error_code ec;
        const lt::add_torrent_params atp2 = lt::load_torrent_buffer(lt::span<char const>(tor2.constData(), tor2.size()), ec, lt::load_torrent_limits{});
        QVERIFY(!ec && atp2.ti);
        const QString tid2 = QString::fromLatin1(QByteArray(atp2.ti->info_hashes().v1.data(), 20).toHex());
        QString err;
        r.a.be->addTorrent(QString(), tor2, src, false, {}, &err);
        QVERIFY2(QTest::qWaitFor([&] { return r.a.be->snapshot(tid2).finished; }, 60000), qPrintable(err));
        r.env.settings.setValue(QString(keys::bt::SeedCompleted), false);   // a finished torrent leaves the session
        const QString id2 = r.env.engine->downloadUri(torPath);
        QVERIFY(!id2.isEmpty());
        int tick = 0;
        QVERIFY(QTest::qWaitFor([&] {
            if (tick++ % 40 == 0 && r.b.be->torrents().contains(tid2)) r.b.ctl->addPeer(tid2, r.a.endpoint());
            return r.env.engine->transfer(id2).state == TransferState::Completed;
        }, 90000));
        // (a finished file is seeded from the library: the torrent leaves the session here as it does when seeding stops)
        if (r.b.be->torrents().contains(tid2)) r.b.be->removeTorrent(tid2, false);
        const bool left = QTest::qWaitFor([&] { return !r.b.be->torrents().contains(tid2); }, 30000);
        qInfo("the second download: state %d, %lld files, its torrent in the session %d", int(r.env.engine->transfer(id2).state),
              qint64(r.env.engine->transfer(id2).files.size()), int(r.b.be->torrents().contains(tid2)));
        QVERIFY2(left, "the second torrent did not complete and leave the session");
        const QString extra = r.top + QStringLiteral("/Sample Lecture extra.txt");
        QVERIFY(QFileInfo::exists(extra));
        QSignalSpy notices(r.env.engine.get(), &TransferService::downloadNotice);
        QVERIFY(r.env.engine->restartDownload(id2));
        QVERIFY2(QTest::qWaitFor([&] { return !notices.isEmpty(); }, 30000), "no notice of the restart");
        const QStringList packAfter = filesOnly(entriesUnder(r.top));
        qInfo("restart: %s; left in the pack's folder: %s", qPrintable(notices.last().at(1).toString()), qPrintable(packAfter.join(QStringLiteral(", "))));
        for (const QString &f : packBefore) QVERIFY2(packAfter.contains(f), qPrintable(QStringLiteral("the pack's file went: ") + f));
        // its own files: in a folder the pack downloads into (the pack claims it while it runs), they stay too; nothing
        // is taken that another download claims
        qInfo("its own file there: %d", int(QFileInfo::exists(extra)));
    }

    // [del-611] the review's attacks (rev-611, tests/engine/tst_rev611.cpp), taken over as they were written:
    //   otherFolderAgain: given up for now, then the same torrent into ANOTHER folder: the old incomplete file is never
    //     offered (only an add into the same place ends the withheld entries and the delete);
    //   replacedSameStamp: a file replaced during the tries by another of the same size and time stays (its identity);
    //   folderBecomesLink: the torrent's folder made a link elsewhere during the tries: nothing deleted through it;
    //   otherDriveSamePlace: a delete that waits, then another drive with a copy of the folder at the same place (also
    //     after a start without the drive, also with the folder at the top of the drive): the copy stays;
    //   refusedFailureWithheld: a delete the system refuses (a read-only folder): the incomplete file is never offered;
    //   namesAndFolders: the disposer with '..', no top folder, the user's empty folders, a linked top folder, names that
    //     differ in a final dot or in case, another torrent's claim, a folder or a link at a file's path, "/" as the folder.
    // A: the delete fails (file in use) and is given up for now; the same torrent is added again into ANOTHER folder.
    // Is the old incomplete file (in the shared incoming folder) offered then?
    void otherFolderAgain()
    {
        Rig r(QStringLiteral("delwait-rev-other"));
        shortTries(r);
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        Hold hold;
        hold.start(r.big1);
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 60000), "no outcome");
        QVERIFY(QFileInfo::exists(r.big1));
        qInfo("A: withheld size after the failed delete: %lld, journal %d", r.withheldSize(r.big1), int(QFileInfo::exists(r.journal)));
        hold.release();
        NeverOffered watch(r.env.library.get(), r.big1);
        const QString other = r.env.root + QStringLiteral("/other");
        QDir().mkpath(other);
        r.b.ctl->setRateLimits(200 * 1000, 0);
        const QString id2 = r.env.engine->downloadUri(r.magnet(), other);
        QVERIFY(!id2.isEmpty());
        QVERIFY(QTest::qWaitFor([&] { return r.b.be->torrents().contains(r.f.tid); }, 30000));
        r.b.ctl->addPeer(r.f.tid, r.a.endpoint());
        const bool listed = QTest::qWaitFor([&] { return listedByLibrary(r.env.library.get(), r.big1); }, 60000);
        qInfo("A: new download saves in %s; old file busy %d, listed by the library %d, withheld size %lld, journal %d; watch: %s",
              qPrintable(r.env.engine->transfer(id2).savePath), int(r.env.library->isBusy(QFileInfo(r.big1).absoluteFilePath())),
              int(listed), r.withheldSize(r.big1), int(QFileInfo::exists(r.journal)), qPrintable(watch.broken));
        QVERIFY2(watch.broken.isEmpty() && !listed, "FINDING A: the old incomplete file is offered");
    }

    // B: a file replaced during the tries by other content of the same size and the same modification time
    void replacedSameStamp()
    {
#ifdef Q_OS_WIN
        QSKIP("a file held without FILE_SHARE_DELETE cannot be replaced by a rename on Windows (the identity on the handle: heldFileGoesWhenFreed)");
#endif
        Rig r(QStringLiteral("delwait-rev-replaced"));
        r.env.tuning.deleteRetryMs = {1500, 1500, 1500, 1500, 1500, 1500};
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        Hold hold;
        hold.start(r.big1);
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("tried again in")) >= 1; }, 60000), "no try failed");
        const QFileInfo before(r.big1);
        const qint64 size = before.size();
        const QDateTime mtime = before.lastModified();
        const QString tmp = r.top + QStringLiteral("/.mine.tmp");
        {
            QFile f(tmp);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("THE USER'S OWN DIFFERENT DATA");
            QVERIFY(f.resize(size));
            f.close();
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.setFileTime(mtime, QFileDevice::FileModificationTime));
        }
        QVERIFY(::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(r.big1).constData()) == 0);
        qInfo("B: replaced; same size %d same mtime %d", int(QFileInfo(r.big1).size() == size),
              int(QFileInfo(r.big1).lastModified() == mtime));
        hold.release();
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 60000), "no outcome");
        qInfo("B: replacement still there: %d", int(QFileInfo::exists(r.big1)));
        QVERIFY2(QFileInfo::exists(r.big1), "FINDING B: a different file of the same size and time was deleted");
    }

    // C: the torrent's folder replaced by a link to another place during the tries (the files there the same)
    void folderBecomesLink()
    {
#ifdef Q_OS_WIN
        QSKIP("QFile::link makes a shortcut on Windows, no folder link");
#endif
        Rig r(QStringLiteral("delwait-rev-link"));
        r.env.tuning.deleteRetryMs = {1500, 1500, 1500, 1500, 1500, 1500};
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        Hold hold;
        hold.start(r.big1);
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return seen(QStringLiteral("tried again in")) >= 1; }, 60000), "no try failed");
        const QString elsewhere = r.env.root + QStringLiteral("/elsewhere");
        QDir().mkpath(elsewhere);
        const QString moved = elsewhere + QLatin1Char('/') + kName;
        QVERIFY(QDir().rename(r.top, moved));
        QVERIFY(QFile::link(moved, r.top));
        g_held = QDir::cleanPath(r.big1);
        hold.release();
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 60000), "no outcome");
        const QString there = moved + QStringLiteral("/Sample Lecture 01.bin");
        qInfo("C: file behind the link still there: %d; link still there: %d", int(QFileInfo::exists(there)), int(QFileInfo(r.top).isSymLink()));
        QVERIFY2(QFileInfo::exists(there), "FINDING C: deleted through a link");
    }


    // F: a delete refused by the system (the torrent's folder made read-only: EACCES, never tried again): what stays
    // and is incomplete must not be offered
    void refusedFailureWithheld()
    {
#ifdef Q_OS_WIN
        QSKIP("a read-only folder does not refuse a delete on Windows");
#endif
        Rig r(QStringLiteral("delwait-rev-refused"));
        shortTries(r);
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        NeverOffered watch(r.env.library.get(), r.big1);
        QVERIFY(QFile::setPermissions(r.top, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        auto back = qScopeGuard([&] { QFile::setPermissions(r.top, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner); });
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 60000), "no outcome");
        qInfo("F: failed %lld, first error %s; journal %d; withheld size %lld", qint64(deleted.first().at(4).toStringList().size()),
              qPrintable(deleted.first().at(5).toStringList().value(0)), int(QFileInfo::exists(r.journal)), r.withheldSize(r.big1));
        QTest::qWait(20000);
        const bool listed = listedByLibrary(r.env.library.get(), r.big1);
        qInfo("F: after 20 s: listed %d; watch %s; withheld size %lld", int(listed), qPrintable(watch.broken), r.withheldSize(r.big1));
        r.restart();
        QTest::qWait(10000);
        qInfo("F: after a restart: listed %d; watch %s; withheld size %lld", int(listedByLibrary(r.env.library.get(), r.big1)), qPrintable(watch.broken), r.withheldSize(r.big1));
        QVERIFY2(watch.broken.isEmpty() && !listed, "FINDING F: an incomplete file is offered after a refused delete");
    }

    // E: names and folders through the disposer itself (a planned delete as the engine runs it)
    void namesAndFolders()
    {
#ifdef Q_OS_WIN
        QSKIP("names that differ only in case or in a final dot or blank are one name on Windows");
#endif
        const QString base = testRoot() + QStringLiteral("/rev611-names");
        QDir(base).removeRecursively();
        const auto mk = [](const QString &p, const QByteArray &d = "x") { writeFile(p, d); };
        const auto run = [](const engine::DiskPlan &pl, const QStringList &claims = {}) {
            engine::DisposeJob job;
            job.id = QStringLiteral("rev");
            job.planned = true;
            job.plan = pl;
            job.limits.claims = claims;
            return engine::runDispose(job, nullptr);
        };
        const auto plan = [](const QString &save, const QStringList &files, bool topExisted) {
            engine::DiskPlan pl;
            pl.kind = engine::DiskPlan::Kind::Torrent;
            pl.finished = true;
            pl.save = save;
            pl.files = files;
            for (int i = 0; i < files.size(); ++i) pl.done << 1;
            pl.ownKnown = true;
            pl.topExisted = topExisted;
            return pl;
        };
        // a: '..' in a name
        {
            const QString save = base + QStringLiteral("/a/save");
            mk(base + QStringLiteral("/a/victim.txt"));
            QDir().mkpath(save + QStringLiteral("/Top"));
            const auto d = run(plan(save, {QStringLiteral("Top/../../victim.txt")}, false));
            qInfo("E a: refused '%s'; victim there %d", qPrintable(d.refused), int(QFileInfo::exists(base + QStringLiteral("/a/victim.txt"))));
            QVERIFY(QFileInfo::exists(base + QStringLiteral("/a/victim.txt")));
        }
        // b: no top folder: the save folder is the torrent's folder; the user's file and empty folder there
        {
            const QString save = base + QStringLiteral("/b");
            mk(save + QStringLiteral("/a.bin"));
            mk(save + QStringLiteral("/sub/b.bin"));
            mk(save + QStringLiteral("/mine.txt"));
            QDir().mkpath(save + QStringLiteral("/Empty"));
            QDir().mkpath(save + QStringLiteral("/sub/MyEmpty"));
            const auto d = run(plan(save, {QStringLiteral("a.bin"), QStringLiteral("sub/b.bin")}, false));
            qInfo("E b: deleted %lld, pruned %s; left %s", qint64(d.result.deleted.size()), qPrintable(d.pruned.join(QStringLiteral(","))),
                  qPrintable(entriesUnder(save).join(QStringLiteral(", "))));
            QVERIFY(QFileInfo::exists(save + QStringLiteral("/mine.txt")) && QFileInfo::exists(save + QStringLiteral("/Empty"))
                    && QFileInfo::exists(save + QStringLiteral("/sub/MyEmpty")));
        }
        // c: its own top folder; the user made empty folders in it afterwards
        {
            const QString save = base + QStringLiteral("/c");
            mk(save + QStringLiteral("/Top/x.bin"));
            mk(save + QStringLiteral("/Top/Sub/y.bin"));
            QDir().mkpath(save + QStringLiteral("/Top/Sub/Mine"));
            QDir().mkpath(save + QStringLiteral("/Top/Own"));
            const auto d = run(plan(save, {QStringLiteral("Top/x.bin"), QStringLiteral("Top/Sub/y.bin")}, false));
            qInfo("E c: pruned %s; left %s", qPrintable(d.pruned.join(QStringLiteral(","))), qPrintable(entriesUnder(save).join(QStringLiteral(", "))));
            QVERIFY(QFileInfo::exists(save + QStringLiteral("/Top/Sub/Mine")) && QFileInfo::exists(save + QStringLiteral("/Top/Own")));
        }
        // d: the top folder was the user's older folder (topExisted) with other files and an empty folder
        {
            const QString save = base + QStringLiteral("/d");
            mk(save + QStringLiteral("/Top/x.bin"));
            mk(save + QStringLiteral("/Top/older.doc"));
            QDir().mkpath(save + QStringLiteral("/Top/Sub"));
            mk(save + QStringLiteral("/Top/Sub/y.bin"));
            QDir().mkpath(save + QStringLiteral("/Top/Sub/Kept"));
            const auto d = run(plan(save, {QStringLiteral("Top/x.bin"), QStringLiteral("Top/Sub/y.bin")}, true));
            qInfo("E d: pruned %s; left %s", qPrintable(d.pruned.join(QStringLiteral(","))), qPrintable(entriesUnder(save).join(QStringLiteral(", "))));
            QVERIFY(QFileInfo::exists(save + QStringLiteral("/Top/older.doc")) && QFileInfo::exists(save + QStringLiteral("/Top/Sub/Kept")));
        }
        // e: the top folder is a link to the user's folder with files of the same names
        {
            const QString save = base + QStringLiteral("/e"), elsewhere = base + QStringLiteral("/e-user/Top");
            mk(elsewhere + QStringLiteral("/x.bin"));
            QDir().mkpath(save);
            QVERIFY(QFile::link(elsewhere, save + QStringLiteral("/Top")));
            const auto d = run(plan(save, {QStringLiteral("Top/x.bin")}, false));
            qInfo("E e: deleted %lld; the user's file there %d", qint64(d.result.deleted.size()), int(QFileInfo::exists(elsewhere + QStringLiteral("/x.bin"))));
            QVERIFY(QFileInfo::exists(elsewhere + QStringLiteral("/x.bin")));
        }
        // f: a name ending in a dot or a blank beside the user's file without it (Linux: different names)
        {
            const QString save = base + QStringLiteral("/f");
            mk(save + QStringLiteral("/Top/clip."));
            mk(save + QStringLiteral("/Top/clip "));
            mk(save + QStringLiteral("/Top/clip"), "the user's");
            const auto d = run(plan(save, {QStringLiteral("Top/clip."), QStringLiteral("Top/clip ")}, false));
            qInfo("E f: left %s", qPrintable(entriesUnder(save).join(QStringLiteral(", "))));
            QVERIFY(QFileInfo::exists(save + QStringLiteral("/Top/clip")));
        }
        // g: case only (Linux: different files)
        {
            const QString save = base + QStringLiteral("/g");
            mk(save + QStringLiteral("/Top/Track.ogg"));
            if (QFileInfo::exists(save + QStringLiteral("/Top/track.ogg"))) {   // macOS: one file, both names are its name
                qInfo("E g: names that differ in case only are one file here");
            } else {
                mk(save + QStringLiteral("/Top/track.ogg"), "the user's");
                const auto d = run(plan(save, {QStringLiteral("Top/Track.ogg")}, false));
                qInfo("E g: left %s", qPrintable(entriesUnder(save).join(QStringLiteral(", "))));
                QVERIFY(QFileInfo::exists(save + QStringLiteral("/Top/track.ogg")));
            }
        }
        // h: two torrents into one folder: B's files and folder claimed
        {
            const QString save = base + QStringLiteral("/h");
            mk(save + QStringLiteral("/Top/a.bin"));
            mk(save + QStringLiteral("/Top/b.bin"));
            const auto d = run(plan(save, {QStringLiteral("Top/a.bin")}, false), {save + QStringLiteral("/Top/b.bin")});
            qInfo("E h: left %s", qPrintable(entriesUnder(save).join(QStringLiteral(", "))));
            QVERIFY(QFileInfo::exists(save + QStringLiteral("/Top/b.bin")));
        }
        // i: a torrent's file path is a folder of the user's; a file path is a link to the user's file
        {
            const QString save = base + QStringLiteral("/i");
            mk(save + QStringLiteral("/Top/dirname/inside.txt"));
            mk(base + QStringLiteral("/i-user/precious.txt"));
            QDir().mkpath(save + QStringLiteral("/Top"));
            QVERIFY(QFile::link(base + QStringLiteral("/i-user/precious.txt"), save + QStringLiteral("/Top/link.bin")));
            const auto d = run(plan(save, {QStringLiteral("Top/dirname"), QStringLiteral("Top/link.bin")}, false));
            qInfo("E i: deleted %s; left %s; precious there %d", qPrintable(d.result.deleted.join(QStringLiteral(","))),
                  qPrintable(entriesUnder(save).join(QStringLiteral(", "))), int(QFileInfo::exists(base + QStringLiteral("/i-user/precious.txt"))));
            QVERIFY(QFileInfo::exists(save + QStringLiteral("/Top/dirname/inside.txt")) && QFileInfo::exists(base + QStringLiteral("/i-user/precious.txt")));
        }
        // j: a save folder given as the drive root or '/'
        {
            engine::DiskPlan pl = plan(QStringLiteral("/"), {QStringLiteral("rev611-never-there.bin")}, false);
            const auto d = run(pl);
            qInfo("E j: save '/': refused '%s', deleted %lld", qPrintable(d.refused), qint64(d.result.deleted.size()));
        }
    }
#ifdef Q_OS_LINUX   // mounts in a namespace of their own
    // D: the drive is exchanged for another with a copy of the same folder (same size, same times): a delete that waits
    // (given up for now, then the drive is away at a start) is carried out on the other drive at a later start
    void otherDriveSamePlace_data()
    {
        QTest::addColumn<QString>("sub");
        QTest::addColumn<bool>("awayStart");
        QTest::newRow("save at the top of the drive, a start while it is away") << QString() << true;
        QTest::newRow("save one folder down, a start while it is away") << QStringLiteral("/Shared") << true;
        QTest::newRow("exchanged while OctoMX was closed") << QStringLiteral("/Shared") << false;
    }
    void otherDriveSamePlace()
    {
        QFETCH(QString, sub);
        QFETCH(bool, awayStart);
        if (qEnvironmentVariableIsEmpty("MX_TEST_MOUNT")) QSKIP("needs MX_TEST_MOUNT=1 inside unshare -rm");
        Rig r(QStringLiteral("delwait-rev-drive-%1-%2").arg(sub.isEmpty() ? 0 : 1).arg(awayStart ? 1 : 0));
        shortTries(r);
        const QString drive = r.env.root + QStringLiteral("/drive");
        QDir().mkpath(drive);
        QVERIFY2(::mount("tmpfs", QFile::encodeName(drive).constData(), "tmpfs", 0, "size=300m") == 0, "cannot mount drive A");
        auto un = qScopeGuard([&] { ::umount2(QFile::encodeName(drive).constData(), MNT_DETACH); });
        moveTo(r, drive + sub + QStringLiteral("/incoming"));
        QDir().mkpath(r.inc);
        QVERIFY(r.up(1000 * 1000));
        QVERIFY(r.add());
        Hold hold;
        hold.start(r.big1);
        QSignalSpy deleted(r.env.engine.get(), &TransferService::downloadFilesDeleted);
        r.env.engine->removeDownload(r.id, FileRemoval::Delete);
        QVERIFY2(QTest::qWaitFor([&] { return !deleted.isEmpty(); }, 60000), "no outcome");
        r.env.engineDown(true);
        hold.release();
        QVERIFY2(QFileInfo::exists(r.journal), "not written down");
        // the user's other drive: a copy of the same folder (cp -a keeps sizes and times)
        const QString staging = r.env.root + QStringLiteral("/staging");
        QDir().mkpath(staging);
        QCOMPARE(sh(QStringLiteral("cp -a --sparse=always '%1' '%2/'").arg(r.inc, staging)), 0);
        QVERIFY(::umount2(QFile::encodeName(drive).constData(), MNT_DETACH) == 0);
        qInfo("D: drive A taken out; drive folder holds %lld entries", qint64(QDir(drive).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size()));
        if (awayStart) {
        r.env.engineUp(r.b.be, r.b.plugin.get());
        const bool waits = QTest::qWaitFor([&] { return seen(QStringLiteral("waits: its folder and its drive are not there")) > 0
                                                     || seen(QStringLiteral("ends: its folder is gone")) > 0; }, 15000);
        qInfo("D: start without the drive: waits %d, ends %d, journal %d", seen(QStringLiteral("its drive are not there")),
              seen(QStringLiteral("ends: its folder is gone")), int(QFileInfo::exists(r.journal)));
        QVERIFY(waits);
        r.env.engineDown(true);
        }
        QVERIFY2(::mount("tmpfs", QFile::encodeName(drive).constData(), "tmpfs", 0, "size=300m") == 0, "cannot mount drive B");
        QDir().mkpath(drive + sub);
        QCOMPARE(sh(QStringLiteral("cp -a --sparse=always '%1/incoming' '%2/'").arg(staging, drive + sub)), 0);
        QVERIFY(QFileInfo::exists(r.big1));
        const qint64 copySize = QFileInfo(r.big1).size();
        qInfo("D: drive B (a copy) in the same place; its file: %lld bytes", copySize);
        r.env.engineUp(r.b.be, r.b.plugin.get());
        (void)QTest::qWaitFor([&] { return !QFileInfo::exists(r.big1) || !QFileInfo::exists(r.journal); }, 20000);
        QTest::qWait(1000);
        qInfo("D: after a start with drive B: its file there %d, journal %d", int(QFileInfo::exists(r.big1)), int(QFileInfo::exists(r.journal)));
        QVERIFY2(QFileInfo::exists(r.big1), "FINDING D: the copy on the other drive was deleted");
    }
#endif
};

QTEST_GUILESS_MAIN(TstEngineDeleteWait)
#include "tst_engine_delete_wait.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [seed-611]: a shared file that came from a torrent is offered with that torrent and never with a torrent OctoMX
// makes of it (bt/seedLibrary), above all a file of a private torrent; and a finished torrent can stay in the session
// without its row in Transfers (TorrentBackend::keepWithoutRow) for as long as its files are shared.
// Offline: sessions on 127.0.0.1, DHT/LSD off (one function turns the DHT on without any node). Every name is made up.
//
// Built against the 6.10 code too (no keepWithoutRow there): "without its row" is then what 6.10 did when a row went,
// the torrent left the session, and the checks of what must hold fail there.
#include "bt_test_util.h"
#include "sync_waits.h"
#ifndef _WIN32
#include <unistd.h>   // link(): a hard link
#else
#include <windows.h>   // CreateFileW without sharing: a file nobody else can open (Unreadable)
#endif
#include "bt_plugin_impl.h"

#include "mx/dht_counts.h"
#include "mx/file_identity.h"
#include "mx/offline_files.h"
#include "mx/publish_info.h"

#include <QtCore/QDirIterator>
#include <QtCore/QProcess>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>

using namespace bttest;

namespace {

constexpr int kPiece = 16384;

struct Made {
    QString id;
    QByteArray torrent;
    QString save;          // the folder the torrent is saved in
    QStringList files;     // absolute paths, in the torrent's order
};

// a torrent of `names` (relative to save/top; one name that is empty: top itself is the only file), its data written
// first. priv: the private flag
Made makeData(const QString &save, const QString &top, const QList<QPair<QString, qint64>> &names, bool priv, quint32 seed)
{
    Made m;
    m.save = save;
    const QString root = save + QLatin1Char('/') + top;
    for (int i = 0; i < names.size(); ++i) {
        const QString p = names.at(i).first.isEmpty() ? root : root + QLatin1Char('/') + names.at(i).first;
        makeFile(p, names.at(i).second, seed + quint32(i));
        m.files << QFileInfo(p).absoluteFilePath();
    }
    std::sort(m.files.begin(), m.files.end());   // the torrent's order (mxtest::torrentFiles)
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(root).toStdString()), kPiece, lt::create_torrent::v1_only);
    ct.set_priv(priv);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(save).toStdString());
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    m.torrent = QByteArray(out.data(), int(out.size()));
    m.id = infoHashOf(m.torrent);
    return m;
}

mx::SharedFile shared(const QString &path)
{
    mx::SharedFile s;
    s.path = path;
    s.name = QFileInfo(path).fileName();
    s.size = QFileInfo(path).size();
    return s;
}

QList<mx::SharedFile> sharedList(const QStringList &paths)
{
    QList<mx::SharedFile> l;
    for (const QString &p : paths)
        l << shared(p);
    return l;
}

QString canon(const QString &p)
{
    const QString c = QFileInfo(p).canonicalFilePath();
    return c.isEmpty() ? QDir::cleanPath(QFileInfo(p).absoluteFilePath()) : c;
}

// the torrents OctoMX made of these files (library seeds)
QStringList ownTorrentsOf(const Node &n, const QStringList &paths)
{
    QSet<QString> want;
    for (const QString &p : paths)
        want.insert(canon(p));
    QStringList out;
    for (const QString &id : n.be->torrents()) {
        const mx::TorrentSnapshot sn = n.snap(id);
        if (!sn.seededPath.isEmpty() && want.contains(canon(sn.seededPath)))
            out << id;
    }
    for (auto it = n.seeded.cbegin(); it != n.seeded.cend(); ++it)
        if (want.contains(canon(it.key())) && !out.contains(it.value()))
            out << it.value();
    return out;
}

mx::bt::BtPlugin *impl(const Node &n) { return static_cast<mx::bt::BtPlugin *>(n.plugin.get()); }

// a file that never came from a torrent, shared last: the library reads one file after the other, so once this one is
// seeded every file of the list before it was read (or never asked for)
QString controlFile(const QString &dir, quint32 seed)
{
    const QString p = QStringLiteral("%1/control-%2.bin").arg(dir).arg(seed);
    makeFile(p, 40000 + seed, seed);
    return QFileInfo(p).absoluteFilePath();
}

bool waitSeeded(Node &n, const QString &path, int ms = 30000)
{
    const QString c = canon(path);
    const bool ok = QTest::qWaitFor([&] { return n.seeded.contains(c) || n.seeded.contains(path); }, ms);
    QTest::qWait(400);   // what the library read before it is handled by now
    return ok;
}

QString addSeeding(Node &n, const Made &m, const QList<int> &wanted = {})
{
    QString err;
    const QString id = n.be->addTorrent(QString(), m.torrent, m.save, false, wanted, &err);
    if (id != m.id)
        qWarning("add failed: %s", qPrintable(err));
    if (!QTest::qWaitFor([&] { return n.snap(m.id).finished && n.snap(m.id).hasMetadata; }, 60000))
        qWarning("not finished: %s", qPrintable(n.snap(m.id).statusText));
    return id;
}

// what the engine does when the user removes the finished row of a torrent whose files are shared
bool rowGoes(Node &n, const QString &id)
{
#ifdef MX_BT_ROWLESS
    return n.be->keepWithoutRow(id);
#else
    n.be->removeTorrent(id, false);   // 6.10: the torrent leaves with its row
    return true;
#endif
}

bool isRowless(const Node &n, const QString &id)
{
#ifdef MX_BT_ROWLESS
    return n.be->torrents().contains(id) && n.snap(id).noRow;
#else
    Q_UNUSED(n) Q_UNUSED(id)
    return false;
#endif
}

QJsonObject readJson(const QString &path);
bool writeJson(const QString &path, const QJsonObject &o);
struct SlowDisk {   // every sync of the program `ms` longer while it lives
    explicit SlowDisk(int ms) { syncwaits::extraDelayMs() = ms; }
    ~SlowDisk() { syncwaits::extraDelayMs() = 0; }
};
// the syncs of the program until now: those of this thread (the window's, where the plugin's facade runs) and of all
// the others (the session's thread above all)
struct SyncSplit {
    qint64 mainCalls = 0, mainNs = 0, otherCalls = 0, otherNs = 0;
};
SyncSplit syncSplit()
{
    QMutexLocker lock(&syncwaits::mutex());
    const qint64 t = syncwaits::clockNs();
    const Qt::HANDLE self = QThread::currentThreadId();
    SyncSplit s;
    for (auto it = syncwaits::perThread().cbegin(); it != syncwaits::perThread().cend(); ++it) {
        const qint64 ns = it->waitedNs + (it->sinceNs >= 0 ? t - it->sinceNs : 0);
        (it.key() == self ? s.mainCalls : s.otherCalls) += it->calls;
        (it.key() == self ? s.mainNs : s.otherNs) += ns;
    }
    return s;
}
QByteArray splitText(const SyncSplit &a, const SyncSplit &b)
{
    return QStringLiteral("this thread %1 syncs %2 ms, the others %3 syncs %4 ms")
        .arg(b.mainCalls - a.mainCalls).arg((b.mainNs - a.mainNs) / 1000000).arg(b.otherCalls - a.otherCalls).arg((b.otherNs - a.otherNs) / 1000000)
        .toUtf8();
}
// the notes of the rowless torrents: one file, {"v":1,"torrents":{"<id>":{"files":[...]}}}
QString notesFile(const QString &profile) { return profile + QStringLiteral("/bt/torrents/rowless.json"); }
// The file is opened only when its size or time changed, or a second after the last read: a reader that opens it every
// 10 ms makes the program's replace of it fail on Windows ("Access denied"; the program tries again after 5 s)
QJsonObject notesIn(const QString &profile)
{
    struct Seen { qint64 size = -2; QDateTime time; QElapsedTimer read; QJsonObject torrents; };
    static QHash<QString, Seen> seen;
    const QFileInfo fi(notesFile(profile));
    Seen &n = seen[profile];
    const qint64 size = fi.exists() ? fi.size() : -1;
    const QDateTime time = fi.exists() ? fi.lastModified() : QDateTime();
    if (size != n.size || time != n.time || !n.read.isValid() || n.read.elapsed() >= 1000) {
        n.size = size;
        n.time = time;
        n.read.start();
        n.torrents = size < 0 ? QJsonObject() : readJson(notesFile(profile)).value(QStringLiteral("torrents")).toObject();
    }
    return n.torrents;
}
bool noted(const Node &n, const QString &id) { return notesIn(n.profile).contains(id); }

// The data of these tests lies where files have an identity (private files are known by it, a drive that cannot be
// identified is "away"): on Windows under wine Z: has none, and a probe of one file there does not tell (it gets an
// identity, the drive does not). So on Windows: MX_BT_SEED_DIR, else MX_BT_TEST_DIR when it is set (tools/wine-tests.py
// is run with C:/octomx-bt), else the temporary folder (C: of the prefix under wine)
QString seedDir(const QString &name)
{
#ifdef Q_OS_WIN
    QString base = qEnvironmentVariable("MX_BT_SEED_DIR");
    if (base.isEmpty())
        base = qEnvironmentVariableIsSet("MX_BT_TEST_DIR") ? dataRoot() : QDir::tempPath() + QStringLiteral("/octomx-bt-seed");
    const QString d = base + QLatin1Char('/') + name;
    QDir(d).removeRecursively();
    QDir().mkpath(d);
    return d;
#else
    return freshDir(name);
#endif
}

// a copy of a folder with the modification times of its files (the notes compare them), as cp -a, on every system
bool copyTree(const QString &from, const QString &to)
{
    QDirIterator it(from, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString src = it.next();
        const QString dst = to + src.mid(from.size());
        QDir().mkpath(QFileInfo(dst).absolutePath());
        QFile in(src);
        if (!in.copy(dst)) {
            qWarning("copyTree: %s to %s: %s", qPrintable(src), qPrintable(dst), qPrintable(in.errorString()));
            return false;
        }
        QFile f(dst);
        if (!f.open(QIODevice::ReadWrite) || !f.setFileTime(QFileInfo(src).lastModified(), QFileDevice::FileModificationTime)) {
            qWarning("copyTree: the time of %s: %s", qPrintable(dst), qPrintable(f.errorString()));
            return false;
        }
    }
    return true;
}

// files nobody can open while this holds them: no rights at all (POSIX; not for root, see holds()), held open without
// sharing on Windows (rights there are not what decides)
class Unreadable {
public:
    explicit Unreadable(const QStringList &paths)
    {
        for (const QString &p : paths) {
            if (!QFileInfo::exists(p))
                continue;
#ifdef Q_OS_WIN
            const HANDLE h = CreateFileW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(p).utf16()), GENERIC_READ, 0, nullptr,
                                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE)
                m_handles << h;
#else
            QFile::setPermissions(p, QFileDevice::Permissions());
#endif
            m_paths << p;
        }
    }
    ~Unreadable() { release(); }
    Unreadable(const Unreadable &) = delete;
    Unreadable &operator=(const Unreadable &) = delete;
    // every file is there and cannot be opened (false: root, or a system where this does not hold)
    bool holds() const
    {
        if (m_paths.isEmpty())
            return false;
        for (const QString &p : m_paths) {
            QFile probe(p);
            if (probe.open(QIODevice::ReadOnly))
                return false;
        }
        return true;
    }
    void release()
    {
#ifdef Q_OS_WIN
        for (HANDLE h : std::as_const(m_handles))
            CloseHandle(h);
        m_handles.clear();
#else
        for (const QString &p : std::as_const(m_paths))
            QFile::setPermissions(p, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif
        m_paths.clear();
    }

private:
    QStringList m_paths;
#ifdef Q_OS_WIN
    QList<HANDLE> m_handles;
#endif
};

QByteArray readAll(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
QJsonObject noteOf(const QString &profile, const QString &id) { return notesIn(profile).value(id).toObject(); }
bool setNote(const QString &profile, const QString &id, const QJsonObject &note)
{
    QJsonObject all = readJson(notesFile(profile));
    QJsonObject t = all.value(QStringLiteral("torrents")).toObject();
    t.insert(id, note);
    all.insert(QStringLiteral("v"), 1);
    all.insert(QStringLiteral("torrents"), t);
    return writeJson(notesFile(profile), all);
}

void setLimits(Node &n, double ratio, const QString &action)
{
    n.settings.setValue(QString(mx::keys::bt::SeedRatioLimit), ratio);
    n.settings.setValue(QString(mx::keys::bt::SeedLimitAction), action);
    QTest::qWait(800);   // the plugin reloads its settings 300 ms after a change
}

} // namespace

class TstBtSeed : public QObject {
    Q_OBJECT
private slots:
    void privateFileNeverGetsATorrentOfOctoMX();      // with its row, without it, after a restart, held at the start
    void privateTorrentThatLeftTheSession();          // its record known: still none; a changed file: may
    void noSecondTorrentBesideARow();                 // and one 6.10 made goes
    void rowlessTorrentSeedsItsOriginal();            // the owner's case: one file of several, the row removed
    void rowWordHoldsAgainstAnOlderReport();          // [mine-614e] a report the worker made before the word
    void rev2RowWordsInARow();                         // [rev2 mine-614e] several words quickly, a late settle of an old one
    void rowlessUnshareHoldsAndShareResumes();
    void rowlessFileGoneChangedOrOffline();
    void rowlessSeedLimitStopsButKeepsIt();
    void rowlessSidecarRules();                       // a step back to 6.10, a stale sidecar, the row taken back
    void otherFileUnsharedIsNamed();
    void privateRowlessNeverTakesDhtTurns();
    void rowlessDriveAwayWaitsNinetyDays();           // a file whose drive is not there is not deleted, for 90 days
    void thousandTorrentsLeaveNothingBehind();        // removed and deleted: no record, note or part file stays
    void strayFilesAndUnrestorableRecordsGo();        // audit-611 J
    void oldProfileIsCleaned();                       // a profile of 6.10 at its first start of 6.11
    void heldTorrentIsHeld();                         // holdsTorrent(): what is kept per torrent stays
    void manyRowsGoTogether();                        // 200 rows at once on a slow disk: the cost, and a close at once
    void crashWhileRowsGo();                          // killed while 60 rows go: noted and rowless, or a row again
    void crashVictim();                               // the process crashWhileRowsGo kills (skipped on its own)
    // rev2-611 (the independent review), each failed before its fix
    void unreadableRecordIsKept();                    // its resume data and .torrent locked: not removed, back later
    void privateFileUnderAnotherName_data();
    void privateFileUnderAnotherName();               // renamed, hard linked, moved, copied: still no torrent of OctoMX
    void rowlessGivesNoFileNeverShared();             // a file of it not shared: it does not go on without its row
    void rowlessWaitsForTheList();                    // at a start: held until the list names every file it covers
    void notesUnreadableOrNewerAreKept();             // rowless.json / private-files.json: kept, nothing from them
    void privateEntriesHaveNoEndByTime();             // a file away a year (or a clock a year ahead): still noted
};

// ---- the private torrent: never a torrent of OctoMX for its files, with its row and without it, after a restart and
// while it is held out of the session at the start
void TstBtSeed::privateFileNeverGetsATorrentOfOctoMX()
{
    const QString root = seedDir(QStringLiteral("seed-private"));
    const QString save = root + QStringLiteral("/data");
    const Made pack = makeData(save, QStringLiteral("pack-one"),
                               {{QStringLiteral("alpha.bin"), 70000}, {QStringLiteral("beta.bin"), 50001}}, true, 11);
    const Made single = makeData(save, QStringLiteral("lone-file.bin"), {{QString(), 90003}}, true, 21);
    const QStringList mine = pack.files + single.files;
    QVERIFY(!pack.id.isEmpty() && !single.id.isEmpty());
    const QString lib = root + QStringLiteral("/lib");
    const QString prof = root + QStringLiteral("/a");
    {
        Node a(prof);
        a.create();
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        QVERIFY(a.start());
        QCOMPARE(addSeeding(a, pack), pack.id);
        QCOMPARE(addSeeding(a, single), single.id);
        QVERIFY(a.snap(pack.id).finished && a.snap(single.id).finished);
        // with its row
        const QString c1 = controlFile(lib, 1);
        a.plugin->setSharedFiles(sharedList(mine + QStringList{c1}));
        QVERIFY(waitSeeded(a, c1));
        QVERIFY2(ownTorrentsOf(a, mine).isEmpty(), "a file of a private torrent got a torrent of OctoMX (with its row)");
        QCOMPARE(impl(a)->counts().seedHashes, 1);   // only the control file was read
        // without its row
        QVERIFY(rowGoes(a, pack.id));
        QVERIFY(rowGoes(a, single.id));
        const QString c2 = controlFile(lib, 2);
        a.plugin->setSharedFiles(sharedList(mine + QStringList{c1, c2}));
        QVERIFY(waitSeeded(a, c2));
        QVERIFY2(ownTorrentsOf(a, mine).isEmpty(), "a file of a private torrent got a torrent of OctoMX (without its row)");
        QVERIFY2(isRowless(a, pack.id) && isRowless(a, single.id), "the private torrents did not stay without their rows");
        a.plugin->stop();
    }
    {   // after a restart
        Node a(prof);
        a.create();
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        QVERIFY(a.start());
        const QString c3 = controlFile(lib, 3);
        a.plugin->setSharedFiles(sharedList(mine + QStringList{controlFile(lib, 1), controlFile(lib, 2), c3}));
        QVERIFY(waitSeeded(a, c3));
        QVERIFY2(ownTorrentsOf(a, mine).isEmpty(), "a file of a private torrent got a torrent of OctoMX (after a restart)");
        QVERIFY2(isRowless(a, pack.id) && isRowless(a, single.id), "the rowless private torrents did not come back");
        // unshared: they stop
        a.plugin->setSharedFiles(sharedList({controlFile(lib, 1), controlFile(lib, 2), c3}));
        QVERIFY(QTest::qWaitFor([&] { return a.snap(pack.id).paused && a.snap(single.id).paused; }, 15000));
        a.plugin->stop();
    }
    // held out of the session at the start (its files not shared); its files shared again: still no torrent of OctoMX,
    // and the original seeds again
    Node a(prof);
    a.create();
    a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
    const QString c4 = controlFile(lib, 4);
    a.plugin->setSharedFiles(sharedList({controlFile(lib, 1), controlFile(lib, 2), controlFile(lib, 3)}));
    QVERIFY(a.start());
    QTest::qWait(1500);
    QVERIFY2(a.be->torrents().contains(pack.id) && a.be->torrents().contains(single.id), "a held torrent is not known");
    a.plugin->setSharedFiles(sharedList(mine + QStringList{controlFile(lib, 1), controlFile(lib, 2), controlFile(lib, 3), c4}));
    QVERIFY(waitSeeded(a, c4));
    QVERIFY2(ownTorrentsOf(a, mine).isEmpty(), "a file of a private torrent got a torrent of OctoMX (held at the start)");
    QVERIFY2(QTest::qWaitFor([&] { return !a.snap(pack.id).paused && !a.snap(single.id).paused; }, 20000),
             qPrintable(a.snap(pack.id).statusText));
    QVERIFY(isRowless(a, pack.id));
}

// ---- a private torrent that left the session with its files kept (a row removed while seeding is off, the seed limit
// action "remove", an earlier version): its files still get no torrent of OctoMX, also after a restart and once a file
// has changed (an entry restricts: it ends only when its file is deleted)
void TstBtSeed::privateTorrentThatLeftTheSession()
{
    const QString root = seedDir(QStringLiteral("seed-private-gone"));
    const QString save = root + QStringLiteral("/data");
    const Made one = makeData(save, QStringLiteral("kept-file.bin"), {{QString(), 81111}}, true, 31);
    const QString lib = root + QStringLiteral("/lib");
    const QString prof = root + QStringLiteral("/a");
    {
        Node a(prof);
        a.create();
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        QVERIFY(a.start());
        QCOMPARE(addSeeding(a, one), one.id);
        a.be->removeTorrent(one.id, false);
        QVERIFY(QTest::qWaitFor([&] { return !a.be->torrents().contains(one.id); }, 10000));
        const QString c1 = controlFile(lib, 1);
        a.plugin->setSharedFiles(sharedList(one.files + QStringList{c1}));
        QVERIFY(waitSeeded(a, c1));
        QVERIFY2(ownTorrentsOf(a, one.files).isEmpty(), "the file of a private torrent that left got a torrent of OctoMX");
        a.plugin->stop();
    }
    Node a(prof);
    a.create();
    a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
    QVERIFY(a.start());
    const QString c2 = controlFile(lib, 2);
    a.plugin->setSharedFiles(sharedList(one.files + QStringList{controlFile(lib, 1), c2}));
    QVERIFY(waitSeeded(a, c2));
    QVERIFY2(ownTorrentsOf(a, one.files).isEmpty(), "the same after a restart");
    // only its time an hour off, the size the same (a FAT drive when summer time ends): still the private torrent's
    {
        QFile f(one.files.first());
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(f.fileTime(QFileDevice::FileModificationTime).addSecs(-3600), QFileDevice::FileModificationTime));
    }
    const QString c3 = controlFile(lib, 3);
    a.plugin->setSharedFiles(sharedList(one.files + QStringList{controlFile(lib, 1), c2, c3}));
    QVERIFY(waitSeeded(a, c3));
    QVERIFY2(ownTorrentsOf(a, one.files).isEmpty(), "a time an hour off ended the note of a private torrent's file");
    // changed by its owner: the entry stays (rev2-611: only a deleted file ends it)
    {
        QFile f(one.files.first());
        QVERIFY(f.open(QIODevice::Append));
        f.write("changed by its owner");
    }
    const QString c4 = controlFile(lib, 4);
#ifdef MX_BT_ROWLESS
    a.plugin->setSharedFiles(sharedList(one.files + QStringList{controlFile(lib, 1), c2, c3, c4}));
    QVERIFY(waitSeeded(a, c4));
    QVERIFY2(ownTorrentsOf(a, one.files).isEmpty(), "a change ended the note of a private torrent's file");
    // deleted: the entry goes
    const QString priv = prof + QStringLiteral("/bt/private-files.json");
    QVERIFY(readJson(priv).value(QStringLiteral("files")).toArray().size() == 1);
    QVERIFY(QFile::remove(one.files.first()));
    a.plugin->setSharedFiles(sharedList({controlFile(lib, 1), c2, c3, c4}));
    QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(priv); }, 5000), "the entry of a deleted file stays");
#endif
}

// ---- a public torrent with its row: its files get no second torrent; one that 6.10 made goes; a torrent that left the
// session leaves its files to bt/seedLibrary as before
void TstBtSeed::noSecondTorrentBesideARow()
{
    const QString root = seedDir(QStringLiteral("seed-double"));
    const QString save = root + QStringLiteral("/data");
    const Made pack = makeData(save, QStringLiteral("pack-two"),
                               {{QStringLiteral("first.bin"), 60000}, {QStringLiteral("second.bin"), 45555}}, false, 41);
    const QString lib = root + QStringLiteral("/lib");
    const QString rowProf = root + QStringLiteral("/row"), libProf = root + QStringLiteral("/old");
    {
        Node a(rowProf);
        a.create();
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        QVERIFY(a.start());
        QCOMPARE(addSeeding(a, pack), pack.id);
        const QString c1 = controlFile(lib, 1);
        a.plugin->setSharedFiles(sharedList(pack.files + QStringList{c1}));
        QVERIFY(waitSeeded(a, c1));
        QVERIFY2(ownTorrentsOf(a, pack.files).isEmpty(), "a second torrent beside the running row");
        a.plugin->stop();
    }
    // a profile of 6.10: library seeds of these files and the row's torrent side by side
    QStringList libIds;
    {
        Node o(libProf);
        o.create();
        o.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        QVERIFY(o.start());
        o.plugin->setSharedFiles(sharedList(pack.files));
        QVERIFY(QTest::qWaitFor([&] { return ownTorrentsOf(o, pack.files).size() == 2; }, 30000));
        libIds = ownTorrentsOf(o, pack.files);
        o.plugin->stop();
    }
    for (const QString &ext : {QStringLiteral(".json"), QStringLiteral(".fastresume"), QStringLiteral(".torrent")}) {
        const QString from = rowProf + QStringLiteral("/bt/torrents/") + pack.id + ext;
        const QString to = libProf + QStringLiteral("/bt/torrents/") + pack.id + ext;
        if (QFile::exists(from))
            QVERIFY(QFile::copy(from, to));
    }
    Node o(libProf);
    o.create();
    o.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
    QVERIFY(o.start());
    QVERIFY(QTest::qWaitFor([&] { return o.be->torrents().contains(pack.id) && o.snap(pack.id).finished; }, 30000));
    o.plugin->setSharedFiles(sharedList(pack.files));
    QVERIFY2(QTest::qWaitFor([&] { return ownTorrentsOf(o, pack.files).isEmpty(); }, 15000), "the torrents 6.10 made stay");
    for (const QString &id : std::as_const(libIds))
        QVERIFY(QTest::qWaitFor([&] { return o.removed.contains(id); }, 10000));
    QVERIFY(o.be->torrents().contains(pack.id));
    QVERIFY(!o.snap(pack.id).paused);
    // the torrent leaves the session (not private): its files are files without an original now
    o.be->removeTorrent(pack.id, false);
    QVERIFY(QTest::qWaitFor([&] { return !o.be->torrents().contains(pack.id); }, 10000));
    o.plugin->setSharedFiles(sharedList(pack.files));
    QVERIFY(QTest::qWaitFor([&] { return ownTorrentsOf(o, pack.files).size() == 2; }, 30000));
}

// ---- the owner's case: one file of a torrent of three wanted, downloaded, its row removed: the same torrent seeds it
// to a peer of the original swarm, the other files are never fetched, nothing of OctoMX's own is made, also after a
// restart
void TstBtSeed::rowlessTorrentSeedsItsOriginal()
{
    const QString root = seedDir(QStringLiteral("seed-owner"));
    const Made pack = makeData(root + QStringLiteral("/src"), QStringLiteral("pack-three"),
                               {{QStringLiteral("a-part.bin"), 70001}, {QStringLiteral("b-part.bin"), 90002},
                                {QStringLiteral("c-part.bin"), 50003}},
                               false, 51);
    Node s(root + QStringLiteral("/s"));
    s.create();
    QVERIFY(s.start());
    QCOMPARE(addSeeding(s, pack), pack.id);
    const QString aSave = root + QStringLiteral("/a-data");
    const QString wantedFile = aSave + QStringLiteral("/pack-three/b-part.bin");
    const QString prof = root + QStringLiteral("/a");
    {
        Node a(prof);
        a.create();
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        QVERIFY(a.start());
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), pack.torrent, aSave, false, {1}, &err), pack.id);
        a.ctl->addPeer(pack.id, s.endpoint());
        QVERIFY2(QTest::qWaitFor([&] { return a.snap(pack.id).finished; }, 60000), qPrintable(a.snap(pack.id).statusText));
        QCOMPARE(sha1File(wantedFile), sha1File(pack.files.at(1)));
        const QString c1 = controlFile(root + QStringLiteral("/lib"), 1);
        a.plugin->setSharedFiles(sharedList({wantedFile, c1}));
        QVERIFY(waitSeeded(a, c1));
        QVERIFY(rowGoes(a, pack.id));
        QTest::qWait(500);
        QVERIFY2(isRowless(a, pack.id), "the torrent left with its row");
        a.plugin->setSharedFiles(sharedList({wantedFile, c1}));
        QTest::qWait(1500);
        QVERIFY2(ownTorrentsOf(a, {wantedFile}).isEmpty(), "OctoMX made a torrent of its own");
        a.plugin->stop();
    }
    s.destroy();   // the first seeder goes: only a has the file now
    Node a(prof);
    a.create();
    a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
    a.plugin->setSharedFiles(sharedList({wantedFile, controlFile(root + QStringLiteral("/lib"), 1)}));
    QVERIFY(a.start());
    QVERIFY2(isRowless(a, pack.id), "not rowless after the restart");
    QVERIFY(QTest::qWaitFor([&] { return a.snap(pack.id).finished && !a.snap(pack.id).paused; }, 20000));
    Node b(root + QStringLiteral("/b"));
    b.create();
    QVERIFY(b.start());
    QString err;
    QCOMPARE(b.be->addTorrent(QString(), pack.torrent, root + QStringLiteral("/b-data"), false, {1}, &err), pack.id);
    b.ctl->addPeer(pack.id, a.endpoint());
    QVERIFY2(QTest::qWaitFor([&] { return b.snap(pack.id).finished; }, 60000), qPrintable(b.snap(pack.id).statusText));
    QCOMPARE(sha1File(root + QStringLiteral("/b-data/pack-three/b-part.bin")), sha1File(pack.files.at(1)));
    QVERIFY(a.snap(pack.id).files.value(0).priority == 0 && a.snap(pack.id).files.value(2).priority == 0);
}

// ---- [mine-614e] the row goes: the plugin says at once that the torrent goes on without it and tells the worker. A
// report the worker made before it took that word (on its way to the plugin, or made while the worker was busy, a
// synced write say) came after it and set the flag back, until the next report (300 ms after the word, later on a busy
// disk): 2 of 4 runs of the whole set failed in rowlessTorrentSeedsItsOriginal there. While the flag was back, the row
// of the same torrent added again was not taken back (Download: was.noRow && takeRowBack): the torrent then went on
// without a row while a row had it. Here such a report is handed in after the word, as the worker's sink gets it
// [rev2 mine-614e] the row goes, comes back, goes, comes back, goes, as fast as the engine can call: the plugin's words 1..5
// (a fresh node numbers them from 1). A settle of word 2 and a report from before all of them are handed in after word
// 5: the word stays. At the end the plugin's flag, the note on the disk and the worker's record (a restart) agree.
// Then the same five words on a second torrent, ending with the row back.
void TstBtSeed::rev2RowWordsInARow()
{
#ifndef MX_BT_ROWLESS
    QSKIP("6.10");
#else
    const QString root = seedDir(QStringLiteral("seed-rev2-words"));
    const QString save = root + QStringLiteral("/data");
    const Made one = makeData(save, QStringLiteral("words-one.bin"), {{QString(), 140003}}, false, 81);
    const Made two = makeData(save, QStringLiteral("words-two.bin"), {{QString(), 120011}}, false, 82);
    QString profile = root + QStringLiteral("/a");
    {
        Node a(profile);
        a.create();
        QVERIFY(a.start());
        QCOMPARE(addSeeding(a, one), one.id);
        QCOMPARE(addSeeding(a, two), two.id);
        a.plugin->setSharedFiles(sharedList(one.files + two.files));
        QTest::qWait(1500);
        auto *sink = dynamic_cast<mx::bt::WorkerSink *>(a.plugin.get());
        QVERIFY(sink);
        const mx::TorrentSnapshot old1 = a.snap(one.id), old2 = a.snap(two.id);
        // one: goes, back, goes, back, goes (words 1..5)
        QVERIFY(rowGoes(a, one.id));
        QVERIFY(a.be->takeRowBack(one.id));
        QVERIFY(rowGoes(a, one.id));
        QVERIFY(a.be->takeRowBack(one.id));
        QVERIFY(rowGoes(a, one.id));
        sink->wNoRowSettled(one.id, 2);
        sink->wSnapshots({old1});
        QVERIFY2(isRowless(a, one.id), "a late settle of an old word, or an old report, undid word 5");
        // two: goes, back, goes, back (words 6..9): ends with its row
        QVERIFY(rowGoes(a, two.id));
        QVERIFY(a.be->takeRowBack(two.id));
        QVERIFY(rowGoes(a, two.id));
        QVERIFY(a.be->takeRowBack(two.id));
        sink->wNoRowSettled(two.id, 7);
        sink->wSnapshots({old2});
        QVERIFY(!isRowless(a, two.id));
        QVERIFY(QTest::qWaitFor([&] { return notesIn(a.profile).contains(one.id); }, 15000));
        QTest::qWait(3000);
        qInfo("rev2: one rowless %d noted %d; two rowless %d noted %d", int(isRowless(a, one.id)), int(notesIn(a.profile).contains(one.id)),
              int(isRowless(a, two.id)), int(notesIn(a.profile).contains(two.id)));
        QVERIFY(isRowless(a, one.id));
        QVERIFY(!isRowless(a, two.id));
        QVERIFY(!notesIn(a.profile).contains(two.id));
        QVERIFY(a.snap(one.id).finished && !a.snap(one.id).paused);
        a.plugin->stop();
    }
    {
        Node b(profile);
        b.create();
        QVERIFY(b.start());
        QVERIFY(QTest::qWaitFor([&] { return b.be->torrents().contains(one.id) && b.be->torrents().contains(two.id); }, 20000));
        b.plugin->setSharedFiles(sharedList(one.files + two.files));
        QTest::qWait(2000);
        qInfo("rev2: after a restart one rowless %d, two rowless %d", int(isRowless(b, one.id)), int(isRowless(b, two.id)));
        QVERIFY(isRowless(b, one.id));
        QVERIFY(!isRowless(b, two.id));
        b.plugin->stop();
    }
#endif
}

void TstBtSeed::rowWordHoldsAgainstAnOlderReport()
{
#ifndef MX_BT_ROWLESS
    QSKIP("6.10: a torrent leaves with its row");
#else
    const QString root = seedDir(QStringLiteral("seed-word"));
    const QString save = root + QStringLiteral("/data");
    const Made one = makeData(save, QStringLiteral("word-file.bin"), {{QString(), 130003}}, false, 71);
    const Made two = makeData(save, QStringLiteral("word-other.bin"), {{QString(), 110009}}, false, 72);
    Node a(root + QStringLiteral("/a"));
    a.create();
    QVERIFY(a.start());
    QCOMPARE(addSeeding(a, one), one.id);
    QCOMPARE(addSeeding(a, two), two.id);
    a.plugin->setSharedFiles(sharedList(one.files + two.files));
    QTest::qWait(1500);
    auto *sink = dynamic_cast<mx::bt::WorkerSink *>(a.plugin.get());
    QVERIFY(sink);
    const mx::TorrentSnapshot before1 = a.snap(one.id), before2 = a.snap(two.id);   // reports made before the word
    QVERIFY(!before1.noRow && !before2.noRow);
    QVERIFY(rowGoes(a, one.id));
    QVERIFY(rowGoes(a, two.id));
    sink->wSnapshots({before1, before2});
    QVERIFY2(isRowless(a, one.id), "a report made before the word undid it");
    QVERIFY2(isRowless(a, two.id), "a report made before the word undid it");
    QVERIFY2(a.be->takeRowBack(two.id), "the row of the torrent added again could not be taken back");
    QVERIFY(!isRowless(a, two.id));
    sink->wSnapshots({before2});   // older than that word too
    QVERIFY(!isRowless(a, two.id));
    // the worker's own reports: the first goes on without its row, the second has its row, also on the disk
    QVERIFY(QTest::qWaitFor([&] { return notesIn(a.profile).contains(one.id); }, 10000));
    QTest::qWait(2000);   // the reports after the note (refreshSoon: 300 and 1500 ms)
    QVERIFY(isRowless(a, one.id) && a.snap(one.id).finished && !a.snap(one.id).paused);
    QVERIFY(a.be->torrents().contains(two.id));
    QVERIFY2(!isRowless(a, two.id), "the row taken back lost to the word before it");
    QVERIFY(!notesIn(a.profile).contains(two.id));
    a.plugin->stop();
#endif
}

// ---- unshared: it stops (no peer gets anything), held out of the session from the next start; shared again: it seeds
// again without reading its files
void TstBtSeed::rowlessUnshareHoldsAndShareResumes()
{
    const QString root = seedDir(QStringLiteral("seed-hold"));
    const QString save = root + QStringLiteral("/data");
    const Made one = makeData(save, QStringLiteral("held-file.bin"), {{QString(), 120007}}, false, 61);
    const QString prof = root + QStringLiteral("/a");
    {
        Node a(prof);
        a.create();
        QVERIFY(a.start());
        QCOMPARE(addSeeding(a, one), one.id);
        a.plugin->setSharedFiles(sharedList(one.files));
        QTest::qWait(1500);
        QVERIFY(rowGoes(a, one.id));
        QTest::qWait(500);
        QVERIFY(isRowless(a, one.id));
        const mx::PublishInfo pi = a.plugin->publishInfo(shared(one.files.first()));
#ifdef MX_BT_ROWLESS
        QCOMPARE(int(pi.reason), int(mx::PublishReason::BtKeptTorrent));
#endif
        a.plugin->setSharedFiles({});
        QVERIFY(QTest::qWaitFor([&] { return a.snap(one.id).paused; }, 15000));
        a.plugin->stop();
    }
    Node a(prof);
    a.create();
    a.plugin->setSharedFiles({});
    QVERIFY(a.start());
    QTest::qWait(1500);
    QVERIFY(a.be->torrents().contains(one.id));
    QVERIFY(a.snap(one.id).paused);
    QVERIFY(isRowless(a, one.id));
    a.plugin->setSharedFiles(sharedList(one.files));
    QVERIFY2(QTest::qWaitFor([&] { return !a.snap(one.id).paused && a.snap(one.id).finished; }, 20000), qPrintable(a.snap(one.id).statusText));
    QVERIFY(!a.snap(one.id).statusText.startsWith(QStringLiteral("Checking")));
    Node b(root + QStringLiteral("/b"));
    b.create();
    QVERIFY(b.start());
    QString err;
    QCOMPARE(b.be->addTorrent(QString(), one.torrent, root + QStringLiteral("/b-data"), false, {}, &err), one.id);
    b.ctl->addPeer(one.id, a.endpoint());
    QVERIFY2(QTest::qWaitFor([&] { return b.snap(one.id).finished; }, 60000), qPrintable(b.snap(one.id).statusText));
}

// ---- its file deleted or changed while its folder is there: it leaves for good; its folder away (#47): it waits
void TstBtSeed::rowlessFileGoneChangedOrOffline()
{
    const QString root = seedDir(QStringLiteral("seed-gone"));
    const Made gone = makeData(root + QStringLiteral("/d1"), QStringLiteral("going.bin"), {{QString(), 50001}}, false, 71);
    const Made changed = makeData(root + QStringLiteral("/d2"), QStringLiteral("changing.bin"), {{QString(), 50002}}, false, 72);
    const QString disk = root + QStringLiteral("/d3"), away = root + QStringLiteral("/d3-away");
    const Made offline = makeData(disk, QStringLiteral("travelling.bin"), {{QString(), 50003}}, false, 73);
    Node a(root + QStringLiteral("/a"));
    a.create();
    QVERIFY(a.start());
    for (const Made *m : {&gone, &changed, &offline})
        QCOMPARE(addSeeding(a, *m), m->id);
    const QStringList all = gone.files + changed.files + offline.files;
    a.plugin->setSharedFiles(sharedList(all));
    QTest::qWait(1500);
    for (const Made *m : {&gone, &changed, &offline})
        QVERIFY(rowGoes(a, m->id));
    // the session's thread took them without their rows (their notes are on the disk) before their files change: on a
    // busy disk it got there after the files had gone, and the three left with their rows
    for (const Made *m : {&gone, &changed, &offline})
        QVERIFY2(QTest::qWaitFor([&] { return noted(a, m->id); }, 60000), qPrintable(m->id));
    for (const Made *m : {&gone, &changed, &offline})
        QVERIFY2(isRowless(a, m->id), qPrintable(m->id));
    // gone and changed
    QVERIFY(QFile::remove(gone.files.first()));
    {
        QFile f(changed.files.first());
        QVERIFY(f.open(QIODevice::Append));
        f.write("edited");
    }
    // the folder of the third is away
    auto *sink = dynamic_cast<mx::OfflineFilesSink *>(a.plugin.get());
    QVERIFY(sink);
    QVERIFY(QDir().rename(disk, away));
    sink->setOfflineFiles(offline.files);
    a.plugin->setSharedFiles(sharedList(changed.files));
    QVERIFY2(QTest::qWaitFor([&] { return a.removed.contains(gone.id) && a.removed.contains(changed.id); }, 15000),
             "a rowless torrent whose file is gone or changed stays");
    QVERIFY(QTest::qWaitFor([&] { return !noted(a, gone.id) && !noted(a, changed.id); }, 15000));   // a replace refused on Windows waits 5 s
    QVERIFY(QTest::qWaitFor([&] { return a.snap(offline.id).paused; }, 15000));
    QTest::qWait(1500);
    QVERIFY2(!a.removed.contains(offline.id) && a.be->torrents().contains(offline.id), "a torrent whose folder is away went");
    QVERIFY(QDir().rename(away, disk));
    sink->setOfflineFiles({});
    a.plugin->setSharedFiles(sharedList(changed.files + offline.files));
    QVERIFY2(QTest::qWaitFor([&] { return !a.snap(offline.id).paused && a.snap(offline.id).finished; }, 20000), qPrintable(a.snap(offline.id).statusText));
    QVERIFY(isRowless(a, offline.id));
}

// ---- the seed limit stops a rowless torrent; "remove" cannot remove it (no row; its record is what keeps the files of a
// private torrent from a torrent of OctoMX): it is kept, stopped. A torrent with its row is removed as before
void TstBtSeed::rowlessSeedLimitStopsButKeepsIt()
{
    const QString root = seedDir(QStringLiteral("seed-limit"));
    const Made kept = makeData(root + QStringLiteral("/d1"), QStringLiteral("limit-kept.bin"), {{QString(), 200003}}, false, 81);
    const Made withRow = makeData(root + QStringLiteral("/d2"), QStringLiteral("limit-row.bin"), {{QString(), 200004}}, false, 82);
    Node a(root + QStringLiteral("/a"));
    a.create();
    QVERIFY(a.start());
    setLimits(a, 0.5, QStringLiteral("remove"));
    QCOMPARE(addSeeding(a, kept), kept.id);
    QCOMPARE(addSeeding(a, withRow), withRow.id);
    a.plugin->setSharedFiles(sharedList(kept.files + withRow.files));
    QTest::qWait(1500);
    QVERIFY(rowGoes(a, kept.id));
    QTest::qWait(500);
    QVERIFY(isRowless(a, kept.id));
    Node b(root + QStringLiteral("/b"));
    b.create();
    QVERIFY(b.start());
    for (const Made *m : {&kept, &withRow}) {
        QString err;
        QCOMPARE(b.be->addTorrent(QString(), m->torrent, root + QStringLiteral("/b-data"), false, {}, &err), m->id);
        b.ctl->addPeer(m->id, a.endpoint());
    }
    QVERIFY(QTest::qWaitFor([&] { return b.snap(kept.id).finished && b.snap(withRow.id).finished; }, 60000));
    QVERIFY2(QTest::qWaitFor([&] { return a.removed.contains(withRow.id); }, 20000), "the row's torrent was not removed by its limit");
    QVERIFY2(QTest::qWaitFor([&] { return a.snap(kept.id).paused; }, 20000), qPrintable(a.snap(kept.id).statusText));
    QTest::qWait(2000);
    QVERIFY2(!a.removed.contains(kept.id) && isRowless(a, kept.id), "the rowless torrent was removed by its limit");
}

// ---- the sidecar: it survives what 6.10 does to the record; one without its record goes at the start; a row taken back
// removes it; a torrent without a sidecar is never made rowless by the start
void TstBtSeed::rowlessSidecarRules()
{
#ifndef MX_BT_ROWLESS
    QFAIL("6.10 has no torrents without a row");
#else
    const QString root = seedDir(QStringLiteral("seed-sidecar"));
    const Made kept = makeData(root + QStringLiteral("/d1"), QStringLiteral("side-kept.bin"), {{QString(), 30001}}, false, 91);
    const Made back = makeData(root + QStringLiteral("/d2"), QStringLiteral("side-back.bin"), {{QString(), 30002}}, false, 92);
    const Made plain = makeData(root + QStringLiteral("/d3"), QStringLiteral("side-plain.bin"), {{QString(), 30003}}, false, 93);
    const QString prof = root + QStringLiteral("/a");
    const QString stale = QStringLiteral("0123456789abcdef0123456789abcdef01234567");
    {
        Node a(prof);
        a.create();
        QVERIFY(a.start());
        for (const Made *m : {&kept, &back, &plain})
            QCOMPARE(addSeeding(a, *m), m->id);
        a.plugin->setSharedFiles(sharedList(kept.files + back.files + plain.files));
        QTest::qWait(1500);
        QVERIFY(a.be->keepWithoutRow(kept.id));
        QVERIFY(a.be->keepWithoutRow(back.id));
        QVERIFY(QTest::qWaitFor([&] { return noted(a, kept.id) && noted(a, back.id); }, 30000));
        QVERIFY(a.be->takeRowBack(back.id));
        QVERIFY(QTest::qWaitFor([&] { return !a.snap(back.id).noRow && !noted(a, back.id); }, 30000));
        a.plugin->stop();
        // what 6.10 does: it writes the record again with the keys it knows (here: the record as it is, rewritten)
        QFile f(prof + QStringLiteral("/bt/torrents/") + kept.id + QStringLiteral(".json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray json = f.readAll();
        f.close();
        QVERIFY(!json.contains("noRow"));
        QVERIFY(setNote(prof, stale, QJsonObject{{QStringLiteral("files"), QJsonArray{QJsonObject{
            {QStringLiteral("path"), root + QStringLiteral("/d1/x.bin")}, {QStringLiteral("size"), 1}, {QStringLiteral("mtime"), 1}}}}}));
    }
    Node a(prof);
    a.create();
    a.plugin->setSharedFiles(sharedList(kept.files + back.files + plain.files));
    QVERIFY(a.start());
    QVERIFY(isRowless(a, kept.id));
    QVERIFY(!a.snap(back.id).noRow);
    QVERIFY(!a.snap(plain.id).noRow);
    QVERIFY2(QTest::qWaitFor([&] { return !noted(a, stale); }, 15000), "a note without its record stays");   // as above
    QVERIFY(noted(a, kept.id));
#endif
}

// ---- one file of several no longer shared: the torrent stops, and the other files say which one keeps it from seeding
void TstBtSeed::otherFileUnsharedIsNamed()
{
#ifndef MX_BT_ROWLESS
    QFAIL("6.10 says only \"no longer shared\" for the files that are shared");
#else
    const QString root = seedDir(QStringLiteral("seed-other"));
    const QString save = root + QStringLiteral("/data");
    const Made pack = makeData(save, QStringLiteral("pack-four"),
                               {{QStringLiteral("a-kept.bin"), 40001}, {QStringLiteral("b-dropped.bin"), 40002}}, false, 101);
    const Made rowPack = makeData(save, QStringLiteral("pack-five"),
                                  {{QStringLiteral("a-stays.bin"), 40003}, {QStringLiteral("b-leaves.bin"), 40004}}, false, 102);
    Node a(root + QStringLiteral("/a"));
    a.create();
    QVERIFY(a.start());
    QCOMPARE(addSeeding(a, pack), pack.id);
    QCOMPARE(addSeeding(a, rowPack), rowPack.id);
    a.plugin->setSharedFiles(sharedList(pack.files + rowPack.files));
    QTest::qWait(1500);
    QVERIFY(a.be->keepWithoutRow(pack.id));
    QTest::qWait(500);
    a.plugin->setSharedFiles(sharedList({pack.files.at(0), rowPack.files.at(0)}));
    QVERIFY(QTest::qWaitFor([&] { return a.snap(pack.id).paused && a.snap(rowPack.id).paused; }, 15000));
    QTest::qWait(1200);   // the plugin's index of the torrents' files is made again
    for (const auto &c : {qMakePair(pack.files.at(0), QStringLiteral("b-dropped.bin")), qMakePair(rowPack.files.at(0), QStringLiteral("b-leaves.bin"))}) {
        const mx::PublishInfo pi = a.plugin->publishInfo(shared(c.first));
        QCOMPARE(int(pi.state), int(mx::PublishState::NotPossible));
        QCOMPARE(int(pi.reason), int(mx::PublishReason::BtOtherFileUnshared));
        QCOMPARE(pi.args.value(0).toString(), c.second);
    }
#endif
}

// ---- a rowless torrent takes the paced DHT turns of the shared files; a private one never
void TstBtSeed::privateRowlessNeverTakesDhtTurns()
{
    const QString root = seedDir(QStringLiteral("seed-dht"));
    const Made pub = makeData(root + QStringLiteral("/d1"), QStringLiteral("turn-public.bin"), {{QString(), 30011}}, false, 111);
    const Made priv = makeData(root + QStringLiteral("/d2"), QStringLiteral("turn-private.bin"), {{QString(), 30012}}, true, 112);
    Node a(root + QStringLiteral("/a"));
    a.create();
    a.settings.setValue(QString(mx::keys::bt::DhtBootstrapNodes), QStringList());
    a.settings.setValue(QString(mx::keys::bt::Dht), true);   // no node: nothing leaves the loopback
    QTest::qWait(800);
    QVERIFY(a.start());
    QCOMPARE(addSeeding(a, pub), pub.id);
    QCOMPARE(addSeeding(a, priv), priv.id);
    a.plugin->setSharedFiles(sharedList(pub.files + priv.files));
    QTest::qWait(1500);
    QVERIFY(rowGoes(a, pub.id));
    QVERIFY(rowGoes(a, priv.id));
    auto *src = dynamic_cast<mx::DhtCountsSource *>(a.plugin.get());
    QVERIFY(src);
    QVERIFY2(QTest::qWaitFor([&] { return src->dhtCounts().librarySeeds == 1; }, 10000),
             qPrintable(QStringLiteral("torrents in the DHT turns: %1").arg(src->dhtCounts().librarySeeds)));
    QTest::qWait(2500);
    QCOMPARE(src->dhtCounts().librarySeeds, 1);
    QVERIFY(isRowless(a, priv.id));
}

namespace {
QJsonObject readJson(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
}

bool writeJson(const QString &path, const QJsonObject &o)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(QJsonDocument(o).toJson()) > 0;
}

// every file under dir, hidden ones too (a part file is ".<hash>.parts")
QStringList filesUnder(const QString &dir)
{
    QStringList out;
    QDirIterator it(dir, QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext())
        out << it.next();
    return out;
}
} // namespace

// ---- the note says where each covered file was and on which drive; a drive that is not there (taken out, a network
// share away) is waited for, at most 90 days from when it was first seen away; then the torrent ends
void TstBtSeed::rowlessDriveAwayWaitsNinetyDays()
{
#ifndef MX_BT_ROWLESS
    QFAIL("6.10 has no torrents without a row");
#else
    const QString root = seedDir(QStringLiteral("seed-away"));
    const Made one = makeData(root + QStringLiteral("/d1"), QStringLiteral("on-a-drive.bin"), {{QString(), 30021}}, false, 121);
    const QString prof = root + QStringLiteral("/a");
    {
        Node a(prof);
        a.create();
        QVERIFY(a.start());
        QCOMPARE(addSeeding(a, one), one.id);
        a.plugin->setSharedFiles(sharedList(one.files));
        QTest::qWait(1500);
        QVERIFY(a.be->keepWithoutRow(one.id));
        QVERIFY(QTest::qWaitFor([&] { return noted(a, one.id); }, 5000));
        a.plugin->stop();
    }
    // its file as if on a drive that is not there now (an invented mount point)
    const QString drive = QStringLiteral("/seed611-no-such-drive");
    QVERIFY(!QFileInfo::exists(drive));
    QJsonObject note = noteOf(prof, one.id);
    QJsonArray files = note.value(QStringLiteral("files")).toArray();
    QCOMPARE(files.size(), 1);
    QJsonObject f = files.at(0).toObject();
    QVERIFY2(!f.value(QStringLiteral("root")).toString().isEmpty(), "the note does not say which drive the file is on");
    f.insert(QStringLiteral("path"), drive + QStringLiteral("/folder/on-a-drive.bin"));
    f.insert(QStringLiteral("root"), drive);
    files.replace(0, f);
    note.insert(QStringLiteral("files"), files);
    QVERIFY(setNote(prof, one.id, note));
    {
        Node a(prof);
        a.create();
        a.plugin->setSharedFiles(sharedList(one.files));
        QVERIFY(a.start());
        QTest::qWait(1500);
        QVERIFY2(a.be->torrents().contains(one.id) && !a.removed.contains(one.id), "a torrent whose drive is away ended");
        QVERIFY(QTest::qWaitFor([&] { return noteOf(prof, one.id).value(QStringLiteral("files")).toArray().at(0).toObject().contains(QStringLiteral("awaySince")); }, 5000));
        const QJsonObject now = noteOf(prof, one.id);
        const qint64 since = qint64(now.value(QStringLiteral("files")).toArray().at(0).toObject().value(QStringLiteral("awaySince")).toDouble());
        QVERIFY2(since > 0, "the day it was first seen away is not noted");
        a.plugin->stop();
    }
    // 91 days later
    note = noteOf(prof, one.id);
    files = note.value(QStringLiteral("files")).toArray();
    f = files.at(0).toObject();
    f.insert(QStringLiteral("awaySince"), double(QDateTime::currentMSecsSinceEpoch() - 91LL * 24 * 3600 * 1000));
    files.replace(0, f);
    note.insert(QStringLiteral("files"), files);
    QVERIFY(setNote(prof, one.id, note));
    Node a(prof);
    a.create();
    QVERIFY(a.start());
    QVERIFY2(QTest::qWaitFor([&] { return !a.be->torrents().contains(one.id); }, 10000), "away for 91 days and still kept");
    QVERIFY(QTest::qWaitFor([&] { return filesUnder(prof + QStringLiteral("/bt/torrents")).isEmpty(); }, 5000));
    QVERIFY(QFileInfo::exists(one.files.first()));   // its files are never touched
#endif
}

// ---- 1,000 torrents: 50 downloaded (one file of two: a part file each), 950 with their data here, 300 of them private.
// Rows removed with their files, torrents kept without their rows whose files are then deleted (while running and
// while the program is closed), private torrents removed with their files kept and then deleted: nothing of any of
// them stays (records, resume data, .torrent, notes, part files, private-files.json)
void TstBtSeed::thousandTorrentsLeaveNothingBehind()
{
    const QString root = seedDir(QStringLiteral("seed-thousand"));
    const QString srcDir = root + QStringLiteral("/src"), dlDir = root + QStringLiteral("/dl"), local = root + QStringLiteral("/local");
    const QString prof = root + QStringLiteral("/a");
    QList<Made> fetched, mine;
    for (int i = 0; i < 50; ++i)
        fetched << makeData(srcDir, QStringLiteral("two-%1").arg(i, 3, 10, QLatin1Char('0')),
                            {{QStringLiteral("a-wanted.bin"), 20000 + i}, {QStringLiteral("b-other.bin"), 30000 + i}}, false, 1000 + quint32(i) * 2);
    for (int i = 0; i < 950; ++i)
        mine << makeData(local + QStringLiteral("/f%1").arg(i / 100), QStringLiteral("item-%1.bin").arg(i, 4, 10, QLatin1Char('0')),
                         {{QString(), 3000 + i * 7}}, i >= 650, 5000 + quint32(i));
    Node s(root + QStringLiteral("/s"));
    s.create();
    QVERIFY(s.start());
    QString err;
    for (const Made &m : std::as_const(fetched))
        QCOMPARE(s.be->addTorrent(QString(), m.torrent, m.save, false, {}, &err), m.id);
    QVERIFY(QTest::qWaitFor([&] {
        for (const Made &m : std::as_const(fetched))
            if (!s.snap(m.id).finished) return false;
        return true;
    }, 120000));
    QStringList wantedFiles;
    {
        Node a(prof);
        a.create();
        QVERIFY(a.start());
        for (const Made &m : std::as_const(fetched)) {
            QCOMPARE(a.be->addTorrent(QString(), m.torrent, dlDir, false, {0}, &err), m.id);
            a.ctl->addPeer(m.id, s.endpoint());
            wantedFiles << QFileInfo(dlDir + QLatin1Char('/') + QFileInfo(m.files.at(0)).dir().dirName() + QStringLiteral("/a-wanted.bin")).absoluteFilePath();
        }
        for (const Made &m : std::as_const(mine))
            QCOMPARE(a.be->addTorrent(QString(), m.torrent, m.save, false, {}, &err), m.id);
        QVERIFY2(QTest::qWaitFor([&] {
            for (const Made &m : std::as_const(fetched)) if (!a.snap(m.id).finished) return false;
            for (const Made &m : std::as_const(mine)) if (!a.snap(m.id).finished) return false;
            return true;
        }, 300000), "not every torrent finished");
        QCOMPARE(a.be->torrents().size(), 1000);
        QStringList parts;
        for (const QString &p : filesUnder(dlDir))
            if (p.endsWith(QLatin1String(".parts"))) parts << p;
        QVERIFY2(parts.size() == 50, qPrintable(QStringLiteral("part files: %1").arg(parts.size())));
        QStringList all = wantedFiles;
        for (const Made &m : std::as_const(mine)) all << m.files;
        a.plugin->setSharedFiles(sharedList(all));
        QTest::qWait(3000);   // each torrent notes its shared files at its next look
        // MX_SEED_SLOW_SYNC_MS: a slow disk from here on (every sync of the program that much longer)
        const SlowDisk slow(qEnvironmentVariableIntValue("MX_SEED_SLOW_SYNC_MS"));
        const SyncSplit atRemoval = syncSplit();
        QElapsedTimer removalClock;
        removalClock.start();
        // rows with their files: 25 fetched, 300 of mine
        for (int i = 0; i < 25; ++i) a.be->removeTorrent(fetched.at(i).id, true);
        for (int i = 0; i < 300; ++i) a.be->removeTorrent(mine.at(i).id, true);
        // without their rows: 25 fetched, 350 public of mine, 150 private of mine
        int kept = 0;
        for (int i = 25; i < 50; ++i) kept += rowGoes(a, fetched.at(i).id);
        for (int i = 300; i < 650; ++i) kept += rowGoes(a, mine.at(i).id);
        for (int i = 800; i < 950; ++i) kept += rowGoes(a, mine.at(i).id);
        QCOMPARE(kept, 525);
        // private rows removed with their files kept
        for (int i = 650; i < 800; ++i) a.be->removeTorrent(mine.at(i).id, false);
#ifdef MX_BT_ROWLESS
        const auto notes = [&] {   // one file of all (6.11) or one a torrent (the first build of the merge)
            return int(notesIn(prof).size()) + int(QDir(prof + QStringLiteral("/bt/torrents")).entryList({QStringLiteral("*.norow")}, QDir::Files).size());
        };
        // each note is a synced write: the 60 s count only time not spent waiting for the disk (sync_waits.h)
        QElapsedTimer notesClock;
        notesClock.start();
        const syncwaits::Count syncBefore = syncwaits::now();
        const auto syncMs = [&] { return syncwaits::mostOneThreadMs(syncBefore, syncwaits::now()); };
        (void)QTest::qWaitFor([&] { return notes() == 525 || notesClock.elapsed() - syncMs() > 60000; }, 600000);   // [small-611] the counts are checked below, with what was waited for
        qInfo("525 rows removed: %d notes written in %lld ms, of them %lld ms waiting for synced writes (%s)", int(notes()),
              notesClock.elapsed(), syncMs(), splitText(atRemoval, syncSplit()).constData());
        QVERIFY2(notes() == 525, qPrintable(QStringLiteral("notes written: %1").arg(notes())));
#endif
        QTest::qWait(2000);
#ifdef MX_BT_ROWLESS
        QVERIFY2(QFileInfo::exists(prof + QStringLiteral("/bt/private-files.json")), "the private torrents' files are not noted");
#endif
        // deleted outside the program while it runs: the fetched ones and 250 public of mine, and the private ones
        QStringList left = all;
        int notDeleted = 0;
        auto del = [&](const QString &p) { notDeleted += !QFile::remove(p); left.removeAll(p); };
        for (int i = 0; i < 50; ++i) {
            if (i >= 25) del(wantedFiles.at(i));
        }
        for (int i = 300; i < 550; ++i) del(mine.at(i).files.first());
        for (int i = 650; i < 950; ++i) del(mine.at(i).files.first());
        for (int i = 0; i < 300; ++i) left.removeAll(mine.at(i).files.first());
        for (int i = 0; i < 25; ++i) left.removeAll(wantedFiles.at(i));
        QVERIFY2(notDeleted == 0, qPrintable(QStringLiteral("%1 files could not be deleted, first %2").arg(notDeleted).arg(wantedFiles.at(25))));
        // 425 torrents end: the 60 s count only time no thread of the program waited for a sync
        const SyncSplit atDelete = syncSplit();
        const syncwaits::Count deleteSyncs = syncwaits::now();
        QElapsedTimer endClock;
        endClock.start();
        a.plugin->setSharedFiles(sharedList(left));
        (void)QTest::qWaitFor([&] {
            return a.be->torrents().size() == 100 || endClock.elapsed() - syncwaits::mostOneThreadMs(deleteSyncs, syncwaits::now()) > 60000;
        }, 900000);
        qInfo("425 torrents whose files were deleted: %d left after %lld ms, the busiest thread waited %lld ms for syncs (%s)",
              int(a.be->torrents().size()), endClock.elapsed(), syncwaits::mostOneThreadMs(deleteSyncs, syncwaits::now()),
              splitText(atDelete, syncSplit()).constData());
        QVERIFY2(a.be->torrents().size() == 100, qPrintable(QStringLiteral("torrents left: %1").arg(a.be->torrents().size())));
        a.plugin->stop();
    }
    // the last 100 deleted while the program is closed
    for (int i = 550; i < 650; ++i)
        QVERIFY(QFile::remove(mine.at(i).files.first()));
    {
        Node a(prof);
        a.create();
        QVERIFY(a.start());
        a.plugin->setSharedFiles({});
        QVERIFY2(QTest::qWaitFor([&] { return a.be->torrents().isEmpty(); }, 30000),
                 qPrintable(QStringLiteral("torrents left after the start: %1").arg(a.be->torrents().size())));
        QTest::qWait(1500);
        a.plugin->stop();
    }
    const QStringList records = filesUnder(prof + QStringLiteral("/bt/torrents"));
    QVERIFY2(records.isEmpty(), qPrintable(QStringLiteral("%1 files stay, first %2").arg(records.size()).arg(records.value(0))));
    QVERIFY2(!QFileInfo::exists(prof + QStringLiteral("/bt/private-files.json")), "the notes of the private files stay");
    for (const QString &dir : {dlDir, local}) {
        const QStringList stay = filesUnder(dir);
        QVERIFY2(stay.isEmpty(), qPrintable(QStringLiteral("%1 files stay in %2, first %3").arg(stay.size()).arg(dir, stay.value(0))));
    }
    Node a(prof);
    a.create();
    QVERIFY(a.start());
    QVERIFY(a.be->torrents().isEmpty());
}

// ---- audit-611 J: the files of a record that is gone (a crash between the removes) go at the start, also the temporary
// files of a cut write; a file of another kind stays. A record that cannot be restored (no resume data, no .torrent,
// no link; or a second record of a torrent another one holds) goes once its .json was not written for 30 days
void TstBtSeed::strayFilesAndUnrestorableRecordsGo()
{
    const QString root = seedDir(QStringLiteral("seed-strays"));
    const Made one = makeData(root + QStringLiteral("/d1"), QStringLiteral("stays.bin"), {{QString(), 40011}}, false, 131);
    const QString prof = root + QStringLiteral("/a");
    const QString dir = prof + QStringLiteral("/bt/torrents/");
    {
        Node a(prof);
        a.create();
        QVERIFY(a.start());
        QCOMPARE(addSeeding(a, one), one.id);
        QTest::qWait(1500);
        a.plugin->stop();
    }
    QVERIFY(QFileInfo::exists(dir + one.id + QStringLiteral(".json")) && QFileInfo::exists(dir + one.id + QStringLiteral(".fastresume")));
    const QString stray = QStringLiteral("1111111111111111111111111111111111111111");
    const QString lost = QStringLiteral("2222222222222222222222222222222222222222");
    const QString twin = QStringLiteral("3333333333333333333333333333333333333333");
    auto put = [](const QString &path, const QByteArray &data) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
    };
    for (const QString &ext : {QStringLiteral(".fastresume"), QStringLiteral(".torrent"), QStringLiteral(".norow")})
        QVERIFY(put(dir + stray + ext, "left by a crash"));
    QVERIFY(put(dir + one.id + QStringLiteral(".json.Ab12Cd"), "a cut write"));
    QVERIFY(put(dir + QStringLiteral("rowless.json.Zx9Yw8"), "a cut write of the notes"));
    QVERIFY(put(dir + QStringLiteral("notes.txt"), "not ours"));
    QVERIFY(put(dir + QStringLiteral("keep-me.json"), "{\"not\":\"a record\"}"));   // a .json not named as a record: never one
    QVERIFY(writeJson(dir + lost + QStringLiteral(".json"),
                      QJsonObject{{QStringLiteral("id"), lost}, {QStringLiteral("savePath"), root}, {QStringLiteral("name"), QStringLiteral("lost")}}));
    for (const QString &ext : {QStringLiteral(".json"), QStringLiteral(".fastresume"), QStringLiteral(".torrent")})
        if (QFileInfo::exists(dir + one.id + ext))
            QVERIFY(QFile::copy(dir + one.id + ext, dir + twin + ext));
    // [audit-611] a clock of the profile, kept between the starts as the core keeps it
    QByteArray clockKept;
    auto startOnce = [&] {
        mx::ProfileClock clock;
        clock.start(clockKept);
        Node a(prof);
        a.clock = &clock;
        a.create();
        QVERIFY(a.start());
        QVERIFY(a.be->torrents().contains(one.id));
        QTest::qWait(1500);   // the clean-up runs after the start, on the session's thread
        a.plugin->stop();
        clockKept = clock.saved();
    };
    startOnce();
    for (const QString &ext : {QStringLiteral(".fastresume"), QStringLiteral(".torrent"), QStringLiteral(".norow")})
        QVERIFY2(!QFileInfo::exists(dir + stray + ext), qPrintable(stray + ext));
    QVERIFY(!QFileInfo::exists(dir + one.id + QStringLiteral(".json.Ab12Cd")));
#ifdef MX_BT_ROWLESS
    QVERIFY(!QFileInfo::exists(dir + QStringLiteral("rowless.json.Zx9Yw8")));
#endif
    QVERIFY(QFileInfo::exists(dir + QStringLiteral("notes.txt")));
    QVERIFY(QFileInfo::exists(dir + one.id + QStringLiteral(".fastresume")));
    // written now: kept (a step back, a newer version's record)
    QVERIFY(QFileInfo::exists(dir + lost + QStringLiteral(".json")) && QFileInfo::exists(dir + twin + QStringLiteral(".json")));
    // not written for 31 days (or a clock set ahead), failed at two starts in a row, but not a day of running since the
    // first: kept
    for (const QString &id : {lost, twin, QStringLiteral("keep-me")}) {
        QFile f(dir + id + QStringLiteral(".json"));
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(QDateTime::currentDateTime().addDays(-31), QFileDevice::FileModificationTime));
    }
    startOnce();
#ifndef MX_BT_ROWLESS
    QFAIL("6.10 keeps a record that cannot be restored for ever");
#else
    for (const QString &id : {lost, twin})
        QVERIFY2(QFileInfo::exists(dir + id + QStringLiteral(".json")), "removed without a day of running since it first failed");
    QJsonObject counted = readJson(dir + QStringLiteral("unrestorable.json"));
    QJsonObject recs = counted.value(QStringLiteral("records")).toObject();
    for (const QString &id : {lost, twin})
        QCOMPARE(recs.value(id).toObject().value(QStringLiteral("starts")).toInt(), 2);
    for (const QString &id : recs.keys())   // whatever was counted: a day of running
        recs.insert(id, QJsonObject{{QStringLiteral("starts"), 2}, {QStringLiteral("ranMs"), 25.0 * 3600 * 1000}});
    counted.insert(QStringLiteral("records"), recs);
    QVERIFY(writeJson(dir + QStringLiteral("unrestorable.json"), counted));
    // a day of running, the .json not written for 31 days, but 30 days have not passed on the profile's clock since
    // they first failed: kept, also with a wall clock a year ahead (the profile's clock moves at most 7 days a start)
    struct Unshift { ~Unshift() { mx::ProfileClock::setWallShiftForTest(0); mx::ProfileClock::setShiftForTest(0); } } unshift;
    mx::ProfileClock::setWallShiftForTest(365LL * 24 * 3600 * 1000);
    startOnce();
    for (const QString &id : {lost, twin})
        QVERIFY2(QFileInfo::exists(dir + id + QStringLiteral(".json")), "removed before 30 days on the profile's clock");
    mx::ProfileClock::setWallShiftForTest(0);
    counted = readJson(dir + QStringLiteral("unrestorable.json"));
    recs = counted.value(QStringLiteral("records")).toObject();
    for (const QString &id : {lost, twin})
        QVERIFY(recs.value(id).toObject().value(QStringLiteral("since")).toDouble() > 0);
    // a young .json (a record written now, by the wall clock) stays whatever the profile's clock says
    {
        QFile f(dir + twin + QStringLiteral(".json"));
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(QDateTime::currentDateTime(), QFileDevice::FileModificationTime));
    }
    // and 31 days later on the profile's clock: gone at this start
    mx::ProfileClock::setShiftForTest(31LL * 24 * 3600 * 1000);
    startOnce();
    QVERIFY2(QFileInfo::exists(dir + twin + QStringLiteral(".json")), "a young record was removed");
    {
        QFile f(dir + twin + QStringLiteral(".json"));
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(QDateTime::currentDateTime().addDays(-31), QFileDevice::FileModificationTime));
    }
    startOnce();
#endif
    for (const QString &id : {lost, twin})
        for (const QString &ext : {QStringLiteral(".json"), QStringLiteral(".fastresume"), QStringLiteral(".torrent")})
            QVERIFY2(!QFileInfo::exists(dir + id + ext), qPrintable(id + ext));
    for (const QString &ext : {QStringLiteral(".json"), QStringLiteral(".fastresume"), QStringLiteral(".torrent")})
        QVERIFY2(QFileInfo::exists(dir + one.id + ext), qPrintable(one.id + ext));
    QVERIFY2(QFileInfo::exists(dir + QStringLiteral("keep-me.json")), "a .json that is no record was taken for one and removed");
}

// ---- a profile an earlier version made (MX_SEED_OLD_PROFILE_MAKE=<folder>: this test, built against 6.10, makes it;
// MX_SEED_OLD_PROFILE=<folder>: built against 6.11, it checks the first start; tools: build/oldprofile.sh). What the
// earlier version left goes at the first start in the background; nothing of doubt is touched
void TstBtSeed::oldProfileIsCleaned()
{
    const QString make = qEnvironmentVariable("MX_SEED_OLD_PROFILE_MAKE"), check = qEnvironmentVariable("MX_SEED_OLD_PROFILE");
    if (make.isEmpty() && check.isEmpty())
        QSKIP("set MX_SEED_OLD_PROFILE_MAKE (an earlier version's build) or MX_SEED_OLD_PROFILE (this one)");
    const QString base = make.isEmpty() ? check : make;
    const QString prof = base + QStringLiteral("/a"), dl = base + QStringLiteral("/dl"), dir = prof + QStringLiteral("/bt/torrents/");
    const QString foreign = QStringLiteral("5555555555555555555555555555555555555555");   // another program's part file
    if (!make.isEmpty()) {
        QDir(base).removeRecursively();
        const Made kept = makeData(base + QStringLiteral("/local"), QStringLiteral("old-kept.bin"), {{QString(), 30031}}, false, 151);
        const Made cut = makeData(base + QStringLiteral("/local"), QStringLiteral("old-cut.bin"), {{QString(), 30032}}, false, 152);
        const Made dead = makeData(base + QStringLiteral("/local"), QStringLiteral("old-dead.bin"), {{QString(), 30033}}, false, 153);
        const Made two = makeData(base + QStringLiteral("/src"), QStringLiteral("old-two"),
                                  {{QStringLiteral("a-wanted.bin"), 20001}, {QStringLiteral("b-other.bin"), 30001}}, false, 154);
        Node s(base + QStringLiteral("/s"));
        s.create();
        QVERIFY(s.start());
        QCOMPARE(addSeeding(s, two), two.id);
        {
            Node a(prof);
            a.create();
            QVERIFY(a.start());
            for (const Made *m : {&kept, &cut, &dead})
                QCOMPARE(addSeeding(a, *m), m->id);
            QString err;
            QCOMPARE(a.be->addTorrent(QString(), two.torrent, dl, false, {0}, &err), two.id);
            a.ctl->addPeer(two.id, s.endpoint());
            QVERIFY(QTest::qWaitFor([&] { return a.snap(two.id).finished; }, 60000));
            a.be->removeTorrent(two.id, false);   // its part file stays (an earlier version)
            QTest::qWait(2000);
            a.plugin->stop();
        }
        QVERIFY(QFile::remove(dir + cut.id + QStringLiteral(".json")));   // a crash between the removes
        QVERIFY(QFile::remove(dir + dead.id + QStringLiteral(".fastresume")));
        QFile::remove(dir + dead.id + QStringLiteral(".torrent"));
        {
            QFile f(dir + dead.id + QStringLiteral(".json"));
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.setFileTime(QDateTime::currentDateTime().addDays(-40), QFileDevice::FileModificationTime));
        }
        QFile other(dl + QStringLiteral("/.") + foreign + QStringLiteral(".parts"));
        QVERIFY(other.open(QIODevice::WriteOnly) && other.write("another program's") > 0);
        QVERIFY(writeJson(base + QStringLiteral("/made.json"),
                          QJsonObject{{QStringLiteral("kept"), kept.id}, {QStringLiteral("cut"), cut.id}, {QStringLiteral("dead"), dead.id},
                                      {QStringLiteral("two"), two.id}}));
        QVERIFY(QFileInfo::exists(dl + QStringLiteral("/.") + two.id + QStringLiteral(".parts")));
        QVERIFY(QFileInfo::exists(dir + cut.id + QStringLiteral(".fastresume")));
        return;
    }
#ifndef MX_BT_ROWLESS
    QFAIL("checked with 6.11 only");
#else
    const QJsonObject ids = readJson(base + QStringLiteral("/made.json"));
    const QString kept = ids.value(QStringLiteral("kept")).toString(), cut = ids.value(QStringLiteral("cut")).toString();
    const QString dead = ids.value(QStringLiteral("dead")).toString(), two = ids.value(QStringLiteral("two")).toString();
    QVERIFY(!kept.isEmpty() && !two.isEmpty());
    Node a(prof);
    a.create();
    QVERIFY(a.start());
    QVERIFY(a.be->torrents().contains(kept));
    QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(dir + cut + QStringLiteral(".fastresume")); }, 10000), "the stray files stay");
    QVERIFY(!QFileInfo::exists(dir + cut + QStringLiteral(".torrent")));
    QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(dir + dead + QStringLiteral(".json")); }, 10000), "the dead record stays");
    QVERIFY(QFileInfo::exists(dir + kept + QStringLiteral(".json")) && QFileInfo::exists(dir + kept + QStringLiteral(".fastresume")));
    // the part file: only when the caller says the torrent is gone; another program's and a held torrent's stay
    QVERIFY(QFileInfo::exists(dl + QStringLiteral("/.") + two + QStringLiteral(".parts")));
    a.be->removeLeftPartFiles({dl}, {kept, two});
    QVERIFY2(QTest::qWaitFor([&] { return !QFileInfo::exists(dl + QStringLiteral("/.") + two + QStringLiteral(".parts")); }, 10000),
             "the part file of a torrent that is gone stays");
    QVERIFY(QFileInfo::exists(dl + QStringLiteral("/.") + foreign + QStringLiteral(".parts")));
    QVERIFY(QFileInfo::exists(dl + QStringLiteral("/old-two/a-wanted.bin")));
#endif
}

// ---- a torrent without its row held out of the session (its files not shared at the start) is held: its upload totals
// stay; removed, it is not
void TstBtSeed::heldTorrentIsHeld()
{
#ifndef MX_BT_ROWLESS
    QFAIL("6.10 has no torrents without a row");
#else
    const QString root = seedDir(QStringLiteral("seed-holds"));
    const Made one = makeData(root + QStringLiteral("/d1"), QStringLiteral("held.bin"), {{QString(), 40021}}, false, 141);
    const QString prof = root + QStringLiteral("/a");
    {
        Node a(prof);
        a.create();
        QVERIFY(a.start());
        QCOMPARE(addSeeding(a, one), one.id);
        a.plugin->setSharedFiles(sharedList(one.files));
        QTest::qWait(1500);
        QVERIFY(a.be->keepWithoutRow(one.id));
        a.plugin->setSharedFiles({});
        QVERIFY(QTest::qWaitFor([&] { return a.snap(one.id).paused; }, 15000));
        a.plugin->stop();
    }
    Node a(prof);
    a.create();
    a.plugin->setSharedFiles({});
    QVERIFY(a.start());
    QTest::qWait(1000);
    QVERIFY(a.be->holdsTorrent(one.id));
    // audit-611: the clean-up of the upload totals keeps what TorrentBackend::torrents() names
    QVERIFY2(a.be->torrents().contains(one.id), "a torrent held out of the session is not named by torrents()");
    QVERIFY(a.snap(one.id).noRow);
    QVERIFY(!a.be->holdsTorrent(QStringLiteral("4444444444444444444444444444444444444444")));
    a.be->removeTorrent(one.id, false);
    QVERIFY(!a.be->holdsTorrent(one.id));
    QVERIFY(!a.be->torrents().contains(one.id));
#endif
}

// ---- 200 rows removed at once (one action of the user), on a disk that takes 20 ms more for every sync. Each row's
// call returns at once (the window is never held: the facade posts to the session's thread). The session's thread
// answers the next request (a pause of another torrent, behind the 200) after what the notes cost; 6.11 writes them
// with one synced write, so it is not held for a sync a row. Then 100 more rows and the program closed at once: the stop
// waits for their notes too (one write), and saves the resume data of every torrent as always
namespace {
QList<Made> manyOf(const QString &dir, const QString &stem, int n, qint64 size, quint32 seed)
{
    QList<Made> out;
    for (int i = 0; i < n; ++i)
        out << makeData(dir + QStringLiteral("/f%1").arg(i / 50), stem + QStringLiteral("-%1.bin").arg(i, 3, 10, QLatin1Char('0')),
                        {{QString(), size + i}}, false, seed + quint32(i));
    return out;
}
} // namespace

namespace {
// how long the session's thread takes to get to a request given now (behind what it was given before)
#ifdef MX_BT_NOTES_BATCHED
qint64 sessionThreadAnswersIn(Node &n, int ms = 600000)
{
    QElapsedTimer c;
    c.start();
    auto done = std::make_shared<bool>(false);
    impl(n)->afterSessionThread([done] { *done = true; });
    (void)QTest::qWaitFor([done] { return *done; }, ms);   // [small-611] *done says whether it answered
    return *done ? c.elapsed() : -1;
}
// the session's thread idle: it answers within 300 ms and started no sync for `quietMs` (35 s: the periodic save of
// the resume data after the adds is over too)
bool waitForQuiet(Node &n, qint64 quietMs = 35000, int ms = 900000)
{
    QElapsedTimer total, since;
    total.start();
    since.start();
    qint64 last = syncwaits::calls();
    while (total.elapsed() < ms) {
        const qint64 answer = sessionThreadAnswersIn(n, ms);
        if (const qint64 now = syncwaits::calls(); now != last || answer > 300) {
            last = now;
            since.restart();
        } else if (since.elapsed() >= quietMs) {
            return true;
        }
        QTest::qWait(500);
    }
    return false;
}
#endif
} // namespace

void TstBtSeed::manyRowsGoTogether()
{
#ifndef MX_BT_NOTES_BATCHED
    QSKIP("the notes are written one a torrent in this build");
#else
    const QString root = seedDir(QStringLiteral("seed-many"));
    const QList<Made> first = manyOf(root + QStringLiteral("/one"), QStringLiteral("many"), 200, 2000, 7000);
    const QList<Made> second = manyOf(root + QStringLiteral("/two"), QStringLiteral("more"), 100, 4000, 8000);
    const QString prof = root + QStringLiteral("/a");
    QStringList all;
    for (const Made &m : first + second)
        all << m.files;
    Node a(prof);
    a.create();
    QVERIFY(a.start());
    QString err;
    for (const Made &m : first + second)
        QCOMPARE(a.be->addTorrent(QString(), m.torrent, m.save, false, {}, &err), m.id);
    QVERIFY2(QTest::qWaitFor([&] {
        for (const Made &m : first + second)
            if (!a.snap(m.id).finished) return false;
        return true;
    }, 300000), "not every torrent finished");
    a.plugin->setSharedFiles(sharedList(all));
    QTest::qWait(3000);   // each torrent notes its shared files at its next look
    QElapsedTimer settle;
    settle.start();
    QVERIFY2(waitForQuiet(a), "the session's thread did not become idle");
    const qint64 settleMs = settle.elapsed();
    const qint64 idleMs = sessionThreadAnswersIn(a);
    qint64 callsMs = 0, answeredMs = 0, notedMs = 0, syncs = 0, writes = 0, stopMs = 0, stopSyncs = 0, stopWrites = 0;
    {
        const SlowDisk slow(20);
        const qint64 syncs0 = syncwaits::calls(), writes0 = impl(a)->counts().rowlessWrites;
        QElapsedTimer clock;
        clock.start();
        int kept = 0;
        for (const Made &m : first)
            kept += rowGoes(a, m.id);
        callsMs = clock.elapsed();
        QCOMPARE(kept, 200);
        answeredMs = sessionThreadAnswersIn(a);   // behind the 200
#ifdef MX_BT_ROWLESS
        QVERIFY2(QTest::qWaitFor([&] { return notesIn(prof).size() == 200; }, 600000), qPrintable(QStringLiteral("noted: %1").arg(notesIn(prof).size())));
#endif
        notedMs = clock.elapsed();
        syncs = syncwaits::calls() - syncs0;
        writes = impl(a)->counts().rowlessWrites - writes0;
        QVERIFY2(QTest::qWaitFor([&] {
            for (const Made &m : first)
                if (!isRowless(a, m.id)) return false;
            return true;
        }, 60000), "a torrent did not stay without its row");
        // 100 more, and the program is closed at once
        for (const Made &m : second)
            QVERIFY(rowGoes(a, m.id));
        const qint64 syncs1 = syncwaits::calls(), writes1 = impl(a)->counts().rowlessWrites;
        QElapsedTimer stopClock;
        stopClock.start();
        a.plugin->stop();
        stopMs = stopClock.elapsed();
        stopSyncs = syncwaits::calls() - syncs1;
        stopWrites = impl(a)->counts().rowlessWrites - writes1;
    }
    qInfo("after the adds and the shared list the session's thread was idle after %lld ms; idle it answers in %lld ms", settleMs, idleMs);
    qInfo("200 rows removed, 20 ms more a sync: the 200 calls took %lld ms; the session's thread answered after %lld ms; "
          "all noted after %lld ms; %lld syncs, %lld writes of the notes", callsMs, answeredMs, notedMs, syncs, writes);
    qInfo("100 rows removed and the program closed at once: the stop took %lld ms, %lld syncs (with the resume data of "
          "the torrents), %lld writes of the notes", stopMs, stopSyncs, stopWrites);
#ifdef MX_BT_ROWLESS
    QVERIFY2(writes <= 3, qPrintable(QStringLiteral("%1 writes of the notes for 200 rows").arg(writes)));
    QVERIFY2(answeredMs < 5000, qPrintable(QStringLiteral("the session's thread was held %1 ms").arg(answeredMs)));
    QCOMPARE(stopWrites, 1);
    QCOMPARE(notesIn(prof).size(), 300);   // the stop wrote the notes of the 100 before it ended
    a.destroy();
    Node b(prof);
    b.create();
    b.plugin->setSharedFiles(sharedList(all));
    QVERIFY(b.start(300000));   // 300 torrents restored on a busy disk
    for (const Made &m : first + second) {
        QVERIFY2(isRowless(b, m.id), "a torrent removed just before the close came back with its row");
        QVERIFY(b.be->torrents().contains(m.id));   // audit-611: named, its upload totals stay
    }
#endif
#endif
}

// ---- killed in the middle: 60 rows go, on a disk that takes 15 ms more for every sync, and the process is killed
// (SIGKILL) 0 to 800 ms after. At the next start every torrent is one of: rowless with its whole note (it runs as one),
// a row's torrent (no note: the engine shows its row again), or gone with its record (it had nothing to give). Never
// rowless without a note, never a note without its record, never a note file cut in the middle
void TstBtSeed::crashWhileRowsGo()
{
#ifndef MX_BT_ROWLESS
    QFAIL("6.10 has no torrents without a row");
#else
    const QString root = seedDir(QStringLiteral("seed-crash"));
    QList<Made> made = manyOf(root + QStringLiteral("/data"), QStringLiteral("crash"), 60, 3000, 9100);
    const Made empty = makeData(root + QStringLiteral("/data"), QStringLiteral("emptied.bin"), {{QString(), 6000}}, false, 9300);
    made << empty;
    const QString base = root + QStringLiteral("/base");
    QStringList all;
    for (const Made &m : made)
        all << m.files;
    {
        Node a(base);
        a.create();
        QVERIFY(a.start());
        for (const Made &m : made)
            QCOMPARE(addSeeding(a, m), m.id);
        a.plugin->stop();
    }
    QVERIFY(QFile::resize(empty.files.first(), 0));   // its file is gone (emptied): nothing to give, it leaves
    QStringList ids;
    for (const Made &m : made)
        ids << m.id;
    QFile list(root + QStringLiteral("/ids.txt"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    list.write(ids.join(QLatin1Char('\n')).toUtf8() + '\n' + all.join(QLatin1Char('\n')).toUtf8());
    list.close();
    QMap<int, QString> outcomes;
    int sawRowless = 0, sawRows = 0;
    // the later delays only while no kill fell after the notes (a slower machine)
    for (int delay : {0, 20, 50, 100, 150, 250, 400, 800, 1600, 3200, 6400, 12800}) {
        if (delay > 800 && sawRowless > 0)
            break;
        const QString prof = root + QStringLiteral("/p%1").arg(delay);
        QVERIFY(copyTree(base, prof));
        QProcess victim;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("MX_SEED_CRASH_PROFILE"), prof);
        env.insert(QStringLiteral("MX_SEED_CRASH_LIST"), list.fileName());
        victim.setProcessEnvironment(env);
        victim.setProcessChannelMode(QProcess::MergedChannels);
        victim.start(QCoreApplication::applicationFilePath(), {QStringLiteral("crashVictim")});
        QVERIFY(victim.waitForStarted(10000));
        QByteArray out;
        QVERIFY2(QTest::qWaitFor([&] {
            victim.waitForReadyRead(50);
            out += victim.readAll();
            return out.contains("ROWS GO") || victim.state() == QProcess::NotRunning;
        }, 600000), "the victim did not get to its rows");
        QVERIFY2(out.contains("ROWS GO"), out.right(2000).constData());
        QThread::msleep(ulong(delay));
        victim.kill();
        QVERIFY(victim.waitForFinished(10000));
        // the note file is whole or not there (never cut): it parses
        const QString notes = notesFile(prof);
        if (QFileInfo::exists(notes)) {
            QFile f(notes);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QJsonParseError pe;
            QJsonDocument::fromJson(f.readAll(), &pe);
            QVERIFY2(pe.error == QJsonParseError::NoError, "the note file was cut");
        }
        const QJsonObject before = notesIn(prof);
        Node a(prof);
        a.create();
        a.plugin->setSharedFiles(sharedList(all));
        QVERIFY(a.start(300000));
        QTest::qWait(1000);
        int rowless = 0, rows = 0, gone = 0;
        for (const Made &m : made) {
            const bool there = a.be->torrents().contains(m.id);
            const bool rec = QFileInfo::exists(prof + QStringLiteral("/bt/torrents/") + m.id + QStringLiteral(".json"));
            if (!there) {
                QVERIFY2(!rec && !before.contains(m.id), "a torrent that is gone left its record or note");
                QVERIFY2(m.id == empty.id, "a torrent with its files there is gone");
                ++gone;
                continue;
            }
            const mx::TorrentSnapshot sn = a.snap(m.id);
            if (sn.noRow) {
                // rowless: its note was on the disk before the start, whole (its file with size and time)
                QVERIFY2(before.contains(m.id), "rowless without a note");
                const QJsonArray files = before.value(m.id).toObject().value(QStringLiteral("files")).toArray();
                QCOMPARE(files.size(), 1);
                QCOMPARE(files.at(0).toObject().value(QStringLiteral("size")).toInteger(), QFileInfo(m.files.first()).size());
                ++rowless;
            } else {
                QVERIFY2(!before.contains(m.id), "noted but a row's torrent");
                ++rows;
            }
        }
        for (auto it = before.cbegin(); it != before.cend(); ++it)
            QVERIFY2(ids.contains(it.key()), "a note of no torrent");
        QVERIFY(rowless + rows + gone == made.size());
        outcomes.insert(delay, QStringLiteral("%1 rowless, %2 rows again, %3 gone").arg(rowless).arg(rows).arg(gone));
        sawRowless += rowless > 0;
        sawRows += rows > 1;   // more than the emptied one, if it had not left yet
        a.plugin->stop();
        a.destroy();
        QDir(prof).removeRecursively();
    }
    for (auto it = outcomes.cbegin(); it != outcomes.cend(); ++it)
        qInfo("killed %d ms after the rows went: %s", it.key(), qPrintable(it.value()));
    QVERIFY2(sawRowless > 0 && sawRows > 0, "no kill fell before and none after the notes: the delays say nothing");
#endif
}

void TstBtSeed::crashVictim()
{
#ifdef MX_BT_ROWLESS
    const QString prof = qEnvironmentVariable("MX_SEED_CRASH_PROFILE");
    if (prof.isEmpty())
        QSKIP("run by crashWhileRowsGo");
    QFile list(qEnvironmentVariable("MX_SEED_CRASH_LIST"));
    QVERIFY(list.open(QIODevice::ReadOnly));
    const QStringList lines = QString::fromUtf8(list.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QStringList ids, files;
    static const QRegularExpression idForm(QStringLiteral("^[0-9a-f]{40}$"));
    for (const QString &l : lines)   // an id, or a path (Windows: "C:/...", not only "/...")
        (idForm.match(l).hasMatch() ? ids : files) << l;
    Node a(prof);
    a.create();
    a.plugin->setSharedFiles(sharedList(files));
    QVERIFY(a.start(300000));
    (void)QTest::qWaitFor([&] {   // the emptied one may never be finished again
        int done = 0;
        for (const QString &id : ids)
            done += a.snap(id).finished;
        return done >= ids.size() - 1;
    }, 60000);
    QTest::qWait(2000);   // each torrent notes its shared files at its next look
    syncwaits::extraDelayMs() = 15;
    std::fprintf(stdout, "ROWS GO\n");
    std::fflush(stdout);
    for (const QString &id : ids)
        a.be->keepWithoutRow(id);
    QTest::qWait(30000);   // killed in here
    QFAIL("not killed");
#else
    QSKIP("6.10");
#endif
}

// ---- rev2-611 J: a record whose resume data and .torrent cannot be READ at a start (a lock of another program, a
// right, an I/O error), not written for 40 days (a seeding torrent is rarely written again): kept, and back once they
// can be read
void TstBtSeed::unreadableRecordIsKept()
{
    const QString root = seedDir(QStringLiteral("seed-unreadable"));
    const Made one = makeData(root + QStringLiteral("/d"), QStringLiteral("old-one.bin"), {{QString(), 50021}}, false, 311);
    const QString prof = root + QStringLiteral("/a");
    const QString dir = prof + QStringLiteral("/bt/torrents/");
    {
        Node a(prof);
        a.create();
        QVERIFY(a.start());
        QCOMPARE(addSeeding(a, one), one.id);
        QTest::qWait(1500);
        a.plugin->stop();
    }
    {
        QFile f(dir + one.id + QStringLiteral(".json"));
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(QDateTime::currentDateTime().addDays(-40), QFileDevice::FileModificationTime));
    }
    const QStringList locked{dir + one.id + QStringLiteral(".fastresume"), dir + one.id + QStringLiteral(".torrent")};
    Unreadable lock(locked);
    if (!lock.holds())
        QSKIP("a file cannot be made unreadable here (root?)");
    for (int start = 0; start < 2; ++start) {   // two starts in a row: still nothing goes
        Node a(prof);
        a.create();
        QVERIFY(a.start());
        QTest::qWait(2000);   // the clean-up runs after the start
        a.plugin->stop();
    }
    lock.release();
    QVERIFY2(QFileInfo::exists(dir + one.id + QStringLiteral(".json")), "a record that could not be read was removed");
    QVERIFY(QFileInfo::exists(locked.at(0)));
    Node a(prof);
    a.create();
    QVERIFY(a.start());
    QVERIFY2(a.be->torrents().contains(one.id), "the torrent is gone after its files can be read again");
    a.plugin->stop();
}

// ---- rev2-611: a private torrent removed with its files kept; its file renamed, hard linked, moved or copied outside
// OctoMX and shared there: never a torrent of OctoMX (bt/seedLibrary)
void TstBtSeed::privateFileUnderAnotherName_data()
{
    QTest::addColumn<int>("how");
    QTest::newRow("renamed") << 0;
#ifndef Q_OS_WIN
    QTest::newRow("hard link") << 1;
#endif
    QTest::newRow("same name, other folder (moved)") << 2;
    QTest::newRow("copy with its time") << 3;
}

void TstBtSeed::privateFileUnderAnotherName()
{
    QFETCH(int, how);
    const QString root = seedDir(QStringLiteral("seed-private-%1").arg(how));
    const Made one = makeData(root + QStringLiteral("/d"), QStringLiteral("closed-club.bin"), {{QString(), 70001}}, true, 411 + quint32(how));
    const QString prof = root + QStringLiteral("/a");
    Node a(prof);
    a.create();
    a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
    QVERIFY(a.start());
    QCOMPARE(addSeeding(a, one), one.id);
    a.be->removeTorrent(one.id, false);   // the row removed, files kept: noted in private-files.json
    QVERIFY(QTest::qWaitFor([&] { return !a.be->torrents().contains(one.id); }, 15000));
    QTest::qWait(500);
    const QString old = one.files.first();
    QString now;
    if (how == 0) {
        now = root + QStringLiteral("/d/renamed-by-user.bin");
        QVERIFY(QFile::rename(old, now));
    } else if (how == 1) {
        now = root + QStringLiteral("/d/second-name.bin");
#ifndef Q_OS_WIN
        QVERIFY(::link(QFile::encodeName(old).constData(), QFile::encodeName(now).constData()) == 0);
#endif
    } else if (how == 2) {
        QDir().mkpath(root + QStringLiteral("/e"));
        now = root + QStringLiteral("/e/closed-club.bin");
        QVERIFY(QFile::rename(old, now));
    } else {
        QDir().mkpath(root + QStringLiteral("/e"));
        now = root + QStringLiteral("/e/copy-of-it.bin");
        QVERIFY(QFile::copy(old, now));
        QFile f(now);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(QFileInfo(old).lastModified(), QFileDevice::FileModificationTime));
    }
    const QString c = controlFile(root + QStringLiteral("/lib"), 7 + quint32(how));
    a.plugin->setSharedFiles(sharedList({now, c}));
    QVERIFY(waitSeeded(a, c));
    const QStringList made = ownTorrentsOf(a, {now});
    qInfo() << "torrents of OctoMX for the private torrent's file under its other name:" << made.size();
    a.plugin->stop();
    QVERIFY2(made.isEmpty(), "a private torrent's file is announced as a public torrent of OctoMX under another name");
}

// ---- rev2-611: a finished torrent of two files, one of them not shared: without its row nothing shows what it gives,
// so it does not go on without its row (it leaves with it); one noted when both were shared stops when one is not
void TstBtSeed::rowlessGivesNoFileNeverShared()
{
    const QString root = seedDir(QStringLiteral("seed-never"));
    const Made pack = makeData(root + QStringLiteral("/src"), QStringLiteral("pack-two"),
                               {{QStringLiteral("a-shared.bin"), 70001}, {QStringLiteral("b-excluded.bin"), 90002}}, false, 511);
    Node s(root + QStringLiteral("/s"));
    s.create();
    QVERIFY(s.start());
    QCOMPARE(addSeeding(s, pack), pack.id);
    const QString aSave = root + QStringLiteral("/a-data");
    const QString shared1 = aSave + QStringLiteral("/pack-two/a-shared.bin");
    const QString shared2 = aSave + QStringLiteral("/pack-two/b-excluded.bin");
    Node a(root + QStringLiteral("/a"));
    a.create();
    a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
    QVERIFY(a.start());
    QString err;
    QCOMPARE(a.be->addTorrent(QString(), pack.torrent, aSave, false, {}, &err), pack.id);
    a.ctl->addPeer(pack.id, s.endpoint());
    QVERIFY2(QTest::qWaitFor([&] { return a.snap(pack.id).finished; }, 60000), qPrintable(a.snap(pack.id).statusText));
    const QString c1 = controlFile(root + QStringLiteral("/lib"), 1);
    a.plugin->setSharedFiles(sharedList({shared1, c1}));
    QVERIFY(waitSeeded(a, c1));
    if (rowGoes(a, pack.id))
        QTest::qWait(800);
    else
        a.be->removeTorrent(pack.id, false);   // what the engine does when the backend says no: it leaves with its row
    QTest::qWait(800);
    s.destroy();
    {
        Node b(root + QStringLiteral("/b"));
        b.create();
        QVERIFY(b.start());
        QCOMPARE(b.be->addTorrent(QString(), pack.torrent, root + QStringLiteral("/b-data"), false, {1}, &err), pack.id);
        b.ctl->addPeer(pack.id, a.endpoint());
        const bool got = QTest::qWaitFor([&] { return b.snap(pack.id).finished; }, 20000);
        qInfo() << "the file never shared, downloaded from the torrent without its row:" << got;
        QVERIFY2(!got, "a torrent without its row gives out a file the user never shared");
        b.destroy();
    }
#ifdef MX_BT_ROWLESS
    QVERIFY2(!isRowless(a, pack.id), "a torrent with a file not shared went on without its row");
    QVERIFY(QTest::qWaitFor([&] { return !a.be->torrents().contains(pack.id); }, 15000));
    QTest::qWait(500);
    // both shared: it goes on without its row; then one leaves the list: it stops (held, not ended)
    QCOMPARE(addSeeding(a, Made{pack.id, pack.torrent, aSave, {shared1, shared2}}), pack.id);
    a.plugin->setSharedFiles(sharedList({shared1, shared2, c1}));
    QTest::qWait(1500);
    QVERIFY(a.be->keepWithoutRow(pack.id));
    QVERIFY(QTest::qWaitFor([&] { return isRowless(a, pack.id) && !a.snap(pack.id).paused; }, 15000));
    a.plugin->setSharedFiles(sharedList({shared1, c1}));
    QVERIFY2(QTest::qWaitFor([&] { return a.snap(pack.id).paused; }, 15000), "a torrent without its row goes on with a file not shared");
    QVERIFY(isRowless(a, pack.id));
#endif
}

// ---- at a start, a torrent without its row gives nothing before the library's list names every file it covers: held
// (not ended) until then
void TstBtSeed::rowlessWaitsForTheList()
{
#ifndef MX_BT_ROWLESS
    QSKIP("6.10");
#else
    const QString root = seedDir(QStringLiteral("seed-waits"));
    const Made pack = makeData(root + QStringLiteral("/data"), QStringLiteral("pack-wait"),
                               {{QStringLiteral("a-one.bin"), 60001}, {QStringLiteral("b-two.bin"), 60002}, {QStringLiteral("empty.txt"), 0}}, false, 611);
    QStringList withBytes;
    for (const QString &f : pack.files)
        if (QFileInfo(f).size() > 0)
            withBytes << f;
    QCOMPARE(withBytes.size(), 2);
    const QString prof = root + QStringLiteral("/a");
    {
        Node a(prof);
        a.create();
        QVERIFY(a.start());
        QCOMPARE(addSeeding(a, pack), pack.id);
        a.plugin->setSharedFiles(sharedList(withBytes));   // the empty file is never in the list: it does not count
        QTest::qWait(1500);
        QVERIFY(a.be->keepWithoutRow(pack.id));
        QVERIFY(QTest::qWaitFor([&] { return isRowless(a, pack.id) && !a.snap(pack.id).paused; }, 15000));
        a.plugin->stop();
    }
    Node a(prof);
    a.create();
    QVERIFY(a.start());
    QTest::qWait(2500);
    QVERIFY2(a.be->torrents().contains(pack.id) && isRowless(a, pack.id), "ended before the list was known");
    QVERIFY2(a.snap(pack.id).paused, "gives before the library's list is known");
    a.plugin->setSharedFiles(sharedList({withBytes.at(0)}));   // a list without one of its files: still held
    QTest::qWait(2500);
    QVERIFY(a.snap(pack.id).paused);
    a.plugin->setSharedFiles(sharedList(withBytes));
    QVERIFY2(QTest::qWaitFor([&] { return !a.snap(pack.id).paused && a.snap(pack.id).finished; }, 20000), qPrintable(a.snap(pack.id).statusText));
    QVERIFY(isRowless(a, pack.id));
#endif
}

// ---- rowless.json there and not readable, of a later version, damaged; private-files.json the same: what cannot be
// read is kept as it is and nothing runs from it
void TstBtSeed::notesUnreadableOrNewerAreKept()
{
#ifndef MX_BT_ROWLESS
    QSKIP("6.10");
#else
    const QString root = seedDir(QStringLiteral("seed-notes-kept"));
    const Made one = makeData(root + QStringLiteral("/data"), QStringLiteral("noted-file.bin"), {{QString(), 50031}}, false, 711);
    const QString prof = root + QStringLiteral("/a");
    const QString notes = prof + QStringLiteral("/bt/torrents/rowless.json");
    {
        Node a(prof);
        a.create();
        QVERIFY(a.start());
        QCOMPARE(addSeeding(a, one), one.id);
        a.plugin->setSharedFiles(sharedList(one.files));
        QTest::qWait(1500);
        QVERIFY(a.be->keepWithoutRow(one.id));
        QVERIFY(QTest::qWaitFor([&] { return isRowless(a, one.id); }, 15000));
        a.plugin->stop();
    }
    QVERIFY(notesIn(prof).contains(one.id));
    QFile nf(notes);
    QVERIFY(nf.open(QIODevice::ReadOnly));
    const QByteArray good = nf.readAll();
    nf.close();
    const QJsonObject later{{QStringLiteral("v"), 2}, {QStringLiteral("torrents"), QJsonDocument::fromJson(good).object().value(QStringLiteral("torrents"))},
                            {QStringLiteral("more"), QStringLiteral("of a later version")}};
    for (int kind = 0; kind < 3; ++kind) {   // 0 unreadable, 1 a later version, 2 rubbish
        QFile::remove(notes);
        QFile w(notes);
        QVERIFY(w.open(QIODevice::WriteOnly));
        const QByteArray content = kind == 1 ? QJsonDocument(later).toJson() : kind == 2 ? QByteArray("{\"v\":1,\"torr") : good;
        w.write(content);
        w.close();
        Unreadable lock(kind == 0 ? QStringList{notes} : QStringList());
        if (kind == 0 && !lock.holds())
            QSKIP("a file cannot be made unreadable here (root?)");
        {
            Node a(prof);
            a.create();
            QVERIFY(a.start());
            a.plugin->setSharedFiles(sharedList(one.files));
            QTest::qWait(1500);
            QVERIFY2(a.be->torrents().contains(one.id), "the torrent is gone");
            QVERIFY2(!isRowless(a, one.id), "runs without its row from notes that could not be used");
            if (kind < 2)
                QVERIFY2(!a.be->keepWithoutRow(one.id), "a note added while the notes cannot be used");
            QTest::qWait(500);
            a.plugin->stop();
        }
        lock.release();
        if (kind < 2) {
            QFile r(notes);
            QVERIFY(r.open(QIODevice::ReadOnly));
            QVERIFY2(r.readAll() == content, "the notes that could not be used were written over");
        } else {
            QVERIFY2(!QFileInfo::exists(notes) || QJsonDocument::fromJson(readAll(notes)).isObject(), "rubbish left");
        }
    }
    // private-files.json of a later version: kept, and the library makes no torrent of any file meanwhile
    const QString priv = prof + QStringLiteral("/bt/private-files.json");
    QVERIFY(writeJson(priv, QJsonObject{{QStringLiteral("v"), 2}, {QStringLiteral("files"), QJsonArray()}}));
    const QByteArray privBefore = readAll(priv);
    {
        Node a(prof);
        a.create();
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        QVERIFY(a.start());
        const QString c = controlFile(root + QStringLiteral("/lib"), 9);
        a.plugin->setSharedFiles(sharedList({c}));
        QVERIFY2(!waitSeeded(a, c, 8000), "a torrent of OctoMX made while the files of private torrents are not known");
        a.plugin->stop();
    }
    QVERIFY2(readAll(priv) == privBefore, "private-files.json of a later version was written over");
#endif
}

// ---- an entry of private-files.json restricts: its file away for a year (or a clock a year ahead) does not end it
void TstBtSeed::privateEntriesHaveNoEndByTime()
{
#ifndef MX_BT_ROWLESS
    QSKIP("6.10");
#else
    const QString root = seedDir(QStringLiteral("seed-private-time"));
    const QString prof = root + QStringLiteral("/a");
    QDir().mkpath(prof + QStringLiteral("/bt"));
    const QString priv = prof + QStringLiteral("/bt/private-files.json");
    const qint64 yearAgo = QDateTime::currentMSecsSinceEpoch() - 400LL * 24 * 3600 * 1000;
    // on a drive that is not mounted (its root is not there): away
    const QJsonObject entry{{QStringLiteral("path"), QStringLiteral("/no-such-mount-of-octomx/stick/club-file.bin")},
                            {QStringLiteral("size"), 70001.0}, {QStringLiteral("mtime"), double(yearAgo)},
                            {QStringLiteral("root"), QStringLiteral("/no-such-mount-of-octomx|uuid:0000-TEST")},
                            {QStringLiteral("torrent"), QStringLiteral("4444444444444444444444444444444444444444")},
                            {QStringLiteral("awaySince"), double(yearAgo)}};
    QVERIFY(writeJson(priv, QJsonObject{{QStringLiteral("v"), 1}, {QStringLiteral("files"), QJsonArray{entry}}}));
    {
        Node a(prof);
        a.create();
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        QVERIFY(a.start());
        const QString c = controlFile(root + QStringLiteral("/lib"), 10);
        a.plugin->setSharedFiles(sharedList({c}));
        QVERIFY(waitSeeded(a, c));
        a.plugin->stop();
    }
    const QJsonArray files = readJson(priv).value(QStringLiteral("files")).toArray();
    QVERIFY2(files.size() == 1, "an entry of a file of a private torrent ended by time");
    QCOMPARE(files.at(0).toObject().value(QStringLiteral("path")).toString(), entry.value(QStringLiteral("path")).toString());
#endif
}

QTEST_MAIN(TstBtSeed)
#include "tst_bt_seed.moc"

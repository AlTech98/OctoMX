// SPDX-License-Identifier: GPL-3.0-or-later
// [bundle-1] A file that belongs to a multi-file torrent (docs/briefs/bundle-1.md, part A): a request that asks for more
// of a torrent than the download of it wants widens that download (wanted = the union, one row for the torrent with
// the torrent's name and size, the finished file kept and not fetched again); a request that asks for nothing new is
// "here already". The real BitTorrent plugin on 127.0.0.1: node A seeds a generated folder torrent of three files,
// the engine (node B) downloads from it. Generated content, invented names.
//   insideThenWhole (listed / cleared / removed keeping the file / partial removed keeping its data)
//                         one file from Search through its "BT (inside ...)" source, finished; then the whole torrent
//   insideRunningThenWhole the same while the first download still runs
//   insideThenOtherInside one file, then another file of the same torrent from Search
//   selectedThenWhole     Select Files with one file, finished; then the whole torrent
//   wholeThenInside       the whole torrent, finished; then one file of it from Search: "here already"
//   selectedThenSame      Select Files with one file, finished; then the same file again: "here already"
#include <QtTest/QTest>

#include <functional>

#include <QtCore/QDirIterator>
#include <QtCore/QElapsedTimer>
#include <QtCore/QMutex>
#include <QtTest/QSignalSpy>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/torrent_info.hpp>

#include "bt_node.h"
#include "engine_env.h"
#include "torrent_files.h"
#include "core/engine/disposer.h"
#include <cstdio>
#ifdef Q_OS_WIN   // [win-604] MoveFileExW
#include <windows.h>
#endif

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


const QString kTorrentName = QStringLiteral("Sample Show Season 1");
const QStringList kFiles = {QStringLiteral("Sample Show 1x01 Pilot.bin"), QStringLiteral("Sample Show 1x02 Second.bin"),
                            QStringLiteral("Sample Show 1x03 Third.bin")};
const QList<qint64> kSizes = {3 * 1000 * 1000 + 7, 2 * 1000 * 1000 + 3, 1500 * 1000 + 1};
constexpr int kPiece = 16384;

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(data);
}

QByteArray makeTorrent(const QString &path)
{
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(path).toStdString()), kPiece, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(path).absolutePath()).toStdString());
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    return QByteArray(out.data(), int(out.size()));
}

QString idOf(const QByteArray &torrent)
{
    lt::error_code ec;
    const lt::add_torrent_params atp = lt::load_torrent_buffer(lt::span<char const>(torrent.constData(), torrent.size()), ec, lt::load_torrent_limits{});
    return ec || !atp.ti ? QString() : QString::fromLatin1(QByteArray(atp.ti->info_hashes().v1.data(), 20).toHex());
}

// every file under dir with its size: "<relative path> <size>"
QStringList filesUnder(const QString &dir)
{
    QStringList out;
    QDirIterator it(dir, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = it.next();
        out << QStringLiteral("%1 %2").arg(QDir(dir).relativeFilePath(p), QString::number(QFileInfo(p).size()));
    }
    out.sort();
    return out;
}

struct Fixture {
    QList<QByteArray> data;
    QByteArray tor;
    QString tid;
    QByteArray btih;
    qint64 total = 0;
};

Fixture makeFixture(const QString &root)
{
    Fixture f;
    for (int i = 0; i < kFiles.size(); ++i) {
        f.data << randomBytes(kSizes.at(i), quint32(7100 + i));
        writeFile(root + QStringLiteral("/seed/") + kTorrentName + QLatin1Char('/') + kFiles.at(i), f.data.last());
        f.total += kSizes.at(i);
    }
    f.tor = makeTorrent(root + QStringLiteral("/seed/") + kTorrentName);
    f.tid = idOf(f.tor);
    f.btih = QByteArray::fromHex(f.tid.toLatin1());
    return f;
}

QString magnetOf(const Fixture &f) { return QStringLiteral("magnet:?xt=urn:btih:%1&dn=Sample%20Show%20Season%201").arg(f.tid); }

// the Search row of one file of the torrent, found on eD2k (its hashes) with the folder torrent as its derived source
// "BT (inside ...)" (SearchMerger::relinkAll)
SearchHit insideHit(const Fixture &f, int idx)
{
    SearchHit h;
    h.key = QStringLiteral("file-%1").arg(idx);
    h.fileName = kFiles.at(idx);
    h.size = kSizes.at(idx);
    h.hashes = hashesOf(f.data.at(idx), 3);
    SearchSource s;
    s.net = Net::BitTorrent;
    s.uri = magnetOf(f) + QStringLiteral("&so=%1").arg(idx);
    s.seeds = 1;
    FileHashes inner;
    inner.btih = f.btih;
    inner.btFileIndex = idx;
    s.extra.insert(QStringLiteral("candidate"), true);
    s.extra.insert(QStringLiteral("hashes"), inner.toVariant());
    s.extra.insert(QStringLiteral("innerOf"), QStringLiteral("bundle"));
    s.extra.insert(QStringLiteral("insideBundle"), kTorrentName);
    s.extra.insert(QStringLiteral("bundlePath"), kTorrentName + QLatin1Char('/') + kFiles.at(idx));
    s.extra.insert(QStringLiteral("btFileIndex"), idx);
    s.extra.insert(QStringLiteral("size"), kSizes.at(idx));
    s.extra.insert(QStringLiteral("fileName"), kFiles.at(idx));
    h.sources << s;
    return h;
}

// the Search row of the whole torrent (a folder: isBundle, its files known)
SearchHit bundleHit(const Fixture &f)
{
    SearchHit h;
    h.key = QStringLiteral("bundle");
    h.fileName = kTorrentName;
    h.size = f.total;
    h.isBundle = true;
    h.hashes.btih = f.btih;
    for (int i = 0; i < kFiles.size(); ++i) {
        BundleFile b;
        b.path = kTorrentName + QLatin1Char('/') + kFiles.at(i);
        b.size = kSizes.at(i);
        b.index = i;
        h.files << b;
    }
    SearchSource s;
    s.net = Net::BitTorrent;
    s.uri = magnetOf(f);
    s.seeds = 1;
    h.sources << s;
    return h;
}

// Select Files in Search (SearchTab::openBundleDialog)
DownloadRequest selectedRequest(const Fixture &f, const QList<int> &wanted)
{
    const SearchHit h = bundleHit(f);
    DownloadRequest r;
    r.name = h.fileName;
    r.size = h.size;
    r.hashes = h.hashes;
    r.sources = h.sources;
    r.wantedFiles = wanted;
    return r;
}

// the rows of the list that belong to this torrent (a download whose torrent it is or whose identity names it)
QList<TransferInfo> rowsOf(Env &env, const Fixture &f)
{
    QList<TransferInfo> out;
    for (const TransferInfo &t : env.engine->downloads())
        if (t.hashes.btih == f.btih || env.engine->debugInfo(t.id).value(QStringLiteral("torrentId")).toString() == f.tid) out << t;
    return out;
}

QString describe(Env &env, const Fixture &f)
{
    QStringList l;
    for (const TransferInfo &t : rowsOf(env, f)) {
        QStringList w;
        for (const BundleFile &b : t.files)
            if (b.wanted) w << QString::number(b.index);
        l << QStringLiteral("[%1 \"%2\" %3 bytes, done %4, state %5 \"%6\", files %7 wanted {%8}]")
                 .arg(t.id.left(8), t.name, QString::number(t.size), QString::number(t.done), QString::number(int(t.state)),
                      QString(t.statusText), QString::number(t.files.size()), w.join(QLatin1Char(',')));
    }
    return l.join(QLatin1Char(' '));
}

// [widen-2] Waits for what libtorrent and the BitTorrent worker do on their own threads wait for that step, not for a
// time: a loaded machine (builds beside the test, the macOS runners) makes any fixed wait too short.

// The program's log as events, in the pattern of tests/bt/sync_waits.h (the test program watches what the threads of
// the program do): a line is written by the thread that acts, at the moment it acts. Kept: the lines a wait asks for.
namespace logwait {
QMutex &mutex()
{
    static QMutex m;
    return m;
}
QStringList &lines()
{
    static QStringList l;
    return l;
}
QtMessageHandler g_prev = nullptr;
void keep(QtMsgType type, const QMessageLogContext &ctx, const QString &msg)
{
    if (msg.contains(QLatin1String("names decided")) || msg.contains(QLatin1String("unwanted files stay"))
        || msg.contains(QLatin1String("unwanted files removed for good"))) {
        QMutexLocker lock(&mutex());
        lines() << msg;
    }
    if (g_prev) g_prev(type, ctx, msg);
}
int count(const QString &needle)
{
    QMutexLocker lock(&mutex());
    int n = 0;
    for (const QString &l : std::as_const(lines())) n += l.contains(needle) ? 1 : 0;
    return n;
}
} // namespace logwait

// A wait for an event: true when it came. It prints what it waited for, how long, and whether the event or the
// limit ended it; the caller fails the test at the limit (QVERIFY2 with the same words), never falls through
bool waitEvent(const QString &what, const std::function<bool()> &cond, int ms = 60000)
{
    QElapsedTimer t;
    t.start();
    bool ok = cond();
    while (!ok && t.elapsed() < ms) {
        QTest::qWait(20);
        ok = cond();
    }
    qInfo("[wait] %s: %s after %lld ms", qPrintable(what), ok ? "event" : "LIMIT", t.elapsed());
    return ok;
}

// the names of a torrent's files are decided and in effect (Worker::decideNames logs it, then namesApplied runs in the
// same step when no file gets a free name): a wish for its files goes to libtorrent at once from then on, and a file
// it makes wanted is one the worker made (before, the wish waits and comes with the names). seen = the lines for that
// torrent before the node in question added it (a seeding node of the same torrent logs one too)
bool waitNamesDecided(const QString &tid, int seen, int ms = 60000)
{
    const QString needle = QStringLiteral("torrent %1 names decided").arg(tid.left(8));
    return waitEvent(QStringLiteral("names of %1 decided").arg(tid.left(8)), [&] { return logwait::count(needle) > seen; }, ms);
}
int namesDecidedSeen(const QString &tid) { return logwait::count(QStringLiteral("torrent %1 names decided").arg(tid.left(8))); }

// the backend's wish for file i is in effect: the worker applied it (Worker::applyWanted sets the priorities the
// snapshot reports, after it removed what goes; BtPlugin::setWantedFiles itself changes nothing in the snapshot)
bool waitPriority(TorrentBackend *be, const QString &tid, int i, bool wanted, int ms = 60000)
{
    return waitEvent(QStringLiteral("file %1 %2 in the snapshot").arg(i).arg(wanted ? QStringLiteral("wanted") : QStringLiteral("not wanted")),
                     [&] { return (be->snapshot(tid).files.value(i).priority > 0) == wanted; }, ms);
}

class Rig {
public:
    Rig(const QString &name, bool limit = false, bool library = false) : env(name, library), a(env.root + QStringLiteral("/nodeA")), b(env.root + QStringLiteral("/nodeB"), limit)
    {
        f = makeFixture(env.root);
        inc = env.root + QStringLiteral("/incoming");
    }
    bool up()
    {
        if (!a.start() || !b.start()) return false;
        QString err;
        a.be->addTorrent(QString(), f.tor, env.root + QStringLiteral("/seed"), false, {}, &err);
        if (!QTest::qWaitFor([&] { return a.be->snapshot(f.tid).finished; }, 60000)) return false;
        ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
        gn = env.addPlugin(Net::Gnutella, NetworkPlugin::CanFetchRanges);
        env.engineUp(b.be, b.plugin.get());
        return true;
    }
    // the torrent in B's session gets A as its peer (no DHT, no tracker)
    bool peer()
    {
        if (!QTest::qWaitFor([&] { return b.be->torrents().contains(f.tid); }, 30000)) return false;
        b.ctl->addPeer(f.tid, a.endpoint());
        return true;
    }
    qint64 uploadedByA() const { return a.be->snapshot(f.tid).uploadedBytes; }
    // what A reports it sent, once the number stays the same for 3 s (its report follows a moment later)
    qint64 settledUploadByA()
    {
        qint64 last = uploadedByA();
        QElapsedTimer same;
        same.start();
        QElapsedTimer all;
        all.start();
        while (same.elapsed() < 3000 && all.elapsed() < 20000) {
            QTest::qWait(200);
            const qint64 now = uploadedByA();
            if (now != last) {
                last = now;
                same.restart();
            }
        }
        return last;
    }
    // [widen-2] what was on its way when the row stopped is counted: A sends nothing more, every piece B verified since
    // the spy started is in B's snapshot (which counts a piece only once it is written), and the row's count, B's
    // and A's stand still for 15 polls (3 s) after that. The row's count; -1 when that does not come in 60 s
    qint64 settledDone(const QString &id, const QSignalSpy &verified)
    {
        QElapsedTimer all;
        all.start();
        qint64 last[3] = {-1, -1, -1};
        int still = 0;
        while (all.elapsed() < 60000) {
            const TorrentSnapshot sn = b.be->snapshot(f.tid);
            bool written = true;
            for (const QList<QVariant> &v : verified)
                if (v.value(0).toString() == f.tid && !sn.have.testBit(v.value(1).toInt())) written = false;
            const qint64 now[3] = {env.engine->transfer(id).done, sn.totalDone, uploadedByA()};
            const bool same = written && now[0] == last[0] && now[1] == last[1] && now[2] == last[2];
            still = same ? still + 1 : 0;
            if (still >= 15) {
                qInfo("[wait] pieces on their way at the pause counted: event after %lld ms (3000 of them standing still)", all.elapsed());
                return now[0];
            }
            for (int k = 0; k < 3; ++k) last[k] = now[k];
            QTest::qWait(200);
        }
        qInfo("[wait] pieces on their way at the pause counted: LIMIT after %lld ms", all.elapsed());
        qWarning("not settled in 60 s: %s, B %lld, A sent %lld", qPrintable(describe(env, f)), b.be->snapshot(f.tid).totalDone, uploadedByA());
        return -1;
    }
    QString fileOnDisk(int i) const { return inc + QLatin1Char('/') + kTorrentName + QLatin1Char('/') + kFiles.at(i); }
    bool whole(int i) const { return readFile(fileOnDisk(i)) == f.data.at(i); }
    // the first download: one file from Search through its "BT (inside ...)" source, until it is complete
    QString downloadInside(int idx)
    {
        const QString id = env.engine->downloadHit(insideHit(f, idx));
        if (id.isEmpty() || !peer()) return QString();
        if (!env.waitDone(id, 120000)) {
            qWarning("first download not done: %s", qPrintable(describe(env, f)));
            return QString();
        }
        return id;
    }
    ~Rig() { env.engineDown(true); }

    Env env;
    BtNode a, b;
    Fixture f;
    QString inc;
    TestPlugin *ed = nullptr;
    TestPlugin *gn = nullptr;
};

// after a widening request: one row for the torrent, the torrent's name and size, every wanted file whole, the
// files that were there already not fetched again, nothing on the disk for a file that is not wanted
void checkWidened(Rig &r, const QString &id, const QList<int> &wanted, const QList<int> &had, qint64 upBefore)
{
    Env &env = r.env;
    QVERIFY2(!id.isEmpty(), "the request was dropped");
    // it downloads again (not "Complete" at once)
    QVERIFY2(env.engine->transfer(id).state != TransferState::Completed || env.engine->transfer(id).done == env.engine->transfer(id).size,
             qPrintable(describe(env, r.f)));
    r.b.ctl->addPeer(r.f.tid, r.a.endpoint());
    const bool done = QTest::qWaitFor([&] {
        bool all = env.engine->transfer(id).state == TransferState::Completed;
        for (int i : wanted) all = all && r.whole(i);
        return all;
    }, 120000);
    const qint64 up = r.settledUploadByA() - upBefore;
    const QList<TransferInfo> rows = rowsOf(env, r.f);
    qInfo("after: %s; disk: %s; A uploaded %lld bytes for it", qPrintable(describe(env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))), up);
    QVERIFY2(done, qPrintable(describe(env, r.f)));
    QCOMPARE(rows.size(), 1);
    const TransferInfo t = rows.first();
    QCOMPARE(t.id, id);
    qint64 wantedSize = 0, newSize = 0;
    for (int i : wanted) {
        wantedSize += kSizes.at(i);
        if (!had.contains(i)) newSize += kSizes.at(i);
    }
    if (wanted.size() == kFiles.size()) {
        QCOMPARE(t.name, kTorrentName);
        QCOMPARE(t.size, r.f.total);
    }
    QVERIFY2(t.isBundle, qPrintable(describe(env, r.f)));
    QCOMPARE(t.done, wantedSize);
    for (const BundleFile &b : t.files) QCOMPARE(b.wanted, wanted.contains(b.index));
    for (int i = 0; i < kFiles.size(); ++i) {
        if (wanted.contains(i)) QVERIFY2(r.whole(i), qPrintable(kFiles.at(i)));
        else QVERIFY2(!QFileInfo::exists(r.fileOnDisk(i)), qPrintable(QStringLiteral("not wanted, but on the disk: ") + kFiles.at(i)));
    }
    // the files it had are not fetched again: what A sent is the new files and at most a piece at each border
    QVERIFY2(up <= newSize + 4LL * kPiece, qPrintable(QStringLiteral("A uploaded %1 bytes, the new files are %2").arg(up).arg(newSize)));
}

} // namespace

class TstEngineWiden : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        registerMetaTypes();
        logwait::g_prev = qInstallMessageHandler(logwait::keep);   // after QTest's own: its output stays as it is
    }
    void insideThenWhole_data();
    void insideThenWhole();
    void insideRunningThenWhole();
    void insideThenOtherInside();
    void selectedThenWhole();
    void wholeThenInside();
    void selectedThenSame();
    void insideFinishedSharedAndSeeded();
    void selectAllInTransfers();
    void insideWithOtherNetworksThenWhole();
    void widenThenUntick();
    void tickUntickBeforeMade();   // [iss-47] round 3
    void wantedBeforeMetadata();
    void untickKeeps_data();
    void untickKeeps();
    void fileIntoPausedRow();
    void fileIntoRowWithoutPeers();
    void untickedFragmentsNotShared_data();
    void untickedFragmentsNotShared();
    void untickedFragmentsGo_data();
    void untickedFragmentsGo();
    void moreFilesAfterCompletion_data();
    void moreFilesAfterCompletion();
    void leftoversByContent_data();
    void leftoversByContent();
};

void TstEngineWiden::insideThenWhole_data()
{
    QTest::addColumn<QString>("first");
    QTest::newRow("listed") << QStringLiteral("listed");
    QTest::newRow("cleared") << QStringLiteral("cleared");
    QTest::newRow("removedKeep") << QStringLiteral("removedKeep");
    QTest::newRow("partialKept") << QStringLiteral("partialKept");
}

// one file finished (or, partialKept: half of it, removed keeping its data); then the whole torrent from Search
void TstEngineWiden::insideThenWhole()
{
    QFETCH(QString, first);
    const bool partial = first == QLatin1String("partialKept");
    Rig r(QStringLiteral("widen-") + first, partial);
    QVERIFY(r.up());
    QString id1;
    if (partial) {
        r.b.ctl->setRateLimits(400 * 1000, 0);
        id1 = r.env.engine->downloadHit(insideHit(r.f, 0));
        QVERIFY(r.peer());
        QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id1).done > kSizes.at(0) / 3; }, 60000), qPrintable(describe(r.env, r.f)));
        r.env.engine->removeDownload(id1, FileRemoval::Keep);
        QVERIFY(QTest::qWaitFor([&] { return r.env.engine->transfer(id1).id.isEmpty(); }, 10000));
        r.b.ctl->setRateLimits(0, 0);
    } else {
        id1 = r.downloadInside(0);
        QVERIFY(!id1.isEmpty());
        QVERIFY(r.whole(0));
        if (first == QLatin1String("cleared")) r.env.engine->clearCompleted();
        if (first == QLatin1String("removedKeep")) r.env.engine->removeDownload(id1, FileRemoval::Keep);
        if (first != QLatin1String("listed")) QVERIFY(QTest::qWaitFor([&] { return r.env.engine->transfer(id1).id.isEmpty(); }, 10000));
    }
    qInfo("before: %s; disk: %s; in the session: %d", qPrintable(describe(r.env, r.f)), qPrintable(r.inc.isEmpty() ? QString() : filesUnder(r.inc).join(QStringLiteral(", "))),
          int(r.b.be->torrents().contains(r.f.tid)));
    const qint64 upBefore = r.settledUploadByA();
    const QString id2 = r.env.engine->downloadHit(bundleHit(r.f));
    QTest::qWait(1500);
    qInfo("at once: id %s (first %s); %s; disk: %s", qPrintable(id2.left(8)), qPrintable(id1.left(8)), qPrintable(describe(r.env, r.f)),
          qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    checkWidened(r, id2, {0, 1, 2}, partial ? QList<int>{} : QList<int>{0}, upBefore);
    if (first == QLatin1String("listed")) QCOMPARE(id2, id1);
}

// the whole torrent is asked for while the download of one of its files still runs
void TstEngineWiden::insideRunningThenWhole()
{
    Rig r(QStringLiteral("widen-running"), true);
    QVERIFY(r.up());
    r.b.ctl->setRateLimits(300 * 1000, 0);
    const QString id1 = r.env.engine->downloadHit(insideHit(r.f, 0));
    QVERIFY(r.peer());
    QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id1).done > kSizes.at(0) / 4; }, 60000), qPrintable(describe(r.env, r.f)));
    const qint64 doneAtRequest = r.env.engine->transfer(id1).done;
    QVERIFY(r.env.engine->transfer(id1).state != TransferState::Completed);
    const qint64 upBefore = r.uploadedByA();
    const QString id2 = r.env.engine->downloadHit(bundleHit(r.f));
    QTest::qWait(1000);
    qInfo("at once (file 0 had %lld of %lld bytes): id %s (first %s); %s", doneAtRequest, kSizes.at(0), qPrintable(id2.left(8)), qPrintable(id1.left(8)),
          qPrintable(describe(r.env, r.f)));
    QVERIFY(doneAtRequest < kSizes.at(0));
    QCOMPARE(id2, id1);
    QCOMPARE(rowsOf(r.env, r.f).size(), 1);
    QVERIFY(r.env.engine->transfer(id1).state != TransferState::Completed);
    r.b.ctl->setRateLimits(0, 0);
    checkWidened(r, id2, {0, 1, 2}, {}, upBefore);
    QVERIFY(r.settledUploadByA() <= r.f.total + 4LL * kPiece);   // nothing twice
}

// one file, then another file of the same torrent from Search: one row wants both, the third is never on the disk
void TstEngineWiden::insideThenOtherInside()
{
    Rig r(QStringLiteral("widen-other"));
    QVERIFY(r.up());
    const QString id1 = r.downloadInside(0);
    QVERIFY(!id1.isEmpty());
    const qint64 upBefore = r.settledUploadByA();
    const QString id2 = r.env.engine->downloadHit(insideHit(r.f, 1));
    QTest::qWait(1500);
    qInfo("at once: id %s (first %s); %s; disk: %s", qPrintable(id2.left(8)), qPrintable(id1.left(8)), qPrintable(describe(r.env, r.f)),
          qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QCOMPARE(id2, id1);
    checkWidened(r, id2, {0, 1}, {0}, upBefore);
}

// Select Files with one file, finished; then the whole torrent
void TstEngineWiden::selectedThenWhole()
{
    Rig r(QStringLiteral("widen-selected"));
    QVERIFY(r.up());
    const QString id1 = r.env.engine->download(selectedRequest(r.f, {1}));
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id1, 120000), qPrintable(describe(r.env, r.f)));
    QVERIFY(r.whole(1));
    const qint64 upBefore = r.settledUploadByA();
    const QString id2 = r.env.engine->downloadHit(bundleHit(r.f));
    QTest::qWait(1500);
    qInfo("at once: id %s (first %s); %s; disk: %s", qPrintable(id2.left(8)), qPrintable(id1.left(8)), qPrintable(describe(r.env, r.f)),
          qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QCOMPARE(id2, id1);
    checkWidened(r, id2, {0, 1, 2}, {1}, upBefore);
}

// the whole torrent finished; one file of it from Search asks for nothing new: here already, no second row, nothing
// fetched, the row stays complete
void TstEngineWiden::wholeThenInside()
{
    Rig r(QStringLiteral("widen-reverse"));
    QVERIFY(r.up());
    const QString id1 = r.env.engine->downloadHit(bundleHit(r.f));
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id1, 120000), qPrintable(describe(r.env, r.f)));
    const qint64 upBefore = r.settledUploadByA();
    QSignalSpy notices(r.env.engine.get(), &TransferService::downloadNotice);
    const QString id2 = r.env.engine->downloadHit(insideHit(r.f, 2));
    QTest::qWait(3000);
    qInfo("at once: id %s (first %s); %s; disk: %s; %d rows in the list", qPrintable(id2.left(8)), qPrintable(id1.left(8)), qPrintable(describe(r.env, r.f)),
          qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))), int(r.env.engine->downloads().size()));
    QCOMPARE(id2, id1);
    QCOMPARE(r.env.engine->downloads().size(), 1);
    QCOMPARE(r.env.engine->transfer(id1).state, TransferState::Completed);
    QCOMPARE(r.settledUploadByA(), upBefore);
}

// Select Files with one file, finished; the same file again (Select Files): nothing new, here already
void TstEngineWiden::selectedThenSame()
{
    Rig r(QStringLiteral("widen-same"));
    QVERIFY(r.up());
    const QString id1 = r.env.engine->download(selectedRequest(r.f, {2}));
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id1, 120000), qPrintable(describe(r.env, r.f)));
    const QString id2 = r.env.engine->download(selectedRequest(r.f, {2}));
    QTest::qWait(1500);
    QCOMPARE(id2, id1);
    QCOMPARE(r.env.engine->downloads().size(), 1);
    QCOMPARE(r.env.engine->transfer(id1).state, TransferState::Completed);
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(0)));
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(1)));
}

// the owner's question: one file of a folder torrent downloaded through its "BT (inside ...)" source and finished. Is
// it shared on the other networks (the library, which eD2k, Kad, Gnutella and the OctoMX network offer from), and
// does it keep seeding inside its torrent (a third node that only knows B gets the file from B)?
void TstEngineWiden::insideFinishedSharedAndSeeded()
{
    Rig r(QStringLiteral("widen-share"), false, true);
    r.env.settings.setValue(QString(keys::transfers::ShareCompleted), true);   // the default
    QVERIFY(r.up());
    const QString id = r.downloadInside(0);
    QVERIFY(!id.isEmpty());
    SharedFile sf;
    const bool shared = QTest::qWaitFor([&] { return r.env.library->findByHash(hashesOf(r.f.data.at(0), 2), &sf); }, 30000);
    const TorrentSnapshot sn = r.b.be->snapshot(r.f.tid);
    qInfo("shared: %s (%s); B's torrent: state %d, file 0 %lld of %lld, paused %d, wanted %d %d %d", shared ? "yes" : "no",
          qPrintable(sf.path), int(sn.state), sn.files.value(0).done, sn.files.value(0).size, int(sn.paused),
          sn.files.value(0).priority, sn.files.value(1).priority, sn.files.value(2).priority);
    // A goes away: only B has the file
    r.a.be->removeTorrent(r.f.tid, false);
    BtNode c(r.env.root + QStringLiteral("/nodeC"));
    QVERIFY(c.start());
    QString err;
    QVERIFY2(!c.be->addTorrent(QString(), r.f.tor, r.env.root + QStringLiteral("/c"), false, {0}, &err).isEmpty(), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return c.be->torrents().contains(r.f.tid); }, 30000));
    c.ctl->addPeer(r.f.tid, r.b.endpoint());
    const bool seeded = QTest::qWaitFor([&] { return c.be->snapshot(r.f.tid).finished; }, 120000);
    const bool got = readFile(r.env.root + QStringLiteral("/c/") + kTorrentName + QLatin1Char('/') + kFiles.at(0)) == r.f.data.at(0);
    qInfo("seeded inside its torrent: %s (C has file 0 whole: %s, B uploaded %lld bytes)", seeded ? "yes" : "no", got ? "yes" : "no",
          r.b.be->snapshot(r.f.tid).uploadedBytes);
    QVERIFY2(shared, "the finished file is not in the library");
    QCOMPARE(QFileInfo(sf.path).canonicalFilePath(), QFileInfo(r.fileOnDisk(0)).canonicalFilePath());
    QVERIFY2(seeded, "B does not seed the file inside its torrent");
    QVERIFY(got);
}

// Select Files in Transfers with every file ticked: the window gives an empty list ("all"); the backend must get every
// file, not none (an empty list there wants nothing)
void TstEngineWiden::selectAllInTransfers()
{
    Rig r(QStringLiteral("widen-all"));
    QVERIFY(r.up());
    const QString id = r.env.engine->download(selectedRequest(r.f, {1}));
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    const qint64 upBefore = r.settledUploadByA();
    r.env.engine->setWantedFiles(id, {});
    QTest::qWait(3000);
    qInfo("at once: %s; disk: %s", qPrintable(describe(r.env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    checkWidened(r, id, {0, 1, 2}, {1}, upBefore);
}

// the owner's real case: the first file came from a Search row with sources on several networks (BT inside the
// torrent, eD2k, Gnutella). After the widening those sources serve their own file only (never asked for a byte past its
// end), and the torrent's row names what it is: the torrent, its size, BitTorrent while it downloads the other files
// (the eD2k and Gnutella copies of a complete file have nothing more to give)
void TstEngineWiden::insideWithOtherNetworksThenWhole()
{
    Rig r(QStringLiteral("widen-nets"), true);
    QVERIFY(r.up());
    SourceConfig c;
    c.data = r.f.data.at(0);
    c.bytesPerSec = 256 * 1024;
    // [widen-2] the row must become the torrent's before the other networks complete file 0 (a promotion that comes
    // after the completion finds no part file to check a piece in, and drops the torrent as "a different file"):
    // together the two copies hold less than the file, so the rest waits for the promotion, not for a race with the
    // metadata (seen once at a load of 22: the copies were faster)
    c.stallAfterBytes = true;
    c.stallAt = 1024 * 1024;
    SearchHit h = insideHit(r.f, 0);
    const QString edUri = QStringLiteral("ed2k://|file|%1|%2|%3|/").arg(kFiles.at(0)).arg(kSizes.at(0)).arg(QString::fromLatin1(h.hashes.ed2k.toHex()));
    h.sources << r.ed->addSource(edUri, c, QStringLiteral("eMuleVisitor"))
              << r.gn->addSource(QStringLiteral("gnut://sample-f0"), c, QStringLiteral("198.51.100.8:6346"));
    const QString id1 = r.env.engine->downloadHit(h);
    QVERIFY(!id1.isEmpty());
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id1, 120000), qPrintable(describe(r.env, r.f)));
    const qint64 edBefore = r.ed->served(edUri), gnBefore = r.gn->served(QStringLiteral("gnut://sample-f0"));
    qInfo("first file: eD2k served %lld, Gnutella %lld bytes", edBefore, gnBefore);
    const qint64 upBefore = r.settledUploadByA();   // also: the eD2k and Gnutella sources have been idle for 3 s and more
    r.b.ctl->setRateLimits(300 * 1000, 0);   // the rest takes a while: the row is seen while it downloads
    QElapsedTimer sinceRequest;
    sinceRequest.start();
    const QString id2 = r.env.engine->downloadHit(bundleHit(r.f));
    QCOMPARE(id2, id1);
    // [widen-2] the row is the torrent's once the backend reports the widened wish (its size comes from there): an
    // event; then the rest of 2.5 s, the product's own rule (a source counts as active for 5 s after its last byte)
    QVERIFY2(waitEvent(QStringLiteral("row of the whole torrent"), [&] {
        const TransferInfo t = r.env.engine->transfer(id1);
        return t.isBundle && t.name == kTorrentName && t.size == r.f.total;
    }), qPrintable(describe(r.env, r.f)));
    if (sinceRequest.elapsed() < 2500) QTest::qWait(int(2500 - sinceRequest.elapsed()));
    const TransferInfo during = r.env.engine->transfer(id1);
    r.b.ctl->setRateLimits(0, 0);
    QStringList nets;
    for (Net n : during.networks) nets << netName(n);
    QStringList srcs;
    for (const TransferSource &s : during.sources) srcs << netName(s.net);
    qInfo("while widening: networks %s; sources %s; %s", qPrintable(nets.join(QLatin1Char('+'))), qPrintable(srcs.join(QLatin1Char(','))),
          qPrintable(describe(r.env, r.f)));
    checkWidened(r, id1, {0, 1, 2}, {0}, upBefore);
    // the other networks' copies of file 0: never asked for a byte past its end, nothing more after it was complete
    for (TestPlugin *p : {r.ed, r.gn})
        for (const auto &st : p->stats)
            for (const auto &q : st->requests)
                QVERIFY2(q.first + q.second <= kSizes.at(0), qPrintable(QStringLiteral("%1 asked %2+%3").arg(st->uri).arg(q.first).arg(q.second)));
    QCOMPARE(r.ed->served(edUri), edBefore);
    QCOMPARE(r.gn->served(QStringLiteral("gnut://sample-f0")), gnBefore);
    QVERIFY2(during.isBundle && during.name == kTorrentName && during.size == kSizes.at(0) + kSizes.at(1) + kSizes.at(2), qPrintable(describe(r.env, r.f)));
    QVERIFY2(during.state != TransferState::Completed, qPrintable(describe(r.env, r.f)));
    QVERIFY2(during.networks == QList<Net>({Net::BitTorrent}), qPrintable(nets.join(QLatin1Char('+'))));
}

// a widening wants files that hold nothing yet (libtorrent makes them: Linux a hollow file of full size, Windows an
// empty one); unticked again in Select Files before any of their data came, they must not stay on the disk
void TstEngineWiden::widenThenUntick()
{
    Rig r(QStringLiteral("widen-untick"), true);
    QVERIFY(r.up());
    const int seen = namesDecidedSeen(r.f.tid);   // node A's
    // [widen-2] slow until the untick: the row must still be downloading file 1 at the pause. A finished row's pause
    // is a pause of its seeding, and the widening of a finished row resumes it, so file 2 would get data
    r.b.ctl->setRateLimits(20 * 1000, 0);
    const QString id = r.env.engine->download(selectedRequest(r.f, {1}));
    QVERIFY(r.peer());
    QVERIFY2(QTest::qWaitFor([&] { return r.b.be->snapshot(r.f.tid).hasMetadata; }, 60000), qPrintable(describe(r.env, r.f)));
    QVERIFY2(waitNamesDecided(r.f.tid, seen), "the names of the torrent were not decided");   // [widen-2] else the wish waits and comes with the names
    // the pause and the wish go to the worker in this order (one queue): no byte of file 2 is asked for
    r.env.engine->pause(id);
    QVERIFY2(waitEvent(QStringLiteral("row paused"), [&] { return r.env.engine->transfer(id).state == TransferState::Paused; }), "the row did not pause");
    QVERIFY2(r.env.engine->transfer(id).done < kSizes.at(1), qPrintable(describe(r.env, r.f)));   // paused while downloading
    r.env.engine->setWantedFiles(id, {1, 2});
    // [widen-2] libtorrent makes the file when its disk job applies the priority: wait for that, not for a time (an
    // untick that comes before that job finds nothing to remove, and the job makes the file afterwards)
    const bool made = waitEvent(QStringLiteral("file 2 made by libtorrent"), [&] { return QFileInfo::exists(r.fileOnDisk(2)); });
    qInfo("widened while paused: file 2 on the disk: %s (%lld bytes); %s; disk: %s", made ? "yes" : "no", QFileInfo(r.fileOnDisk(2)).size(),
          qPrintable(describe(r.env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QVERIFY2(made, "libtorrent did not make the newly wanted file");
    QVERIFY2(waitPriority(r.b.be, r.f.tid, 2, true), "file 2 not wanted in the snapshot");   // the snapshot has the tick: priority 0 below is the untick's
    r.env.engine->setWantedFiles(id, {1});
    QVERIFY2(waitPriority(r.b.be, r.f.tid, 2, false), "file 2 still wanted in the snapshot");   // the worker applied the untick (the removal comes first in it)
    qInfo("unticked: %s; disk: %s", qPrintable(describe(r.env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QVERIFY2(!QFileInfo::exists(r.fileOnDisk(2)), "an unwanted file that holds nothing stayed on the disk");
    r.b.ctl->setRateLimits(0, 0);
    r.env.engine->resume(id);
    r.b.ctl->addPeer(r.f.tid, r.a.endpoint());
    QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id).state == TransferState::Completed && r.whole(1); }, 120000),
             qPrintable(describe(r.env, r.f)));
    QTest::qWait(1000);
    qInfo("after: %s; disk: %s", qPrintable(describe(r.env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(0)));
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(2)));
    QCOMPARE(rowsOf(r.env, r.f).size(), 1);
}

// [iss-47] round 3 (seen in widenThenUntick's runs): a file ticked and unticked again before libtorrent's disk job of
// the tick had made it. The untick found nothing to remove, the job made the file afterwards, and it stayed on the
// disk, empty. Now it is looked at after the untick and goes once it is there and holds nothing.
void TstEngineWiden::tickUntickBeforeMade()
{
    Rig r(QStringLiteral("widen-quick"), true);
    QVERIFY(r.up());
    const int seen = namesDecidedSeen(r.f.tid);
    r.b.ctl->setRateLimits(20 * 1000, 0);   // still downloading file 1 at the pause (see widenThenUntick)
    const QString id = r.env.engine->download(selectedRequest(r.f, {1}));
    QVERIFY(r.peer());
    QVERIFY2(QTest::qWaitFor([&] { return r.b.be->snapshot(r.f.tid).hasMetadata; }, 60000), qPrintable(describe(r.env, r.f)));
    QVERIFY2(waitNamesDecided(r.f.tid, seen), "the names of the torrent were not decided");
    r.env.engine->pause(id);
    QVERIFY2(waitEvent(QStringLiteral("row paused"), [&] { return r.env.engine->transfer(id).state == TransferState::Paused; }), "the row did not pause");
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(2)));
    // ticked and unticked at once: both reach the worker before the disk job of the tick has run
    r.env.engine->setWantedFiles(id, {1, 2});
    r.env.engine->setWantedFiles(id, {1});
    QVERIFY2(waitPriority(r.b.be, r.f.tid, 2, false), "file 2 still wanted in the snapshot");
    // the tick's disk job makes the file (Linux: one hole of its size) some time after; then it must go
    QElapsedTimer t;
    t.start();
    bool everMade = false;
    while (t.elapsed() < 8000) {
        everMade = everMade || QFileInfo::exists(r.fileOnDisk(2));
        QTest::qWait(50);
    }
    qInfo("ticked and unticked: file 2 seen on the disk meanwhile: %s; now: %s; disk: %s", everMade ? "yes" : "no",
          QFileInfo::exists(r.fileOnDisk(2)) ? "there" : "gone", qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QVERIFY2(!QFileInfo::exists(r.fileOnDisk(2)), "a file ticked and unticked before it was made stayed on the disk");
    r.b.ctl->setRateLimits(0, 0);
    r.env.engine->resume(id);
    r.b.ctl->addPeer(r.f.tid, r.a.endpoint());
    QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id).state == TransferState::Completed && r.whole(1); }, 120000),
             qPrintable(describe(r.env, r.f)));
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(2)));
}

// a torrent added for all its files whose wish changes before its metadata came (the files chosen, or "nothing yet"
// as a fallback to a part file does): when its names are decided it gets that wish at once; before, every file was
// wanted for a moment, so libtorrent made all of them (Linux: hollow, full size; Windows: empty) and they stayed
void TstEngineWiden::wantedBeforeMetadata()
{
    Rig r(QStringLiteral("widen-early"));
    QVERIFY(r.up());
    DownloadRequest whole = selectedRequest(r.f, {});
    const QString id = r.env.engine->download(whole);
    QVERIFY(!id.isEmpty());
    QVERIFY(QTest::qWaitFor([&] { return r.b.be->torrents().contains(r.f.tid); }, 30000));
    QVERIFY(!r.b.be->snapshot(r.f.tid).hasMetadata);
    r.env.engine->setWantedFiles(id, {1});
    QVERIFY(r.peer());   // after the wish in the worker's queue (one queue): the metadata comes after it
    QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    QTest::qWait(1000);
    qInfo("after: %s; disk: %s", qPrintable(describe(r.env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QVERIFY(r.whole(1));
    QVERIFY2(!QFileInfo::exists(r.fileOnDisk(0)), "file 0, never wanted, is on the disk");
    QVERIFY2(!QFileInfo::exists(r.fileOnDisk(2)), "file 2, never wanted, is on the disk");
}

void TstEngineWiden::untickKeeps_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("madeFolder") << QStringLiteral("madeFolder");   // made by the widening, empty: it goes, and its folder
    QTest::newRow("partialByte") << QStringLiteral("partialByte");   // made by the widening, one byte of a piece: it stays
    QTest::newRow("userEmptyFile") << QStringLiteral("userEmptyFile");   // the user's empty file, there before: it stays
    QTest::newRow("seededInPlace") << QStringLiteral("seededInPlace");   // seeded in place, the user's empty file unticked
}

// [bundle-1] the removal of an unticked file that holds nothing (Worker::applyWanted), on the backend alone (no peer, so
// no data comes): only a file this session made wanted and that was not on the disk then, only while it holds no byte
// (a block written into a piece that is not complete yet counts: libtorrent's progress says 0 for it), and the folders
// made for it when they are empty
void TstEngineWiden::untickKeeps()
{
    QFETCH(QString, kind);
    Env env(QStringLiteral("widen-keep-") + kind, false);
    const Fixture f = makeFixture(env.root);
    BtNode c(env.root + QStringLiteral("/nodeC"));
    QVERIFY(c.start());
    const QString save = env.root + QStringLiteral("/c");
    const QString dir = save + QLatin1Char('/') + kTorrentName;
    const QString file2 = dir + QLatin1Char('/') + kFiles.at(2);
    const bool user = kind == QLatin1String("userEmptyFile") || kind == QLatin1String("seededInPlace");
    if (kind == QLatin1String("seededInPlace"))   // "Open Torrent File To" onto the user's folder: files 0 and 1 whole
        for (int i = 0; i < 2; ++i) writeFile(dir + QLatin1Char('/') + kFiles.at(i), f.data.at(i));
    if (user) {
        writeFile(file2, QByteArray());
        QVERIFY(QFileInfo(file2).isFile() && QFileInfo(file2).size() == 0);
    }
    QString err;
    const QList<int> first = kind == QLatin1String("seededInPlace") ? QList<int>{} : QList<int>{1};
    QVERIFY2(!c.be->addTorrent(QString(), f.tor, save, false, first, &err).isEmpty(), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return c.be->torrents().contains(f.tid) && c.be->snapshot(f.tid).hasMetadata; }, 30000));
    if (kind == QLatin1String("seededInPlace"))
        QVERIFY2(QTest::qWaitFor([&] {   // checked: file 0 whole, file 1 but its piece shared with the empty file 2
            const TorrentSnapshot s = c.be->snapshot(f.tid);
            return s.files.value(0).done == kSizes.at(0) && s.files.value(1).done >= kSizes.at(1) - kPiece;
        }, 30000), qPrintable(QStringLiteral("file 0 %1, file 1 %2").arg(c.be->snapshot(f.tid).files.value(0).done).arg(c.be->snapshot(f.tid).files.value(1).done)));
    // [widen-2] in libtorrent's session (a .torrent added here has its names decided at the add, nothing is held): a
    // wish before that waits and comes with the add, and the file it makes is not one the worker made wanted
    QVERIFY2(waitEvent(QStringLiteral("torrent in the session"), [&] { return c.be->torrentDiagnostics(f.tid).valid; }), "the torrent is not in the session");
    const bool dirBefore = QFileInfo::exists(dir);
    if (kind != QLatin1String("seededInPlace")) {
        c.be->setWantedFiles(f.tid, {1, 2});   // the widening (or Select Files ticking file 2)
        // [widen-2] libtorrent's disk job made the file (it opens it to write: the byte below goes in after that)
        QVERIFY2(waitEvent(QStringLiteral("file 2 made by libtorrent"), [&] { return QFileInfo::exists(file2); }), "libtorrent did not make the newly wanted file");
        QVERIFY2(waitPriority(c.be, f.tid, 2, true), "file 2 not wanted in the snapshot");
    }
    if (kind == QLatin1String("partialByte")) {   // one byte of a block in file 2's first piece, the piece not complete
        QFile w(file2);
        QVERIFY(w.open(QIODevice::ReadWrite));
        QVERIFY(w.seek(100));
        QVERIFY(w.write(f.data.at(2).mid(100, 1)) == 1);
        w.close();
    }
    const qint64 sizeBefore = QFileInfo(file2).size();
    qInfo("%s: folder there before the widening: %s; file 2 before the untick: %lld bytes; done %lld", qPrintable(kind), dirBefore ? "yes" : "no", sizeBefore,
          c.be->snapshot(f.tid).files.value(2).done);
    QCOMPARE(c.be->snapshot(f.tid).files.value(2).done, 0LL);
    c.be->setWantedFiles(f.tid, kind == QLatin1String("seededInPlace") ? QList<int>{0, 1} : QList<int>{1});
    QVERIFY2(waitPriority(c.be, f.tid, 2, false), "file 2 still wanted in the snapshot");   // [widen-2] the worker applied the untick (the removal comes first in it)
    qInfo("%s: after the untick: file 2 %s (%lld bytes), folder %s; disk: %s", qPrintable(kind), QFileInfo::exists(file2) ? "there" : "gone",
          QFileInfo(file2).size(), QFileInfo::exists(dir) ? "there" : "gone", qPrintable(filesUnder(save).join(QStringLiteral(", "))));
    if (kind == QLatin1String("madeFolder")) {
        QVERIFY2(!QFileInfo::exists(file2), "an unwanted file made by the widening that holds nothing stayed");
        QVERIFY2(!dirBefore, "the folder was there before: the case does not test the folder");
        QVERIFY2(!QFileInfo::exists(dir), "the empty folder made for it stayed");
    } else if (kind == QLatin1String("partialByte")) {
        QVERIFY2(QFileInfo::exists(file2), "a file holding a byte was removed");
        QFile rd(file2);
        QVERIFY(rd.open(QIODevice::ReadOnly) && rd.seek(100));
        QCOMPARE(rd.read(1), f.data.at(2).mid(100, 1));
    } else {
        QVERIFY2(QFileInfo(file2).isFile(), "the user's file was removed");
        for (int i = 0; i < 2 && user && kind == QLatin1String("seededInPlace"); ++i)
            QCOMPARE(readFile(dir + QLatin1Char('/') + kFiles.at(i)), f.data.at(i));
    }
    c.be->removeTorrent(f.tid, false);
}

namespace {
// file idx of the torrent from Search as the owner sees it: found on eD2k and Gnutella (sources that have that file),
// with the folder torrent as its "BT (inside ...)" source. A plain file request: no btih of its own
SearchHit fileWithOtherNetworks(Rig &r, int idx, int bytesPerSec, QString *edUri)
{
    SourceConfig c;
    c.data = r.f.data.at(idx);
    c.bytesPerSec = bytesPerSec;
    SearchHit h = insideHit(r.f, idx);
    *edUri = QStringLiteral("ed2k://|file|%1|%2|%3|/").arg(kFiles.at(idx)).arg(kSizes.at(idx)).arg(QString::fromLatin1(h.hashes.ed2k.toHex()));
    h.sources << r.ed->addSource(*edUri, c, QStringLiteral("eMuleVisitor"))
              << r.gn->addSource(QStringLiteral("gnut://sample-f%1").arg(idx), c, QStringLiteral("198.51.100.8:6346"));
    return h;
}
} // namespace

// [bundle-1] a file of the torrent asked for in Search (a plain request with a "BT (inside ...)" source) while the
// torrent's download is paused by the user: the file joins that row, the row stays paused (nothing is fetched, from
// no network) and the notice says so; resumed, it downloads the file
void TstEngineWiden::fileIntoPausedRow()
{
    Rig r(QStringLiteral("widen-paused"), true);
    QVERIFY(r.up());
    r.b.ctl->setRateLimits(300 * 1000, 0);
    const QString id = r.env.engine->download(selectedRequest(r.f, {0}));
    QVERIFY(r.peer());
    QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id).done > kSizes.at(0) / 4; }, 60000), qPrintable(describe(r.env, r.f)));
    QSignalSpy verified(r.b.ev, &TorrentEvents::torrentPieceFinished);
    r.env.engine->pause(id);
    QVERIFY2(waitEvent(QStringLiteral("row paused"), [&] { return r.env.engine->transfer(id).state == TransferState::Paused; }), "the row did not pause");
    r.b.ctl->setRateLimits(0, 0);
    // [widen-2] the pieces on their way at the pause are verified, written and counted (an event, not a time)
    const qint64 doneBefore = r.settledDone(id, verified);
    QVERIFY2(doneBefore >= 0, "the pieces on their way at the pause were not counted in 60 s");
    const QBitArray haveBefore = r.b.be->snapshot(r.f.tid).have;
    // [widen-2] once the row wants file 1 it counts the part of file 1 in the pieces it has already (the piece it shares
    // with file 0 when that one is complete): that comes without a byte
    qint64 file1Had = 0;
    for (int p = 0; p < haveBefore.size(); ++p) {
        if (!haveBefore.testBit(p)) continue;
        const qint64 a = qMax<qint64>(qint64(p) * kPiece, kSizes.at(0)), b = qMin<qint64>(qint64(p + 1) * kPiece, kSizes.at(0) + kSizes.at(1));
        if (b > a) file1Had += b - a;
    }
    const qint64 upBefore = r.uploadedByA();
    QSignalSpy notices(r.env.engine.get(), &TransferService::downloadNotice);
    QString edUri;
    const QString id2 = r.env.engine->downloadHit(fileWithOtherNetworks(r, 1, 1000 * 1000, &edUri));
    QVERIFY2(waitPriority(r.b.be, r.f.tid, 1, true), "file 1 not wanted in the snapshot");   // [widen-2] the row wants file 1 in the backend
    QTest::qWait(4000);   // a window in which nothing may come (a slow machine only makes it longer in effect)
    QStringList said;
    for (const QList<QVariant> &n : notices) said << n.value(1).toString();
    const TransferInfo t = r.env.engine->transfer(id);
    qInfo("paused row asked for file 1: id %s; %s; notices: %s; eD2k served %lld, Gnutella %lld, A %lld bytes", qPrintable(id2.left(8)),
          qPrintable(describe(r.env, r.f)), qPrintable(said.join(QStringLiteral(" | "))), r.ed->served(edUri),
          r.gn->served(QStringLiteral("gnut://sample-f1")), r.uploadedByA() - upBefore);
    QCOMPARE(id2, id);
    QCOMPARE(rowsOf(r.env, r.f).size(), 1);
    QCOMPARE(t.state, TransferState::Paused);
    QCOMPARE(r.b.be->snapshot(r.f.tid).have, haveBefore);   // not one piece more
    QCOMPARE(t.done, doneBefore + file1Had);
    bool wants1 = false;
    for (const BundleFile &b : t.files) wants1 = wants1 || (b.index == 1 && b.wanted);
    QVERIFY2(wants1, qPrintable(describe(r.env, r.f)));
    QCOMPARE(r.ed->served(edUri), 0LL);
    QCOMPARE(r.gn->served(QStringLiteral("gnut://sample-f1")), 0LL);
    QCOMPARE(r.uploadedByA(), upBefore);
    QCOMPARE(said.size(), 1);
    QCOMPARE(said.first(), QStringLiteral("\"%1\" is now part of the download of \"%2\", which is paused: resume it to download.").arg(kFiles.at(1), kTorrentName));
    r.env.engine->resume(id);
    r.b.ctl->addPeer(r.f.tid, r.a.endpoint());
    QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id).state == TransferState::Completed && r.whole(0) && r.whole(1); }, 120000),
             qPrintable(describe(r.env, r.f)));
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(2)));
}

// [bundle-1] the same while the torrent has no peer at all (its only seed went away after file 0): file 1 comes from
// the eD2k and Gnutella sources through the torrent's row, into the torrent's file, every piece checked by the
// torrent's piece hashes. KNOWN LIMIT (6.01): the last piece of file 1 also holds the start of file 2, which is not
// wanted and which no source of another network has; such a piece is fetched only from BitTorrent peers
// (TorrentStore: a piece is "coverable" only when every file in it has a source), so the last bytes of file 1 stay
// missing and the row waits for a peer, though the eD2k source has those bytes and the file's eD2k hash could check
// them. The test pins what happens now; the expected failure turns into a pass the day the engine finishes such a file
void TstEngineWiden::fileIntoRowWithoutPeers()
{
    Rig r(QStringLiteral("widen-nopeers"));
    QVERIFY(r.up());
    const QString id = r.env.engine->download(selectedRequest(r.f, {0}));
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    r.a.be->removeTorrent(r.f.tid, false);   // the only seed goes away
    QVERIFY(QTest::qWaitFor([&] { const TorrentSnapshot s = r.b.be->snapshot(r.f.tid); return s.peers + s.seeds == 0; }, 30000));
    QString edUri;
    const QString id2 = r.env.engine->downloadHit(fileWithOtherNetworks(r, 1, 0, &edUri));
    QCOMPARE(id2, id);
    const qint64 end1 = kSizes.at(0) + kSizes.at(1);
    const qint64 tail = end1 % kPiece;   // the bytes of file 1 in the piece it shares with file 2
    QVERIFY(tail > 0);
    // everything of file 1 but that piece arrives from the other networks and is checked by the torrent's pieces
    QVERIFY2(QTest::qWaitFor([&] { return r.b.be->snapshot(r.f.tid).files.value(1).done >= kSizes.at(1) - tail; }, 120000), qPrintable(describe(r.env, r.f)));
    // [widen-2] the row counts it and it is in the file (the engine follows the backend a moment later)
    QVERIFY2(waitEvent(QStringLiteral("file 1 counted and on the disk"), [&] {
        return r.env.engine->transfer(id).done >= kSizes.at(0) + kSizes.at(1) - tail
               && readFile(r.fileOnDisk(1)).left(int(kSizes.at(1) - tail)) == r.f.data.at(1).left(int(kSizes.at(1) - tail));
    }), qPrintable(describe(r.env, r.f)));
    QTest::qWait(5000);   // a window in which nothing more may come
    const TorrentSnapshot sn = r.b.be->snapshot(r.f.tid);
    const TransferInfo t = r.env.engine->transfer(id);
    const QByteArray disk = readFile(r.fileOnDisk(1));
    qInfo("no peers, file 1 from the other networks: %s; eD2k served %lld, Gnutella %lld bytes; the torrent: file 1 %lld of %lld, peers %d; "
          "file 1 on the disk: %lld bytes, the same as the source up to %lld; disk: %s",
          qPrintable(describe(r.env, r.f)), r.ed->served(edUri), r.gn->served(QStringLiteral("gnut://sample-f1")), sn.files.value(1).done,
          sn.files.value(1).size, sn.peers + sn.seeds, qint64(disk.size()), qint64(kSizes.at(1) - tail),
          qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QCOMPARE(disk.left(int(kSizes.at(1) - tail)), r.f.data.at(1).left(int(kSizes.at(1) - tail)));
    QVERIFY(r.whole(0));
    QCOMPARE(rowsOf(r.env, r.f).size(), 1);
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(2)));
    QCOMPARE(t.done, kSizes.at(0) + kSizes.at(1) - tail);
    QVERIFY2(t.state != TransferState::Completed, qPrintable(describe(r.env, r.f)));
    QEXPECT_FAIL("", "6.01 limit: a piece shared with an unwanted file that only BitTorrent has is not fetched from other networks", Continue);
    QVERIFY2(r.whole(1), qPrintable(QStringLiteral("the last %1 bytes of file 1 are missing; the row says \"%2\"").arg(tail).arg(QString(t.statusText))));
}

QTEST_MAIN(TstEngineWiden)
// [hot-603b] The owner's case: the whole torrent started, then all but two files unticked in Select Files while it ran.
// The unticked file holds a fragment (what came before, and the edges of the pieces it shares with the wanted files):
// it is never hashed, listed or offered, whatever the row's state, while the two wanted files are shared as before.
//   finished   the row is finished and listed
//   restart    the engine starts again without its torrent backend (the time before the torrent's state is known)
//   cleared    the row was cleared from the list, the files stay (the engine keeps the incomplete files withheld)
//   upgrade    a 6.02 profile that hashed and offered the fragment: it is withdrawn at the engine's start
void TstEngineWiden::untickedFragmentsNotShared_data()
{
    QTest::addColumn<QString>("mode");
    for (const char *m : {"finished", "restart", "cleared", "upgrade"}) QTest::newRow(m) << QString::fromLatin1(m);
}

void TstEngineWiden::untickedFragmentsNotShared()
{
    QFETCH(QString, mode);
    Rig r(QStringLiteral("fragments-") + mode, true, true);
    r.env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
    r.env.tuning.dropUnwanted = false;   // [after-files] the fragment stays here (as 6.02 and every file not proven ours)
    QVERIFY(r.up());
    r.b.ctl->setRateLimits(300 * 1000, 0);
    const QString id = r.env.engine->downloadHit(bundleHit(r.f));
    QVERIFY(!id.isEmpty());
    QVERIFY(r.peer());
    // some of the first file came: it is unticked now (Select Files on the running row)
    QVERIFY2(waitEvent(QStringLiteral("a part of file 0 arrived"), [&] {
                 const TorrentFile f0 = r.b.be->snapshot(r.f.tid).files.value(0);
                 return f0.done >= 4 * kPiece;
             }), qPrintable(describe(r.env, r.f)));
    r.env.engine->setWantedFiles(id, {1, 2});
    QVERIFY(waitPriority(r.b.be, r.f.tid, 0, false));
    r.b.ctl->setRateLimits(0, 0);
    QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    const QString frag = r.fileOnDisk(0);
    const TorrentFile f0 = r.b.be->snapshot(r.f.tid).files.value(0);
    qInfo("finished: %s; disk: %s; file 0 done %lld of %lld", qPrintable(describe(r.env, r.f)),
          qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))), f0.done, f0.size);
    QVERIFY2(QFileInfo(frag).isFile() && f0.done < f0.size, "the case needs a fragment of file 0 on the disk");
    // an empty file beside them: nothing to offer either
    const QString empty = r.inc + QLatin1Char('/') + kTorrentName + QStringLiteral("/Sample Show extra.bin");
    writeFile(empty, QByteArray());
    Library *lib = r.env.library.get();
    auto sharedPath = [&](const QString &p) {
        for (const SharedFile &sf : lib->sharedFiles())
            if (QFileInfo(sf.path).absoluteFilePath() == QFileInfo(p).absoluteFilePath()) return true;
        return false;
    };
    auto listedPath = [&](const QString &p) {
        for (const SharedFile &sf : lib->files())
            if (QFileInfo(sf.path).absoluteFilePath() == QFileInfo(p).absoluteFilePath()) return true;
        return false;
    };
    QVERIFY2(waitEvent(QStringLiteral("the wanted files shared"), [&] { return sharedPath(r.fileOnDisk(1)) && sharedPath(r.fileOnDisk(2)); }),
             qPrintable(describe(r.env, r.f)));
    if (mode == QLatin1String("cleared")) {
        r.env.engine->clearCompleted();
        QVERIFY(QTest::qWaitFor([&] { return r.env.engine->transfer(id).id.isEmpty(); }, 10000));
        QVERIFY2(QFileInfo(frag).isFile(), "the fragment stays on the disk when the row is cleared");
    } else if (mode == QLatin1String("restart")) {
        r.env.engineDown(true);
        lib->setBusyPaths({});   // nothing of the old engine is left
        r.env.engineUp(nullptr, nullptr);   // its torrent's state is not known
    } else if (mode == QLatin1String("upgrade")) {
        // what 6.02 did: the finished row made nothing busy, the scan hashed the fragment and every network got it
        r.env.engineDown(true);
        lib->setBusyPaths({});
        lib->rescan();
        QVERIFY2(waitEvent(QStringLiteral("the fragment hashed and shared as 6.02 did"), [&] { return sharedPath(frag); }), "the 6.02 state was not made");
        QSignalSpy pushes(lib, &Library::sharedFilesUpdated);
        r.env.engineUp(r.b.be, r.b.plugin.get());
        QVERIFY2(!pushes.isEmpty(), "no list went to the networks at the start");
        bool offered = false;
        for (const SharedFile &sf : pushes.last().value(0).value<QList<SharedFile>>())
            offered = offered || QFileInfo(sf.path).absoluteFilePath() == QFileInfo(frag).absoluteFilePath();
        QVERIFY2(!offered, "the fragment was still in the list the networks got");
    }
    lib->rescan();
    QVERIFY(QTest::qWaitFor([&] { return !lib->isScanning(); }, 30000));
    QTest::qWait(3000);   // a hash of it would be done now
    lib->waitIdle(30000);
    qInfo("%s: shared %s; fragment listed %d shared %d busy %d; empty file listed %d", qPrintable(mode),
          qPrintable([&] { QStringList l; for (const SharedFile &sf : lib->sharedFiles()) l << QFileInfo(sf.path).fileName(); return l.join(QStringLiteral(", ")); }()),
          int(listedPath(frag)), int(sharedPath(frag)), int(lib->isBusy(frag)), int(listedPath(empty)));
    QVERIFY2(!listedPath(frag), "the fragment is listed in Shared Files");
    QVERIFY2(!sharedPath(frag), "the fragment is offered to the networks");
    QVERIFY2(!lib->findByHash(hashesOf(readFile(frag), 2), nullptr), "the fragment can be found by its hash");
    QVERIFY2(!listedPath(empty), "an empty file is listed");
    QVERIFY2(sharedPath(r.fileOnDisk(1)) && sharedPath(r.fileOnDisk(2)), "the wanted files are not shared any more");
    if (mode == QLatin1String("restart")) {
        // the torrent's state comes: the same
        r.env.engineDown(true);
        lib->setBusyPaths({});   // as a library that starts anew
        r.env.engineUp(r.b.be, r.b.plugin.get());
        QTest::qWait(1500);   // the engine's first second with the torrent's state
        lib->rescan();
        QVERIFY(QTest::qWaitFor([&] { return !lib->isScanning(); }, 30000));
        QTest::qWait(3000);
        lib->waitIdle(30000);
        const TorrentSnapshot later = r.b.be->snapshot(r.f.tid);
        qInfo("the torrent's state after the start: %d files, file 0 done %lld priority %d; row %s", int(later.files.size()),
              later.files.value(0).done, later.files.value(0).priority, qPrintable(describe(r.env, r.f)));
        QVERIFY2(!sharedPath(frag) && !listedPath(frag), "the fragment is offered once the torrent's state is known");
        QVERIFY2(waitEvent(QStringLiteral("the wanted files shared"), [&] { return sharedPath(r.fileOnDisk(1)) && sharedPath(r.fileOnDisk(2)); }), "wanted files");
    }
    if (mode == QLatin1String("cleared")) {
        // and after a restart of the engine (the list is stored in the profile)
        r.env.engineDown(true);
        lib->setBusyPaths({});
        r.env.engineUp(r.b.be, r.b.plugin.get());
        lib->rescan();
        QVERIFY(QTest::qWaitFor([&] { return !lib->isScanning(); }, 30000));
        QTest::qWait(3000);
        QVERIFY2(!sharedPath(frag) && !listedPath(frag), "the fragment of a cleared row is offered after a restart");
        // the folder is away for a while (a drive that is not there at a start): the entry stays, and holds when it is back
        const QString folder = r.inc + QLatin1Char('/') + kTorrentName;
        QVERIFY(QDir().rename(folder, folder + QStringLiteral(" away")));
        r.env.engineDown(true);
        lib->setBusyPaths({});
        r.env.engineUp(r.b.be, r.b.plugin.get());   // its look at the list at the start
        QTest::qWait(1500);
        QVERIFY(QDir().rename(folder + QStringLiteral(" away"), folder));
        lib->rescan();
        QVERIFY(QTest::qWaitFor([&] { return !lib->isScanning(); }, 30000));
        QTest::qWait(3000);
        lib->waitIdle(30000);
        QVERIFY2(!sharedPath(frag) && !listedPath(frag), "the fragment is offered after its folder was away for a while");
        // the file changes (completed by some other way): it is the user's file now, shared again
        QFile f(frag);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(r.f.data.at(0));
        f.setFileTime(QDateTime::currentDateTime().addSecs(5), QFileDevice::FileModificationTime);
        f.close();
        r.env.engineDown(true);   // the check of the kept list at the start
        lib->setBusyPaths({});
        r.env.engineUp(r.b.be, r.b.plugin.get());
        lib->rescan();
        QVERIFY2(waitEvent(QStringLiteral("the changed file shared"), [&] { return sharedPath(frag); }), "a changed file stays withheld");
    }
}

// [after-files] The owner's case again, now for the disk: the files unticked while the torrent ran are gone when the row
// completes (only what this download made, never a file of the user's), the folder holds exactly the wanted files, and
// the pieces the gone file shared with them stay: a recheck finds the wanted files complete, a second peer gets them
// whole from this node alone. A file is deleted only when (a) this download made it (its record, not its name), (b) it
// is not complete by the torrent's count, (c) at a later start its size and time are what was recorded, (d) nothing
// else claims it, (e) no link on the way; else it stays, withheld from sharing.
//   completion  the fragment goes when the row completes; recheck; a peer C fetches the wanted files from B only
//   hold        a stop between the record and the delete: it goes at the next start (its size and time recorded)
//   upgrade     a profile of 6.02 (the fragment left at completion, nothing recorded): it stays, not shared
//   changed     recorded, then its time changed (someone wrote it): it stays
//   link        recorded, then the torrent's folder became a link to another folder: it stays
//   userFile    file 0 was on the disk before the download (the user's): it stays
//   larger      recorded, then the fragment grew beyond the torrent's file (changed by someone): it stays
//   complete    file 0 was complete and unticked before the row completed: it stays
//   asked       the same, then the user ticks "delete them" in Select Files: file 0 goes, the wanted files stay whole
void TstEngineWiden::untickedFragmentsGo_data()
{
    QTest::addColumn<QString>("mode");
    for (const char *m : {"completion", "late", "chosen", "chosenSome", "hold", "upgrade", "changed", "link", "userFile", "larger", "complete", "asked"})
        QTest::newRow(m) << QString::fromLatin1(m);
}

void TstEngineWiden::untickedFragmentsGo()
{
    QFETCH(QString, mode);
    auto is = [&](const char *m) { return mode == QLatin1String(m); };
#ifdef Q_OS_WIN   // [win-604]
    if (is("link")) QSKIP("Windows: QFile::link makes a shortcut (.lnk), not a link the path goes through; junctions are checked on real Windows");
#endif
    Rig r(QStringLiteral("fragments-go-") + mode, true, true);
    // complete: not shared, so that only rule (b) keeps file 0 (a file the library lists stays by rule (d) too)
    r.env.settings.setValue(QString(keys::transfers::ShareCompleted), mode != QLatin1String("complete"));
    const bool old602 = is("upgrade");
    const bool held = is("hold") || is("changed") || is("link") || is("larger");
    r.env.tuning.dropUnwanted = !old602;
    r.env.tuning.dropHold = held;
    r.env.tuning.dropLateLooks = is("late") ? 2 : 0;   // the backend says "finished" only after the completion: nothing went
    const QString frag = r.fileOnDisk(0);
    // the user's: a file of the torrent's name and size that was there before (libtorrent takes it and writes into it), and
    // a file of the user's in the torrent's folder
    const QString notes = r.inc + QLatin1Char('/') + kTorrentName + QStringLiteral("/Sample Show notes.txt");
    if (is("userFile")) {
        writeFile(frag, randomBytes(kSizes.at(0), 4711));
        writeFile(notes, QByteArrayLiteral("notes"));
    }
    QVERIFY(r.up());
    r.b.ctl->setRateLimits(300 * 1000, 0);
    const QString id = r.env.engine->downloadHit(bundleHit(r.f), QString(), is("chosen") || is("chosenSome"));
    QVERIFY(!id.isEmpty());
    QVERIFY(r.peer());
    // the files chosen in the question window, as every torrent of several files starts, and only unticked after it (a file
    // ticked later is recorded by the widening): every file, or files 0 and 1
    if (is("chosen") || is("chosenSome")) {
        QVERIFY2(waitEvent(QStringLiteral("the row waits for the choice"), [&] { return r.env.engine->transfer(id).chooseFiles == 2; }, 60000),
                 qPrintable(describe(r.env, r.f)));
        r.env.engine->setWantedFiles(id, is("chosen") ? QList<int>{0, 1, 2} : QList<int>{0, 1});
        QVERIFY(waitPriority(r.b.be, r.f.tid, 0, true));
        r.b.ctl->addPeer(r.f.tid, r.a.endpoint());
    }
    if (is("chosenSome")) {
        QVERIFY2(waitEvent(QStringLiteral("a part of file 0 arrived"), [&] { return r.b.be->snapshot(r.f.tid).files.value(0).done >= 4 * kPiece; }),
                 qPrintable(describe(r.env, r.f)));
        r.env.engine->setWantedFiles(id, {1});
        QVERIFY(waitPriority(r.b.be, r.f.tid, 0, false));
        r.b.ctl->setRateLimits(0, 0);
        QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
        QVERIFY2(waitEvent(QStringLiteral("the fragment gone"), [&] { return !QFileInfo::exists(frag); }, 30000),
                 qPrintable(filesUnder(r.inc + QLatin1Char('/') + kTorrentName).join(QStringLiteral(", "))));
        QVERIFY(r.whole(1));
        return;
    }
    if (is("complete") || is("asked")) {   // file 0 alone first, complete; then 1 and 2 instead
        r.env.engine->setWantedFiles(id, {0});
        QVERIFY(waitPriority(r.b.be, r.f.tid, 1, false));
        r.b.ctl->setRateLimits(0, 0);
        QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
        QVERIFY(r.whole(0));
        r.env.engine->setWantedFiles(id, {1, 2});
        QVERIFY(waitPriority(r.b.be, r.f.tid, 0, false));
        QVERIFY(waitEvent(QStringLiteral("the row runs again"), [&] { return r.env.engine->transfer(id).state != TransferState::Completed; }, 10000));
        QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    } else {
        QVERIFY2(waitEvent(QStringLiteral("a part of file 0 arrived"), [&] { return r.b.be->snapshot(r.f.tid).files.value(0).done >= 4 * kPiece; }),
                 qPrintable(describe(r.env, r.f)));
        r.env.engine->setWantedFiles(id, {1, 2});
        QVERIFY(waitPriority(r.b.be, r.f.tid, 0, false));
        r.b.ctl->setRateLimits(0, 0);
        QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    }
    const QString folder = r.inc + QLatin1Char('/') + kTorrentName;
    const QStringList onlyWanted = {kFiles.at(1) + QLatin1Char(' ') + QString::number(kSizes.at(1)), kFiles.at(2) + QLatin1Char(' ') + QString::number(kSizes.at(2))};
    auto wantedWhole = [&] { return r.whole(1) && r.whole(2); };
    // libtorrent has every piece of the wanted files again (the shared ones written back after the check)
    auto seedOfWanted = [&] {
        const TorrentSnapshot sn = r.b.be->snapshot(r.f.tid);
        return sn.finished && sn.files.value(1).done == kSizes.at(1) && sn.files.value(2).done == kSizes.at(2) && sn.state != TransferState::Verifying;
    };
    Library *lib = r.env.library.get();
    auto sharedPath = [&](const QString &p) {
        for (const SharedFile &sf : lib->sharedFiles())
            if (QFileInfo(sf.path).absoluteFilePath() == QFileInfo(p).absoluteFilePath()) return true;
        return false;
    };
    // A goes at once: a piece B lost could not come back from the network, only from what B kept
    if (!is("complete") && !is("userFile")) r.a.be->removeTorrent(r.f.tid, false);
    qInfo("completed: disk %s", qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
    if (old602 || held) {   // the fragment is there after the completion; the engine starts again
        QTest::qWait(4000);
        QVERIFY2(QFileInfo(frag).isFile(), "the case needs the fragment after the completion");
        r.env.engineDown(true);
        if (is("larger")) {
            QFile f(frag);
            QVERIFY(f.open(QIODevice::Append));
            f.write(QByteArray(100, 'x'));
            f.close();
        } else if (is("changed")) {   // the same size, another time: written by someone
            QFile f(frag);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.setFileTime(QFileInfo(frag).lastModified().addSecs(-3600), QFileDevice::FileModificationTime));
            f.close();
        } else if (is("link")) {   // the torrent's folder now a link to a folder elsewhere (its files as they were)
            const QString away = r.env.root + QStringLiteral("/elsewhere");
            QVERIFY(QDir().mkpath(away));
            QVERIFY(QDir().rename(folder, away + QLatin1Char('/') + kTorrentName));
            QVERIFY(QFile::link(away + QLatin1Char('/') + kTorrentName, folder));
        }
        r.env.tuning.dropUnwanted = true;
        r.env.tuning.dropHold = false;
        lib->setBusyPaths({});
        r.env.engineUp(r.b.be, r.b.plugin.get());
    }
    if (is("completion") || is("late") || is("chosen") || is("hold") || is("asked")) {
        const int checks0 = r.b.be->snapshot(r.f.tid).checksDone;
        if (is("asked")) {
            QTest::qWait(3000);
            QVERIFY2(r.whole(0), "file 0 complete and kept until the user asks");
            r.env.engine->dropCompleteUnwanted(id, r.env.engine->unwantedFileStamps(id));
        }
        QVERIFY2(waitEvent(QStringLiteral("the fragment gone"), [&] { return !QFileInfo::exists(frag); }, 30000),
                 qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
        // the check that follows the removal ended, and the shared pieces are back
        QVERIFY2(waitEvent(QStringLiteral("the wanted files seeded whole again"), [&] { return r.b.be->snapshot(r.f.tid).checksDone > checks0 && seedOfWanted(); }, 60000),
                 qPrintable(describe(r.env, r.f)));
        QCOMPARE(filesUnder(folder), onlyWanted);
        QVERIFY(wantedWhole());
        QCOMPARE(r.env.engine->transfer(id).state, TransferState::Completed);
        // a recheck: still complete, nothing missing
        const int checks = r.b.be->snapshot(r.f.tid).checksDone;
        r.b.be->recheck(r.f.tid);
        QVERIFY(waitEvent(QStringLiteral("the recheck ended"), [&] { return r.b.be->snapshot(r.f.tid).checksDone > checks; }, 60000));
        QVERIFY2(waitEvent(QStringLiteral("complete after the recheck"), seedOfWanted, 30000), qPrintable(describe(r.env, r.f)));
        QCOMPARE(filesUnder(folder), onlyWanted);
        if (is("completion")) {
            // a peer C gets the wanted files from B alone (A is gone), the pieces B shared with the gone file included
            BtNode c(r.env.root + QStringLiteral("/nodeC"));
            QVERIFY(c.start());
            QString err;
            const QString cdir = r.env.root + QStringLiteral("/nodeC-files");
            QVERIFY(!c.be->addTorrent(QString(), r.f.tor, cdir, false, {1, 2}, &err).isEmpty());
            QVERIFY(QTest::qWaitFor([&] { return c.be->torrents().contains(r.f.tid); }, 30000));
            c.ctl->addPeer(r.f.tid, r.b.endpoint());
            QVERIFY2(waitEvent(QStringLiteral("C has the wanted files"), [&] { return c.be->snapshot(r.f.tid).finished; }, 120000),
                     qPrintable(QStringLiteral("C: %1 of %2").arg(c.be->snapshot(r.f.tid).totalDone).arg(c.be->snapshot(r.f.tid).totalSize)));
            QCOMPARE(readFile(cdir + QLatin1Char('/') + kTorrentName + QLatin1Char('/') + kFiles.at(1)), r.f.data.at(1));
            QCOMPARE(readFile(cdir + QLatin1Char('/') + kTorrentName + QLatin1Char('/') + kFiles.at(2)), r.f.data.at(2));
            c.be->removeTorrent(r.f.tid, false);
        }
        // the engine and libtorrent start again (B anew on its profile: its resume data and part file): nothing comes back,
        // the row is complete, the torrent finished without "missing files"
        r.env.engineDown(true);
        pluginGoes(r.b.plugin.get());
        r.b.plugin.reset();
        BtNode b2(r.env.root + QStringLiteral("/nodeB"), true);
        QVERIFY(b2.start());
        QVERIFY(QTest::qWaitFor([&] { return b2.be->torrents().contains(r.f.tid); }, 30000));
        r.env.engineUp(b2.be, b2.plugin.get());
        auto seedB2 = [&] {
            const TorrentSnapshot sn = b2.be->snapshot(r.f.tid);
            return sn.finished && sn.files.value(1).done == kSizes.at(1) && sn.files.value(2).done == kSizes.at(2);
        };
        QVERIFY2(waitEvent(QStringLiteral("finished after libtorrent's restart"), seedB2, 60000), qPrintable(describe(r.env, r.f)));
        QTest::qWait(6000);
        QVERIFY2(b2.be->snapshot(r.f.tid).errorText.isEmpty(), qPrintable(b2.be->snapshot(r.f.tid).errorText));
        QVERIFY(seedB2());
        const int checks2 = b2.be->snapshot(r.f.tid).checksDone;   // and a recheck from the files and the part file
        b2.be->recheck(r.f.tid);
        QVERIFY(waitEvent(QStringLiteral("the recheck after the restart ended"), [&] { return b2.be->snapshot(r.f.tid).checksDone > checks2; }, 60000));
        QVERIFY2(waitEvent(QStringLiteral("complete after that recheck"), seedB2, 30000), qPrintable(describe(r.env, r.f)));
        QCOMPARE(filesUnder(folder), onlyWanted);
        QCOMPARE(r.env.engine->transfer(id).state, TransferState::Completed);
        r.env.engineDown(true);
        return;
    }
    // never removed
    const qint64 sizeBefore = QFileInfo(frag).size();
    const QDateTime timeBefore = QFileInfo(frag).lastModified();
    QTest::qWait(12000);   // two looks of a finished row and the completion
    qInfo("%s: disk %s", qPrintable(mode), qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
    QVERIFY2(QFileInfo(frag).isFile(), "a file that is not proven ours was removed");
    if (is("userFile")) QVERIFY2(QFileInfo(notes).isFile(), "a file of the user's in the torrent's folder was removed");
    QCOMPARE(QFileInfo(frag).size(), sizeBefore);
    QCOMPARE(QFileInfo(frag).lastModified(), timeBefore);
    QVERIFY(wantedWhole());
    if (is("complete")) {
        QVERIFY(r.whole(0));
    } else if (!is("userFile")) {   // an incomplete file that stays: never offered
        lib->rescan();
        QTest::qWait(3000);
        QVERIFY2(!sharedPath(frag), "a fragment that stays is shared");
    }
}

// [after-files] More files of a completed row, "another file (or many or all)": Select Files on the completed row (as the
// Transfers page gives it: TransferInfo::files with what it wants and what is here) adds files; the row downloads them,
// the files that are here are not fetched again and stay shared.
//   listed   the row as it completed
//   restart  after a start of the engine (the row has no store then: its files come from the record and the backend)
void TstEngineWiden::moreFilesAfterCompletion_data()
{
    QTest::addColumn<QString>("mode");
    QTest::newRow("listed") << QStringLiteral("listed");
    QTest::newRow("restart") << QStringLiteral("restart");
}

void TstEngineWiden::moreFilesAfterCompletion()
{
    QFETCH(QString, mode);
    Rig r(QStringLiteral("more-files-") + mode, false, true);
    r.env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
    QVERIFY(r.up());
    const QString id = r.env.engine->download(selectedRequest(r.f, {1}));
    QVERIFY(!id.isEmpty());
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    QVERIFY(r.whole(1));
    if (mode == QLatin1String("restart")) {
        r.env.engineDown(true);
        r.env.engineUp(r.b.be, r.b.plugin.get());
        QVERIFY(QTest::qWaitFor([&] { return r.env.engine->transfer(id).state == TransferState::Completed; }, 10000));
    }
    // what Select Files shows: file 1 wanted and here, 0 and 2 not wanted and not here
    const TransferInfo t = r.env.engine->transfer(id);
    QStringList shown;
    for (const BundleFile &b : t.files)
        shown << QStringLiteral("%1:%2:%3").arg(b.index).arg(b.wanted ? QStringLiteral("wanted") : QStringLiteral("-"))
                     .arg(b.size > 0 && b.done >= b.size ? QStringLiteral("here") : QStringLiteral("-"));
    qInfo("Select Files shows: %s", qPrintable(shown.join(QLatin1Char(' '))));
    QCOMPARE(shown.join(QLatin1Char(' ')), QStringLiteral("0:-:- 1:wanted:here 2:-:-"));
    // the user ticks all: the row downloads 0 and 2, 1 is not fetched again and stays shared
    SharedFile sf;
    QVERIFY(QTest::qWaitFor([&] { return r.env.library->findByHash(hashesOf(r.f.data.at(1), 2), &sf); }, 30000));
    const qint64 upBefore = r.settledUploadByA();
    r.env.engine->setWantedFiles(id, {});
    QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id).state != TransferState::Completed; }, 10000) || r.whole(0),
             qPrintable(describe(r.env, r.f)));
    QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id).state == TransferState::Completed && r.whole(0) && r.whole(2); }, 120000),
             qPrintable(describe(r.env, r.f)));
    const qint64 up = r.settledUploadByA() - upBefore;
    qInfo("A sent %lld bytes for files 0 and 2 (%lld bytes)", up, kSizes.at(0) + kSizes.at(2));
    QVERIFY(r.whole(1));
    QVERIFY2(up <= kSizes.at(0) + kSizes.at(2) + 4LL * kPiece, "the file that was here was fetched again");
    QCOMPARE(rowsOf(r.env, r.f).size(), 1);
    // Shared Files, Other Files Of This Torrent...: a file finds its torrent through the row, after Clear and after a
    // start through what was stored (its folder, its files and a link of it)
    TorrentOrigin o = r.env.engine->torrentOfPath(r.fileOnDisk(1));
    QVERIFY(o.found);
    QCOMPARE(o.rowId, id);
    QCOMPARE(o.fileIndex, 1);
    QCOMPARE(r.env.engine->torrentOfPath(r.inc + QLatin1Char('/') + kTorrentName).fileIndex, -1);
    QVERIFY(!r.env.engine->torrentOfPath(r.inc + QStringLiteral("/Big Buck Bunny.bin")).found);
    r.env.engine->clearCompleted();
    QVERIFY(QTest::qWaitFor([&] { return rowsOf(r.env, r.f).isEmpty(); }, 10000));
    for (int pass = 0; pass < 2; ++pass) {
        o = r.env.engine->torrentOfPath(r.fileOnDisk(2));
        QVERIFY2(o.found, pass ? "after a start" : "after Clear");
        QVERIFY(o.rowId.isEmpty());
        QCOMPARE(o.fileIndex, 2);
        QCOMPARE(QString::fromLatin1(o.btih.toHex()), r.f.tid);
        QCOMPARE(o.files.size(), 3);
        QCOMPARE(o.saveDir, QDir::cleanPath(r.inc));
        QVERIFY(o.link.contains(r.f.tid));
        if (pass == 0) {
            r.env.engineDown(true);
            r.env.engineUp(r.b.be, r.b.plugin.get());
        }
    }
}

// [after2] A leftover goes only by what it holds (and only when this download ever wanted it): every byte outside the pieces
// the torrent has is zero, every had piece is on the disk as the torrent verified it, one at least. The user's own files
// at those paths stay, byte for byte. Each "stays" row deleted the user's file with the rules of after-files.
//   copySame        the user's own copy of the unticked file, its full size, put there while the torrent runs
//   copySmaller     the same, 100 KB
//   openElsewhere   a real fragment that another program has open at the delete: it stays (Linux: the lease; Windows:
//                   opened alone), on a Mac it goes
//   changedWhile    a real fragment that is written while it is read: it stays
//   zeroEdgeHad     an empty file put at the path of a file it wanted, where the torrent has the piece it shares with
//                   file 1: libtorrent cannot read that piece back, nothing is released, it stays (the empty file
//                   that goes is a row of engine_delete contentRule)
//   tickAfter       the row is complete, the real fragment went; then the user's own copy is put there and the tick box
//                   asks for the complete unticked files: it stays
//   widenAfter      a row that wanted file 1 only is complete; the user puts their own file 0 there and ticks file 2:
//                   file 0 was never wanted by this download: it stays
//   zeroNeverWanted the same with an empty file of the user's
//   unfinished      a recorded fragment with data in a piece the torrent does not have (a piece written in part): stays
//   byteChanged     a recorded fragment with one byte changed inside a piece the torrent has: it stays
void TstEngineWiden::leftoversByContent_data()
{
    QTest::addColumn<QString>("mode");
    for (const char *m : {"copySame", "copySmaller", "openElsewhere", "changedWhile", "zeroEdgeHad", "tickAfter", "widenAfter",
                          "zeroNeverWanted", "unfinished", "byteChanged"})
        QTest::newRow(m) << QString::fromLatin1(m);
}

void TstEngineWiden::leftoversByContent()
{
    QFETCH(QString, mode);
    auto is = [&](const char *m) { return mode == QLatin1String(m); };
    Rig r(QStringLiteral("by-content-") + mode, true, true);
    r.env.settings.setValue(QString(keys::transfers::ShareCompleted), false);
    const bool held = is("unfinished") || is("byteChanged");
    const bool never = is("widenAfter") || is("zeroNeverWanted");
    r.env.tuning.dropHold = held;
    const QString frag = r.fileOnDisk(0);
    const QString folder = r.inc + QLatin1Char('/') + kTorrentName;
    // the user's file put at a path as a copy does (a new file renamed over it; libtorrent keeps what it has open)
    auto putUserFile = [&](const QByteArray &bytes) {
        const QString tmp = frag + QStringLiteral(".user");
        writeFile(tmp, bytes);
        return renameOver(tmp, frag);
    };
    QVERIFY(r.up());
    r.b.ctl->setRateLimits(300 * 1000, 0);
    const QString id = never ? r.env.engine->download(selectedRequest(r.f, {1})) : r.env.engine->downloadHit(bundleHit(r.f));
    QVERIFY(!id.isEmpty());
    QVERIFY(r.peer());
    // [after2] the engine decided (a line saying what stayed or what went), counted from `base`
    auto decided = [] { return logwait::count(QStringLiteral("unwanted files stay")) + logwait::count(QStringLiteral("removed for good")); };
    int base = decided();
    QByteArray user;   // what the user's file holds (empty: the row has no user's file)
    QFile other(frag);
    bool hookCalled = false, hookOpened = false;
    struct HookReset { ~HookReset() { engine::g_contentReadHook = nullptr; } } hookReset;
    if (never) {
        r.b.ctl->setRateLimits(0, 0);
        QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
        user = is("zeroNeverWanted") ? QByteArray() : randomBytes(kSizes.at(0), 9001);
        QVERIFY(putUserFile(user));
        r.b.ctl->setRateLimits(300 * 1000, 0);
        QTest::qWait(3000);   // what the first completion decided is logged
        base = decided();
        r.env.engine->setWantedFiles(id, {1, 2});
        QVERIFY(waitEvent(QStringLiteral("the row runs again"), [&] { return r.env.engine->transfer(id).state != TransferState::Completed; }, 10000));
        r.b.ctl->setRateLimits(0, 0);
        QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    } else {
        QVERIFY2(waitEvent(QStringLiteral("a part of file 0 arrived"), [&] { return r.b.be->snapshot(r.f.tid).files.value(0).done >= 4 * kPiece; }),
                 qPrintable(describe(r.env, r.f)));
        r.env.engine->setWantedFiles(id, {1, 2});
        QVERIFY(waitPriority(r.b.be, r.f.tid, 0, false));
        const int edge = int((kSizes.at(0) - 1) / kPiece);   // the piece file 0 shares with file 1: libtorrent writes it
        r.b.ctl->setRateLimits(0, 0);
        QVERIFY(waitEvent(QStringLiteral("the edge piece is had"), [&] {
            const QBitArray h = r.b.be->snapshot(r.f.tid).have;
            return h.size() > edge && h.testBit(edge);
        }));
        if (is("copySame")) user = randomBytes(kSizes.at(0), 9002);
        if (is("copySmaller")) user = randomBytes(100 * 1000, 9003);
        if (is("copySame") || is("copySmaller") || is("zeroEdgeHad")) {
            const bool put = putUserFile(user);
#ifdef Q_OS_WIN
            // [win-604] libtorrent may hold the fragment open (the edge piece it shares with file 1) without sharing
            // delete: then no program can put another file over it on Windows, and the case cannot happen there
            if (!put && (g_renameError == ERROR_SHARING_VIOLATION || g_renameError == ERROR_ACCESS_DENIED))
                QSKIP(qPrintable(QStringLiteral("Windows: the fragment is open in libtorrent, no file can be put over it (error %1)").arg(g_renameError)));
#endif
            QVERIFY2(put, qPrintable(QStringLiteral("error %1").arg(g_renameError)));
        }
        if (is("openElsewhere")) QVERIFY(other.open(QIODevice::ReadOnly));
        if (is("changedWhile"))
            engine::g_contentReadHook = [&](const QString &) {   // written while it is read (the same bytes, a new time)
                hookCalled = true;
                QFile w(frag);
                if (w.open(QIODevice::ReadWrite)) {
                    hookOpened = true;
                    const QByteArray b = w.read(1);
                    w.seek(0);
                    w.write(b);
                }
            };
        QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    }
    r.a.be->removeTorrent(r.f.tid, false);
    if (is("tickAfter")) {
        QVERIFY2(waitEvent(QStringLiteral("the real fragment gone"), [&] { return !QFileInfo::exists(frag); }, 30000),
                 qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
        QTest::qWait(3000);
        user = randomBytes(kSizes.at(0), 9004);
        QVERIFY(putUserFile(user));
        base = decided();
        r.env.engine->dropCompleteUnwanted(id, r.env.engine->unwantedFileStamps(id));
    }
    if (held) {   // recorded and not deleted; then changed in a way size and time do not show
        QTest::qWait(4000);
        QVERIFY2(QFileInfo(frag).isFile(), "the case needs the fragment");
        r.env.engineDown(true);
        const QBitArray have = r.b.be->snapshot(r.f.tid).have;
        int hadPiece = -1, holePiece = -1;
        for (int p = 0; p + 1 < int((kSizes.at(0)) / kPiece); ++p) {
            if (have.size() > p && have.testBit(p) && hadPiece < 0) hadPiece = p;
            if (have.size() > p && !have.testBit(p) && holePiece < 0) holePiece = p;
        }
        QVERIFY(hadPiece >= 0 && holePiece >= 0);
        const QDateTime t = QFileInfo(frag).lastModified();
        {
            QFile w(frag);
            QVERIFY(w.open(QIODevice::ReadWrite));
            if (is("unfinished")) {   // blocks of a piece the torrent does not have
                w.seek(qint64(holePiece) * kPiece);
                w.write(QByteArray(4096, char(0x55)));
            } else {
                w.seek(qint64(hadPiece) * kPiece + 100);
                const char c = w.read(1).at(0);
                w.seek(qint64(hadPiece) * kPiece + 100);
                w.write(QByteArray(1, char(c ^ 0x01)));
            }
            QVERIFY(w.flush());   // written before the time is set back
            QVERIFY(w.setFileTime(t, QFileDevice::FileModificationTime));
        }
        QCOMPARE(QFileInfo(frag).lastModified(), t);   // size and time as recorded: only the content tells
        user = readFile(frag);
        r.env.tuning.dropHold = false;
        r.env.library->setBusyPaths({});
        base = decided();
        r.env.engineUp(r.b.be, r.b.plugin.get());
    }
    if (never)   // a file never wanted is not asked for at all (no line): as long as a delete takes (with the rule off: 4 s)
        QTest::qWait(10000);
    else
        QVERIFY2(waitEvent(QStringLiteral("the engine decided"), [&] { return decided() > base; }, 30000), "no line on what stays");
    QTest::qWait(1000);
    qInfo("%s: disk %s", qPrintable(mode), qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
#ifdef Q_OS_WIN
    if (is("changedWhile")) {   // [win-604] removeIfProven reads with share mode 0: the write cannot happen, the fragment goes rightly
        QVERIFY2(hookCalled, "the read did not start");
        QVERIFY2(!hookOpened, "another program could open the file for writing while it was read");
        QVERIFY2(!QFileInfo(frag).isFile(), "the unchanged fragment stayed");
        QVERIFY(r.whole(1));
        return;
    }
#endif
#ifdef Q_OS_MACOS
    if (is("openElsewhere")) {   // no write lease there: a fragment another program only reads goes (its content is the torrent's own)
        QVERIFY2(!QFileInfo(frag).isFile(), "the fragment stayed");
        QVERIFY(r.whole(1));
        return;
    }
#endif
    QVERIFY2(QFileInfo(frag).isFile(), "the file at the path was deleted");
    if (!user.isNull() || is("zeroNeverWanted")) QCOMPARE(readFile(frag), user);   // the user's bytes, every one
    QVERIFY(r.whole(1));
}

#include "tst_engine_widen.moc"


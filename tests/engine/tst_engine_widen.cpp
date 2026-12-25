// SPDX-License-Identifier: GPL-3.0-or-later
// [bundle-1] A file that belongs to a multi-file torrent (docs/briefs/bundle-1.md, part A): a request that asks for more
// of a torrent than the download of it wants widens that download (wanted = the union, one row for the torrent with
// the torrent's name and size, the finished file kept and not fetched again); a request that asks for nothing new is
// "here already". The real BitTorrent plugin on 127.0.0.1: node A seeds a generated folder torrent of three files,
// the engine (node B) downloads from it. Generated content, invented names.
//   insideThenWhole (listed / cleared / removed keeping the file / partial removed keeping its data, also cut short as
//                   Windows leaves it [wine-612])
//                         one file from Search through its "BT (inside ...)" source, finished; then the whole torrent
//   insideRunningThenWhole the same while the first download still runs
//   insideThenOtherInside one file, then another file of the same torrent from Search
//   selectedThenWhole     Select Files with one file, finished; then the whole torrent
//   wholeThenInside       the whole torrent, finished; then one file of it from Search: "here already"
//   selectedThenSame      Select Files with one file, finished; then the same file again: "here already"
#include <QtTest/QTest>

#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

#include <QtCore/QDirIterator>
#include <QtCore/QElapsedTimer>
#include <QtCore/QMutex>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonDocument>
#include <QtCore/QRegularExpression>
#include <QtTest/QSignalSpy>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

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

QByteArray makeTorrent(const QString &path, int piece = kPiece)
{
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(path).toStdString()), piece, lt::create_torrent::v1_only);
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

Fixture makeFixture(const QString &root, int piece = kPiece)
{
    Fixture f;
    for (int i = 0; i < kFiles.size(); ++i) {
        f.data << randomBytes(kSizes.at(i), quint32(7100 + i));
        writeFile(root + QStringLiteral("/seed/") + kTorrentName + QLatin1Char('/') + kFiles.at(i), f.data.last());
        f.total += kSizes.at(i);
    }
    f.tor = makeTorrent(root + QStringLiteral("/seed/") + kTorrentName, piece);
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
QList<qint64> &times()   // [frag-611] when each line came (logClock())
{
    static QList<qint64> t;
    return t;
}
QElapsedTimer &logClock()
{
    static QElapsedTimer c = [] {
        QElapsedTimer e;
        e.start();
        return e;
    }();
    return c;
}
// [frag-611] when the nth line (from 0) with the needle came; -1: not (yet)
qint64 whenNth(const QString &needle, int nth)
{
    QMutexLocker lock(&mutex());
    for (int i = 0; i < lines().size(); ++i)
        if (lines().at(i).contains(needle) && nth-- == 0) return times().value(i, -1);
    return -1;
}
QtMessageHandler g_prev = nullptr;
void keep(QtMsgType type, const QMessageLogContext &ctx, const QString &msg)
{
    if (msg.contains(QLatin1String("names decided")) || msg.contains(QLatin1String("unwanted files stay"))
        || msg.contains(QLatin1String("unwanted files closed for the engine"))
        || msg.contains(QLatin1String("unwanted files removed for good"))
        || msg.contains(QLatin1String("out of the torrent while it runs")) || msg.contains(QLatin1String("drop of unwanted files done"))
        || msg.contains(QLatin1String("not dropped while it runs")) || msg.contains(QLatin1String("files not dropped now"))
        || msg.contains(QLatin1String("promoted to torrent")) || msg.contains(QLatin1String("takes the drop up"))) {   // [frag-611] [drop-616]
        QMutexLocker lock(&mutex());
        lines() << msg;
        times() << logClock().elapsed();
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
    Rig(const QString &name, bool limit = false, bool library = false, int piece = kPiece)
        : env(name, library), a(env.root + QStringLiteral("/nodeA")), b(env.root + QStringLiteral("/nodeB"), limit)
    {
        f = makeFixture(env.root, piece);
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
    // what the seeds sent: A and the fresh ones ([frag-611] freshSeed; they start after any count taken before)
    qint64 uploadedByA() const
    {
        qint64 n = a.be->snapshot(f.tid).uploadedBytes;
        for (const auto &s : seeds) n += s->be->snapshot(f.tid).uploadedBytes;
        return n;
    }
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
    // [frag-611] a seed B was never connected to, given to B: libtorrent dials a peer whose connection ended (a pause
    // ends every connection) only min_reconnect_time (60 s) later; a peer it does not know yet is dialled at once
    BtNode *freshSeed()
    {
        seeds.push_back(std::make_unique<BtNode>(env.root + QStringLiteral("/nodeS%1").arg(seeds.size())));
        BtNode &s = *seeds.back();
        QString err;
        if (!s.start() || s.be->addTorrent(QString(), f.tor, env.root + QStringLiteral("/seed"), false, {}, &err).isEmpty())
            return nullptr;
        if (!waitEvent(QStringLiteral("a fresh seed ready"), [&] { return s.be->snapshot(f.tid).finished; }, 60000))
            return nullptr;
        b.ctl->addPeer(f.tid, s.endpoint());
        return &s;
    }
    // [frag-611] as up(), but A's copy of the pieces in bad differs (a copy of the seed folder, 100 bytes changed in each):
    // A has all but those after its check and never offers them, so B cannot complete a file one of them lies in while
    // A is its only seed, however fast B is
    bool upLacking(const QList<int> &bad, int piece)
    {
        const QString from = env.root + QStringLiteral("/seed/") + kTorrentName;
        const QString seedA = env.root + QStringLiteral("/seedA");
        const QString to = seedA + QLatin1Char('/') + kTorrentName;
        if (!QDir().mkpath(to)) return false;
        qint64 offset = 0;   // of the file in the torrent
        for (int i = 0; i < kFiles.size(); ++i) {
            QByteArray d = readFile(from + QLatin1Char('/') + kFiles.at(i));
            for (int p : bad) {
                const qint64 at = qint64(p) * piece + 77 - offset;
                if (at >= 0 && at + 100 <= d.size()) d.replace(int(at), 100, QByteArray(100, char(0x5a)));
            }
            writeFile(to + QLatin1Char('/') + kFiles.at(i), d);
            offset += kSizes.at(i);
        }
        if (!a.start() || !b.start()) return false;
        QString err;
        if (a.be->addTorrent(QString(), f.tor, seedA, false, {}, &err).isEmpty()) return false;
        if (!waitEvent(QStringLiteral("A checked"), [&] {
                const TorrentSnapshot sn = a.be->snapshot(f.tid);
                return sn.numPieces > 0 && sn.have.count(true) == sn.numPieces - bad.size() && sn.checkPpm < 0;
            }, 60000))
            return false;
        ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
        gn = env.addPlugin(Net::Gnutella, NetworkPlugin::CanFetchRanges);
        env.engineUp(b.be, b.plugin.get());
        return true;
    }
    // the seeds leave (A and the fresh ones)
    void seedsLeave()
    {
        a.be->removeTorrent(f.tid, false);
        for (const auto &s : seeds) s->be->removeTorrent(f.tid, false);
    }
    ~Rig() { env.engineDown(true); }

    Env env;
    BtNode a, b;
    Fixture f;
    QString inc;
    TestPlugin *ed = nullptr;
    TestPlugin *gn = nullptr;
    std::vector<std::unique_ptr<BtNode>> seeds;   // [frag-611] freshSeed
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
    void beganFilesGo_data();
    void beganFilesGo();
    void runningDrop_data();   // [frag-611] step 2: unticked files go while the torrent runs
    void runningDrop();
    void runningDropOtherNets();   // [frag-611] step 2 beside data that came from eD2k and Gnutella
};

void TstEngineWiden::insideThenWhole_data()
{
    QTest::addColumn<QString>("first");
    QTest::newRow("listed") << QStringLiteral("listed");
    QTest::newRow("cleared") << QStringLiteral("cleared");
    QTest::newRow("removedKeep") << QStringLiteral("removedKeep");
    QTest::newRow("partialKept") << QStringLiteral("partialKept");
    // [wine-612] the partial as Windows leaves it: libtorrent gives a sparse file no length there, so it is only as long
    // as its last written block (on Linux it has the torrent's length): here it is cut after its last written block
    // while the download is paused (libtorrent has let go of it), before it is removed with its data kept
    QTest::newRow("partialKeptShort") << QStringLiteral("partialKeptShort");
    // [mine-612] the whole torrent's download waits 20 s before its start, armed for the look at its folder and with its
    // torrent's id from the hit: the kept partial stays held from the library (never shared incomplete), and the download
    // takes it up in the same folder (no "(2)"). It starts paused (the reviewer's row), waits in the queue behind another
    // download, or starts paused and the program restarts (its record restored with "armed")
    QTest::newRow("partialKeptShortPaused") << QStringLiteral("partialKeptShortPaused");
    QTest::newRow("partialKeptShortQueued") << QStringLiteral("partialKeptShortQueued");
    QTest::newRow("partialKeptShortRestart") << QStringLiteral("partialKeptShortRestart");
}

// [wine-612] the length a file of the torrent has on Windows: up to the end of its last 16 KiB block with data (the
// test's data has no zero block); when that is the file's last block, before it (a block fetched again: the download
// of the whole torrent fetches every file anew in this row)
qint64 cutAfterLastBlock(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadWrite)) return -1;
    const QByteArray all = f.readAll();
    qint64 end = 0;
    for (qint64 at = 0; at < all.size(); at += kPiece) {
        const QByteArray block = all.mid(at, kPiece);
        if (block.count('\0') != block.size()) end = qMin<qint64>(all.size(), at + kPiece);
    }
    end = qMin(end, (all.size() - 1) / kPiece * kPiece);
    return f.resize(end) ? end : -1;
}

// one file finished (or, partialKept: half of it, removed keeping its data); then the whole torrent from Search
void TstEngineWiden::insideThenWhole()
{
    QFETCH(QString, first);
    const bool partial = first.startsWith(QLatin1String("partialKept"));
    // [mine-612] the second download waits before its start (see insideThenWhole_data)
    const bool paused = first.endsWith(QLatin1String("Paused")), queued = first.endsWith(QLatin1String("Queued")),
               restart = first.endsWith(QLatin1String("Restart")), hold = paused || queued || restart;
    const QByteArray minuteWas = qgetenv("MX_TEST_MINUTE_MS");   // the engine's minutes as the review ran them: 6 s
    struct Minute { QByteArray was; bool set; ~Minute() { if (!set) return; if (was.isEmpty()) qunsetenv("MX_TEST_MINUTE_MS"); else qputenv("MX_TEST_MINUTE_MS", was); } } minute{minuteWas, hold};
    if (hold) qputenv("MX_TEST_MINUTE_MS", "6000");
    Rig r(QStringLiteral("widen-") + first, partial, hold);
    if (hold) r.env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
    QVERIFY(r.up());
    QString id1;
    if (partial) {
        r.b.ctl->setRateLimits(400 * 1000, 0);
        id1 = r.env.engine->downloadHit(insideHit(r.f, 0));
        QVERIFY(r.peer());
        QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id1).done > kSizes.at(0) / 3; }, 60000), qPrintable(describe(r.env, r.f)));
        if (first.startsWith(QLatin1String("partialKeptShort"))) {
            r.env.engine->pause(id1);
            QVERIFY(QTest::qWaitFor([&] { return r.b.be->snapshot(r.f.tid).paused; }, 20000));
            QTest::qWait(500);
            const QString part = r.inc + QLatin1Char('/') + kTorrentName + QLatin1Char('/') + kFiles.at(0);
            const qint64 cut = cutAfterLastBlock(part);
            qInfo("the partial cut after its last written block: %lld of %lld bytes", cut, kSizes.at(0));
            QVERIFY(cut > 0 && cut < kSizes.at(0));
        }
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
    if (paused || restart) r.env.settings.setValue(QString(keys::transfers::StartPaused), true);
    QString holder;
    if (queued) {   // one download at a time: a magnet link nobody has holds the place
        r.env.settings.setValue(QString(keys::transfers::MaxDownloads), 1);
        DownloadRequest q;
        q.uri = QStringLiteral("magnet:?xt=urn:btih:%1&dn=Sample+Holder").arg(QString(40, QLatin1Char('a')));
        holder = r.env.engine->download(q);
        QVERIFY(!holder.isEmpty());
    }
    const QString id2 = r.env.engine->downloadHit(bundleHit(r.f));
    if (hold) {
        QVERIFY(!id2.isEmpty());
        if (restart) {   // its record as stored, armed: a new start of the program
            QTest::qWait(1000);
            r.env.engineDown(true);
            r.env.engineUp(r.b.be, r.b.plugin.get());
            QVERIFY(QTest::qWaitFor([&] { return !r.env.engine->transfer(id2).id.isEmpty(); }, 30000));
        }
        const QString part0 = QFileInfo(r.inc + QLatin1Char('/') + kTorrentName + QLatin1Char('/') + kFiles.at(0)).absoluteFilePath();
        Library *lib = r.env.library.get();
        QString freeAt, sharedAt;
        QElapsedTimer c;
        c.start();
        auto look = [&](const char *ph) {
            if (r.env.engine->transfer(id2).state == TransferState::Completed) return;   // [mine-612] complete: its to share
            const QString at = QStringLiteral("%1 %2 ms (%3 bytes)").arg(QLatin1String(ph)).arg(c.elapsed()).arg(QFileInfo(part0).size());
            if (freeAt.isEmpty() && QFileInfo::exists(part0) && !lib->isBusy(part0)) freeAt = at;
            if (sharedAt.isEmpty())
                for (const SharedFile &sf : lib->sharedFiles())
                    if (QFileInfo(sf.path).absoluteFilePath() == part0) sharedAt = at;
        };
        while (c.elapsed() < 20000) { look("paused"); QTest::qWait(20); }
        qInfo("held 20 s: %s; in the session: %d", qPrintable(describe(r.env, r.f)), int(r.b.be->torrents().contains(r.f.tid)));
        r.env.settings.setValue(QString(keys::transfers::StartPaused), false);
        if (queued) r.env.engine->removeDownload(holder, FileRemoval::Keep);
        else r.env.engine->resume(id2);
        QVERIFY(QTest::qWaitFor([&] { look("starting"); return r.b.be->torrents().contains(r.f.tid); }, 30000));
        r.b.ctl->addPeer(r.f.tid, r.a.endpoint());
        const bool done = QTest::qWaitFor([&] { look("running"); return r.env.engine->transfer(id2).state == TransferState::Completed; }, 120000);
        const qint64 e = c.elapsed();
        while (c.elapsed() < e + 20000) { look("after"); QTest::qWait(20); }
        qInfo("rev2: done %d; the kept partial: not busy at %s; shared at %s; row %s; disk: %s", int(done), qPrintable(freeAt), qPrintable(sharedAt),
              qPrintable(describe(r.env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
        QVERIFY2(sharedAt.isEmpty(), qPrintable(QStringLiteral("the kept incomplete partial was shared: ") + sharedAt));
        QVERIFY2(!describe(r.env, r.f).contains(QLatin1String("(2)")), "a second folder");
        QVERIFY2(done, qPrintable(describe(r.env, r.f)));   // [mine-613] it completed, every file as the torrent has it
        QVERIFY(r.whole(0) && r.whole(1) && r.whole(2));
        return;
    }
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

// [frag-611] QTEST_MAIN with "-maxwarnings 0" added: QtTest prints no message after its 2000th (the reason of a failure
// late in the suite was lost so); a -maxwarnings given on the command line is kept
int main(int argc, char *argv[])
{
    static char maxWarnings[] = "-maxwarnings";
    static char unlimited[] = "0";
    std::vector<char *> args(argv, argv + argc);
    if (std::none_of(argv, argv + argc, [](const char *a) { return std::strcmp(a, "-maxwarnings") == 0; }))
        args.insert(args.begin() + 1, {maxWarnings, unlimited});
    argc = int(args.size());
    args.push_back(nullptr);
    argv = args.data();
    QTest::Internal::callInitMain<TstEngineWiden>();
    QTEST_MAIN_SETUP()
    TstEngineWiden tc;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&tc, argc, argv);
}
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
    QVERIFY(lib->waitIdle(30000));   // [frag-611] the scan and every hash it started (a hash of the fragment would be done)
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
        QVERIFY(lib->waitIdle(30000));   // [frag-611] the scan and every hash it started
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
        QVERIFY(lib->waitIdle(30000));   // [frag-611] the scan and every hash it started
        QVERIFY2(!sharedPath(frag) && !listedPath(frag), "the fragment of a cleared row is offered after a restart");
        // the folder is away for a while (a drive that is not there at a start; [del-611] or renamed away and back on a
        // drive that is there): the entry stays, and holds when it is back
        const QString folder = r.inc + QLatin1Char('/') + kTorrentName;
        QVERIFY(QDir().rename(folder, folder + QStringLiteral(" away")));
        r.env.engineDown(true);
        lib->setBusyPaths({});
        r.env.engineUp(r.b.be, r.b.plugin.get());   // its look at the list at the start
        QTest::qWait(1500);
        // [del-611] meanwhile the library does not take it under the other name either (its identity is withheld)
        lib->rescan();
        QVERIFY(QTest::qWaitFor([&] { return !lib->isScanning(); }, 30000));
        lib->waitIdle(30000);
        const QString awayFrag = folder + QStringLiteral(" away") + frag.mid(folder.size());
        QVERIFY2(!sharedPath(awayFrag) && !listedPath(awayFrag), "the fragment is offered under the name of its folder renamed away");
        QVERIFY(QDir().rename(folder + QStringLiteral(" away"), folder));
        lib->rescan();
        QVERIFY(lib->waitIdle(30000));   // [frag-611] the scan and every hash it started
        QVERIFY2(!sharedPath(frag) && !listedPath(frag), "the fragment is offered after its folder was away for a while");
        // [del-611] the file written to where it is (the same file, completed by some other way or not: that is not known
        // without reading it): still withheld. What ends the entry: another file at its place (another identity and another
        // size), a download that takes the torrent again (its check tells), or 30 days gone
        {
            QFile f(frag);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(r.f.data.at(0));
            f.setFileTime(QDateTime::currentDateTime().addSecs(5), QFileDevice::FileModificationTime);
            f.close();
        }
        r.env.engineDown(true);   // the check of the kept list at the start
        lib->setBusyPaths({});
        r.env.engineUp(r.b.be, r.b.plugin.get());
        lib->rescan();
        QVERIFY(lib->waitIdle(30000));   // [frag-611] the scan and every hash it started
        QVERIFY2(!sharedPath(frag) && !listedPath(frag), "the fragment written to in place is offered");
        // another file at its place (saved by another program: a new file of another size): the user's, shared
        {
            const QString tmp = frag + QStringLiteral(".new");
            QFile f(tmp);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(r.f.data.at(0));
            f.write("+");
            f.close();
            QFile::remove(frag);
            QVERIFY(QFile::rename(tmp, frag));
        }
        // [net-611] the third review (B3): this file holds data at every missing place of the fragment (the torrent's
        // file and one byte), so its samples say "filled", and that is only taken when the file has not changed for
        // tune.withheldFilledSettleMs (10 minutes) and a read of all its missing places finds no empty block. Here 3 s,
        // looked at every 200 ms (it was shared at once before)
        r.env.tuning.withheldCheckMs = 200;
        r.env.tuning.withheldFilledSettleMs = 3000;
        r.env.engineDown(true);
        lib->setBusyPaths({});
        r.env.engineUp(r.b.be, r.b.plugin.get());
        lib->rescan();
        QVERIFY2(waitEvent(QStringLiteral("the other file shared"), [&] { return sharedPath(frag); }), "another file at the place stays withheld");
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
    // [drop3-612] held: the delete at the completion, recorded and held (what the row is about). With the drop while it
    // runs (2 s after the untick; it won the race on a busy machine) the torrent that comes back claims nothing of file 0
    // any more, and the fragment the hold kept stays at the next start ("data where the torrent has none")
    r.env.tuning.dropWhileRunning = !held;
    r.env.tuning.dropLateLooks = is("late") ? 2 : 0;   // the backend says "finished" only after the completion: nothing went
    const QString frag = r.fileOnDisk(0);
    const int stays0 = logwait::count(QStringLiteral("unwanted files stay"));   // [frag-611] the decision lines before it
    // [drop3-612] the drop while it runs (2 s after the untick) and the completion race: on a busy machine the drop came
    // first, took the fragment, and needs no check of the whole torrent (the edited resume data); only a drop at the
    // completion is followed by one. Either is what a user gets
    const int runDrops0 = logwait::count(QStringLiteral("drop of unwanted files done"));
    // the user's: a file of the torrent's name and size that was there before (libtorrent takes it and writes into it), and
    // a file of the user's in the torrent's folder
    const QString notes = r.inc + QLatin1Char('/') + kTorrentName + QStringLiteral("/Sample Show notes.txt");
    if (is("userFile")) {
        writeFile(frag, randomBytes(kSizes.at(0), 4711));
        writeFile(notes, QByteArrayLiteral("notes"));
    }
    // [frag-611] the modes that untick file 0 after a part of it came: A lacks a piece in the middle of file 0, so file 0
    // is never complete at the untick, however fast it comes (the Mac runner's chosen had the whole torrent when the
    // untick came: "unwanted files stay: complete"). complete and asked want file 0 whole
    const bool lacking0 = !is("complete") && !is("asked");
    constexpr int kLacking0 = 100;   // bytes 1,638,400 to 1,654,783 of file 0 (pieces of 16 KiB)
    if (lacking0) QVERIFY(r.upLacking({kLacking0}, kPiece));
    else QVERIFY(r.up());
    r.b.ctl->setRateLimits(300 * 1000, 0);
    // [ask-612] userFile: the file there is taken up (the window asks; a new name beside it is what a start without one gets)
    if (is("userFile")) r.env.engine->setStartMode(int(IfExists::UseMine), false);
    const QString id = r.env.engine->downloadHit(bundleHit(r.f), QString(), is("chosen") || is("chosenSome"));
    r.env.engine->clearStartMode();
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
        QVERIFY(r.b.be->snapshot(r.f.tid).files.value(0).done < kSizes.at(0));   // [frag-611] the case: not complete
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
        // [frag-611] finished, libtorrent closed its connection to the seed A and dials it again only 60 s later
        QVERIFY(r.freshSeed());
        QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    } else {
        QVERIFY2(waitEvent(QStringLiteral("a part of file 0 arrived"), [&] { return r.b.be->snapshot(r.f.tid).files.value(0).done >= 4 * kPiece; }),
                 qPrintable(describe(r.env, r.f)));
        r.env.engine->setWantedFiles(id, {1, 2});
        QVERIFY(waitPriority(r.b.be, r.f.tid, 0, false));
        QVERIFY(!r.b.be->snapshot(r.f.tid).have.testBit(kLacking0));   // [frag-611] the case: file 0 not complete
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
    if (!is("complete") && !is("userFile")) r.seedsLeave();   // [frag-611] and the fresh seeds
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
        auto checked = [&] {
            return r.b.be->snapshot(r.f.tid).checksDone > checks0 || (!held && logwait::count(QStringLiteral("drop of unwanted files done")) > runDrops0);
        };
        QVERIFY2(waitEvent(QStringLiteral("the wanted files seeded whole again"), [&] { return checked() && seedOfWanted(); }, 60000),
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
    // [frag-611] the decision that it stays (a line of the engine's or of the backend's), then 2 s in which nothing may
    // go. A 6.02 profile's file, and a recorded one after the start (upgrade, changed, link, larger), get no line then:
    // two looks of a finished row and the completion
    if (is("upgrade") || held)   // nothing is said after the start: two looks of a finished row
        QTest::qWait(12000);
    else
        QVERIFY2(waitEvent(QStringLiteral("the decision that it stays"), [&] { return logwait::count(QStringLiteral("unwanted files stay")) > stays0; }, 30000),
                 qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
    QTest::qWait(2000);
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
        QVERIFY(lib->waitIdle(30000));   // the scan and every hash it started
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
    // [frag-611] finished, libtorrent closed its connection to the seed A and dials it again only 60 s later (what the
    // seeds sent is counted for A and the fresh one)
    QVERIFY(r.freshSeed());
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
//   unfinishedLate  [drop-616] unfinished, the BitTorrent side taking the ask up 2.5 s late (a busy machine): the engine
//                   took the backend's snapshot of before its ask (an older drop's answer, nothing running) for "nothing
//                   now" and never decided (no line; the drop stayed open on the BitTorrent side until a restart)
void TstEngineWiden::leftoversByContent_data()
{
    QTest::addColumn<QString>("mode");
    for (const char *m : {"copySame", "copySmaller", "openElsewhere", "changedWhile", "zeroEdgeHad", "tickAfter", "widenAfter",
                          "zeroNeverWanted", "unfinished", "byteChanged", "unfinishedLate"})
        QTest::newRow(m) << QString::fromLatin1(m);
}

void TstEngineWiden::leftoversByContent()
{
    QFETCH(QString, mode);
    auto is = [&](const char *m) { return mode == QLatin1String(m); };
    Rig r(QStringLiteral("by-content-") + mode, true, true);
    r.env.settings.setValue(QString(keys::transfers::ShareCompleted), false);
    const bool unfinished = is("unfinished") || is("unfinishedLate");
    const bool held = unfinished || is("byteChanged");
    const bool never = is("widenAfter") || is("zeroNeverWanted");
    r.env.tuning.dropHold = held;
    // [drop3-612] held: a recorded fragment with pieces the torrent has (the delete at the completion). The drop while it
    // runs won the race on a busy machine: the torrent that came back had no piece of file 0 ("hadPiece >= 0" failed)
    r.env.tuning.dropWhileRunning = !held;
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
    // [drop-616 review] the late row: the seam held the ask (once), and the file stayed by its content, not by a lost answer
    const QString lateLine = QStringLiteral("takes the drop up"), noneLine = QStringLiteral("stay (content): 1 ( \"data where the torrent has none");
    int late0 = logwait::count(lateLine), none0 = logwait::count(noneLine);
    QByteArray user;   // what the user's file holds (empty: the row has no user's file)
    QFile other(frag);
    bool hookCalled = false, hookOpened = false;
    struct HookReset { ~HookReset() { engine::g_contentReadHook = nullptr; qunsetenv("MX_TEST_DROP_ASK_LATE_MS"); } } hookReset;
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
        QVERIFY(r.freshSeed());   // [frag-611] finished, libtorrent dials the seed A again only 60 s later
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
            // [drop5-612] the blocks of file 0 asked for before the untick are in first: libtorrent writes such a block into
            // whatever file is at the path then (the flush the untick asks closes its handle, the block opens the path
            // again). Under wine the put once came before one: the user's 100,000 bytes grew to 1,589,248 (piece 96 written
            // into it). A known limit of a file put at the path of a file of a running torrent, not what this row is about
            qint64 last = -1;
            QElapsedTimer still, all;
            still.start();
            all.start();
            while (still.elapsed() < 2000 && all.elapsed() < 60000) {
                QTest::qWait(100);
                if (const qint64 d = r.b.be->snapshot(r.f.tid).files.value(0).done; d != last) {
                    last = d;
                    still.restart();
                }
            }
            QVERIFY2(still.elapsed() >= 2000, "file 0 still grows 60 s after its untick");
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
    r.seedsLeave();   // [frag-611] A and the fresh seeds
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
            if (unfinished) {   // blocks of a piece the torrent does not have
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
        late0 = logwait::count(lateLine);
        none0 = logwait::count(noneLine);
        if (is("unfinishedLate")) qputenv("MX_TEST_DROP_ASK_LATE_MS", "2500");   // [drop-616] read by the worker at the ask
        r.env.engineUp(r.b.be, r.b.plugin.get());
    }
    if (never)   // a file never wanted is not asked for at all (no line): as long as a delete takes (with the rule off: 4 s)
        QTest::qWait(10000);
    else
        QVERIFY2(waitEvent(QStringLiteral("the engine decided"), [&] { return decided() > base; }, 30000), "no line on what stays");
    QTest::qWait(1000);
    qInfo("%s: disk %s", qPrintable(mode), qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
    if (is("unfinishedLate")) QCOMPARE(logwait::count(lateLine) - late0, 1);   // [drop-616 review] the ask was held back
    if (unfinished) QVERIFY2(logwait::count(noneLine) > none0, "the file did not stay by its content (the release was not decided)");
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

// [frag-611] The owner's case: every file ticked, all but one unticked while the download runs, the download finished:
// nothing of the others is left. Their files hold blocks of pieces libtorrent never completed (pieces of 16 blocks, a
// slow peer): the 6.10 rule kept them ("data where the torrent has none"); now the blocks libtorrent wrote count, for a
// file it made (not on the disk when the names were decided, its identity the same as when it was first seen).
//   owner      the case: files 0 and 2 go (file 0 began, with blocks of an unfinished piece; file 2 as far as it came)
//   replaced   file 0 replaced by the user while it runs (a copy of its bytes renamed over it): another file, it stays
//              (libtorrent still writes the piece it shares with file 1 into what is at the path, as in 6.10)
//   before     file 0 on the disk before the download (the user's): never libtorrent's own, it stays
//   hashFailed a piece of file 0 failed its hash (the peer sent other bytes): those bytes are in no known range, it stays
//   [frag-611] the change time (the modification time proves nothing):
//   copyKeepTime the user's bytes written over file 0 in place after libtorrent's last write, the old modification time
//              set again (cp -p, rsync -t): it stays, byte for byte, and has no origin from then on
//   touchR     only an old modification time set (touch -r): it stays (on doubt); or it goes, when the piece held
//              open completed before the untick and file 0 is the torrent's by its hashes alone (no block counted)
//   renamed    file 0 renamed by OctoMX while it downloads (the rename moves the change time too): it goes as the owner's
void TstEngineWiden::beganFilesGo_data()
{
    QTest::addColumn<QString>("mode");
    for (const char *m : {"owner", "replaced", "before", "hashFailed", "noBirth", "copyKeepTime", "touchR", "renamed"})
        QTest::newRow(m) << QString::fromLatin1(m);
}

void TstEngineWiden::beganFilesGo()
{
    QFETCH(QString, mode);
    auto is = [&](const char *m) { return mode == QLatin1String(m); };
#ifdef Q_OS_WIN
    if (is("noBirth")) QSKIP("Windows: the volume and the file ID are the identity, no birth time needed");
#endif
    // [frag-611] noBirth: the owner's case on a file system without birth times: no origin, file 0 stays as in 6.10
    struct NoBirth {
        bool on;
        explicit NoBirth(bool o) : on(o) { if (on) mx::setTestNoBirthTimes(true); }
        ~NoBirth() { if (on) mx::setTestNoBirthTimes(false); }
    } noBirth(is("noBirth"));
    constexpr int kBig = 16 * kPiece;   // 256 KiB: a piece takes a while at the slow rate, its blocks come one by one
    Rig r(QStringLiteral("began-") + mode, true, false, kBig);
    r.env.tuning.dropWhileRunning = false;   // [frag-611] the delete at the completion (the drop while it runs: tst_bt_drop)
    QString frag = r.fileOnDisk(0);
    const QString third = r.fileOnDisk(2);
    const QString folder = r.inc + QLatin1Char('/') + kTorrentName;
    QByteArray user;
    if (is("before")) {
        user = randomBytes(200 * 1000, 9101);
        writeFile(frag, user);
    }
    QVERIFY(r.up());
    const int badPiece = 3;   // inside file 0 (3 MB: pieces 0 to 10, 11 its edge with file 1)
    if (is("hashFailed")) {   // A's copy of that piece changed after A checked it: A sends other bytes for it
        const QString seed = r.env.root + QStringLiteral("/seed/") + kTorrentName + QLatin1Char('/') + kFiles.at(0);
        QFile w(seed);
        QVERIFY(w.open(QIODevice::ReadWrite));
        w.seek(qint64(badPiece) * kBig + 1000);
        w.write(QByteArray(100, char(0x5a)));
    }
    QSignalSpy failed(r.b.ev, &TorrentEvents::torrentPieceFailed);
    r.b.ctl->setRateLimits(200 * 1000, 0);
    if (is("before")) r.env.engine->setStartMode(int(IfExists::UseMine), false);   // [ask-612] the user's file is taken up
    const QString id = r.env.engine->downloadHit(bundleHit(r.f));
    r.env.engine->clearStartMode();
    QVERIFY(!id.isEmpty());
    // [frag-611] file 0 first: its pieces come before any other (libtorrent picks among pieces of one priority at random:
    // file 0 began after 24 s once, when file 1 was complete; the row then completed while it was paused). The rest is
    // wanted again at the untick
    r.env.engine->setWantedFiles(id, {0});
    QVERIFY(r.peer());
    if (!is("hashFailed"))
        QVERIFY2(waitEvent(QStringLiteral("file 0 began"), [&] { return r.b.be->snapshot(r.f.tid).files.value(0).done >= 2 * kBig; }, 60000),
                 qPrintable(describe(r.env, r.f)));
    else
        QVERIFY2(waitEvent(QStringLiteral("the bad piece failed"), [&] {
                     for (const QList<QVariant> &a : failed)
                         if (a.value(1).toInt() == badPiece) return true;
                     return false;
                 }, 60000), qPrintable(describe(r.env, r.f)));
    // libtorrent bans a peer that alone sent a piece that failed (A may be gone for good): a second seed C, from the
    // same folder with that piece right again, lets the wanted file complete
    std::unique_ptr<BtNode> c;
    if (is("hashFailed")) {
        const QString seed = r.env.root + QStringLiteral("/seed/") + kTorrentName + QLatin1Char('/') + kFiles.at(0);
        QFile w(seed);
        QVERIFY(w.open(QIODevice::ReadWrite));
        w.seek(qint64(badPiece) * kBig + 1000);
        w.write(r.f.data.at(0).mid(badPiece * kBig + 1000, 100));
        w.close();
        c = std::make_unique<BtNode>(r.env.root + QStringLiteral("/nodeC"));
        QVERIFY(c->start());
        QString err;
        QVERIFY2(!c->be->addTorrent(QString(), r.f.tor, r.env.root + QStringLiteral("/seed"), false, {}, &err).isEmpty(), qPrintable(err));
        QVERIFY(waitEvent(QStringLiteral("C seeds"), [&] { return c->be->snapshot(r.f.tid).finished; }, 30000));
    }
    // the peer goes in the middle of a piece (a pause: its connection closes), as peers of a swarm come and go: blocks of
    // pieces not finished are on the disk; then the files are unticked and it runs again (a fixed wait of 700 ms found no
    // piece open under wine)
    // [frag-611] owner
    auto openInside0 = [&] {   // data on the disk in a piece inside file 0 that libtorrent does not have
        const TorrentSnapshot sn = r.b.be->snapshot(r.f.tid);
        QFile f(frag);
        if (sn.have.isEmpty() || !f.open(QIODevice::ReadOnly)) return false;
        for (int p = 0; p < sn.have.size() && (p + 1) * kBig <= kSizes.at(0); ++p) {
            if (sn.have.testBit(p) || !f.seek(qint64(p) * kBig)) continue;
            const QByteArray b = f.read(kBig);
            if (b.count('\0') != b.size()) return true;
        }
        return false;
    };
    if (is("owner") || is("replaced") || is("noBirth") || is("copyKeepTime") || is("touchR") || is("renamed")) {
        // [frag-611] a piece inside file 0 that libtorrent has been receiving for 400 ms (at 200 KB/s: some of its 16
        // blocks, not all); then B is held (100 B/s) so that it stays open: its blocks written before the hold are on the
        // disk (wine shows libtorrent's mapped writes to other readers only later) and nothing completes it. A piece that
        // completed meanwhile (its last block was on its way): on again for the next one (it was a pause, and A came
        // back only 60 s later: libtorrent's min_reconnect_time; a pause now gets a fresh seed)
        bool held = false;
        for (int round = 0; !held && round < 5; ++round) {
            if (round > 0) {
                qInfo("no piece of file 0 open while B is held (round %d): on again", round);
                r.b.ctl->setRateLimits(200 * 1000, 0);
            }
            QElapsedTimer clock;
            clock.start();
            QHash<int, qint64> since;
            // a piece open for 400 ms: some of its blocks came, not all (they show on the disk about a second after they
            // came: a piece whose blocks are seen there has come whole by then, and completes while B is held)
            QVERIFY2(waitEvent(QStringLiteral("a piece of file 0 open for 400 ms"), [&] {
                         const TorrentSnapshot sn = r.b.be->snapshot(r.f.tid);
                         QHash<int, qint64> now;
                         for (int p = 0; p < sn.downloading.size() && (p + 1) * kBig <= kSizes.at(0); ++p)
                             if (sn.downloading.testBit(p) && !sn.have.testBit(p))
                                 now.insert(p, since.value(p, clock.elapsed()));
                         since = now;
                         for (auto it = since.cbegin(); it != since.cend(); ++it)
                             if (clock.elapsed() - it.value() >= 400) return true;
                         return false;
                     }, 60000), qPrintable(describe(r.env, r.f)));
            r.b.ctl->setRateLimits(100, 0);
            // open on the disk, and still so a second later (a block on its way to the disk at the hold that completed
            // the piece is checked and had by then). libtorrent writes the blocks it got later on its own (seconds: a
            // file without its origin, noBirth, gets no flush asked); the pause writes them: paused then, and on again
            // with a seed B does not know yet when nothing is open
            bool paused = false;
            if (!waitEvent(QStringLiteral("blocks of an open piece of file 0 on the disk while B is held"), openInside0, is("noBirth") ? 0 : 5000)) {
                r.env.engine->pause(id);
                QVERIFY(waitEvent(QStringLiteral("paused"), [&] { return r.env.engine->transfer(id).state == TransferState::Paused; }, 10000));
                paused = true;
                waitEvent(QStringLiteral("blocks of an open piece of file 0 on the disk after the pause"), openInside0, 5000);
            }
            QTest::qWait(1000);
            held = openInside0();
            if (!held && paused) {
                r.env.engine->resume(id);
                QVERIFY(waitEvent(QStringLiteral("running"), [&] { return r.env.engine->transfer(id).state != TransferState::Paused; }, 10000));
                QVERIFY(r.freshSeed());
            }
        }
        QVERIFY2(held, "no piece of file 0 open while B is held");
    } else {
        QTest::qWait(700);
    }
    if (is("renamed")) {   // [frag-611] OctoMX renames file 0 while it downloads
        const QString to = QStringLiteral("Sample Show 1x01 Pilot (kept name).bin");
        QString err;
        QVERIFY2(r.env.engine->renameDownload(id, to, kTorrentName + QLatin1Char('/') + kFiles.at(0), &err), qPrintable(err));
        frag = r.inc + QLatin1Char('/') + kTorrentName + QLatin1Char('/') + to;
        QVERIFY(waitEvent(QStringLiteral("file 0 renamed"), [&] { return QFileInfo(frag).isFile() && !QFileInfo::exists(r.fileOnDisk(0)); }, 30000));
    }
    auto originOf0 = [&] {   // the worker's note of file 0 in its record
        QFile rec(r.env.root + QStringLiteral("/nodeB/bt/torrents/") + r.f.tid + QStringLiteral(".json"));
        if (!rec.open(QIODevice::ReadOnly)) return QVariantMap();
        return QJsonDocument::fromJson(rec.readAll()).object().toVariantMap().value(QStringLiteral("origins")).toMap().value(QStringLiteral("0")).toMap();
    };
    r.env.engine->pause(id);
    QVERIFY(waitEvent(QStringLiteral("paused"), [&] { return r.env.engine->transfer(id).state == TransferState::Paused; }, 10000));
    // [frag-611] B is held: the piece open at the pause is the one held open (nothing came since)
    if (is("owner") || is("noBirth"))
        QVERIFY2(openInside0(), "no piece of file 0 open at the pause");
    // the engine decided (a line on what goes or stays) and its last word, counted from the untick on
    auto decided = [] { return logwait::count(QStringLiteral("unwanted files closed for the engine")) + logwait::count(QStringLiteral("unwanted files stay")); };
    const int base = decided();
    // [frag-611] the engine's last word on the files: they stay, or they went
    auto finalWord = [] { return logwait::count(QStringLiteral("unwanted files stay")) + logwait::count(QStringLiteral("removed for good")); };
    const int final0 = finalWord();
    const int written0 = logwait::count(QStringLiteral("written to after libtorrent's last write"));
    r.env.engine->setWantedFiles(id, {1});
    QVERIFY(waitPriority(r.b.be, r.f.tid, 0, false));
    if (is("copyKeepTime") || is("touchR")) {
        // [frag-611] after libtorrent's last write to it: the row is paused (nothing is fetched) and file 0 stood still
        // and was looked at after a flush. A change made while blocks of the file still come is taken for libtorrent's:
        // the remaining case (docs/status/frag-611.md)
        // settled, and still so 5 s later with the same change time: blocks that were on their way at the pause are
        // written and looked at (a record read between such a write and the next look shows the old settled note)
        QString stable;
        QElapsedTimer stableFor;
        QVERIFY2(waitEvent(QStringLiteral("file 0 settled"), [&] {
                     const QVariantMap o = originOf0();
                     const QString now = o.value(QStringLiteral("still")).toString() == QLatin1String("1") ? o.value(QStringLiteral("changed")).toString() : QString();
                     if (now.isEmpty() || now != stable) {
                         stable = now;
                         stableFor.start();
                         return false;
                     }
                     return stableFor.elapsed() >= 5000;
                 }, 60000),
                 qPrintable(QJsonDocument::fromVariant(originOf0()).toJson(QJsonDocument::Compact)));
        const QDateTime old = QFileInfo(frag).lastModified(QTimeZone::UTC);
        QTest::qWait(50);
        QFile w(frag);
        QVERIFY(w.open(QIODevice::ReadWrite));
        if (is("copyKeepTime")) {   // the user's own bytes over the whole file, in place, then the old time again
            const QByteArray mine = randomBytes(w.size(), 4242);
            QVERIFY(w.seek(0));
            QCOMPARE(w.write(mine), qint64(mine.size()));
            QVERIFY(w.flush());
        }
        QVERIFY(w.setFileTime(old, QFileDevice::FileModificationTime));
        w.close();
        QCOMPARE(QFileInfo(frag).lastModified(QTimeZone::UTC), old);
        user = readFile(frag);
        // the look while it is settled, not wanted and not complete finds the change before libtorrent writes again
        QVERIFY2(waitEvent(QStringLiteral("file 0 without its origin"), [&] { return originOf0().isEmpty(); }, 30000),
                 qPrintable(QJsonDocument::fromVariant(originOf0()).toJson(QJsonDocument::Compact)));
    }
    r.env.engine->resume(id);
    // [frag-611] the pause ended the connection to A: a seed B does not know yet is dialled at once (C after a failed
    // piece is one); A is given again too (dialled 60 s after the pause)
    QVERIFY(r.peer());
    if (c) r.b.ctl->addPeer(r.f.tid, c->endpoint());
    else QVERIFY(r.freshSeed());
    if (is("replaced")) {   // the user's copy of what is there, renamed over it while it runs
        QTest::qWait(1500);
        const QString tmp = frag + QStringLiteral(".copy");
        QVERIFY(QFile::copy(frag, tmp));
        QVERIFY(renameOver(tmp, frag));
        user = readFile(frag);
    }
    r.b.ctl->setRateLimits(0, 0);
    QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    r.seedsLeave();
    if (c) c->be->removeTorrent(r.f.tid, false);
    QVERIFY2(waitEvent(QStringLiteral("the engine decided"), [&] { return decided() > base; }, 30000),
             qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
    QString released;
    {
        QMutexLocker lock(&logwait::mutex());
        for (const QString &l : std::as_const(logwait::lines()))
            if (l.contains(QLatin1String("unwanted files closed for the engine"))) released = l;
    }
    qInfo("%s: %s", qPrintable(mode), qPrintable(released));
    {   // the worker's record: file 0 was looked at before libtorrent could write it (not there: an origin; there: none)
        QFile rec(r.env.root + QStringLiteral("/nodeB/bt/torrents/") + r.f.tid + QStringLiteral(".json"));
        QVERIFY(rec.open(QIODevice::ReadOnly));
        const QVariantMap m = QJsonDocument::fromJson(rec.readAll()).object().toVariantMap();
        const bool absent0 = m.value(QStringLiteral("absent")).toList().contains(QVariant(0));
        const bool origin0 = m.value(QStringLiteral("origins")).toMap().contains(QStringLiteral("0"));
        qInfo("%s: record absent %s, origins %s", qPrintable(mode), qPrintable(QJsonDocument::fromVariant(m.value(QStringLiteral("absent"))).toJson(QJsonDocument::Compact)),
              qPrintable(QStringList(m.value(QStringLiteral("origins")).toMap().keys()).join(QLatin1Char(','))));
        // noBirth: looked at, no origin, not looked at again; copyKeepTime, touchR: changed by another program, no origin
        const bool none = is("before") || is("noBirth") || is("copyKeepTime") || is("touchR");
        QCOMPARE(absent0, !none);
        QCOMPARE(origin0, !none);
    }
    if (is("owner") || is("renamed")) {   // the case needs blocks of a piece libtorrent does not have
        QVERIFY2(waitEvent(QStringLiteral("the files released"), [&] {
                     QMutexLocker lock(&logwait::mutex());
                     for (const QString &l : std::as_const(logwait::lines()))
                         if (l.contains(QLatin1String("unwanted files closed for the engine"))) released = l;
                     return !released.isEmpty();
                 }, 30000), "nothing released");
        // file 2 complete before the untick stays (complete unticked files go only by the tick box), else it goes too
        const bool thirdWhole = r.whole(2);
        QVERIFY2(waitEvent(QStringLiteral("the unwanted files gone"), [&] { return !QFileInfo::exists(frag) && (thirdWhole || !QFileInfo::exists(third)); }, 30000),
                 qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
        QVERIFY(r.whole(1));
        QStringList left{QStringLiteral("%1 %2").arg(kFiles.at(1)).arg(kSizes.at(1))};
        if (thirdWhole) left << QStringLiteral("%1 %2").arg(kFiles.at(2)).arg(kSizes.at(2));
        left.sort();
        QCOMPARE(filesUnder(folder), left);
        // and the case was the one it is about: file 0 held blocks of a piece libtorrent does not have
        const QRegularExpression rx(QStringLiteral("libtorrent, (\\d+) bytes in blocks"));
        const QRegularExpressionMatch m = rx.match(released);
        // renamed: the rename takes its time and the open piece may finish meanwhile (under wine): it is about the
        // change time of OctoMX's rename, the files went
        const bool blocks = m.hasMatch() && m.captured(1).toLongLong() > 0;
        if (is("owner"))
            QVERIFY2(blocks, qPrintable(released));
        else if (!blocks)
            qInfo("renamed: no open piece at the release this time (%s)", qPrintable(released));
        return;
    }
    // [frag-611] the release, the reading and the engine's last word (it was a fixed 8 s), then 1 s in which nothing may go
    QVERIFY2(waitEvent(QStringLiteral("the engine's last word"), [&] { return finalWord() > final0; }, 30000),
             qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
    QTest::qWait(1000);
    qInfo("%s: disk %s", qPrintable(mode), qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
    if (is("touchR") && !QFileInfo(frag).isFile()) {
        // [frag-611] only the time changed, and the piece held open completed before the untick (a block of it was on
        // its way at the hold: the Mac runner): what file 0 held is the torrent's by the hashes of its pieces alone, so
        // it may go. Only so: the release counted no block, and every byte the user's file held that is not zero is the
        // torrent's own byte there
        qInfo("touchR: file 0 went by the hashes of its pieces (no piece open at the untick)");
        const QRegularExpressionMatch m = QRegularExpression(QStringLiteral("libtorrent, (\\d+) bytes in blocks")).match(released);
        QVERIFY2(m.hasMatch() && m.captured(1) == QLatin1String("0"), qPrintable(QStringLiteral("file 0 went with blocks counted: ") + released));
        const QByteArray &data0 = r.f.data.at(0);
        QVERIFY2(!user.isEmpty() && user.size() <= data0.size(), qPrintable(QStringLiteral("what file 0 held: %1 bytes").arg(user.size())));
        qint64 other = -1;
        for (qint64 i = 0; i < user.size() && other < 0; ++i)
            if (user.at(i) != '\0' && user.at(i) != data0.at(i)) other = i;
        QVERIFY2(other < 0, qPrintable(QStringLiteral("file 0 went holding other data at byte %1").arg(other)));
        QVERIFY2(logwait::count(QStringLiteral("written to after libtorrent's last write")) == written0, "went by its blocks");
        QVERIFY(r.whole(1));
        return;
    }
    QVERIFY2(QFileInfo(frag).isFile(), "file 0 was deleted");
    if (is("copyKeepTime") || is("touchR")) {   // [frag-611] the user's bytes, every one (as in "replaced": libtorrent
        // writes the piece file 0 shares with file 1 into whatever file is at the path); and why
        // (under wine the file had not its full size yet when the user wrote: libtorrent makes it longer later)
        const qint64 edge = qMin(((kSizes.at(0) - 1) / kBig) * kBig, qint64(user.size()));
        const QByteArray now = readFile(frag);
        QVERIFY(now.size() >= user.size());
        QVERIFY2(now.left(int(edge)) == user.left(int(edge)), "the user's bytes changed");
        // without its origin the 6.10 rule decides (its blocks are not known; the user's bytes are data the torrent has not)
        QVERIFY2(logwait::count(QStringLiteral("unwanted files stay")) > 0, "no file stayed");
    }
    if (is("noBirth")) {   // it held blocks of an open piece (the case), and they were not taken without an origin
        const QRegularExpressionMatch m = QRegularExpression(QStringLiteral("libtorrent, (\\d+) bytes in blocks")).match(released);
        QVERIFY2(m.hasMatch() && m.captured(1).toLongLong() > 0, qPrintable(released));
        QVERIFY2(logwait::count(QStringLiteral("its ranges are not known")) > 0, "another reason");
    }
    if (is("replaced")) {
        // the user's bytes, every one, but for the piece file 0 shares with file 1: libtorrent writes that piece into
        // whatever file is at the path (it did so in 6.10 too, as every BitTorrent program): the torrent's own bytes
        const qint64 edge = ((kSizes.at(0) - 1) / kBig) * kBig;
        // (on Windows libtorrent's file grows as it is written: the copy may end earlier, the edge piece lengthens it)
        const QByteArray now = readFile(frag);
        QCOMPARE(now.size(), qMax(user.size(), int(kSizes.at(0))));
        QByteArray before = user.left(int(edge));
        before.append(QByteArray(int(edge) - before.size(), '\0'));
        QVERIFY2(now.left(int(edge)) == before, "the user's bytes changed");
        QVERIFY2(now.mid(int(edge)) == r.f.data.at(0).mid(int(edge)), "not the torrent's bytes in the shared piece");
    }
    QVERIFY(r.whole(1));
}


// [frag-611] step 2: a file unticked while the torrent runs goes at once, not at the completion (bt_drop.cpp). Pieces of
// 256 KiB at 200 KB/s; file 0 is 3 MB (pieces 0 to 10, piece 11 its edge with file 1), file 1 2 MB (19 its edge with
// file 2).
//   owner       file 0 unticked once it began: it goes while the row runs, files 1 and 2 complete whole, B's check agrees
//   seedLeaves  A lacks pieces 5 to 10 (file 0 can never complete); the edge piece 11 is had, then file 0 is unticked:
//               file 0 goes, piece 11 stays had (written back from the sidecar, not fetched again); then A, the only
//               seed, leaves: B still has piece 11 and the bytes of file 1 in it
//   private     a private torrent: nothing goes while it runs ("at the completion"), file 0 goes at the completion
//   twice       file 0 unticked, then file 2 at once after that drop: the second drop runs 30 s after the first or later
//   tracker     what an HTTP tracker hears around a drop: the torrent leaves the session and comes back (a "stopped"
//               and a "started", the stop first [drop-612]); B's own counts of the download do not jump
namespace {
class DropTracker : public QTcpServer {
public:
    struct Ask { QString event; qint64 downloaded = -1, uploaded = -1, left = -1; };
    QList<Ask> asks;
    DropTracker()
    {
        listen(QHostAddress::LocalHost);
        connect(this, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *s = nextPendingConnection();
            connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            connect(s, &QTcpSocket::readyRead, this, [this, s] {
                const QByteArray q = s->property("q").toByteArray() + s->readAll();
                s->setProperty("q", q);
                if (!q.contains("\r\n\r\n") || s->property("answered").toBool()) return;
                s->setProperty("answered", true);
                const QString line = QString::fromLatin1(q).section(QLatin1Char('\n'), 0, 0);
                auto arg = [&line](const char *k) {
                    return line.section(QStringLiteral("%1=").arg(QLatin1String(k)), 1).section(QLatin1Char('&'), 0, 0).section(QLatin1Char(' '), 0, 0);
                };
                Ask a;
                a.event = arg("event");
                a.downloaded = arg("downloaded").toLongLong();
                a.uploaded = arg("uploaded").toLongLong();
                a.left = arg("left").toLongLong();
                asks << a;
                const QByteArray body = "d8:intervali1800e5:peers0:e";
                s->write("HTTP/1.0 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                s->disconnectFromHost();
            });
        });
    }
    QString url() const { return QStringLiteral("http://127.0.0.1:%1/announce").arg(serverPort()); }
    QString text() const
    {
        QStringList o;
        for (const Ask &a : asks)
            o << QStringLiteral("[%1 down %2 up %3 left %4]").arg(a.event.isEmpty() ? QStringLiteral("-") : a.event).arg(a.downloaded).arg(a.uploaded).arg(a.left);
        return o.join(QLatin1Char(' '));
    }
};

QByteArray makeTorrentFor(const QString &path, int piece, bool priv)
{
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(path).toStdString()), piece, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(path).absolutePath()).toStdString());
    ct.set_priv(priv);
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    return QByteArray(out.data(), int(out.size()));
}
} // namespace

void TstEngineWiden::runningDrop_data()
{
    QTest::addColumn<QString>("mode");
    for (const char *m : {"owner", "seedLeaves", "private", "twice", "tracker", "nameTaken"})
        QTest::newRow(m) << QString::fromLatin1(m);
}

// [frag-611] The known race of a drop while it runs (docs/status/frag-611.md): the content the drop writes is taken from
// libtorrent's resume data, which holds only finished blocks; a block of a held piece that was asked for before the hold
// and is written just before the torrent leaves the session is on the disk and not in that content, so the engine keeps
// the file. True only when every line of the engine on what stayed by its content, for this download, names that reason
// for one file, and there is such a line
bool keptByTheRace(const QString &id)
{
    const QString head = QStringLiteral("\"%1\" unwanted files stay (content):").arg(id);
    const QString race = head + QStringLiteral(" 1 ( \"data where the torrent has none\" )");
    QStringList said;
    {
        QMutexLocker lock(&logwait::mutex());   // (printed after: the message handler takes it too)
        for (const QString &l : std::as_const(logwait::lines()))
            if (l.contains(head)) said << l.mid(l.indexOf(head)).trimmed();
    }
    int races = 0;
    for (const QString &l : std::as_const(said)) {
        qInfo("the engine on what stayed: %s", qPrintable(l));
        races += l.endsWith(race) ? 1 : 0;
    }
    return races == 1 && said.size() == 1;
}

// the race came: said, and what becomes of the file is seen (the row completes from a seed with every piece, then the
// look at the completion); the row then starts again with a fresh rig
// the content of file 0 the drop wrote into B's record (taken while the drop runs: the note goes when it ends); each part
// [offset, length, sha1 hex, written]. Empty while there is none
QVariantList dropContentOf0(const QString &record)
{
    QFile f(record);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QVariantMap drop = QJsonDocument::fromJson(f.readAll()).object().toVariantMap().value(QStringLiteral("drop")).toMap();
    for (const QVariant &c : drop.value(QStringLiteral("content")).toList())
        if (c.toMap().value(QStringLiteral("i")).toInt() == 0) return c.toMap().value(QStringLiteral("parts")).toList();
    return {};
}

template <typename R>
void afterTheRace(R &r, const QString &id, const QString &file, int piece, const char *row, const QVariantList &content, const QBitArray &haveAtUntick)
{
    {   // what file 0 holds where the content the drop wrote has nothing: per piece (file 0 begins the torrent), its bytes
        // that are not zero, how many of them are the torrent's, and whether B had the piece when file 0 was unticked
        const QByteArray disk = readFile(file);
        const QByteArray &data0 = r.f.data.at(0);
        QByteArray known(disk.size(), '\0');   // 1 where the content has a part
        int written = 0;
        for (const QVariant &v : content) {
            const QVariantList l = v.toList();
            const qint64 from = qBound<qint64>(0, l.value(0).toLongLong(), disk.size());
            const qint64 to = qBound<qint64>(0, from + l.value(1).toLongLong(), disk.size());
            known.replace(int(from), int(to - from), QByteArray(int(to - from), '\1'));
            written += l.value(3).toBool() ? 1 : 0;
        }
        QStringList outside;
        for (qint64 at = 0; at < disk.size(); at += piece) {
            const int p = int(at / piece);
            int bytes = 0, theirs = 0;
            for (qint64 i = at; i < qMin<qint64>(at + piece, disk.size()); ++i) {
                if (disk.at(int(i)) == '\0') continue;
                if (known.at(int(i))) continue;
                ++bytes;
                theirs += (i < data0.size() && disk.at(int(i)) == data0.at(int(i))) ? 1 : 0;
            }
            if (bytes > 0)
                outside << QStringLiteral("piece %1 (%2 at the untick): %3 bytes, %4 the torrent's").arg(p)
                               .arg(p < haveAtUntick.size() && haveAtUntick.testBit(p) ? QStringLiteral("had") : QStringLiteral("not had"))
                               .arg(bytes).arg(theirs);
        }
        qWarning("%s: the drop's content of file 0: %lld parts (%d of them blocks); data on the disk outside it: %s", row,
                 qint64(content.size()), written, outside.isEmpty() ? "none" : qPrintable(outside.join(QStringLiteral("; "))));
    }
    qWarning("%s: file 0 stayed after the drop, \"data where the torrent has none\" (a block written just before the torrent "
             "left the session: the known race); the row starts again with a fresh rig", row);
    QVERIFY(r.freshSeed());
    r.b.ctl->setRateLimits(0, 0);
    QVERIFY2(r.env.waitDone(id, 240000), qPrintable(describe(r.env, r.f)));
    const bool went = waitEvent(QStringLiteral("the race's file 0 gone at the completion"), [&] { return !QFileInfo::exists(file); }, 40000);
    qWarning("%s: the file the race kept %s at the completion", row, went ? "went" : "stayed for good");
}

// runs a row once more, with a fresh rig, while the race alone kept file 0: at most 3 times in all, then it fails
void againWhileTheRace(const std::function<void(int, bool *)> &once, const char *row)
{
    for (int attempt = 0;; ++attempt) {
        bool raced = false;
        once(attempt, &raced);
        if (QTest::currentTestFailed() || !raced) return;
        if (attempt == 2) QFAIL(qPrintable(QStringLiteral("%1: the race kept file 0 three times in a row").arg(QLatin1String(row))));
        qWarning("%s: again (%d of 3)", row, attempt + 2);
    }
}

void runningDropOnce(const QString &mode, int attempt, bool *raced);
void TstEngineWiden::runningDrop()
{
    QFETCH(QString, mode);
    againWhileTheRace([&mode](int attempt, bool *raced) { runningDropOnce(mode, attempt, raced); }, "runningDrop");
}

void runningDropOnce(const QString &mode, int attempt, bool *raced)
{
    auto is = [&mode](const char *m) { return mode == QLatin1String(m); };
    auto hasPiece = [](const TorrentSnapshot &sn, int p) { return p < sn.have.size() && sn.have.testBit(p); };
    constexpr int kBig = 16 * kPiece;
    constexpr int kEdge01 = 11;
    Rig r(QStringLiteral("rdrop-") + mode + (attempt > 0 ? QStringLiteral("-again%1").arg(attempt) : QString()), true, false, kBig);
    r.env.tuning.dropWhileRunning = true;
    const QString frag = r.fileOnDisk(0);
    const QString folder = r.inc + QLatin1Char('/') + kTorrentName;
    if (is("private")) {
        r.f.tor = makeTorrentFor(r.env.root + QStringLiteral("/seed/") + kTorrentName, kBig, true);
        r.f.tid = idOf(r.f.tor);
        r.f.btih = QByteArray::fromHex(r.f.tid.toLatin1());
    }
    // [frag-611] A's copy of some pieces differs (a copy of the seed folder): A has all but those after its check, and
    // the row cannot complete while A is its only seed (a completion before the drop takes the other way: the Mac
    // runner's seedLeaves had every other piece before the edge piece came).
    //   seedLeaves  pieces 5 to 10 (file 0 never completes) and 22 (inside file 2: files 1 and 2 never complete)
    //   twice       15 (inside file 1) and 22: the row still runs when the second drop may come, 30 s after the first;
    //               then a seed with every piece completes it
    //   the others  22: the row still runs when the drop ends (or when the window of private ends), however long the
    //               drop takes; then a seed with every piece completes it
    QList<int> bad = {22};
    if (is("seedLeaves")) bad = {5, 6, 7, 8, 9, 10, 22};
    if (is("twice")) bad = {15, 22};
    DropTracker tracker;
    const qint64 drops0 = logwait::count(QStringLiteral("drop of unwanted files done"));
    QVERIFY(r.upLacking(bad, kBig));   // r.up() waits for a seed: A here is not one
    // 200 KB/s until the untick (a piece of 256 KiB in 1.3 s): file 0 is far from complete then (libtorrent finishes
    // the pieces of an unticked file it has begun, and a complete file stays)
    r.b.ctl->setRateLimits(200 * 1000, 0);
    SearchHit hit = bundleHit(r.f);
    if (is("tracker"))
        hit.sources[0].uri += QStringLiteral("&tr=") + QString::fromLatin1(QUrl::toPercentEncoding(tracker.url()));
    QString id;
    if (is("private")) {   // libtorrent gives no metadata of a private torrent to a peer: the row comes from its .torrent
        const QString file = r.env.root + QStringLiteral("/Sample Show.torrent");
        QFile tf(file);
        QVERIFY(tf.open(QIODevice::WriteOnly) && tf.write(r.f.tor) == r.f.tor.size());
        tf.close();
        id = r.env.engine->downloadUri(file);
    } else {
        id = r.env.engine->downloadHit(hit);
    }
    QVERIFY(!id.isEmpty());
    // [frag-611] file 0 first: its pieces come before any other (libtorrent picks among pieces of one priority at
    // random; on the Mac runner file 0 had less than 2 of 12 pieces when 3.3 MB of the torrent had come). The others are
    // wanted again at the untick
    r.env.engine->setWantedFiles(id, {0});
    QVERIFY(r.peer());
    if (is("seedLeaves"))
        QVERIFY2(waitEvent(QStringLiteral("the edge piece of files 0 and 1 had"), [&] { return hasPiece(r.b.be->snapshot(r.f.tid), kEdge01); }, 120000),
                 qPrintable(describe(r.env, r.f)));
    else
        QVERIFY2(waitEvent(QStringLiteral("file 0 began"), [&] { return r.b.be->snapshot(r.f.tid).files.value(0).done >= 2 * kBig; }, 60000),
                 qPrintable(describe(r.env, r.f)));
    if (is("tracker"))
        QVERIFY2(waitEvent(QStringLiteral("the tracker heard the start"), [&] { return !tracker.asks.isEmpty(); }, 30000), qPrintable(tracker.text()));
    const int asksBefore = int(tracker.asks.size());
    const qint64 doneBefore = r.env.engine->transfer(id).done;
    const QBitArray haveAtUntick = r.b.be->snapshot(r.f.tid).have;
    QVERIFY(r.b.be->snapshot(r.f.tid).files.value(0).done < kSizes.at(0));
    // nameTaken: somebody makes a new file under file 0's name while it is set aside (the seam writes it right before the
    // put back): file 0 goes from where it was set aside, the new file stays untouched, nothing is left under the hidden name
    if (is("nameTaken")) qputenv("MX_TEST_DROP_NAME_TAKEN", "1");
    r.env.engine->setWantedFiles(id, {1, 2});
    if (is("private")) {
        QVERIFY2(waitEvent(QStringLiteral("the backend says: not while it runs"), [&] { return logwait::count(QStringLiteral("a private torrent: at the completion")) > 0; }, 30000),
                 qPrintable(describe(r.env, r.f)));
        QTest::qWait(3000);
        QVERIFY2(QFileInfo(frag).isFile(), "file 0 went while a private torrent ran");
        QVERIFY(r.freshSeed());   // [frag-611] every piece: the row completes
        r.b.ctl->setRateLimits(0, 0);
        QVERIFY(r.env.waitDone(id, 180000));
        QVERIFY2(waitEvent(QStringLiteral("file 0 gone at the completion"), [&] { return !QFileInfo::exists(frag); }, 60000), qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
        QVERIFY(r.whole(1) && r.whole(2));
        QCOMPARE(logwait::count(QStringLiteral("drop of unwanted files done")), drops0);
        return;
    }
    // file 0 goes while the row runs
    const QString record = r.env.root + QStringLiteral("/nodeB/bt/torrents/") + r.f.tid + QStringLiteral(".json");
    QVariantList content0;   // [frag-611] what the drop wrote of file 0's content (said when the race comes)
    const bool dropDone = waitEvent(QStringLiteral("the drop while it runs done"), [&] {
        const QVariantList c = dropContentOf0(record);
        if (!c.isEmpty()) content0 = c;
        return logwait::count(QStringLiteral("drop of unwanted files done")) > drops0;
    }, 120000);
    qunsetenv("MX_TEST_DROP_NAME_TAKEN");
    QVERIFY2(dropDone, qPrintable(describe(r.env, r.f)));
    if (is("nameTaken")) {
        QCOMPARE(readFile(frag), QByteArray("the user's new file"));
        if (keptByTheRace(id)) {   // [frag-611] the known race: file 0 stays under its hidden name (incomplete, never shared)
            qWarning("nameTaken: file 0 stayed under its hidden name, \"data where the torrent has none\" (the known race); the row "
                     "starts again with a fresh rig");
            *raced = true;
            return;
        }
        for (const QString &n : QDir(QFileInfo(frag).absolutePath()).entryList(QDir::Files | QDir::Hidden))
            QVERIFY2(!n.contains(QStringLiteral(".octomx-")), qPrintable(QStringLiteral("left: ") + n));
        QVERIFY(r.freshSeed());   // [frag-611] every piece: the row completes
        r.b.ctl->setRateLimits(0, 0);
        QVERIFY(r.env.waitDone(id, 240000));
        QVERIFY(r.whole(1) && r.whole(2));
        QCOMPARE(readFile(frag), QByteArray("the user's new file"));
        return;
    }
    if (QFileInfo::exists(frag) && keptByTheRace(id)) {   // [frag-611]
        afterTheRace(r, id, frag, kBig, "runningDrop", content0, haveAtUntick);
        *raced = true;
        return;
    }
    QVERIFY2(!QFileInfo::exists(frag), qPrintable(filesUnder(folder).join(QStringLiteral(", "))));
    const TorrentSnapshot after = r.b.be->snapshot(r.f.tid);
    qInfo("%s: after the drop: %s; row: %s", qPrintable(mode), qPrintable(filesUnder(folder).join(QStringLiteral(", "))), qPrintable(describe(r.env, r.f)));
    if (!is("seedLeaves"))
        QVERIFY2(r.env.engine->transfer(id).state != TransferState::Completed, "the row was complete before the drop ended (nothing to show)");
    if (is("seedLeaves")) {
        QVERIFY2(hasPiece(after, kEdge01), "the edge piece was lost");
        const qint64 inFile1 = qint64(kEdge01 + 1) * kBig - kSizes.at(0);   // the bytes of file 1 in piece 11
        QCOMPARE(readFile(r.fileOnDisk(1)).left(int(inFile1)), r.f.data.at(1).left(int(inFile1)));
        r.a.be->removeTorrent(r.f.tid, false);   // the only seed leaves
        QVERIFY(waitEvent(QStringLiteral("the seed gone"), [&] { const TorrentSnapshot sn = r.b.be->snapshot(r.f.tid); return sn.peers + sn.seeds == 0; }, 30000));
        const TorrentSnapshot gone = r.b.be->snapshot(r.f.tid);
        QVERIFY2(hasPiece(gone, kEdge01), "the edge piece was lost after the seed left");
        QCOMPARE(gone.peers + gone.seeds, 0);
        QCOMPARE(readFile(r.fileOnDisk(1)).left(int(inFile1)), r.f.data.at(1).left(int(inFile1)));
        return;
    }
    if (is("twice")) {
        // file 2 made by libtorrent (only such a file goes while it runs), then unticked; the row cannot complete (A
        // lacks a piece of file 1): the second drop runs while it runs, 30 s after the first or later
        QVERIFY2(waitEvent(QStringLiteral("file 2 began"), [&] { return r.b.be->snapshot(r.f.tid).files.value(2).done >= kBig; }, 60000),
                 qPrintable(describe(r.env, r.f)));
        const int refused0 = logwait::count(QStringLiteral("less than 30 s ago"));
        r.env.engine->setWantedFiles(id, {1});
        // the engine asks 30 s after its first ask. The backend counts its 30 s from the end of the first drop and says
        // "less than 30 s ago" then: the file goes at the completion (6.11, reported with this row). Either way it never
        // runs within 30 s of the first
        QVERIFY2(waitEvent(QStringLiteral("the second drop done, or refused"), [&] {
                     return logwait::count(QStringLiteral("drop of unwanted files done")) > drops0 + 1 || logwait::count(QStringLiteral("less than 30 s ago")) > refused0;
                 }, 90000), qPrintable(describe(r.env, r.f)));
        const qint64 first = logwait::whenNth(QStringLiteral("out of the torrent while it runs"), int(drops0));
        const qint64 second = logwait::whenNth(QStringLiteral("out of the torrent while it runs"), int(drops0) + 1);
        qInfo("twice: the first drop at %lld ms, the second at %lld ms%s", first, second,
              second < 0 ? " (refused: \"less than 30 s ago\", file 2 goes at the completion)" : "");
        if (second >= 0)
            QVERIFY2(second - first >= 30000 - 2000, qPrintable(QStringLiteral("%1 ms apart").arg(second - first)));
        QVERIFY(r.freshSeed());   // every piece: the row completes
    }
    // B's counts do not jump: the row's bytes only lose what went with file 0 (and pieces the drop forgot are fetched again)
    const qint64 doneAfter = r.env.engine->transfer(id).done;
    qInfo("%s: the row's bytes %lld before the untick, %lld after the drop", qPrintable(mode), doneBefore, doneAfter);
    QVERIFY2(doneAfter >= doneBefore - kSizes.at(0) - 2 * kBig, "the row lost more than file 0");
    if (!is("twice")) QVERIFY(r.freshSeed());   // [frag-611] every piece: the row completes
    r.b.ctl->setRateLimits(0, 0);   // [frag-611] the rest at full speed
    QVERIFY(r.env.waitDone(id, 240000));
    QVERIFY(r.whole(1));
    if (!is("twice")) QVERIFY(r.whole(2));
    // [frag-611] file 2, unticked and refused while it ran: it goes at the completion, also when the engine's ask was still
    // open then (the look at the completion waits for the answer)
    const bool twoGone = is("twice") && waitEvent(QStringLiteral("file 2 gone"), [&] { return !QFileInfo::exists(r.fileOnDisk(2)); }, 40000);
    if (is("twice")) QVERIFY2(twoGone, "file 2, unticked while it ran, stayed after the completion");
    QVERIFY(!QFileInfo::exists(frag));
    if (is("tracker")) {
        // [frag-611] the "stopped" of the torrent that left and the "started" of the one that came back are two
        // requests on two connections. [drop-612] The worker pauses the torrent first and takes it out when the tracker
        // has answered the stop (bt_drop.cpp swapStopTrackers): the stop comes first (before, the Mac runner had the
        // start first in both tries)
        int stoppedAt = -1, startedAt = -1;
        waitEvent(QStringLiteral("the tracker heard a stop and a start again"), [&] {
            stoppedAt = startedAt = -1;
            for (int i = asksBefore; i < tracker.asks.size(); ++i) {
                if (stoppedAt < 0 && tracker.asks.at(i).event == QLatin1String("stopped")) stoppedAt = i;
                else if (startedAt < 0 && tracker.asks.at(i).event == QLatin1String("started")) startedAt = i;
            }
            return stoppedAt >= 0 && startedAt >= 0;
        }, 10000);
        qInfo("tracker: %s; %s", qPrintable(tracker.text()),
              stoppedAt < 0 || startedAt < 0 ? "not both" : stoppedAt < startedAt ? "stop first" : "start first (the stop came later)");
        QVERIFY2(stoppedAt >= 0 && startedAt >= 0, qPrintable(tracker.text()));
        QVERIFY2(stoppedAt < startedAt, qPrintable(QStringLiteral("the start came first: ") + tracker.text()));   // [drop-612]
        // the stop is the torrent that left (what it had come), the start the one that came back
        QVERIFY2(tracker.asks.at(stoppedAt).downloaded > 0, qPrintable(tracker.text()));
    }
    // file 2 went at the completion: the check after that delete takes its pieces (20 to 24 lie in it). [stay-612] Piece 19
    // holds the end of file 1 and the start of file 2: it is written again (add_piece) when that check has ended and is
    // had again when libtorrent has hashed it, a moment later (once in 45 runs the snapshot came between: the recheck
    // then had piece 19 and the snapshot did not)
    if (twoGone)
        QVERIFY(waitEvent(QStringLiteral("the check after file 2 went"), [&] {
            const TorrentSnapshot sn = r.b.be->snapshot(r.f.tid);
            for (int p = 20; p <= 24; ++p)
                if (hasPiece(sn, p)) return false;
            return sn.checkPpm < 0 && hasPiece(sn, 19);
        }, 30000));
    // B's own check agrees with what the drop left
    const TorrentSnapshot fin = r.b.be->snapshot(r.f.tid);
    const qint64 checks = fin.checksDone;
    r.b.be->recheck(r.f.tid);
    QVERIFY(waitEvent(QStringLiteral("B's check done"), [&] { return r.b.be->snapshot(r.f.tid).checksDone > checks && r.b.be->snapshot(r.f.tid).checkPpm < 0; }, 60000));
    QCOMPARE(r.b.be->snapshot(r.f.tid).have, fin.have);
}

// [frag-611] step 2 beside the other networks: file 1 began as a download of its own from eD2k and Gnutella (1 MB, then
// they stall), the row then wants the whole torrent, file 0 begins and is unticked again while it runs. What eD2k and
// Gnutella brought of file 1 (moved into the torrent at the promotion) is still claimed after the drop and is not fetched
// again; the pieces claimed agree with a check; files 1 and 2 end whole
void runningDropOtherNetsOnce(int attempt, bool *raced);
void TstEngineWiden::runningDropOtherNets()
{
    againWhileTheRace([](int attempt, bool *raced) { runningDropOtherNetsOnce(attempt, raced); }, "runningDropOtherNets");
}

void runningDropOtherNetsOnce(int attempt, bool *raced)
{
    Rig r(QStringLiteral("rdrop-nets") + (attempt > 0 ? QStringLiteral("-again%1").arg(attempt) : QString()), true);
    r.env.tuning.dropWhileRunning = true;
    // [frag-611] A lacks a piece inside file 2 (bytes 5,734,400 to 5,750,783 of the torrent): the row still runs when the
    // drop ends, however long it takes; a seed with every piece completes it after the drop
    QVERIFY(r.upLacking({350}, kPiece));
    SourceConfig c;
    c.data = r.f.data.at(1);
    c.bytesPerSec = 256 * 1024;
    c.stallAfterBytes = true;
    c.stallAt = 1024 * 1024;
    SearchHit h = insideHit(r.f, 1);
    const QString edUri = QStringLiteral("ed2k://|file|%1|%2|%3|/").arg(kFiles.at(1)).arg(kSizes.at(1)).arg(QString::fromLatin1(h.hashes.ed2k.toHex()));
    h.sources << r.ed->addSource(edUri, c, QStringLiteral("eMuleVisitor"))
              << r.gn->addSource(QStringLiteral("gnut://sample-f1"), c, QStringLiteral("198.51.100.8:6346"));
    // BitTorrent slow (the metadata, a few KB, still comes at once): what file 1 holds first comes from eD2k and Gnutella
    r.b.ctl->setRateLimits(20 * 1000, 0);
    const int promoted0 = logwait::count(QStringLiteral("promoted to torrent"));
    const QString id = r.env.engine->downloadHit(h);
    QVERIFY(!id.isEmpty());
    QVERIFY(r.peer());
    QVERIFY2(waitEvent(QStringLiteral("1 MB of file 1 from the other networks"), [&] {
        return r.ed->served(edUri) + r.gn->served(QStringLiteral("gnut://sample-f1")) >= 1024 * 1024;
    }, 60000), qPrintable(describe(r.env, r.f)));
    const qint64 fromNets = r.ed->served(edUri) + r.gn->served(QStringLiteral("gnut://sample-f1"));
    // the row becomes the torrent's (the promotion: the metadata, a piece that matches its data, the move) before the
    // whole torrent is asked for; a widening of a row that is not the torrent's yet is another row
    QVERIFY2(waitEvent(QStringLiteral("the row promoted to the torrent"), [&] { return logwait::count(QStringLiteral("promoted to torrent")) > promoted0; }, 60000),
             qPrintable(describe(r.env, r.f)));
    QCOMPARE(r.env.engine->downloadHit(bundleHit(r.f)), id);
    r.b.ctl->setRateLimits(200 * 1000, 0);
    QVERIFY2(waitEvent(QStringLiteral("the row is the torrent's"), [&] { const TransferInfo t = r.env.engine->transfer(id); return t.isBundle && t.size == r.f.total; }),
             qPrintable(describe(r.env, r.f)));
    QVERIFY2(waitEvent(QStringLiteral("file 0 began"), [&] { return r.b.be->snapshot(r.f.tid).files.value(0).done >= 2 * 256 * 1024; }, 60000),
             qPrintable(describe(r.env, r.f)));
    const qint64 drops0 = logwait::count(QStringLiteral("drop of unwanted files done"));
    const TorrentSnapshot before = r.b.be->snapshot(r.f.tid);
    const qint64 file1Before = before.files.value(1).done;
    QVERIFY(before.files.value(0).done < kSizes.at(0));
    r.env.engine->setWantedFiles(id, {1, 2});
    const QString record = r.env.root + QStringLiteral("/nodeB/bt/torrents/") + r.f.tid + QStringLiteral(".json");
    QVariantList content0;   // [frag-611] what the drop wrote of file 0's content (said when the race comes)
    QVERIFY2(waitEvent(QStringLiteral("the drop while it runs done"), [&] {
                 const QVariantList c = dropContentOf0(record);
                 if (!c.isEmpty()) content0 = c;
                 return logwait::count(QStringLiteral("drop of unwanted files done")) > drops0;
             }, 120000),
             qPrintable(describe(r.env, r.f)));
    const TorrentSnapshot after = r.b.be->snapshot(r.f.tid);
    qInfo("other networks brought %lld bytes; file 1 held %lld before the drop, %lld after; %s", fromNets, file1Before, after.files.value(1).done,
          qPrintable(describe(r.env, r.f)));
    QVERIFY2(after.files.value(1).done >= file1Before, "what file 1 held went with the drop");
    if (QFileInfo::exists(r.fileOnDisk(0)) && keptByTheRace(id)) {   // [frag-611]
        afterTheRace(r, id, r.fileOnDisk(0), kPiece, "runningDropOtherNets", content0, before.have);
        *raced = true;
        return;
    }
    QVERIFY2(!QFileInfo::exists(r.fileOnDisk(0)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    // [frag-611] the peer B connected to is connected again when the torrent is back (swapKeepPeers). Under wine it once
    // did not come back in 240 s (no tracker here; in a swarm the tracker's "started" brings the peers again): the test
    // says whether it came back in 10 s, then gives a seed B does not know yet (dialled at once, every piece)
    QVERIFY2(r.env.engine->transfer(id).state != TransferState::Completed, "the row was complete before the drop ended (nothing to show)");
    if (!waitEvent(QStringLiteral("a peer after the drop"), [&] { const TorrentSnapshot sn = r.b.be->snapshot(r.f.tid); return sn.peers + sn.seeds > 0; }, 10000))
        qInfo("no peer 10 s after the drop");
    QVERIFY(r.freshSeed());   // every piece: the row completes
    r.b.ctl->setRateLimits(0, 0);   // the rest at full speed
    QVERIFY2(r.env.waitDone(id, 240000), qPrintable(describe(r.env, r.f)));
    QVERIFY(r.whole(1) && r.whole(2));
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(0)));
    const TorrentSnapshot fin = r.b.be->snapshot(r.f.tid);
    const qint64 checks = fin.checksDone;
    r.b.be->recheck(r.f.tid);
    QVERIFY(waitEvent(QStringLiteral("B's check done"), [&] { return r.b.be->snapshot(r.f.tid).checksDone > checks && r.b.be->snapshot(r.f.tid).checkPpm < 0; }, 60000));
    QCOMPARE(r.b.be->snapshot(r.f.tid).have, fin.have);
}

#include "tst_engine_widen.moc"


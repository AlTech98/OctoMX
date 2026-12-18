// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] The names of a torrent's files, decided once before it can write (docs/briefs/iss-12-review3.md): a file
// another torrent of either session has or will write (unless both have it complete and of one size), or another
// row's or a library file of another size, gets a free name; anything else is as before (a file of its name is
// taken as its data and checked). Generated content, invented names, documentation addresses, peers on 127.0.0.1.
// Children are this program with --child stop <kind> <when> <endpoint>.
//   twoMagnetsSameName         two magnet links with a file "same.bin" (other content), added back to back: 20 runs
//   twoTorrentsSameName        the same with .torrent files: 5 runs
//   ed2kFileArrivesLater       a torrent added (no peer yet); an eD2k download of its file name finishes; then the peer
//   rowOfOtherSize             an unfinished eD2k download of the name and another size: the torrent gets a free name
//   libraryFileOfOtherSize     a shared library file of the name and another size: the same
//   stopsAndPausedAdds         kills, clean stops and paused adds of a .torrent and of a magnet, before and after the
//                              metadata, while another torrent has a file of the name: it downloads at the next start
//   partialAlbum               every other file complete on the disk (another client's): taken up, no "(2)"
//   sameSizeCompleteShared     two torrents with one complete file of one size: both use it and seed
//   otherIncompleteSameSize    the other torrent's file of that size is not complete: a free name
//   flagsKept                  PEX off, web seeds, the sequential flag and the upload count after the names step
// Review 4 (docs/briefs/iss-12-review4.md):
//   idleSeedsOnlyWhileHeld     a magnet link without metadata does not keep idle connections to seeds; a magnet link
//                              downloads from its one seed at once (no wait of min_reconnect_time after its metadata)
//   stageFailsThenResume       the folder of the names step cannot be made (a file in the way; no write access):
//                              the row says why it waits; Resume (or the timer) tries again, it downloads, no restart
//   pauseWhileHeld             paused while it is held for its names, then a kill or a clean stop: the next start
//                              has it paused and its metadata without a peer
//   stageFolderGoes            the empty folder of the names step goes when the torrent is removed during the step
//                              and after a failed step; a folder of that name with a file in it is never touched
#include <QtTest/QTest>

#include <mutex>

#include <QtCore/QDirIterator>
#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QProcess>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/read_resume_data.hpp>
#include <libtorrent/torrent_info.hpp>

#include <csignal>
#include <cstdlib>
#include <cstring>

#include "bt_node.h"
#include "bt_pacing.h"   // [find-612] kNamesRenewals
#include "torrent_files.h"   // [iss-12] the files in one order on every system
#include "engine_env.h"

using namespace mx;
using namespace mx::etest;

namespace {

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(data);
}

QByteArray makeTorrent(const QString &path, int pieceSize = 16384)
{
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(path).toStdString()), pieceSize, lt::create_torrent::v1_only);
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

QStringList filesUnder(const QString &dir)
{
    QStringList out;
    QDirIterator it(dir, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) out << QDir(dir).relativeFilePath(it.next());
    out.sort();
    return out;
}

bool startNode(BtNode &n)
{
    return n.startWithin(60000);   // [eng-1] says what the status was when it fails
}

bool seed(BtNode &s, const QByteArray &tor, const QString &tid, const QString &dir)
{
    QString err;
    s.be->addTorrent(QString(), tor, dir, false, {}, &err);
    return QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 60000);
}

QString pathOf(const TorrentSnapshot &s, int i) { return QDir::fromNativeSeparators(s.files.value(i).path); }
// every file's path, sorted: what a torrent's files are called, whatever their order in it
QStringList pathsOf(const TorrentSnapshot &s)
{
    QStringList out;
    for (int i = 0; i < s.files.size(); ++i)
        out << pathOf(s, i);
    out.sort();
    return out;
}

// the log lines of this process that contain a text (both nodes of a test log here)
std::mutex g_logMutex;
QStringList g_log;
QtMessageHandler g_prevHandler = nullptr;

void keepLog(QtMsgType type, const QMessageLogContext &ctx, const QString &msg)
{
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        g_log << msg;
    }
    if (g_prevHandler)
        g_prevHandler(type, ctx, msg);
}

QStringList logLines(const QString &part)
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    QStringList out;
    for (const QString &l : std::as_const(g_log))
        if (l.contains(part))
            out << l;
    return out;
}

void clearLog()
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_log.clear();
}

QString stageOf(const QString &inc, const QString &tid) { return inc + QStringLiteral("/.") + tid + QStringLiteral(".names"); }

// "Pair": Pair/a.bin (3 MB) and Pair/b.bin (2 MB), the seed's copy under <root>/seed; Q: another torrent with a file
// Pair/a.bin of another size (it has or will write that path)
struct Pair {
    QByteArray a, b, tor, q;
    QString tid, qid;
};

Pair makePair(const QString &root)
{
    Pair p;
    p.a = randomBytes(3 * 1000 * 1000 + 7, 6001);
    p.b = randomBytes(2 * 1000 * 1000 + 3, 6002);
    writeFile(root + QStringLiteral("/seed/Pair/a.bin"), p.a);
    writeFile(root + QStringLiteral("/seed/Pair/b.bin"), p.b);
    p.tor = makeTorrent(root + QStringLiteral("/seed/Pair"));
    p.tid = idOf(p.tor);
    writeFile(root + QStringLiteral("/Pair.torrent"), p.tor);
    writeFile(root + QStringLiteral("/seedQ/Pair/a.bin"), randomBytes(1234567, 6003));
    p.q = makeTorrent(root + QStringLiteral("/seedQ/Pair"));
    p.qid = idOf(p.q);
    writeFile(root + QStringLiteral("/Q.torrent"), p.q);
    return p;
}

int runChild(const QStringList &args)
{
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedChannels);
    child.start(QCoreApplication::applicationFilePath(), QStringList{QStringLiteral("--child")} + args);
    if (!child.waitForFinished(180000)) return -1;
    return child.exitStatus() == QProcess::CrashExit ? 9 : child.exitCode();
}

// child: E has Q (paused, nothing written) and adds Pair; it stops as `when` says (kill / clean, at once or after the
// metadata, or a paused add and a clean stop)
int childStop(const QString &kind, const QString &when, const QString &endpoint)
{
    const QString root = testRoot() + QStringLiteral("/names-stop");
    const QString inc = root + QStringLiteral("/incoming");
    const QByteArray tor = readFile(root + QStringLiteral("/Pair.torrent")), q = readFile(root + QStringLiteral("/Q.torrent"));
    const QString tid = idOf(tor);
    auto e = std::make_unique<BtNode>(root + QStringLiteral("/nodeE"));
    if (!startNode(*e)) return 2;
    QString err;
    if (e->be->addTorrent(QString(), q, inc, true, {}, &err).isEmpty()) return 3;
    const bool paused = when == QLatin1String("paused");
    const QString added = kind == QLatin1String("torrent")
                              ? e->be->addTorrent(QString(), tor, inc, paused, {}, &err)
                              : e->be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Pair").arg(tid), QByteArray(), inc, paused, {}, &err);
    if (added != tid) return 4;
    // the add on the disk (a kill before it loses the add, as in 5.15: the engine adds it again from its own list)
    const QString base = root + QStringLiteral("/nodeE/bt/torrents/") + tid;
    const bool file = kind == QLatin1String("torrent");
    if (!QTest::qWaitFor([&] { return QFileInfo::exists(base + QStringLiteral(".json")) && (!file || QFileInfo::exists(base + QStringLiteral(".torrent"))); }, 10000))
        return 5;
    if (when.startsWith(QLatin1String("meta"))) {   // after the metadata: the names are decided now
        e->ctl->addPeer(tid, endpoint);
        if (!QTest::qWaitFor([&] { return e->be->snapshot(tid).hasMetadata; }, 30000)) return 6;
        if (when.endsWith(QLatin1String("300"))) QTest::qWait(300);
    } else if (paused) {
        QTest::qWait(1500);
    }
    qInfo("child: %s %s: stops now (%s)", qPrintable(kind), qPrintable(when), qPrintable(filesUnder(inc).join(QStringLiteral(", "))));
    if (when.contains(QLatin1String("kill"))) {
#ifdef SIGKILL
        ::raise(SIGKILL);
#else
        std::_Exit(9);
#endif
    }
    e.reset();
    return 0;
}

// child: E has Q (paused) and adds the magnet link of Pair; the folder of its names step is taken by a file, so it is
// held with its metadata; the user pauses it; then a kill or a clean stop
int childHeld(const QString &when, const QString &endpoint)
{
    const QString root = testRoot() + QStringLiteral("/names-held");
    const QString inc = root + QStringLiteral("/incoming");
    const QByteArray tor = readFile(root + QStringLiteral("/Pair.torrent")), q = readFile(root + QStringLiteral("/Q.torrent"));
    const QString tid = idOf(tor);
    auto e = std::make_unique<BtNode>(root + QStringLiteral("/nodeE"));
    if (!startNode(*e)) return 2;
    QString err;
    if (e->be->addTorrent(QString(), q, inc, true, {}, &err).isEmpty()) return 3;
    if (e->be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Pair").arg(tid), QByteArray(), inc, false, {}, &err) != tid) return 4;
    if (!QTest::qWaitFor([&] { return !e->be->snapshot(tid).id.isEmpty(); }, 10000)) return 5;
    e->ctl->addPeer(tid, endpoint);
    if (!QTest::qWaitFor([&] { return !e->be->snapshot(tid).errorText.isEmpty(); }, 30000)) return 6;   // held: it waits
    const QString rec = root + QStringLiteral("/nodeE/bt/torrents/") + tid + QStringLiteral(".json");
    auto namesRun = [&] { return QJsonDocument::fromJson(readFile(rec)).object().value(QStringLiteral("namesRun")).toInt(); };
    // [small-611] the record is read only after it has changed (its size and time, which do not open it): on Windows a
    // reader that holds the file makes the program's replace of it fail ("Access denied", and the pause is not written;
    // seen under wine with a read every 10 ms)
    auto stamp = [&] {
        const QFileInfo fi(rec);
        return QPair<qint64, QDateTime>(fi.size(), fi.lastModified());
    };
    QPair<qint64, QDateTime> seen = stamp();
    int run = 0;
    e->be->pauseTorrent(tid);
    const bool held = QTest::qWaitFor([&] {
        const QPair<qint64, QDateTime> now = stamp();
        if (now != seen) {
            seen = now;
            QTest::qWait(50);   // the program's write is over (a replace, then the folder is synced)
            run = namesRun();
        }
        return e->be->snapshot(tid).paused && run == 3;
    }, 10000);
    if (!held) return 7;
    const TorrentSnapshot s = e->be->snapshot(tid);
    qInfo("child: held, paused %d, metadata %d, done %lld, error '%s'; stops now (%s)", int(s.paused), int(s.hasMetadata), s.totalDone,
          qPrintable(s.errorText), qPrintable(when));
    if (when == QLatin1String("kill")) {
#ifdef SIGKILL
        ::raise(SIGKILL);
#else
        std::_Exit(9);
#endif
    }
    e.reset();
    return 0;
}

} // namespace

class TstEngineNames : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        registerMetaTypes();
        g_prevHandler = qInstallMessageHandler(keepLog);   // after QTest's own: its output stays as it is
    }
    void twoMagnetsSameName();
    void twoTorrentsSameName();
    void ed2kFileArrivesLater();
    void rowOfOtherSize();
    void libraryFileOfOtherSize();
    void stopsAndPausedAdds_data();
    void stopsAndPausedAdds();
    void partialAlbum();
    void sameSizeCompleteShared();
    void otherIncompleteSameSize();
    void flagsKept();
    void idleSeedsOnlyWhileHeld();
    void seedBackWhenPrioritiesLate_data();
    void seedBackWhenPrioritiesLate();
    void seedBackWhenMetadataLate_data();
    void seedBackWhenMetadataLate();
    void stageFailsThenResume_data();
    void stageFailsThenResume();
    void pauseWhileHeld_data();
    void pauseWhileHeld();
    void stageFolderGoes_data();
    void stageFolderGoes();
};

// two torrents with a file "same.bin" of other content added back to back, `runs` times; magnets: neither knows its
// files when it is added. Every run: both files whole and correct, under two names
static void twoSameName(bool magnets, int runs)
{
    const QString root = testRoot() + (magnets ? QStringLiteral("/names-two-magnets") : QStringLiteral("/names-two-torrents"));
    QDir(root).removeRecursively();
    const QByteArray x = randomBytes(1500 * 1000 + 1, 6100), y = randomBytes(1200 * 1000 + 5, 6101);
    writeFile(root + QStringLiteral("/seedX/same.bin"), x);
    writeFile(root + QStringLiteral("/seedY/same.bin"), y);
    const QByteArray tx = makeTorrent(root + QStringLiteral("/seedX/same.bin")), ty = makeTorrent(root + QStringLiteral("/seedY/same.bin"));
    const QString ix = idOf(tx), iy = idOf(ty);
    BtNode s(root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, tx, ix, root + QStringLiteral("/seedX")));
    QVERIFY(seed(s, ty, iy, root + QStringLiteral("/seedY")));
    int corrupt = 0, notDone = 0;
    for (int run = 0; run < runs; ++run) {
        const QString inc = root + QStringLiteral("/incoming%1").arg(run);
        BtNode e(root + QStringLiteral("/nodeE%1").arg(run));
        QVERIFY(startNode(e));
        QString err;
        if (magnets) {
            e.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1").arg(ix), QByteArray(), inc, false, {}, &err);
            e.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1").arg(iy), QByteArray(), inc, false, {}, &err);
        } else {
            e.be->addTorrent(QString(), tx, inc, false, {}, &err);
            e.be->addTorrent(QString(), ty, inc, false, {}, &err);
        }
        QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(ix).id.isEmpty() && !e.be->snapshot(iy).id.isEmpty(); }, 10000));
        e.ctl->addPeer(ix, s.endpoint());
        e.ctl->addPeer(iy, s.endpoint());
        const bool done = QTest::qWaitFor([&] { return e.be->snapshot(ix).finished && e.be->snapshot(iy).finished; }, 60000);
        const QString px = pathOf(e.be->snapshot(ix), 0), py = pathOf(e.be->snapshot(iy), 0);
        const bool ok = px != py && readFile(inc + QLatin1Char('/') + px) == x && readFile(inc + QLatin1Char('/') + py) == y;
        qInfo("run %d: finished %d, X at %s, Y at %s, both whole %d; disk: %s", run, int(done), qPrintable(px), qPrintable(py), int(ok),
              qPrintable(filesUnder(inc).join(QStringLiteral(", "))));
        notDone += done ? 0 : 1;
        corrupt += ok ? 0 : 1;
    }
    QCOMPARE(notDone, 0);
    QCOMPARE(corrupt, 0);
}

void TstEngineNames::twoMagnetsSameName() { twoSameName(true, 20); }
void TstEngineNames::twoTorrentsSameName() { twoSameName(false, 5); }

// the torrent's names are decided at its add: the eD2k download that finishes later into that folder takes the
// next free name (it never takes a path a torrent will write); both files whole
void TstEngineNames::ed2kFileArrivesLater()
{
    Env env(QStringLiteral("names-later"));
    const QString inc = env.root + QStringLiteral("/incoming");
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray mine = randomBytes(900 * 1024 + 1, 6200), theirs = randomBytes(900 * 1024 + 1, 6201);
    writeFile(env.root + QStringLiteral("/seed/beta.bin"), theirs);
    const QByteArray tor = makeTorrent(env.root + QStringLiteral("/seed/beta.bin"));
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/B.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, tor, tid, env.root + QStringLiteral("/seed")));
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    SourceConfig c;
    c.data = mine;
    const SearchSource src = ed->addSource(QStringLiteral("ed2k://later"), c, QStringLiteral("192.0.2.41:4662"));
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    DownloadRequest rb;
    rb.uri = env.root + QStringLiteral("/B.torrent");
    const QString idB = env.engine->download(rb);   // no peer yet: it writes nothing
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).id.isEmpty(); }, 10000));
    QTest::qWait(1000);
    DownloadRequest r;
    r.name = QStringLiteral("beta.bin");
    r.size = mine.size();
    r.hashes = hashesOf(mine, 2);
    r.sources = {src};
    const QString idA = env.engine->download(r);
    QVERIFY(env.waitDone(idA, 60000));
    const QString aPath = env.info(idA).savePath;
    QCOMPARE(QFileInfo(aPath).fileName(), QStringLiteral("beta (1).bin"));
    e.ctl->addPeer(tid, s.endpoint());
    QVERIFY2(env.waitDone(idB, 60000), qPrintable(env.info(idB).statusText));
    QTest::qWait(1000);
    qInfo("disk: %s", qPrintable(filesUnder(inc).join(QStringLiteral(", "))));
    QCOMPARE(readFile(aPath), mine);
    QCOMPARE(readFile(inc + QStringLiteral("/beta.bin")), theirs);
    QCOMPARE(env.info(idB).name, QStringLiteral("beta.bin"));
}

// an unfinished eD2k download of that name and another size: the torrent gets a free name, the eD2k download
// finishes under its own
void TstEngineNames::rowOfOtherSize()
{
    Env env(QStringLiteral("names-row"));
    const QString inc = env.root + QStringLiteral("/incoming");
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray mine = randomBytes(700 * 1024 + 3, 6300), theirs = randomBytes(800 * 1024 + 9, 6301);
    writeFile(env.root + QStringLiteral("/seed/delta.bin"), theirs);
    const QByteArray tor = makeTorrent(env.root + QStringLiteral("/seed/delta.bin"));
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/D.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, tor, tid, env.root + QStringLiteral("/seed")));
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    SourceConfig c;
    c.data = mine;
    c.bytesPerSec = 100 * 1024;   // still unfinished when the torrent comes
    const SearchSource src = ed->addSource(QStringLiteral("ed2k://row"), c, QStringLiteral("192.0.2.42:4662"));
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    DownloadRequest r;
    r.name = QStringLiteral("delta.bin");
    r.size = mine.size();
    r.hashes = hashesOf(mine, 2);
    r.sources = {src};
    const QString idA = env.engine->download(r);
    DownloadRequest rb;
    rb.uri = env.root + QStringLiteral("/D.torrent");
    const QString idB = env.engine->download(rb);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).id.isEmpty(); }, 10000));
    e.ctl->addPeer(tid, s.endpoint());
    QVERIFY2(env.waitDone(idB, 60000), qPrintable(env.info(idB).statusText));
    QVERIFY(env.waitDone(idA, 60000));
    qInfo("torrent: %s; eD2k: %s; disk: %s", qPrintable(env.info(idB).savePath), qPrintable(env.info(idA).savePath),
          qPrintable(filesUnder(inc).join(QStringLiteral(", "))));
    QCOMPARE(env.info(idB).name, QStringLiteral("delta (2).bin"));
    QCOMPARE(readFile(inc + QStringLiteral("/delta (2).bin")), theirs);
    QCOMPARE(readFile(inc + QStringLiteral("/delta.bin")), mine);
}

// a file of the shared library of that name and another size: the torrent gets a free name
void TstEngineNames::libraryFileOfOtherSize()
{
    Env env(QStringLiteral("names-library"), /*library*/ true);
    const QString inc = env.root + QStringLiteral("/incoming");
    const QString share = env.root + QStringLiteral("/share");
    const QByteArray lib = randomBytes(500 * 1024 + 1, 6400), theirs = randomBytes(600 * 1024 + 5, 6401);
    writeFile(share + QStringLiteral("/eps.bin"), lib);
    writeFile(env.root + QStringLiteral("/seed/eps.bin"), theirs);
    const QByteArray tor = makeTorrent(env.root + QStringLiteral("/seed/eps.bin"));
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/E.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, tor, tid, env.root + QStringLiteral("/seed")));
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    env.library->addFolder(share, true);
    SharedFile sf;
    QVERIFY(QTest::qWaitFor([&] { return env.library->sharedFileAt(share + QStringLiteral("/eps.bin"), &sf); }, 30000));
    DownloadRequest rb;
    rb.uri = env.root + QStringLiteral("/E.torrent");
    rb.saveDir = share;
    const QString idB = env.engine->download(rb);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).id.isEmpty(); }, 10000));
    e.ctl->addPeer(tid, s.endpoint());
    QVERIFY2(env.waitDone(idB, 60000), qPrintable(env.info(idB).statusText));
    qInfo("torrent: %s; disk: %s", qPrintable(env.info(idB).savePath), qPrintable(filesUnder(share).join(QStringLiteral(", "))));
    QCOMPARE(env.info(idB).name, QStringLiteral("eps (2).bin"));
    QCOMPARE(readFile(share + QStringLiteral("/eps (2).bin")), theirs);
    QCOMPARE(readFile(share + QStringLiteral("/eps.bin")), lib);
}

void TstEngineNames::stopsAndPausedAdds_data()
{
    QTest::addColumn<QString>("kind");
    QTest::addColumn<QString>("when");
    for (const char *k : {"torrent", "magnet"})
        for (const char *w : {"kill", "stop", "paused", "metaKill", "metaKill300", "metaStop"})
            QTest::newRow(qPrintable(QStringLiteral("%1 %2").arg(QLatin1String(k), QLatin1String(w)))) << QString::fromLatin1(k) << QString::fromLatin1(w);
}

// E has Q (a file Pair/a.bin of another size, paused: it writes nothing) and adds Pair; a kill or a clean stop at
// once or after the metadata, or a paused add and a stop. The next start: Pair downloads, its a.bin under a free
// name, nothing of it under Q's path and no folder of the names step left
void TstEngineNames::stopsAndPausedAdds()
{
    QFETCH(QString, kind);
    QFETCH(QString, when);
    const QString root = testRoot() + QStringLiteral("/names-stop");
    QDir(root).removeRecursively();
    const Pair p = makePair(root);
    const QString inc = root + QStringLiteral("/incoming");
    BtNode s(root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, p.tor, p.tid, root + QStringLiteral("/seed")));
    const int code = runChild({QStringLiteral("stop"), kind, when, s.endpoint()});
    qInfo("child ended %d", code);
    QVERIFY(code == 0 || code == 9);
    BtNode e(root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(p.tid).id.isEmpty() && !e.be->snapshot(p.qid).id.isEmpty(); }, 10000));
    e.be->resumeTorrent(p.tid);
    e.ctl->addPeer(p.tid, s.endpoint());
    const bool done = QTest::qWaitFor([&] { return e.be->snapshot(p.tid).finished; }, 60000);
    QTest::qWait(500);
    const TorrentSnapshot sn = e.be->snapshot(p.tid);
    QStringList names;
    for (int i = 0; i < sn.files.size(); ++i) names << pathOf(sn, i);
    qInfo("after the start: finished %d, done %lld of %lld, paused %d '%s'; files %s; disk: %s", int(done), sn.totalDone, sn.totalSize,
          int(sn.paused), qPrintable(sn.statusText), qPrintable(names.join(QStringLiteral(", "))), qPrintable(filesUnder(inc).join(QStringLiteral(", "))));
    QVERIFY2(done, "the torrent does not download after the stop");
    QVERIFY(names.contains(QStringLiteral("Pair/a (2).bin")));
    QCOMPARE(readFile(inc + QStringLiteral("/Pair/a (2).bin")), p.a);
    QCOMPARE(readFile(inc + QStringLiteral("/Pair/b.bin")), p.b);
    QVERIFY2(!QFileInfo::exists(inc + QStringLiteral("/Pair/a.bin")), "a file was written under the path of the other torrent");
    QVERIFY(!QFileInfo::exists(inc + QStringLiteral("/.") + p.tid + QStringLiteral(".names")));
    QVERIFY(e.be->snapshot(p.qid).paused);
}

// what another client left: every other file complete; taken up as the torrent's data, no "(2)"
void TstEngineNames::partialAlbum()
{
    const QString root = testRoot() + QStringLiteral("/names-album");
    QDir(root).removeRecursively();
    const int n = 8;
    QList<QByteArray> data;
    for (int i = 0; i < n; ++i) {
        data << randomBytes(1000000 + i * 1111, 6500 + i);
        writeFile(root + QStringLiteral("/seed/Album/%1 track.bin").arg(i + 1, 2, 10, QLatin1Char('0')), data.last());
    }
    const QByteArray tor = makeTorrent(root + QStringLiteral("/seed/Album"), 512 * 1024);
    const QString tid = idOf(tor);
    const QString inc = root + QStringLiteral("/incoming");
    for (int i = 0; i < n; i += 2)
        writeFile(inc + QStringLiteral("/Album/%1 track.bin").arg(i + 1, 2, 10, QLatin1Char('0')), data.at(i));
    BtNode s(root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, tor, tid, root + QStringLiteral("/seed")));
    BtNode e(root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    QString err;
    e.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Album").arg(tid), QByteArray(), inc, false, {}, &err);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).id.isEmpty(); }, 10000));
    e.ctl->addPeer(tid, s.endpoint());
    const bool done = QTest::qWaitFor([&] { return e.be->snapshot(tid).finished; }, 90000);
    const QStringList disk = filesUnder(inc);
    qInfo("finished %d; disk: %s", int(done), qPrintable(disk.join(QStringLiteral(", "))));
    QVERIFY(done);
    QCOMPARE(disk.size(), n);
    for (int i = 0; i < n; ++i)
        QCOMPARE(readFile(inc + QStringLiteral("/Album/%1 track.bin").arg(i + 1, 2, 10, QLatin1Char('0'))), data.at(i));
}

// two torrents (other piece sizes) with one file "s.bin" of one size: the second finds the first's complete file,
// uses it and both seed
void TstEngineNames::sameSizeCompleteShared()
{
    const QString root = testRoot() + QStringLiteral("/names-shared");
    QDir(root).removeRecursively();
    const QByteArray data = randomBytes(1100 * 1000 + 3, 6600);
    writeFile(root + QStringLiteral("/seed/s.bin"), data);
    const QByteArray t1 = makeTorrent(root + QStringLiteral("/seed/s.bin"), 16384), t2 = makeTorrent(root + QStringLiteral("/seed/s.bin"), 32768);
    const QString i1 = idOf(t1), i2 = idOf(t2);
    QVERIFY(i1 != i2);
    BtNode s(root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, t1, i1, root + QStringLiteral("/seed")));
    BtNode e(root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    const QString inc = root + QStringLiteral("/incoming");
    QString err;
    e.be->addTorrent(QString(), t1, inc, false, {}, &err);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(i1).id.isEmpty(); }, 10000));
    e.ctl->addPeer(i1, s.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(i1).finished; }, 60000));
    clearLog();
    e.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&dn=s.bin").arg(i2), QByteArray(), inc, false, {}, &err);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(i2).id.isEmpty(); }, 10000));
    QVERIFY(seed(s, t2, i2, root + QStringLiteral("/seed")));
    e.ctl->addPeer(i2, s.endpoint());   // its metadata
    QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(i2).finished; }, 60000));
    QTest::qWait(1000);
    const TorrentSnapshot a = e.be->snapshot(i1), b = e.be->snapshot(i2);
    qInfo("disk: %s", qPrintable(filesUnder(inc).join(QStringLiteral(", "))));
    QCOMPARE(pathOf(a, 0), QStringLiteral("s.bin"));
    QCOMPARE(pathOf(b, 0), QStringLiteral("s.bin"));
    QCOMPARE(filesUnder(inc), QStringList{QStringLiteral("s.bin")});
    QCOMPARE(readFile(inc + QStringLiteral("/s.bin")), data);
    QVERIFY(a.finished && !a.paused && b.finished && !b.paused);
    QCOMPARE(int(b.have.count(true)), b.numPieces);
    // review 4: the log names both when a torrent takes another torrent's file as its data (E's line: S logs its own
    // for the seed folder, where its two torrents share s.bin as well)
    const QStringList told = logLines(QDir::toNativeSeparators(inc + QStringLiteral("/s.bin")) + QChar(0x00BB) + QStringLiteral(" as its data"));
    qInfo("%s", qPrintable(told.join(QLatin1Char('\n'))));
    QCOMPARE(told.size(), 1);
    QVERIFY(told.first().contains(i2.left(8)) && told.first().contains(QStringLiteral("torrent ") + i1.left(8)));
}

// the other torrent's file of that size is not complete: two torrents would write one file, the second gets a free name
void TstEngineNames::otherIncompleteSameSize()
{
    const QString root = testRoot() + QStringLiteral("/names-incomplete");
    QDir(root).removeRecursively();
    const QByteArray d1 = randomBytes(900 * 1000 + 1, 6700), d2 = randomBytes(900 * 1000 + 1, 6701);
    writeFile(root + QStringLiteral("/s1/same.bin"), d1);
    writeFile(root + QStringLiteral("/s2/same.bin"), d2);
    const QByteArray t1 = makeTorrent(root + QStringLiteral("/s1/same.bin")), t2 = makeTorrent(root + QStringLiteral("/s2/same.bin"));
    const QString i1 = idOf(t1), i2 = idOf(t2);
    BtNode s(root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, t1, i1, root + QStringLiteral("/s1")));
    QVERIFY(seed(s, t2, i2, root + QStringLiteral("/s2")));
    BtNode e(root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    const QString inc = root + QStringLiteral("/incoming");
    QString err;
    e.be->addTorrent(QString(), t1, inc, false, {}, &err);
    e.be->addTorrent(QString(), t2, inc, false, {}, &err);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(i1).id.isEmpty() && !e.be->snapshot(i2).id.isEmpty(); }, 10000));
    QCOMPARE(pathOf(e.be->snapshot(i2), 0), QStringLiteral("same (2).bin"));
    e.ctl->addPeer(i1, s.endpoint());
    e.ctl->addPeer(i2, s.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(i1).finished && e.be->snapshot(i2).finished; }, 60000));
    QCOMPARE(readFile(inc + QStringLiteral("/same.bin")), d1);
    QCOMPARE(readFile(inc + QStringLiteral("/same (2).bin")), d2);
}

// PEX off, a web seed, the sequential flag and the upload count stay what they were across the names step (a
// magnet link whose a.bin gets a free name): the fastresume of a clean stop has them
void TstEngineNames::flagsKept()
{
    const QString root = testRoot() + QStringLiteral("/names-flags");
    QDir(root).removeRecursively();
    const Pair p = makePair(root);
    const QString inc = root + QStringLiteral("/incoming");
    const QString ws = QStringLiteral("http://192.0.2.7/files/");
    BtNode s(root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, p.tor, p.tid, root + QStringLiteral("/seed")));
    {
        BtNode e(root + QStringLiteral("/nodeE"));
        e.settings.setValue(QString(keys::bt::Pex), false);
        QVERIFY(startNode(e));
        QString err;
        QVERIFY(!e.be->addTorrent(QString(), p.q, inc, true, {}, &err).isEmpty());
        QCOMPARE(e.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Pair&ws=%2").arg(p.tid, QString::fromLatin1(QUrl::toPercentEncoding(ws))),
                                  QByteArray(), inc, false, {}, &err),
                 p.tid);
        QVERIFY(e.be->setDownloadOrder(p.tid, true, false));
        e.ctl->addPeer(p.tid, s.endpoint());
        QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(p.tid).finished; }, 60000));
        QCOMPARE(pathsOf(e.be->snapshot(p.tid)), (QStringList{QStringLiteral("Pair/a (2).bin"), QStringLiteral("Pair/b.bin")}));
        // a second node downloads it from E: E's upload count
        BtNode f(root + QStringLiteral("/nodeF"));
        QVERIFY(startNode(f));
        QCOMPARE(f.be->addTorrent(QString(), p.tor, root + QStringLiteral("/f"), false, {}, &err), p.tid);
        f.ctl->addPeer(p.tid, e.endpoint());
        QVERIFY(QTest::qWaitFor([&] { return f.be->snapshot(p.tid).finished; }, 60000));
        QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(p.tid).uploadedBytes > 0; }, 10000));
        qInfo("E uploaded %lld", e.be->snapshot(p.tid).uploadedBytes);
    }
    const QByteArray resume = readFile(root + QStringLiteral("/nodeE/bt/torrents/") + p.tid + QStringLiteral(".fastresume"));
    QVERIFY(!resume.isEmpty());
    lt::error_code ec;
    const lt::add_torrent_params atp = lt::read_resume_data(lt::span<char const>(resume.constData(), resume.size()), ec);
    QVERIFY2(!ec, ec.message().c_str());
    QStringList seeds;
    for (const std::string &u : atp.url_seeds) seeds << QString::fromStdString(u);
    qInfo("fastresume: pex off %d, sequential %d, web seeds %s, uploaded %lld", int(bool(atp.flags & lt::torrent_flags::disable_pex)),
          int(bool(atp.flags & lt::torrent_flags::sequential_download)), qPrintable(seeds.join(QStringLiteral(", "))), qint64(atp.total_uploaded));
    QVERIFY(atp.flags & lt::torrent_flags::disable_pex);
    QVERIFY(atp.flags & lt::torrent_flags::sequential_download);
    QVERIFY(seeds.contains(ws));
    QVERIFY(atp.total_uploaded > 0);
    // and the next start has them as well
    BtNode e(root + QStringLiteral("/nodeE"));
    e.settings.setValue(QString(keys::bt::Pex), false);
    QVERIFY(startNode(e));
    QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(p.tid).finished; }, 30000));
    QVERIFY(e.be->snapshot(p.tid).uploadedBytes >= atp.total_uploaded);
    QCOMPARE(readFile(inc + QStringLiteral("/Pair/a (2).bin")), p.a);
}

// review 4, point 2: a magnet link without metadata changes nothing; a magnet link with one seed (its file needs a
// free name, so it is held at its metadata) downloads at once: the seed libtorrent let go comes back without the 60 s
void TstEngineNames::idleSeedsOnlyWhileHeld()
{
    const QString root = testRoot() + QStringLiteral("/names-idle");
    QDir(root).removeRecursively();
    const Pair p = makePair(root);
    const QString inc = root + QStringLiteral("/incoming");
    BtNode s(root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, p.tor, p.tid, root + QStringLiteral("/seed")));
    BtNode e(root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    clearLog();
    QString err;
    const QString dead = QStringLiteral("5e0c1d2a3b4f5e6d7c8b9a0f1e2d3c4b5a697887");   // no peer has it
    QCOMPARE(e.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&dn=nobody").arg(dead), QByteArray(), inc, false, {}, &err), dead);
    QTest::qWait(3000);
    QCOMPARE(logLines(QStringLiteral("idle connections to seeds are kept")).size(), 0);
    QVERIFY(!e.be->snapshot(dead).hasMetadata);
    QVERIFY(!e.be->addTorrent(QString(), p.q, inc, true, {}, &err).isEmpty());   // Q: its a.bin of another size
    QElapsedTimer clock;
    clock.start();
    QCOMPARE(e.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Pair").arg(p.tid), QByteArray(), inc, false, {}, &err), p.tid);
    e.ctl->addPeer(p.tid, s.endpoint());
    const bool done = QTest::qWaitFor([&] { return e.be->snapshot(p.tid).finished; }, 45000);
    qInfo("finished %d after %lld ms; setting lines: %s", int(done), clock.elapsed(),
          qPrintable(logLines(QStringLiteral("connections")).join(QStringLiteral(" | "))));
    QVERIFY2(done && clock.elapsed() < 40000, "the magnet link waited for its seed");
    QCOMPARE(pathsOf(e.be->snapshot(p.tid)), (QStringList{QStringLiteral("Pair/a (2).bin"), QStringLiteral("Pair/b.bin")}));
    QCOMPARE(readFile(inc + QStringLiteral("/Pair/a (2).bin")), p.a);
    // held for a moment with its metadata: kept then, closed again after, the dead one still waiting
    QVERIFY(QTest::qWaitFor([&] { return !logLines(QStringLiteral("redundant connections are closed again")).isEmpty(); }, 5000));
    QVERIFY(!e.be->snapshot(dead).id.isEmpty());
}

// [frag-611] a magnet link with one source that lacks a piece (not a seed: a finished torrent dials it), whose
// priorities libtorrent applies 3 s after the names are in effect (a disk job that waits: the Linux runner beside other
// suites). Until then the torrent is finished for libtorrent and tells the source it is upload-only; the source closes
// each connection (its close_redundant_connections: "uninteresting upload-only peer"), and libtorrent dials a peer
// whose connection ended only 60 s later unless the torrent is still in NamesWait. The file the source has whole comes
// at once. [late-612] 35 s: later than the 30 s after which NamesWait was left whatever libtorrent had
// (engine_widen_files runningDrop(nameTaken) beside three suites: nothing for 60 s after "finished torrents dial peers
// again")
void TstEngineNames::seedBackWhenPrioritiesLate_data()
{
    QTest::addColumn<int>("lateMs");
    QTest::newRow("3 s") << 3000;
    QTest::newRow("35 s") << 35000;
}

void TstEngineNames::seedBackWhenPrioritiesLate()
{
    QFETCH(int, lateMs);
    const QString root = testRoot() + QStringLiteral("/names-late");
    QDir(root).removeRecursively();
    const Pair p = makePair(root);
    const QString inc = root + QStringLiteral("/incoming");
    // the source's b.bin differs in 100 bytes in its middle: after its check it has every piece but that one (a.bin whole)
    QByteArray b = p.b;
    b.replace(1000 * 1000, 100, QByteArray(100, char(0x5a)));
    writeFile(root + QStringLiteral("/source/Pair/a.bin"), p.a);
    writeFile(root + QStringLiteral("/source/Pair/b.bin"), b);
    BtNode s(root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QString err;
    QVERIFY2(!s.be->addTorrent(QString(), p.tor, root + QStringLiteral("/source"), false, {}, &err).isEmpty(), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] {
        const TorrentSnapshot sn = s.be->snapshot(p.tid);
        return sn.numPieces > 0 && sn.checkPpm < 0 && sn.have.count(true) == sn.numPieces - 1;
    }, 60000));
    BtNode e(root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    clearLog();
    qputenv("MX_TEST_NAMES_LATE", QByteArray::number(lateMs));
    struct Unset {
        ~Unset() { qunsetenv("MX_TEST_NAMES_LATE"); }
    } unset;
    QElapsedTimer clock;
    clock.start();
    QCOMPARE(e.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Pair").arg(p.tid), QByteArray(), inc, false, {}, &err), p.tid);
    e.ctl->addPeer(p.tid, s.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return !logLines(QStringLiteral("MX_TEST_NAMES_LATE")).isEmpty(); }, 30000));
    const qint64 named = clock.elapsed();
    const bool done = QTest::qWaitFor([&] { return e.be->snapshot(p.tid).files.value(0).done == p.a.size(); }, lateMs + 75000);
    qInfo("names in effect after %lld ms, a.bin complete %d after %lld ms; setting lines: %s", named, int(done), clock.elapsed(),
          qPrintable(logLines(QStringLiteral("connections")).join(QStringLiteral(" | "))));
    QVERIFY2(done && clock.elapsed() - named < lateMs + 30000, "the magnet link waited for its source");
    // [wine-612] libtorrent counts a piece as had once its hash passed, from its write cache (pread_disk_io); its disk
    // threads write the cache to the file afterwards: the file holds the content a little later (under wine it was still
    // zeros when the progress said complete)
    QElapsedTimer onDisk;
    onDisk.start();
    const bool written = QTest::qWaitFor([&] { return readFile(inc + QStringLiteral("/Pair/a.bin")) == p.a; }, 30000);
    qInfo("a.bin's content on the disk %lld ms after its progress said complete", onDisk.elapsed());
    QVERIFY2(written, "a.bin does not hold the content 30 s after its progress said complete");
}

// [find-612] a magnet link with one source that lacks a piece (a whole seed is no candidate of a finished torrent in
// libtorrent), on a loaded computer: libtorrent has the metadata and takes the torrent for finished (every file at
// priority 0) before the worker has taken the metadata alert, the seam holds the worker that long. Meanwhile the source
// closes the upload-only connection, the torrent dials it again (finished torrents still dial then) and the source
// closes again: libtorrent's two fast reconnects were spent (one by our encrypted handshake), and the next dial came
// after min_reconnect_time, 60 s (engine_widen_files untickedFragmentsGo beside a full suite: "a part of file 0
// arrived: LIMIT after 60014 ms"). "20 s": the fresh reconnects are bounded, one a second and kNamesRenewals in all,
// however long the worker is late
void TstEngineNames::seedBackWhenMetadataLate_data()
{
    QTest::addColumn<int>("lateMs");
    QTest::newRow("3 s") << 3000;
    QTest::newRow("20 s") << 20000;
}

void TstEngineNames::seedBackWhenMetadataLate()
{
    QFETCH(int, lateMs);
    const QString root = testRoot() + QStringLiteral("/names-metadata-late");
    QDir(root).removeRecursively();
    const Pair p = makePair(root);
    const QString inc = root + QStringLiteral("/incoming");
    // the source's b.bin differs in 100 bytes in its middle: after its check it has every piece but that one (a.bin whole)
    QByteArray b = p.b;
    b.replace(1000 * 1000, 100, QByteArray(100, char(0x5a)));
    writeFile(root + QStringLiteral("/source/Pair/a.bin"), p.a);
    writeFile(root + QStringLiteral("/source/Pair/b.bin"), b);
    BtNode s(root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QString err;
    QVERIFY2(!s.be->addTorrent(QString(), p.tor, root + QStringLiteral("/source"), false, {}, &err).isEmpty(), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] {
        const TorrentSnapshot sn = s.be->snapshot(p.tid);
        return sn.numPieces > 0 && sn.checkPpm < 0 && sn.have.count(true) == sn.numPieces - 1;
    }, 60000));
    BtNode e(root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    clearLog();
    qputenv("MX_TEST_METADATA_LATE", QByteArray::number(lateMs));
    struct Unset {
        ~Unset() { qunsetenv("MX_TEST_METADATA_LATE"); }
    } unset;
    const QString renewed = QStringLiteral("a source that closed may be dialled again at once");
    QElapsedTimer clock;
    clock.start();
    QCOMPARE(e.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Pair").arg(p.tid), QByteArray(), inc, false, {}, &err), p.tid);
    e.ctl->addPeer(p.tid, s.endpoint());
    // when each fresh reconnect came (the worker's log lines are written by libtorrent's thread: they come while it sleeps)
    QList<qint64> at;
    auto look = [&] {
        while (at.size() < logLines(renewed).size())
            at << clock.elapsed();
    };
    QVERIFY(QTest::qWaitFor([&] { look(); return !logLines(QStringLiteral("names decided,")).isEmpty(); }, lateMs + 30000));
    const qint64 named = clock.elapsed();
    QStringList gaps;
    for (int i = 1; i < at.size(); ++i)
        gaps << QString::number(at.at(i) - at.at(i - 1));
    if (lateMs >= 20000) {
        // longer than kNamesRenewals seconds: all of them were used, one a second (20 ms of polling: 900 ms at least)
        QTest::qWait(3000);
        look();
        qInfo("worker %d ms late: %lld fresh reconnects, %s ms apart; names in effect after %lld ms", lateMs, qint64(at.size()),
              qPrintable(gaps.join(QLatin1Char(' '))), named);
        QCOMPARE(int(at.size()), bt::kNamesRenewals);
        for (int i = 1; i < at.size(); ++i)
            QVERIFY2(at.at(i) - at.at(i - 1) >= 900, qPrintable(gaps.join(QLatin1Char(' '))));
        return;
    }
    const bool done = QTest::qWaitFor([&] { look(); return e.be->snapshot(p.tid).files.value(0).done == p.a.size(); }, 75000);
    qInfo("worker %d ms late: names in effect after %lld ms, a.bin complete %d after %lld ms; %lld fresh reconnects (%s ms apart)", lateMs, named,
          int(done), clock.elapsed(), qint64(at.size()), qPrintable(gaps.join(QLatin1Char(' '))));
    QVERIFY2(done && clock.elapsed() - named < 30000, "the magnet link waited for its source");
    // [wine-612] the content is on the disk a little after the progress said complete (seedBackWhenPrioritiesLate)
    QVERIFY2(QTest::qWaitFor([&] { return readFile(inc + QStringLiteral("/Pair/a.bin")) == p.a; }, 30000),
             "a.bin does not hold the content 30 s after its progress said complete");
}

void TstEngineNames::stageFailsThenResume_data()
{
    QTest::addColumn<QString>("block");
    QTest::addColumn<bool>("resume");
    QTest::newRow("a file in the way, Resume") << QStringLiteral("file") << true;
    QTest::newRow("a file in the way, the timer") << QStringLiteral("file") << false;
    QTest::newRow("no write access, Resume") << QStringLiteral("access") << true;
}

// review 4, point 3: the folder of the names step cannot be made: the torrent waits (nothing written), its error says
// why; the cause goes, Resume (or the timed try) runs the step again and it downloads without a restart
void TstEngineNames::stageFailsThenResume()
{
    QFETCH(QString, block);
    QFETCH(bool, resume);
    const QString root = testRoot() + QStringLiteral("/names-fails");
    const QString inc = root + QStringLiteral("/incoming");
    QFile::setPermissions(inc, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    QDir(root).removeRecursively();
    const Pair p = makePair(root);
    const QString stage = stageOf(inc, p.tid);
    QDir().mkpath(inc);
    BtNode s(root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, p.tor, p.tid, root + QStringLiteral("/seed")));
    BtNode e(root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    QString err;
    QVERIFY(!e.be->addTorrent(QString(), p.q, inc, true, {}, &err).isEmpty());
    if (block == QLatin1String("file")) {
        writeFile(stage, "someone's file");
    } else {
#ifdef Q_OS_WIN
        QSKIP("a folder without write access is a POSIX case");
#else
        QFile::setPermissions(inc, QFile::ReadOwner | QFile::ExeOwner);
        if (QDir().mkdir(inc + QStringLiteral("/probe"))) {
            QDir().rmdir(inc + QStringLiteral("/probe"));
            QFile::setPermissions(inc, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            QSKIP("this user writes to a folder without write access (root)");
        }
#endif
    }
    QCOMPARE(e.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Pair").arg(p.tid), QByteArray(), inc, false, {}, &err), p.tid);
    e.ctl->addPeer(p.tid, s.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(p.tid).errorText.isEmpty(); }, 30000));
    TorrentSnapshot sn = e.be->snapshot(p.tid);
    qInfo("waits: '%s', done %lld, finished %d", qPrintable(sn.errorText), sn.totalDone, int(sn.finished));
    QVERIFY(sn.errorText.startsWith(QStringLiteral("Cannot prepare the names in ") + QDir::toNativeSeparators(inc) + QStringLiteral(": ")));
    QVERIFY(sn.hasMetadata && !sn.finished);
    QCOMPARE(sn.totalDone, qint64(0));
    QTest::qWait(2000);
    QVERIFY(!e.be->snapshot(p.tid).errorText.isEmpty());   // it still waits, and says why
    QVERIFY(!QFileInfo::exists(inc + QStringLiteral("/Pair/a (2).bin")));
    // the cause goes
    if (block == QLatin1String("file"))
        QVERIFY(QFile::remove(stage));
    else
        QFile::setPermissions(inc, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    if (resume)
        e.be->resumeTorrent(p.tid);
    const bool done = QTest::qWaitFor([&] { return e.be->snapshot(p.tid).finished; }, resume ? 30000 : 60000);
    sn = e.be->snapshot(p.tid);
    qInfo("finished %d, error '%s', disk: %s", int(done), qPrintable(sn.errorText), qPrintable(filesUnder(inc).join(QStringLiteral(", "))));
    QVERIFY(done);
    QVERIFY(sn.errorText.isEmpty());
    QCOMPARE(readFile(inc + QStringLiteral("/Pair/a (2).bin")), p.a);
    QCOMPARE(readFile(inc + QStringLiteral("/Pair/b.bin")), p.b);
    QVERIFY(!QFileInfo::exists(stage));
}

void TstEngineNames::pauseWhileHeld_data()
{
    QTest::addColumn<QString>("when");
    QTest::newRow("kill") << QStringLiteral("kill");
    QTest::newRow("clean stop") << QStringLiteral("stop");
}

// review 4, point 5: paused while held for its names (no resume data is written then), a kill or a clean stop: the
// next start has it paused, with its metadata (no peer needed for it); resumed, it downloads under its free name
void TstEngineNames::pauseWhileHeld()
{
    QFETCH(QString, when);
    const QString root = testRoot() + QStringLiteral("/names-held");
    QDir(root).removeRecursively();
    const Pair p = makePair(root);
    const QString inc = root + QStringLiteral("/incoming");
    writeFile(stageOf(inc, p.tid), "in the way");
    BtNode s(root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, p.tor, p.tid, root + QStringLiteral("/seed")));
    const int code = runChild({QStringLiteral("held"), when == QLatin1String("kill") ? QStringLiteral("kill") : QStringLiteral("stop"), s.endpoint()});
    qInfo("child ended %d", code);
    QCOMPARE(code, when == QLatin1String("kill") ? 9 : 0);
    QVERIFY(QFile::remove(stageOf(inc, p.tid)));
    BtNode e(root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(p.tid).id.isEmpty(); }, 10000));
    QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(p.tid).hasMetadata; }, 10000));   // no peer was added
    QTest::qWait(1500);
    TorrentSnapshot sn = e.be->snapshot(p.tid);
    qInfo("after the start: paused %d, metadata %d, '%s', done %lld", int(sn.paused), int(sn.hasMetadata), qPrintable(sn.statusText), sn.totalDone);
    QVERIFY(sn.paused);
    QCOMPARE(sn.totalDone, qint64(0));
    e.be->resumeTorrent(p.tid);
    e.ctl->addPeer(p.tid, s.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(p.tid).finished; }, 60000));
    QCOMPARE(pathsOf(e.be->snapshot(p.tid)), (QStringList{QStringLiteral("Pair/a (2).bin"), QStringLiteral("Pair/b.bin")}));
    QCOMPARE(readFile(inc + QStringLiteral("/Pair/a (2).bin")), p.a);
    QVERIFY(!QFileInfo::exists(inc + QStringLiteral("/Pair/a.bin")));
}

void TstEngineNames::stageFolderGoes_data()
{
    QTest::addColumn<QString>("how");
    QTest::newRow("removed during the step") << QStringLiteral("remove");
    QTest::newRow("a failed step") << QStringLiteral("fail");
    QTest::newRow("a folder with a file in it") << QStringLiteral("foreign");
}

// review 4, point 4: the folder of the names step goes when it is empty (a removal during the step, a failed step); a
// folder of that name with something in it is never used nor removed
void TstEngineNames::stageFolderGoes()
{
    QFETCH(QString, how);
    const QString root = testRoot() + QStringLiteral("/names-folder");
    QDir(root).removeRecursively();
    const Pair p = makePair(root);
    const QString inc = root + QStringLiteral("/incoming");
    const QString stage = stageOf(inc, p.tid);
    BtNode s(root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QVERIFY(seed(s, p.tor, p.tid, root + QStringLiteral("/seed")));
    BtNode e(root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    QString err;
    QVERIFY(!e.be->addTorrent(QString(), p.q, inc, true, {}, &err).isEmpty());
    if (how == QLatin1String("foreign"))
        writeFile(stage + QStringLiteral("/keep.txt"), "someone's file");
    qputenv("MX_TEST_NAMES_STEP", how == QLatin1String("remove") ? "wait:4000" : how == QLatin1String("fail") ? "fail2" : "");
    struct Unset {
        ~Unset() { qunsetenv("MX_TEST_NAMES_STEP"); }
    } unset;
    QCOMPARE(e.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Pair").arg(p.tid), QByteArray(), inc, false, {}, &err), p.tid);
    e.ctl->addPeer(p.tid, s.endpoint());
    if (how == QLatin1String("remove")) {
        QVERIFY(QTest::qWaitFor([&] { return QFileInfo(stage).isDir(); }, 30000));   // the step holds with its folder made
        e.be->removeTorrent(p.tid, false);
        QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(p.tid).id.isEmpty(); }, 10000));
        QTest::qWait(5000);   // the step's own wait, and the second look after a removal
        qInfo("disk: %s", qPrintable(filesUnder(inc).join(QStringLiteral(", "))));
        QVERIFY2(!QFileInfo::exists(stage), "the folder of the step is left");
        QVERIFY(!QFileInfo::exists(inc + QStringLiteral("/Pair/a (2).bin")));
        return;
    }
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(p.tid).errorText.isEmpty(); }, 30000));
    qInfo("waits: '%s'", qPrintable(e.be->snapshot(p.tid).errorText));
    if (how == QLatin1String("fail")) {
        QVERIFY2(!QFileInfo::exists(stage), "the folder of a failed step is left");
        e.be->resumeTorrent(p.tid);
        QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(p.tid).finished; }, 30000));
        QCOMPARE(readFile(inc + QStringLiteral("/Pair/a (2).bin")), p.a);
        QVERIFY(!QFileInfo::exists(stage));
        return;
    }
    QVERIFY(e.be->snapshot(p.tid).errorText.contains(QStringLiteral("is in the way")));
    e.be->removeTorrent(p.tid, false);
    QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(p.tid).id.isEmpty(); }, 10000));
    QTest::qWait(1000);
    QCOMPARE(readFile(stage + QStringLiteral("/keep.txt")), QByteArray("someone's file"));
}

int main(int argc, char **argv)
{
    if (argc >= 5 && std::strcmp(argv[1], "--child") == 0 && std::strcmp(argv[2], "held") == 0) {
        QCoreApplication app(argc, argv);
        registerMetaTypes();
        return childHeld(QString::fromLocal8Bit(argv[3]), QString::fromLocal8Bit(argv[4]));
    }
    if (argc >= 6 && std::strcmp(argv[1], "--child") == 0 && std::strcmp(argv[2], "stop") == 0) {
        QCoreApplication app(argc, argv);
        registerMetaTypes();
        return childStop(QString::fromLocal8Bit(argv[3]), QString::fromLocal8Bit(argv[4]), QString::fromLocal8Bit(argv[5]));
    }
    QCoreApplication app(argc, argv);
    TstEngineNames tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "tst_engine_names.moc"

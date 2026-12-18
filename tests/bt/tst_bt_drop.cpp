// SPDX-License-Identifier: GPL-3.0-or-later
// [frag-611] BitTorrent plugin: unwanted files of a torrent dropped while it downloads (bt_drop.cpp), with real libtorrent
// sessions on 127.0.0.1. Generated content, invented names. A torrent of three files, "Sample Show/a.bin", "b.bin",
// "c.bin", 64 KiB pieces, none of the edges on a piece's edge. The seeder holds a and b only, so the downloader can never
// finish c: it downloads a and b, then wants a and c, and b goes while it still downloads. The test plays the engine's
// part: when the snapshot releases files (a new dropSerial) it deletes them and calls dropFilesDone().
//   * dropWhileRunning: no check of the whole torrent, the piece a shares with b is back (a unchanged, its time too), the
//     pieces of b are no longer claimed (a check agrees), b is not made again, the sidecar and the note are gone, the
//     torrent finishes when c comes and after a restart everything is the same;
//   * crashAt (MX_TEST_DROP_CRASH_AT in a child process): a stop at each step of the drop; the next start either finds
//     nothing changed or takes the drop up, and the end is the same;
//   * badEdit (MX_TEST_DROP_BAD_EDIT): resume data edited wrongly is found before it is used: the files are released as
//     they are and the whole torrent is checked (with MX_TEST_DROP_NO_CHECK as well the row fails: the check matters);
//   * refusals: a private torrent and a file libtorrent did not make are not dropped while it runs (nothing changes).
//   * stayingBlocksKnown [stay-612]: c downloads while b goes; the synced writes of the drop take 3 s
//     (MX_TEST_DROP_SLOW_SYNC_MS), blocks of c come meanwhile: the torrent that comes back knows them (the seeder sends
//     nothing twice; before, about 12 blocks were fetched again) and a check agrees with what it claims.
//   * writtenBackKeepsOrigin [stay-612]: the piece written back after the check of a finished torrent is libtorrent's
//     write into the wanted file (MX_TEST_DROP_LOOK_AFTER_PUT)
// [load-612] The bounds of the waits do not count the time the program's threads wait for the disk to confirm synced
// writes (sync_waits.h, Linux): on a busy disk one sync took seconds and a 10 s bound ran out while nothing else was late.
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QElapsedTimer>
#include <QtCore/QProcess>
#include <QtCore/QScopeGuard>
#include <QtCore/QThread>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <atomic>
#include <functional>

#include <cstdio>
#include <cstring>

#include "bt_test_util.h"
#include "sync_waits.h"   // [load-612] the syncs of this program (Linux), one source file only
#include "bt_common.h"
#include "mx/file_identity.h"

#include <libtorrent/load_torrent.hpp>

#ifdef MX_HAVE_CORE   // [frag-611] a scan of the library (partialNameTaken)
#include "core/database.h"
#include "core/library.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"
#include "mx/types.h"
#include "core/engine/disposer.h"
#endif

using namespace bttest;

namespace {
constexpr int kPiece = 64 * 1024;
const QString kTop = QStringLiteral("Sample Show");

// [load-612] waits until done() holds; the bound (ms) does not count the time a thread of the program waited for a sync
// (the most one thread waited since the start of the wait)
bool waitFor(const std::function<bool()> &done, int ms)
{
    const syncwaits::Count from = syncwaits::now();
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() - syncwaits::mostOneThreadMs(from, syncwaits::now()) >= ms) return done();
        QTest::qWait(10);
    }
    return true;
}

struct Pack {
    QString root, src, seedDir, dl, sProfile, dProfile, id;
    QString bName = QStringLiteral("b.bin");   // [frag-611] the second file's name (longName: one the aside name does not fit)
    QByteArray tor;
    QString file(const QString &dir, const QString &name) const { return dir + QLatin1Char('/') + kTop + QLatin1Char('/') + name; }
};

Pack makePack(const QString &name, const QString &bName = QStringLiteral("b.bin"))
{
    Pack p;
    p.bName = bName;
    p.root = freshDir(name);
    p.src = p.root + QStringLiteral("/src");
    makeFile(p.file(p.src, QStringLiteral("a.bin")), 3 * kPiece + 5000, 11);
    makeFile(p.file(p.src, bName), 9 * kPiece + 777, 12);
    makeFile(p.file(p.src, QStringLiteral("c.bin")), 5 * kPiece + 31, 13);
    p.tor = makeTorrent(p.src + QLatin1Char('/') + kTop, kPiece);
    p.id = infoHashOf(p.tor);
    p.seedDir = p.root + QStringLiteral("/seed");
    for (const QString &f : {QStringLiteral("a.bin"), bName, QStringLiteral("c.bin")}) {
        QDir().mkpath(p.seedDir + QLatin1Char('/') + kTop);
        QFile::copy(p.file(p.src, f), p.file(p.seedDir, f));
    }
    p.dl = p.root + QStringLiteral("/dl");
    p.sProfile = p.root + QStringLiteral("/s");
    p.dProfile = p.root + QStringLiteral("/d");
    return p;
}

void dump(Node &n, const QString &id, const char *who)
{
    const mx::TorrentSnapshot x = n.snap(id);
    QString bits;
    for (int i = 0; i < x.have.size(); ++i) bits += x.have.testBit(i) ? QLatin1Char('1') : QLatin1Char('0');
    qWarning("%s: have %s, state %d \"%s\", peers %d seeds %d, finished %d", who, qPrintable(bits), int(x.state), qPrintable(QString(x.statusText)),
             x.peers, x.seeds, int(x.finished));
    for (const mx::TorrentFile &f : x.files) qWarning("  %s prio %d done %lld of %lld", qPrintable(f.path), f.priority, f.done, f.size);
}

QString sidecar(const Pack &p) { return p.dProfile + QStringLiteral("/bt/torrents/") + p.id + QStringLiteral(".dropedges"); }

QVariantMap record(const Pack &p)
{
    QFile f(p.dProfile + QStringLiteral("/bt/torrents/") + p.id + QStringLiteral(".json"));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object().toVariantMap();
}

// [load-612] the record notes an origin for each of the files (looked at every 2 s, after a flush)
bool waitOrigins(const Pack &p, const QList<int> &files, int ms = 30000)
{
    return waitFor([&] {
        const QVariantMap o = record(p).value(QStringLiteral("origins")).toMap();
        for (int i : files)
            if (!o.contains(QString::number(i))) return false;
        return true;
    }, ms);
}

// the pieces of file i of the snapshot: [first, last]
QPair<int, int> piecesOf(const mx::TorrentSnapshot &s, int i)
{
    const mx::TorrentFile &f = s.files.at(i);
    return {int(f.offset / s.pieceLength), int((f.offset + f.size - 1) / s.pieceLength)};
}

bool waitIdle(Node &n, const QString &id, int ms = 30000)
{
    return waitFor([&] {
        const mx::TorrentSnapshot s = n.snap(id);
        return s.hasMetadata && s.state != mx::TransferState::Verifying && !s.dropRunning;
    }, ms);
}

// the engine's part: the next answer of the backend (a dropSerial above `after`); released files are deleted
struct Answer {
    bool got = false;
    QList<int> released;
    qint64 serial = 0;
};
Answer playEngine(Node &n, const Pack &p, qint64 after, int ms = 30000)
{
    Answer a;
    if (!waitFor([&] { return n.snap(p.id).dropSerial > after; }, ms)) return a;
    const mx::TorrentSnapshot s = n.snap(p.id);
    a.got = true;
    a.serial = s.dropSerial;
    a.released = s.dropReleased;
    if (a.released.isEmpty()) return a;
    for (int i : std::as_const(a.released)) QFile::remove(QDir(s.savePath).filePath(s.files.at(i).path));
    n.be->dropFilesDone(p.id, true);
    return a;
}

// downloader: a and b downloaded from the seeder, then the seeder loses c (it can never finish c), and it wants a and
// c (b unticked)
void downloadAB(Node &s, const Pack &p)
{
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    QString err;
    QCOMPARE(d.be->addTorrent(QString(), p.tor, p.dl, false, {0, 1}, &err), p.id);
    d.ctl->addPeer(p.id, s.endpoint());
    const bool got = waitFor([&] { return d.snap(p.id).finished; }, 60000);
    if (!got) {
        const mx::TorrentSnapshot x = d.snap(p.id), y = s.snap(p.id);
        qWarning("d: have %d of %d, state %d, peers %d seeds %d, status %s; s: have %d", int(x.have.count(true)), x.numPieces, int(x.state),
                 x.peers, x.seeds, qPrintable(QString(x.statusText)), int(y.have.count(true)));
        for (const mx::TorrentFile &f : x.files) qWarning("  %s prio %d done %lld of %lld", qPrintable(f.path), f.priority, f.done, f.size);
    }
    QVERIFY2(got, "a and b downloaded");
    QVERIFY(QFile::remove(p.file(p.seedDir, QStringLiteral("c.bin"))));
    const int checks = s.snap(p.id).checksDone;
    s.be->recheck(p.id);
    QVERIFY(waitFor([&] { return s.snap(p.id).checksDone > checks && s.snap(p.id).state != mx::TransferState::Verifying; }, 30000));
    QVERIFY(!s.snap(p.id).finished);
    d.be->setWantedFiles(p.id, {0, 2});
    // [load-612] measured on a busy machine: 0.3 to 9.2 s until the snapshot shows it (10 s was the bound); the bound only
    // catches a wish that is never applied
    QVERIFY(waitFor([&] { return !d.snap(p.id).finished; }, 30000));
    // [load-612] was a wait of 2.5 s: a and b, and c (the piece it shares with b is written into it when it is wanted;
    // quitWhileAside and neighbourKeepsOrigin look at its origin)
    QVERIFY2(waitOrigins(p, {0, 1, 2}), "a, b and c have an origin");
    d.destroy();
}

Node *startSeeder(std::unique_ptr<Node> &s, const Pack &p)
{
    s = std::make_unique<Node>(p.sProfile);
    s->create();
    if (!s->start()) return nullptr;
    QString err;
    if (s->be->addTorrent(QString(), p.tor, p.seedDir, false, {}, &err) != p.id) return nullptr;
    if (!waitFor([&] { const mx::TorrentSnapshot x = s->snap(p.id); return x.hasMetadata && x.state != mx::TransferState::Verifying && x.have.count(true) > 0; }, 30000))
        return nullptr;
    return s.get();
}

// what must hold after a drop of b: a is whole and had (its time unchanged), b is gone and none of its own pieces is
// claimed, the piece a shares with b is had, the sidecar and the note are gone; a check agrees with what is claimed
void checkDropped(Node &d, const Pack &p, const QDateTime &aTime, int checksBefore, int checksExpected)
{
    QVERIFY2(waitIdle(d, p.id, 60000), "the drop ended");
    const mx::TorrentSnapshot s = d.snap(p.id);
    QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("a.bin"))), sha1File(p.file(p.src, QStringLiteral("a.bin"))));
    if (aTime.isValid()) QCOMPARE(QFileInfo(p.file(p.dl, QStringLiteral("a.bin"))).lastModified(), aTime);
    const auto [a0, a1] = piecesOf(s, 0);
    const auto [b0, b1] = piecesOf(s, 1);
    for (int q = a0; q <= a1; ++q) QVERIFY2(s.have.testBit(q), qPrintable(QStringLiteral("piece %1 of a").arg(q)));
    for (int q = a1 + 1; q < b1; ++q) QVERIFY2(!s.have.testBit(q), qPrintable(QStringLiteral("piece %1 of b claimed").arg(q)));
    QCOMPARE(b0, a1);   // the shared pieces, back
    QVERIFY2(s.have.testBit(b1), "the piece b shares with c");
    QVERIFY(!QFileInfo::exists(sidecar(p)));
    QVERIFY(!record(p).contains(QStringLiteral("drop")));
    QCOMPARE(s.checksDone - checksBefore, checksExpected);
    // a check finds what is claimed: nothing more, nothing less
    const QBitArray claimed = s.have;
    d.be->recheck(p.id);
    const bool checked = waitFor([&] { return d.snap(p.id).checksDone > s.checksDone && d.snap(p.id).state != mx::TransferState::Verifying; }, 60000);
    if (!checked)
        qWarning("not checked: checksDone %d (before %d), state %d \"%s\"", d.snap(p.id).checksDone, s.checksDone, int(d.snap(p.id).state),
                 qPrintable(QString(d.snap(p.id).statusText)));
    QVERIFY(checked);
    QCOMPARE(d.snap(p.id).have, claimed);
    QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));
}

// child mode: the drop with MX_TEST_DROP_CRASH_AT set (the seam ends the process), the engine's part played
int runChild(const QString &profile, const QString &id)
{
    Node d(profile);
    d.create();
    if (!d.start()) return 2;
    if (!waitFor([&] { const mx::TorrentSnapshot s = d.snap(id); return s.hasMetadata && s.state != mx::TransferState::Verifying; }, 30000)) return 4;
    QTest::qWait(500);
    d.be->dropFiles(id, {1});
    Pack p;
    p.id = id;
    p.dProfile = profile;
    const Answer a = playEngine(d, p, 0, 30000);
    QTest::qWait(10000);   // the seam ends the process long before
    return a.got ? 6 : 5;
}
// [frag-611] the review's helpers
QStringList asideFiles(const Pack &p)
{
    return QDir(p.dl + QLatin1Char('/') + kTop).entryList({QStringLiteral("b.bin.octomx-*"), QStringLiteral(".b.bin.octomx-*")}, QDir::Files | QDir::Hidden);
}
QString asidePath(const Pack &p)
{
    const QStringList l = asideFiles(p);
    return l.isEmpty() ? QString() : p.dl + QLatin1Char('/') + kTop + QLatin1Char('/') + l.first();
}
QVariantMap asideNote(const Pack &p) { return record(p).value(QStringLiteral("drop")).toMap().value(QStringLiteral("aside")).toMap(); }
// the engine's part, but nothing is deleted (as the real engine does for a file that is not libtorrent's)
Answer playEngineKeep(Node &n, const Pack &p, qint64 after, int ms = 30000)
{
    Answer a;
    if (!waitFor([&] { return n.snap(p.id).dropSerial > after; }, ms)) return a;
    const mx::TorrentSnapshot s = n.snap(p.id);
    a.got = true;
    a.serial = s.dropSerial;
    a.released = s.dropReleased;
    if (!a.released.isEmpty()) n.be->dropFilesDone(p.id, false);
    return a;
}
bool crashChild(const Pack &p, int step)
{
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedChannels);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("MX_TEST_DROP_CRASH_AT"), QString::number(step));
    child.setProcessEnvironment(env);
    child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--child"), p.dProfile, p.id});
    if (!child.waitForStarted()) return false;
    if (!waitFor([&] { return child.state() == QProcess::NotRunning; }, 90000)) return false;
    return child.exitCode() == 3;
}
// a tight look (no events) for the aside file, then `act`: the step between the removal and libtorrent's check
bool whenAside(const Pack &p, int ms, const std::function<void()> &act)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        if (!asideFiles(p).isEmpty()) {
            act();
            return true;
        }
        QThread::usleep(200);
    }
    return false;
}
// the downloader of a pack with a and b downloaded, running with the seeder as its peer
bool startDownloader(Node &d, Node &s, const Pack &p)
{
    d.create();
    if (!d.start()) return false;
    d.ctl->addPeer(p.id, s.endpoint());
    return waitIdle(d, p.id);
}
void writeInto(const QString &path, const QByteArray &bytes, qint64 at = 100)
{
    QFile f(path);
    if (f.open(QIODevice::ReadWrite) && f.seek(at)) f.write(bytes);
}
QString contentAt(const mx::TorrentSnapshot &s, int i, QVariantMap *origin = nullptr)
{
    for (const mx::TorrentFileContent &c : s.dropContent)
        if (c.index == i) {
            if (origin) *origin = c.origin;
            return c.at;
        }
    return {};
}
// [load-612] when the worker said that the drop began and that it paused the torrent for it, on the tracker's clock (the
// log is written on the worker's thread)
std::atomic<const QElapsedTimer *> g_markClock{nullptr};
std::atomic<qint64> g_dropAt{-1}, g_pausedAt{-1};
QtMessageHandler g_prevHandler = nullptr;
void markHandler(QtMsgType type, const QMessageLogContext &ctx, const QString &msg)
{
    if (const QElapsedTimer *clock = g_markClock.load()) {
        qint64 none = -1;
        if (msg.contains(QLatin1String("unwanted files while it runs:"))) g_dropAt.compare_exchange_strong(none, clock->elapsed());
        none = -1;
        if (msg.contains(QLatin1String("paused for the drop:"))) g_pausedAt.compare_exchange_strong(none, clock->elapsed());
    }
    if (g_prevHandler) g_prevHandler(type, ctx, msg);
}
} // namespace

class TstBtDrop : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        mx::registerMetaTypes();
        g_prevHandler = qInstallMessageHandler(markHandler);   // [load-612]
    }
    void dropWhileRunning();
    void crashAt_data();
    void crashAt();
    void badEdit();
    void refusals();
    void heldByAnotherProgram();
    void nameTaken();
    void longName();
    // [frag-611] the review of step 2 (rows of tst_bt_rev2drop, taken over), and a row for each of its points
    void putBackBlockedAtStart();   // D1
    void driveAwayAtStart();        // D2
    void removedWhileAside();       // D4
    void removedWithDeleteWhileAside();
    void removedAtStartWhileAside();
    void tickedWhileAside();
    void tickedAtStartWhileAside();
    void movedWhileAside();
    void quitWhileAside();
    void damagedSidecar();          // D3
    void writtenWhileAside();       // D5
    void writtenAtStartWhileAside();
    void neighbourKeepsOrigin();    // D6
    void partialNameTaken_data();   // the review of 385e34e: an incomplete file never gets a visible name
    void partialNameTaken();
    void finishedNothingOnDisk();   // [drop-612] 1: a drop of a finished torrent with none of the files on the disk is answered
    void latePieceInContent_data();   // [drop-612] 3: a whole piece the last resume data does not tell of
    void latePieceInContent();
    void lateEdgeWrittenBack();   // [drop3-612] an edge piece completed after the edges were read is written back
    void trackerStopBeforeStart_data();   // [drop-612] 4: the tracker has the stop before the start
    void trackerStopBeforeStart();
    void stayingBlocksKnown();   // [stay-612] blocks of a file that stays, come after the resume data of the drop
    void writtenBackKeepsOrigin();   // [stay-612] the piece written back after the check is libtorrent's write into b
};

void TstBtDrop::dropWhileRunning()
{
    const Pack p = makePack(QStringLiteral("drop1"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;

    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    d.ctl->addPeer(p.id, s->endpoint());
    QVERIFY(waitIdle(d, p.id));
    QVERIFY(waitFor([&] { return d.snap(p.id).peers + d.snap(p.id).seeds > 0; }, 20000));
    const QDateTime aTime = QFileInfo(p.file(p.dl, QStringLiteral("a.bin"))).lastModified();
    const mx::TorrentSnapshot before = d.snap(p.id);
    const int finishedBefore = int(d.finished.count(p.id));
    QVERIFY(!before.finished);
    QVERIFY(QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));

    d.be->dropFiles(p.id, {1});
    // while it runs nothing is shown as lost: the shared piece stays had in every snapshot
    const auto [a0, a1] = piecesOf(before, 0);
    bool lostShown = false;
    QElapsedTimer t;
    t.start();
    while (d.snap(p.id).dropSerial <= before.dropSerial && t.elapsed() < 30000) {
        lostShown = lostShown || !d.snap(p.id).have.testBit(a1);
        QTest::qWait(5);
    }
    const Answer a = playEngine(d, p, before.dropSerial, 1000);
    QVERIFY(a.got);
    QCOMPARE(a.released, QList<int>{1});
    while (d.snap(p.id).dropRunning && t.elapsed() < 60000) {
        lostShown = lostShown || !d.snap(p.id).have.testBit(a1);
        QTest::qWait(5);
    }
    QVERIFY2(!lostShown, "the piece a shares with b was shown as missing");
    QCOMPARE(int(d.finished.count(p.id)), finishedBefore);
    // the seeder is a peer again by itself (the resume data keeps the peers; it left the session for a moment)
    QElapsedTimer back;
    back.start();
    const bool talk = waitFor([&] { return d.snap(p.id).peers + d.snap(p.id).seeds > 0; }, 20000);
    qInfo("peer again after %lld ms (from the end of the drop)", back.elapsed());
    if (!talk) dump(d, p.id, "d");
    QVERIFY2(talk, "the seeder did not come back");
    checkDropped(d, p, aTime, before.checksDone, 0);
    if (QTest::currentTestFailed()) return;

    // c comes: the torrent finishes, b is not made again
    // [load-612] from a second seeder with every file, on another port. Before, the seeder was paused for c to be put in
    // its folder (Windows: libtorrent holds a file open) and resumed: the pause closed its connection to d, and libtorrent
    // dials a peer it was connected to again only after min_reconnect_time (60 s, longer after a failed dial; addPeer does
    // not shorten it). The test waited 60 s: c came after 57.9 and 60.4 s on a busy machine, and not at all when a dial
    // failed meanwhile ("not finished with c", the seeder's three files at 100 %, d's c at the bytes of its edge piece)
    const QString seed2 = p.root + QStringLiteral("/seed2");
    for (const QString &f : {QStringLiteral("a.bin"), p.bName, QStringLiteral("c.bin")}) {
        QDir().mkpath(seed2 + QLatin1Char('/') + kTop);
        QVERIFY(QFile::copy(p.file(p.src, f), p.file(seed2, f)));
    }
    Node s2(p.root + QStringLiteral("/s2"));
    s2.create();
    QVERIFY(s2.start());
    QString err2;
    QCOMPARE(s2.be->addTorrent(QString(), p.tor, seed2, false, {}, &err2), p.id);
    QVERIFY(waitFor([&] { return s2.snap(p.id).finished; }, 60000));
    d.ctl->addPeer(p.id, s2.endpoint());
    QElapsedTimer cTime;
    cTime.start();
    if (!waitFor([&] { return d.snap(p.id).finished; }, 60000)) {
        dump(d, p.id, "d");
        dump(s2, p.id, "s2");
        QFAIL("not finished with c");
    }
    qInfo("c came from the second seeder in %lld ms", cTime.elapsed());
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("c.bin"))), sha1File(p.file(p.src, QStringLiteral("c.bin"))));
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("a.bin"))), sha1File(p.file(p.src, QStringLiteral("a.bin"))));
    QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));
    const QBitArray have = d.snap(p.id).have;
    d.destroy();

    Node d2(p.dProfile);
    d2.create();
    QVERIFY(d2.start());
    QVERIFY(waitFor([&] { return d2.snap(p.id).finished; }, 30000));
    QCOMPARE(d2.snap(p.id).have, have);
    QCOMPARE(d2.snap(p.id).checksDone, 0);
    QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));
}

void TstBtDrop::crashAt_data()
{
    QTest::addColumn<int>("step");
    QTest::addColumn<bool>("takenUp");
    QTest::newRow("sidecarWritten") << 1 << false;
    QTest::newRow("noteWritten") << 2 << false;
    QTest::newRow("resumeEdited") << 3 << true;
    QTest::newRow("backInSession") << 4 << true;
    QTest::newRow("afterDelete") << 5 << true;
}

void TstBtDrop::crashAt()
{
    QFETCH(int, step);
    QFETCH(bool, takenUp);
    const Pack p = makePack(QStringLiteral("drop-crash%1").arg(step));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    const QDateTime aTime = QFileInfo(p.file(p.dl, QStringLiteral("a.bin"))).lastModified();

    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedChannels);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("MX_TEST_DROP_CRASH_AT"), QString::number(step));
    child.setProcessEnvironment(env);
    child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--child"), p.dProfile, p.id});
    QVERIFY(child.waitForStarted());
    QVERIFY(waitFor([&] { return child.state() == QProcess::NotRunning; }, 90000));
    QCOMPARE(child.exitCode(), 3);   // the seam, not the end of the child
    // b: there before the delete (at step 4 under another name in its folder while libtorrent came back)
    const QStringList bs = QDir(p.dl + QLatin1Char('/') + kTop).entryList({QStringLiteral("b.bin*"), QStringLiteral(".b.bin*")}, QDir::Files | QDir::Hidden);
    QCOMPARE(bs.size(), step < 5 ? 1 : 0);
    QCOMPARE(bs.value(0) == QLatin1String("b.bin"), step != 4 && step < 5);

    qInfo("a's time: after the download %s, after the child %s", qPrintable(aTime.toString(Qt::ISODateWithMs)),
          qPrintable(QFileInfo(p.file(p.dl, QStringLiteral("a.bin"))).lastModified().toString(Qt::ISODateWithMs)));
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    d.ctl->addPeer(p.id, s->endpoint());
    if (takenUp) {
        // the next start takes the drop up: the release again (b already gone after the delete), then the pieces back
        const Answer a = playEngine(d, p, 0, 30000);
        QVERIFY2(a.got && a.released == QList<int>{1}, "released again at the start");
        checkDropped(d, p, aTime, 0, 0);
        return;
    }
    // nothing had changed: everything as before, the note and the sidecar gone; then the drop runs again
    QVERIFY(waitIdle(d, p.id));
    QVERIFY(!QFileInfo::exists(sidecar(p)));
    QVERIFY(!record(p).contains(QStringLiteral("drop")));
    const mx::TorrentSnapshot again = d.snap(p.id);
    const auto [b0, b1] = piecesOf(again, 1);
    for (int q = b0; q <= b1 - 1; ++q) QVERIFY2(again.have.testBit(q), "b's pieces still had");
    QCOMPARE(again.checksDone, 0);
    QTest::qWait(500);
    qInfo("a's time before the drop again %s", qPrintable(QFileInfo(p.file(p.dl, QStringLiteral("a.bin"))).lastModified().toString(Qt::ISODateWithMs)));
    d.be->dropFiles(p.id, {1});
    const Answer a = playEngine(d, p, again.dropSerial, 30000);
    QVERIFY(a.got && a.released == QList<int>{1});
    checkDropped(d, p, aTime, 0, 0);
}

void TstBtDrop::badEdit()
{
    const Pack p = makePack(QStringLiteral("drop-bad"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    d.ctl->addPeer(p.id, s->endpoint());
    QVERIFY(waitIdle(d, p.id));
    const mx::TorrentSnapshot before = d.snap(p.id);
    qputenv("MX_TEST_DROP_BAD_EDIT", "1");
    d.be->dropFiles(p.id, {1});
    const Answer a = playEngine(d, p, before.dropSerial, 30000);
    qunsetenv("MX_TEST_DROP_BAD_EDIT");
    QVERIFY(a.got && a.released == QList<int>{1});
    // the safe way: the whole torrent is checked once, then the shared piece comes back from the sidecar
    const bool unchecked = qEnvironmentVariableIsSet("MX_TEST_DROP_NO_CHECK");
    checkDropped(d, p, QDateTime(), before.checksDone, unchecked ? 0 : 1);
}

void TstBtDrop::refusals()
{
    const Pack p = makePack(QStringLiteral("drop-refused"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    // b without an origin (as if it had been on the disk before): it is not dropped while it runs
    {
        QFile f(p.dProfile + QStringLiteral("/bt/torrents/") + p.id + QStringLiteral(".json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVariantMap m = QJsonDocument::fromJson(f.readAll()).object().toVariantMap();
        f.close();
        QVariantMap o = m.value(QStringLiteral("origins")).toMap();
        o.remove(QStringLiteral("1"));
        m.insert(QStringLiteral("origins"), o);
        QVariantList absent = m.value(QStringLiteral("absent")).toList();
        absent.removeAll(QVariant(1));
        m.insert(QStringLiteral("absent"), absent);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(QJsonObject::fromVariantMap(m)).toJson());
    }
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    QVERIFY(waitIdle(d, p.id));
    const mx::TorrentSnapshot before = d.snap(p.id);
    d.be->dropFiles(p.id, {1});
    const Answer a = playEngine(d, p, before.dropSerial, 30000);
    QVERIFY(a.got);   // answered: nothing now
    QVERIFY(a.released.isEmpty());
    QVERIFY(QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));
    QCOMPARE(d.snap(p.id).have, before.have);
    QVERIFY(!QFileInfo::exists(sidecar(p)));
    QVERIFY(!record(p).contains(QStringLiteral("drop")));
}


// another program holds b open while it is to be deleted (Windows: without sharing the delete, as most programs open a
// file; on Linux and macOS an open file can be deleted, there it goes as usual). The engine cannot delete it and says
// so (dropFilesDone(false)): b stays as it is, the pieces a shares with it are written back, nothing of b is claimed,
// no sidecar or note is left, and the torrent goes on
void TstBtDrop::heldByAnotherProgram()
{
    const Pack p = makePack(QStringLiteral("drop5"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    d.ctl->addPeer(p.id, s->endpoint());
    QVERIFY(waitIdle(d, p.id));
    const mx::TorrentSnapshot before = d.snap(p.id);
    const QString b = p.file(p.dl, QStringLiteral("b.bin"));
    const QByteArray bBytes = [&] { QFile f(b); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }();
    QFile other(b);   // the other program
    QVERIFY(other.open(QIODevice::ReadOnly));
    d.be->dropFiles(p.id, {1});
    QVERIFY(waitFor([&] { return d.snap(p.id).dropSerial > before.dropSerial; }, 30000));
    const mx::TorrentSnapshot rel = d.snap(p.id);
    QCOMPARE(rel.dropReleased, QList<int>{1});
    const bool removed = QFile::remove(b);   // the engine's delete (removeIfProven fails the same way on Windows)
    qInfo("the delete while another program holds the file: %s", removed ? "done" : "refused");
#ifdef Q_OS_WIN
    QVERIFY2(!removed, "Windows deleted a file another program holds open");
#else
    QVERIFY(removed);
#endif
    d.be->dropFilesDone(p.id, removed);
    QVERIFY2(waitIdle(d, p.id, 60000), "the drop ended");
    other.close();
    const mx::TorrentSnapshot after = d.snap(p.id);
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("a.bin"))), sha1File(p.file(p.src, QStringLiteral("a.bin"))));
    const auto [a0, a1] = piecesOf(after, 0);
    const auto [b0, b1] = piecesOf(after, 1);
    for (int q = a0; q <= a1; ++q) QVERIFY2(after.have.testBit(q), qPrintable(QStringLiteral("piece %1 of a").arg(q)));
    // gone: none of b's own pieces is claimed. Kept (Windows: it could not be set aside while libtorrent came back, so the
    // whole torrent was checked after the delete, the safe way): the check found b as it was, its pieces are had again
    for (int q = a1 + 1; q < b1; ++q)
        QVERIFY2(after.have.testBit(q) == !removed, qPrintable(QStringLiteral("piece %1 of b: had %2").arg(q).arg(after.have.testBit(q))));
    QCOMPARE(after.checksDone > before.checksDone, !removed);
    QCOMPARE(b0, a1);
    QVERIFY(!QFileInfo::exists(sidecar(p)));
    QVERIFY(!record(p).contains(QStringLiteral("drop")));
    if (!removed) {   // b as the other program saw it
        QFile f(b);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), bBytes);
    }
    QVERIFY(waitFor([&] { return d.snap(p.id).peers + d.snap(p.id).seeds > 0; }, 20000));
}


int main(int argc, char **argv)
{
    if (argc >= 4 && std::strcmp(argv[1], "--child") == 0) {
        QCoreApplication app(argc, argv);
        mx::registerMetaTypes();
        return runChild(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]));
    }
    QCoreApplication app(argc, argv);
    TstBtDrop tc;
    return QTest::qExec(&tc, argc, argv);
}


// [frag-611] a file is set aside under a hidden name while libtorrent comes back; meanwhile somebody makes a new file under
// its name (the seam MX_TEST_DROP_NAME_TAKEN writes it right before the put back). The file that goes is not put back
// over it: it stays where it is, the engine is told that place (TorrentFileContent::at) and decides it there; the new
// file under the name is never touched; nothing is left under the hidden name when the engine took it; the record keeps
// the place until the engine answered
void TstBtDrop::nameTaken()
{
    const Pack p = makePack(QStringLiteral("drop-taken"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    qputenv("MX_TEST_DROP_NAME_TAKEN", "1");
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    d.ctl->addPeer(p.id, s->endpoint());
    QVERIFY(waitIdle(d, p.id));
    const mx::TorrentSnapshot before = d.snap(p.id);
    const QString b = p.file(p.dl, QStringLiteral("b.bin"));
    const mx::FileIdentity bId = mx::fileIdentityOf(b);
    const auto readAll = [](const QString &path) { QFile f(path); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); };
    d.be->dropFiles(p.id, {1});
    const bool got = waitFor([&] { return d.snap(p.id).dropSerial > before.dropSerial; }, 30000);
    qunsetenv("MX_TEST_DROP_NAME_TAKEN");
    QVERIFY(got);
    const mx::TorrentSnapshot rel = d.snap(p.id);
    QCOMPARE(rel.dropReleased, QList<int>{1});
    QString at;
    for (const mx::TorrentFileContent &c : rel.dropContent)
        if (c.index == 1) at = c.at;
    qInfo("b is at %s", qPrintable(QFileInfo(at).fileName()));
    QVERIFY2(!at.isEmpty() && QFileInfo(at).fileName().startsWith(QLatin1Char('.')) && QFileInfo(at).fileName().contains(QStringLiteral(".octomx-")),
             "the place of b set aside is not told");
    QVERIFY2(mx::fileIdentityOf(at).sameFile(bId), "the file at the place told is not b");
    QCOMPARE(readAll(b), QByteArray("the user's new file"));
    QVERIFY2(record(p).value(QStringLiteral("drop")).toMap().value(QStringLiteral("content")).toList().value(0).toMap().value(QStringLiteral("at")).toString() == at,
             "the record does not keep the place");
    // the engine: b goes from where it is
    QVERIFY(QFile::remove(at));
    d.be->dropFilesDone(p.id, true);
    QVERIFY2(waitIdle(d, p.id, 60000), "the drop ended");
    QCOMPARE(readAll(b), QByteArray("the user's new file"));
    const QStringList left = QDir(QFileInfo(b).absolutePath()).entryList(QDir::Files | QDir::Hidden);
    for (const QString &n : left) QVERIFY2(!n.contains(QStringLiteral(".octomx-")), qPrintable(QStringLiteral("left: ") + n));
    QVERIFY(!record(p).contains(QStringLiteral("drop")));
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("a.bin"))), sha1File(p.file(p.src, QStringLiteral("a.bin"))));
}

// [frag-611] b's name is so long (240 characters) that its aside name (".<name>.octomx-<mark8>", 257) does not fit a
// file system's limit of 255: the rename fails, and the safe way follows (b is released as it is, the whole torrent is
// checked after the delete); nothing is left under another name
void TstBtDrop::longName()
{
    QString bName = QStringLiteral("b Sample Show long ");   // after "a.bin" and before "c.bin": file 1 of the torrent
    while (bName.size() < 236) bName += QLatin1Char('x');
    bName += QStringLiteral(".bin");
    QCOMPARE(bName.size(), 240);
    const Pack p = makePack(QStringLiteral("drop-long"), bName);
    QCOMPARE(QString::fromStdString(std::string(lt::load_torrent_buffer(lt::span<const char>(p.tor.constData(), p.tor.size())).ti->layout().file_name(lt::file_index_t(1)))),
             bName);
    QVERIFY2(QFileInfo::exists(p.file(p.src, bName)), "this file system does not take a name of 240 characters");
    {   // a file system that takes the aside name (257 characters) too: nothing to test here
        QFile probe(p.file(p.src, QLatin1Char('.') + bName + QStringLiteral(".octomx-12345678")));
        if (probe.open(QIODevice::WriteOnly)) {
            probe.remove();
            QSKIP("this file system takes a name of 257 characters");
        }
    }
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    d.ctl->addPeer(p.id, s->endpoint());
    QVERIFY(waitIdle(d, p.id));
    const mx::TorrentSnapshot before = d.snap(p.id);
    const QString b = p.file(p.dl, bName);
    QVERIFY(QFileInfo::exists(b));
    d.be->dropFiles(p.id, {1});
    QVERIFY(waitFor([&] { return d.snap(p.id).dropSerial > before.dropSerial; }, 30000));
    const mx::TorrentSnapshot rel = d.snap(p.id);
    QCOMPARE(rel.dropReleased, QList<int>{1});
    QVERIFY2(QFileInfo::exists(b), "b is not under its name at the release");
    QVERIFY2(record(p).value(QStringLiteral("drop")).toMap().value(QStringLiteral("check")).toBool(), "no check of the whole torrent is noted");
    QVERIFY(QFile::remove(b));   // the engine's delete
    d.be->dropFilesDone(p.id, true);
    QVERIFY2(waitIdle(d, p.id, 60000), "the drop ended");
    const mx::TorrentSnapshot after = d.snap(p.id);
    QVERIFY2(after.checksDone > before.checksDone, "the whole torrent was not checked");
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("a.bin"))), sha1File(p.file(p.src, QStringLiteral("a.bin"))));
    const auto [a0, a1] = piecesOf(after, 0);
    for (int q = a0; q <= a1; ++q) QVERIFY2(after.have.testBit(q), qPrintable(QStringLiteral("piece %1 of a").arg(q)));
    for (const QString &n : QDir(QFileInfo(b).absolutePath()).entryList(QDir::Files | QDir::Hidden))
        QVERIFY2(!n.contains(QStringLiteral(".octomx-")), qPrintable(QStringLiteral("left: ") + n.left(40)));
    QVERIFY(!QFileInfo::exists(b));
    QVERIFY(!record(p).contains(QStringLiteral("drop")));
}

// [frag-611] review D1: a kill while b is aside; before the next start a file of the user's at b's name (the user put a
// copy there). b's data is b (its hidden name) and stays the drop's: decided where it is; the engine keeps it here, so it
// gets a free name of its own beside the user's file. Nothing is written into the user's file by OctoMX (the piece a
// shares with b is fetched again, not written back); the add says that libtorrent itself may write into it
void TstBtDrop::putBackBlockedAtStart()
{
    const Pack p = makePack(QStringLiteral("rv-putback"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    QVERIFY(crashChild(p, 4));
    QCOMPARE(asideFiles(p).size(), 1);
    const QString hidden = asidePath(p);
    const mx::FileIdentity bId = mx::fileIdentityOf(hidden);
    const QString b = p.file(p.dl, QStringLiteral("b.bin"));
    makeFile(b, 9 * kPiece + 777, 99);   // the user's own, same size, other bytes
    const QByteArray mine = sha1File(b);
    // no peer at this start: nothing is fetched. With one, libtorrent would fetch the piece a shares with b and write b's
    // part of it into the file it finds at b's name (its own rule for any file it finds there, said in the log at the add)
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    const Answer a = playEngineKeep(d, p, 0, 60000);
    QVERIFY2(a.got, "no answer");
    QCOMPARE(a.released, QList<int>{1});
    QVERIFY(waitIdle(d, p.id, 90000));
    QTest::qWait(1000);
    qInfo() << "aside now:" << asideFiles(p) << "noted:" << asideNote(p).size() << "drop note:" << record(p).contains(QStringLiteral("drop"));
    QVERIFY2(sha1File(b) == mine, "the user's file at b's name was written into");
    QVERIFY2(asideFiles(p).isEmpty(), "b is left under its hidden name");
    const QString kept = p.file(p.dl, QStringLiteral("b (2).bin"));
    QVERIFY2(mx::fileIdentityOf(kept).sameFile(bId), "b, kept, is not under a free name beside the user's file");
    QVERIFY(!record(p).contains(QStringLiteral("drop")));
}

// [frag-611] review D2: a kill while b is aside; the drive (here: the download folder) is away at the next start, back
// later in the same run: the drop waits (its note and b's entry stay), then it is taken up and ends
void TstBtDrop::driveAwayAtStart()
{
    const Pack p = makePack(QStringLiteral("rv-away"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    QVERIFY(crashChild(p, 4));
    QCOMPARE(asideFiles(p).size(), 1);
    const QString away = p.root + QStringLiteral("/dl-away");
    QVERIFY(QDir().rename(p.dl, away));
    {
        Node d(p.dProfile);
        d.create();
        QVERIFY(d.start());
        QTest::qWait(6000);
        qInfo() << "drive away: drop note" << record(p).contains(QStringLiteral("drop")) << "aside noted" << asideNote(p).size();
        QVERIFY2(asideNote(p).size() == 1, "b's entry is gone while its folder is away");
        d.destroy();
    }
    QVERIFY(QDir().rename(away, p.dl));
    // away at the start, back while it runs
    QVERIFY(QDir().rename(p.dl, away));
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    QTest::qWait(4000);
    QVERIFY2(asideNote(p).size() == 1, "b's entry is gone while its folder is away");
    QVERIFY(QDir().rename(away, p.dl));
    const Answer a = playEngine(d, p, d.snap(p.id).dropSerial, 30000);
    qInfo() << "answer with the drive back:" << a.got << a.released;
    QVERIFY2(a.got && a.released == QList<int>{1}, "b not released when its folder is back");
    QVERIFY(waitIdle(d, p.id, 60000));
    QVERIFY(waitFor([&] { return !record(p).contains(QStringLiteral("drop")); }, 30000));
    QVERIFY2(asideFiles(p).isEmpty(), "an aside file left");
    QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));
}

// [frag-611] review D4: the row is removed (files kept) right while b is aside: b under its name again
void TstBtDrop::removedWhileAside()
{
    qputenv("MX_TEST_DROP_HOLD_ASIDE_MS", "1500");   // the files stay aside 1.5 s
    const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_DROP_HOLD_ASIDE_MS"); });
    const Pack p = makePack(QStringLiteral("rv-removed"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    Node d(p.dProfile);
    QVERIFY(startDownloader(d, *s, p));
    const QByteArray bBefore = sha1File(p.file(p.dl, QStringLiteral("b.bin")));
    d.be->dropFiles(p.id, {1});
    QVERIFY2(whenAside(p, 30000, [&] { d.be->removeTorrent(p.id, false); }), "b was never aside");
    QVERIFY(waitFor([&] { return !d.be->torrents().contains(p.id); }, 20000));
    QVERIFY2(waitFor([&] { return asideFiles(p).isEmpty(); }, 15000), "b is left under the aside name with nothing that knows it");
    QTest::qWait(1000);
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("b.bin"))), bBefore);
    QVERIFY(!QFileInfo::exists(sidecar(p)));
}

// [frag-611] review D4: removed with its files right while b is aside: nothing of it is left
void TstBtDrop::removedWithDeleteWhileAside()
{
    qputenv("MX_TEST_DROP_HOLD_ASIDE_MS", "1500");   // the files stay aside 1.5 s
    const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_DROP_HOLD_ASIDE_MS"); });
    const Pack p = makePack(QStringLiteral("rv-removed-del"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    Node d(p.dProfile);
    QVERIFY(startDownloader(d, *s, p));
    d.be->dropFiles(p.id, {1});
    // back in the session, b not yet put back (the files stay aside 1.5 s)
    QVERIFY2(whenAside(p, 30000, [&] { QTest::qWait(500); d.be->removeTorrent(p.id, true); }), "b was never aside");
    QVERIFY(waitFor([&] { return !d.be->torrents().contains(p.id); }, 20000));
    QVERIFY2(waitFor([&] { return asideFiles(p).isEmpty() && !QFileInfo::exists(p.file(p.dl, QStringLiteral("a.bin"))); }, 15000), "files left");
    const QStringList left = QDir(p.dl + QLatin1Char('/') + kTop).entryList(QDir::Files | QDir::Hidden);
    qInfo() << "left:" << left;
    QVERIFY2(asideFiles(p).isEmpty(), "b is left under the aside name");
    QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));
    QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("a.bin"))));
}

// [frag-611] review D4: a kill while b is aside, then at the next start the row is removed (files kept) at once
void TstBtDrop::removedAtStartWhileAside()
{
    qputenv("MX_TEST_DROP_HOLD_ASIDE_MS", "1500");   // the files stay aside 1.5 s after the start
    const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_DROP_HOLD_ASIDE_MS"); });
    const Pack p = makePack(QStringLiteral("rv-removed2"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    QVERIFY(crashChild(p, 4));
    QCOMPARE(asideFiles(p).size(), 1);
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    d.be->removeTorrent(p.id, false);
    QVERIFY(waitFor([&] { return !d.be->torrents().contains(p.id); }, 20000));
    QVERIFY2(waitFor([&] { return asideFiles(p).isEmpty(); }, 15000), "b is left under the aside name with nothing that knows it");
    QTest::qWait(1000);
    QVERIFY(QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));
}

// [frag-611] review D4: b is ticked again right while it is aside: the wish after the put back, b whole on the disk
void TstBtDrop::tickedWhileAside()
{
    qputenv("MX_TEST_DROP_HOLD_ASIDE_MS", "1500");   // the files stay aside 1.5 s
    const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_DROP_HOLD_ASIDE_MS"); });
    const Pack p = makePack(QStringLiteral("rv-tick"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    Node d(p.dProfile);
    QVERIFY(startDownloader(d, *s, p));
    const mx::TorrentSnapshot before = d.snap(p.id);
    d.be->dropFiles(p.id, {1});
    // back in the session, b not yet put back (the files stay aside 1.5 s)
    QVERIFY2(whenAside(p, 30000, [&] { QTest::qWait(500); d.be->setWantedFiles(p.id, {0, 1, 2}); }), "b was never aside");
    const Answer a = playEngineKeep(d, p, before.dropSerial, 30000);   // the engine: wanted again, it stays
    qInfo() << "answer" << a.got << a.released;
    QVERIFY(waitIdle(d, p.id, 90000));
    const QString b = p.file(p.dl, QStringLiteral("b.bin"));
    const bool whole = waitFor([&] { return sha1File(b) == sha1File(p.file(p.src, QStringLiteral("b.bin"))); }, 30000);
    QVERIFY2(asideFiles(p).isEmpty(), "b's data left under the aside name");
    QVERIFY2(whole, "b, ticked again, is not whole on the disk");
    const QStringList files = QDir(p.dl + QLatin1Char('/') + kTop).entryList(QDir::Files | QDir::Hidden, QDir::Name);
    QCOMPARE(files, (QStringList{QStringLiteral("a.bin"), QStringLiteral("b.bin"), QStringLiteral("c.bin")}));
}

// [frag-611] review D4: a kill while b is aside, then at the next start b is ticked again at once
void TstBtDrop::tickedAtStartWhileAside()
{
    qputenv("MX_TEST_DROP_HOLD_ASIDE_MS", "1500");   // the files stay aside 1.5 s after the start
    const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_DROP_HOLD_ASIDE_MS"); });
    const Pack p = makePack(QStringLiteral("rv-tick2"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    QVERIFY(crashChild(p, 4));
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    d.be->setWantedFiles(p.id, {0, 1, 2});
    d.ctl->addPeer(p.id, s->endpoint());
    const Answer a = playEngineKeep(d, p, 0, 30000);
    qInfo() << "answer" << a.got << a.released;
    waitIdle(d, p.id, 90000);
    const QString b = p.file(p.dl, QStringLiteral("b.bin"));
    const bool whole = waitFor([&] { return sha1File(b) == sha1File(p.file(p.src, QStringLiteral("b.bin"))); }, 30000);
    QVERIFY2(asideFiles(p).isEmpty(), "b's data left under the aside name");
    QVERIFY2(whole, "b, ticked again, is not whole on the disk");
    const QStringList files = QDir(p.dl + QLatin1Char('/') + kTop).entryList(QDir::Files | QDir::Hidden, QDir::Name);
    QCOMPARE(files, (QStringList{QStringLiteral("a.bin"), QStringLiteral("b.bin"), QStringLiteral("c.bin")}));
}

// [frag-611] review D4: a move to another folder asked while b is aside: after the drop (b gone), nothing left behind
void TstBtDrop::movedWhileAside()
{
    qputenv("MX_TEST_DROP_HOLD_ASIDE_MS", "1500");   // the files stay aside 1.5 s
    const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_DROP_HOLD_ASIDE_MS"); });
    const Pack p = makePack(QStringLiteral("rv-moved"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    Node d(p.dProfile);
    QVERIFY(startDownloader(d, *s, p));
    const mx::TorrentSnapshot before = d.snap(p.id);
    const QString to = p.root + QStringLiteral("/moved");
    QVERIFY(QDir().mkpath(to));
    d.be->dropFiles(p.id, {1});
    QVERIFY2(whenAside(p, 30000, [&] { d.be->moveStorage(p.id, to); }), "b was never aside");
    const Answer a = playEngine(d, p, before.dropSerial, 30000);
    QVERIFY(a.got);
    QCOMPARE(a.released, QList<int>{1});
    QVERIFY(waitIdle(d, p.id, 60000));
    QVERIFY2(waitFor([&] { return QFileInfo::exists(to + QLatin1Char('/') + kTop + QStringLiteral("/a.bin")); }, 30000), "not moved");
    QTest::qWait(2000);
    const QStringList oldLeft = QDir(p.dl + QLatin1Char('/') + kTop).entryList(QDir::Files | QDir::Hidden);
    const QStringList newLeft = QDir(to + QLatin1Char('/') + kTop).entryList(QDir::Files | QDir::Hidden);
    qInfo() << "old folder:" << oldLeft << "new folder:" << newLeft;
    QVERIFY2(oldLeft.isEmpty(), "files left in the old folder");
    QVERIFY(!newLeft.contains(QStringLiteral("b.bin")));
    for (const QString &n : newLeft) QVERIFY2(!n.contains(QStringLiteral(".octomx-")), qPrintable(n));
    QCOMPARE(sha1File(to + QLatin1Char('/') + kTop + QStringLiteral("/a.bin")), sha1File(p.file(p.src, QStringLiteral("a.bin"))));
}

// [frag-611] review D4: the program quits while b is aside: the next start takes the drop up and ends it
void TstBtDrop::quitWhileAside()
{
    qputenv("MX_TEST_DROP_HOLD_ASIDE_MS", "1500");   // the files stay aside 1.5 s
    const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_DROP_HOLD_ASIDE_MS"); });
    const Pack p = makePack(QStringLiteral("rv-quit"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    {
        Node d(p.dProfile);
        QVERIFY(startDownloader(d, *s, p));
        d.be->dropFiles(p.id, {1});
        QVERIFY2(whenAside(p, 30000, [&] { d.destroy(); }), "b was never aside");
    }
    qInfo() << "after the quit: aside" << asideFiles(p) << "noted" << asideNote(p).size();
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    d.ctl->addPeer(p.id, s->endpoint());
    const Answer a = playEngine(d, p, 0, 30000);
    QVERIFY(a.got);
    QCOMPARE(a.released, QList<int>{1});
    QVERIFY(waitIdle(d, p.id, 60000));
    QVERIFY(waitFor([&] { return !record(p).contains(QStringLiteral("drop")); }, 30000));
    QVERIFY2(asideFiles(p).isEmpty(), "b left under the aside name");
    QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("a.bin"))), sha1File(p.file(p.src, QStringLiteral("a.bin"))));
    // the neighbours the pieces were written back into keep their origins (D6)
    const QVariantMap o = record(p).value(QStringLiteral("origins")).toMap();
    QVERIFY2(o.contains(QStringLiteral("0")) && o.contains(QStringLiteral("2")), qPrintable(QStringLiteral("origins left: ") + o.keys().join(u' ')));
}

// [frag-611] review D3: the sidecar damaged on the disk before its pieces are written back (a kill after the delete), no
// seed at the start: the complete file a, which shares the piece, stays whole (nothing written, the safe way)
void TstBtDrop::damagedSidecar()
{
    const Pack p = makePack(QStringLiteral("rv-sidecar"));
    {
        std::unique_ptr<Node> sp;
        Node *s = startSeeder(sp, p);
        QVERIFY(s);
        downloadAB(*s, p);
        if (QTest::currentTestFailed()) return;
        QVERIFY(crashChild(p, 5));
    }   // the seeder is gone
    QVERIFY(QFileInfo::exists(sidecar(p)));
    writeInto(sidecar(p), QByteArray(64, char(0x7e)), 10);
    const QByteArray aWhole = sha1File(p.file(p.src, QStringLiteral("a.bin")));
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("a.bin"))), aWhole);
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    playEngine(d, p, 0, 30000);
    QVERIFY(waitIdle(d, p.id, 90000));
    QTest::qWait(1000);
    QVERIFY2(sha1File(p.file(p.dl, QStringLiteral("a.bin"))) == aWhole, "the complete file a was written with the damaged bytes of the sidecar");
    QVERIFY(!record(p).contains(QStringLiteral("drop")));
}

// [frag-611] review D5: somebody writes into b while it is aside: b is not taken as libtorrent's any more
void TstBtDrop::writtenWhileAside()
{
    qputenv("MX_TEST_DROP_HOLD_ASIDE_MS", "1500");   // the files stay aside 1.5 s
    const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_DROP_HOLD_ASIDE_MS"); });
    const Pack p = makePack(QStringLiteral("rv-written"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    Node d(p.dProfile);
    QVERIFY(startDownloader(d, *s, p));
    const mx::TorrentSnapshot before = d.snap(p.id);
    d.be->dropFiles(p.id, {1});
    QVERIFY2(whenAside(p, 30000, [&] { QThread::msleep(20); writeInto(asidePath(p), "somebody else's bytes"); }), "b was never aside");
    QVERIFY(waitFor([&] { return d.snap(p.id).dropSerial > before.dropSerial; }, 30000));
    QVariantMap origin;
    contentAt(d.snap(p.id), 1, &origin);
    QVERIFY2(origin.isEmpty(), "b, written by somebody else while aside, is still taken as libtorrent's");
    d.be->dropFilesDone(p.id, false);
    QVERIFY(waitIdle(d, p.id, 60000));
}

// [frag-611] review D5: a kill while b is aside; somebody writes into it before the next start
void TstBtDrop::writtenAtStartWhileAside()
{
    const Pack p = makePack(QStringLiteral("rv-written2"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    QVERIFY(crashChild(p, 4));
    QCOMPARE(asideFiles(p).size(), 1);
    QTest::qWait(20);
    writeInto(asidePath(p), "somebody else's bytes");
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    QVERIFY(waitFor([&] { return d.snap(p.id).dropSerial > 0; }, 30000));
    QVariantMap origin;
    contentAt(d.snap(p.id), 1, &origin);
    QVERIFY2(origin.isEmpty(), "b, written by somebody else while aside, is still taken as libtorrent's");
    d.be->dropFilesDone(p.id, false);
    QVERIFY(waitIdle(d, p.id, 60000));
}

// [frag-611] review D6: the piece b shares with c (wanted, not complete, nothing comes for it) is written back into c:
// that write is OctoMX's own, c keeps its origin with the change time of that write
void TstBtDrop::neighbourKeepsOrigin()
{
    const Pack p = makePack(QStringLiteral("rv-neighbour"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    Node d(p.dProfile);
    QVERIFY(startDownloader(d, *s, p));
    QVERIFY2(record(p).value(QStringLiteral("origins")).toMap().contains(QStringLiteral("2")), "c has no origin before");
    const mx::TorrentSnapshot before = d.snap(p.id);
    d.be->dropFiles(p.id, {1});
    const Answer a = playEngine(d, p, before.dropSerial, 30000);
    QVERIFY(a.got);
    QVERIFY(waitIdle(d, p.id, 60000));
    QTest::qWait(3000);   // looks of the files meanwhile
    const QVariantMap o = record(p).value(QStringLiteral("origins")).toMap();
    QVERIFY2(o.contains(QStringLiteral("2")), "c lost its origin");
    const qint64 noted = o.value(QStringLiteral("2")).toMap().value(QStringLiteral("changed")).toString().toLongLong();
    const qint64 now = mx::fileIdentityOf(p.file(p.dl, QStringLiteral("c.bin"))).changed;
    qInfo("c: noted %lld, now %lld", noted, now);
    QVERIFY2(noted == now, "the write back into c is not noted as OctoMX's own");
}

// [frag-611] the review of 385e34e: b only partly received (whole pieces and blocks of a piece not had yet), dropped,
// its name taken (at the next start after a kill while it was aside, or by the seam right before the put back), the
// engine keeps it. It stays under its hidden name: a visible free name ("b (2).bin") would let the library hash and
// offer an incomplete file. OctoMX writes nothing into the user's file, the drop ends, and a scan of the folder with every type and
// hidden files shared does not list it
void TstBtDrop::partialNameTaken_data()
{
    QTest::addColumn<bool>("atStart");
    QTest::newRow("atStart") << true;
    QTest::newRow("seam") << false;
}

void TstBtDrop::partialNameTaken()
{
    QFETCH(bool, atStart);
    const Pack p = makePack(atStart ? QStringLiteral("drop-partial-start") : QStringLiteral("drop-partial-seam"));
    QVERIFY(QFile::remove(p.file(p.seedDir, QStringLiteral("c.bin"))));   // the seeder never has c: the download runs on
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    const QString b = p.file(p.dl, QStringLiteral("b.bin"));
    const QByteArray src = [&] { QFile f(p.file(p.src, QStringLiteral("b.bin"))); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }();
    // a first and whole: the piece a shares with b is had before the drop, so nothing of it is fetched afterwards (a
    // piece fetched for a neighbour writes its share into the file under b's name, as libtorrent does for any file it
    // finds there; the status file's D1). Then b at 16 kB/s, held at once (100 B/s) when it has a whole piece of its own
    // and the first block of a piece it does not have is on the disk (sparse: what was not written reads as zeros)
    auto d = std::make_unique<Node>(p.dProfile, /*limitLan*/ true);
    d->create();
    QVERIFY(d->start());
    d->ctl->setRateLimits(16 * 1024, 0);
    QString err;
    QCOMPARE(d->be->addTorrent(QString(), p.tor, p.dl, false, {0}, &err), p.id);
    d->ctl->addPeer(p.id, s->endpoint());
    QVERIFY2(waitFor([&] { const mx::TorrentSnapshot x = d->snap(p.id); return x.files.size() > 1 && x.files.value(0).done == x.files.value(0).size; }, 90000), "a did not complete");
    d->be->setWantedFiles(p.id, {0, 1});
    const qint64 bOff = 3 * kPiece + 5000, bSize = 9 * kPiece + 777;
    QString seen;
    const auto partial = [&] {
        const mx::TorrentSnapshot x = d->snap(p.id);
        seen.clear();
        for (int q = 0; q < x.have.size(); ++q) seen += x.have.testBit(q) ? QLatin1Char('1') : QLatin1Char('0');
        seen += QStringLiteral(" b done %1").arg(x.files.value(1).done);
        const int b0 = int(bOff / kPiece), b1 = int((bOff + bSize - 1) / kPiece);
        bool whole = false, block = false;
        QFile f(b);
        if (!f.open(QIODevice::ReadOnly)) return false;
        for (int q = b0 + 1; q < b1; ++q) {   // the pieces inside b
            if (x.have.testBit(q)) {
                whole = true;
                continue;
            }
            const qint64 at = qint64(q) * kPiece - bOff;
            if (f.seek(at) && f.read(16 * 1024) == src.mid(at, 16 * 1024)) block = true;
        }
        return whole && block;
    };
    QVERIFY2(waitFor(partial, 90000), qPrintable(QStringLiteral("b has no whole piece and no block of another one: ") + seen));
    d->ctl->setRateLimits(100, 0);
    d->be->setWantedFiles(p.id, {0, 2});   // b unticked, c wanted (it never comes: the drop is one while it runs)
    QVERIFY2(waitFor([&] { return record(p).value(QStringLiteral("origins")).toMap().contains(QStringLiteral("1")); }, 20000), "b has no origin");
    QVERIFY(waitFor([&] { return d->snap(p.id).files.value(1).priority == 0; }, 10000));
    const mx::FileIdentity bId = mx::fileIdentityOf(b);
    QByteArray mine;
    mx::TorrentSnapshot rel;
    std::unique_ptr<Node> d2;
    if (atStart) {
        d.reset();   // a stop; then the drop in a child that is killed while b is aside
        QVERIFY(crashChild(p, 4));
        QCOMPARE(asideFiles(p).size(), 1);
        makeFile(b, bSize, 99);   // the user's own, under b's name
        mine = sha1File(b);
        d2 = std::make_unique<Node>(p.dProfile);
        d2->create();
        QVERIFY(d2->start());
        QVERIFY(waitFor([&] { return d2->snap(p.id).dropSerial > 0; }, 60000));
        rel = d2->snap(p.id);
    } else {
        qputenv("MX_TEST_DROP_NAME_TAKEN", "1");
        const qint64 serial = d->snap(p.id).dropSerial;
        d->be->dropFiles(p.id, {1});
        const bool got = waitFor([&] { return d->snap(p.id).dropSerial > serial; }, 30000);
        qunsetenv("MX_TEST_DROP_NAME_TAKEN");
        QVERIFY(got);
        mine = sha1File(b);
        rel = d->snap(p.id);
    }
    Node &n = atStart ? *d2 : *d;
    QCOMPARE(rel.dropReleased, QList<int>{1});
    qint64 verified = 0;
    int blocks = 0;
    QString at;
    for (const mx::TorrentFileContent &c : rel.dropContent)
        if (c.index == 1) {
            at = c.at;
            for (const mx::TorrentContentPart &cp : c.parts) {
                verified += cp.written ? 0 : cp.length;
                blocks += cp.written ? 1 : 0;
            }
        }
    qInfo("b: %lld of %lld bytes verified, %d parts in blocks, decided at %s", verified, bSize, blocks, qPrintable(QFileInfo(at).fileName()));
    QVERIFY2(verified >= kPiece && verified < bSize, "b is not partly had");
    QVERIFY2(!at.isEmpty() && mx::fileIdentityOf(at).sameFile(bId), "b is not decided where it is");
    n.be->dropFilesDone(p.id, false);   // the engine keeps it
    QVERIFY2(waitIdle(n, p.id, 60000), "the drop did not end");
    QVERIFY(waitFor([&] { return !record(p).contains(QStringLiteral("drop")); }, 20000));
    QTest::qWait(1000);
    const QString dir = p.dl + QLatin1Char('/') + kTop;
    const QStringList files = QDir(dir).entryList(QDir::Files | QDir::Hidden, QDir::Name);
    qInfo() << "folder:" << files;
    QVERIFY2(!QFileInfo::exists(p.file(p.dl, QStringLiteral("b (2).bin"))), "the incomplete b got a visible name");
    QCOMPARE(asideFiles(p).size(), 1);
    QVERIFY2(mx::fileIdentityOf(asidePath(p)).sameFile(bId), "the file under the hidden name is not b");
#ifdef MX_HAVE_CORE
    // the library: every type, hidden files too; a.bin is listed, b's data under its hidden name is not
    mx::SimpleSettings settings;
    settings.setValue(mx::keys::library::WatchFolders, false);
    settings.setValue(mx::keys::library::SharedTypes, mx::sharedTypeIds());
    settings.setValue(mx::keys::library::ShareUnlistedTypes, true);
    settings.setValue(mx::keys::library::ShareHidden, true);
    mx::Database db;
    QVERIFY(db.open(p.root + QStringLiteral("/library.db")));
    auto lib = std::make_unique<mx::Library>(&settings, &db);
    lib->addFolder(dir, true);
    lib->start();
    QVERIFY(lib->waitIdle(60000));
    QStringList shared;
    for (const mx::SharedFile &f : lib->sharedFiles()) shared << f.name;
    shared.sort();
    qInfo() << "shared:" << shared;
    QVERIFY2(shared.contains(QStringLiteral("a.bin")), "the scan did not run");
    for (const QString &f : std::as_const(shared))
        QVERIFY2(!f.contains(QStringLiteral(".octomx-")) && f != QLatin1String("b (2).bin"), qPrintable(QStringLiteral("shared: ") + f));
    lib.reset();
#endif
    // the user's file last. At the start the piece b shares with a, held for the drop and not written back into the taken
    // name, is fetched again for a, and libtorrent writes its share for b into the file it finds under b's name (its rule
    // for any file there; the README says so). Nothing beyond that share may change, nor the size
    if (atStart) {
        const QString ref = p.root + QStringLiteral("/ref.bin");
        makeFile(ref, bSize, 99);
        QCOMPARE(sha1File(ref), mine);
        QFile x(b), y(ref);
        QVERIFY(x.open(QIODevice::ReadOnly) && y.open(QIODevice::ReadOnly));
        const QByteArray bx = x.readAll(), by = y.readAll();
        const qint64 share = 4 * kPiece - bOff;
        QCOMPARE(bx.size(), by.size());
        QVERIFY2(bx.mid(share) == by.mid(share), "the user's file changed beyond the share of the piece fetched for a");
        return;
    }
    QCOMPARE(sha1File(b), mine);
}

// [drop-612] 1: a finished torrent asked to drop files of which none is on the disk (the shared piece of b went into the
// part file; a file deleted meanwhile) answers "nothing now" (a new dropSerial, nothing released). Before, it did not
// answer: the engine took the drop for open and asked nothing more for 10 minutes
void TstBtDrop::finishedNothingOnDisk()
{
    const Pack p = makePack(QStringLiteral("drop-none"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    QString err;
    QCOMPARE(d.be->addTorrent(QString(), p.tor, p.dl, false, {0}, &err), p.id);
    d.ctl->addPeer(p.id, s->endpoint());
    QVERIFY2(waitFor([&] { return d.snap(p.id).finished; }, 60000), "a downloaded");
    QVERIFY(waitIdle(d, p.id));
    QVERIFY(!QFileInfo::exists(p.file(p.dl, p.bName)));
    QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("c.bin"))));
    const mx::TorrentSnapshot before = d.snap(p.id);
    d.be->dropFiles(p.id, {1, 2});
    const Answer a = playEngine(d, p, before.dropSerial, 10000);
    QVERIFY2(a.got, "no answer");
    QVERIFY(a.released.isEmpty());
    QVERIFY(!d.snap(p.id).dropRunning);
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("a.bin"))), sha1File(p.file(p.src, QStringLiteral("a.bin"))));
}

// [drop-612] 3: a whole piece of b that came after the resume data the drop edits (blocks asked for before the holds,
// written before the torrent left the session; MX_TEST_DROP_LATE_PIECE leaves one out of that resume data's account) is
// on the disk with the torrent's bytes. The content the engine checks must account for it, or b stays for good ("data
// where the torrent has none"). The engine's own content rule decides here (engine::contentFits)
//   theTorrents: b goes; otherBytes: 16 other bytes in that piece on the disk (written after the resume data): the
//   piece adds nothing, b stays ("data where the torrent has none") and the drop ends with b as it is
//   handleGone [load-612]: otherBytes, and libtorrent has released the torrent that left when the rule looks at b (its
//   calls throw; MX_TEST_DROP_HANDLE_GONE): the drop goes on (seen once on a busy machine: no answer in 30 s, and the
//   torrent stayed out of the session)
void TstBtDrop::latePieceInContent_data()
{
    QTest::addColumn<int>("mode");
    QTest::newRow("theTorrents") << 1;
    QTest::newRow("otherBytes") << 2;
    QTest::newRow("handleGone") << 3;
}

void TstBtDrop::latePieceInContent()
{
#ifndef MX_HAVE_CORE
    QSKIP("needs the engine's content rule (mxcore)");
#else
    QFETCH(int, mode);
    const Pack p = makePack(QStringLiteral("drop-late%1").arg(mode));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    qputenv("MX_TEST_DROP_LATE_PIECE", QByteArray::number(qMin(mode, 2)));
    if (mode == 3) qputenv("MX_TEST_DROP_HANDLE_GONE", "1");
    const auto unset = qScopeGuard([] {
        qunsetenv("MX_TEST_DROP_LATE_PIECE");
        qunsetenv("MX_TEST_DROP_HANDLE_GONE");
    });
    Node d(p.dProfile);
    QVERIFY(startDownloader(d, *s, p));
    const QDateTime aTime = QFileInfo(p.file(p.dl, QStringLiteral("a.bin"))).lastModified();
    const mx::TorrentSnapshot before = d.snap(p.id);
    QVERIFY(!before.finished);
    d.be->dropFiles(p.id, {1});
    QVERIFY2(waitFor([&] { return d.snap(p.id).dropSerial > before.dropSerial; }, 30000), "no answer to the drop");
    const mx::TorrentSnapshot x = d.snap(p.id);
    QCOMPARE(x.dropReleased, QList<int>{1});
    const QString b = QDir(x.savePath).filePath(x.files.at(1).path);
    mx::engine::ContentRule rule;
    rule.maxSize = x.files.at(1).size;
    bool known = false;
    for (const mx::TorrentFileContent &c : x.dropContent)
        if (c.index == 1 && c.known) {
            known = true;
            for (const mx::TorrentContentPart &cp : c.parts) rule.parts << mx::engine::ContentPart{cp.offset, cp.length, cp.sha1, cp.bytes, cp.written};
            rule.origin = mx::FileIdentity::fromVariant(c.origin);
        }
    QVERIFY2(known, "no content of b");
    QFile f(b);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QString why;
    const bool fits = mx::engine::contentFits([&](qint64 at, char *buf, qint64 n) { return f.seek(at) && f.read(buf, n) == n; }, f.size(), rule,
                                              nullptr, &why);
    f.close();
    if (mode >= 2) {
        QVERIFY2(!fits, "b with other bytes in a piece would go");
        QCOMPARE(why, QStringLiteral("data where the torrent has none"));
        d.be->dropFilesDone(p.id, false);
        QVERIFY2(waitIdle(d, p.id, 60000), "the drop ended");
        QVERIFY(QFileInfo::exists(b));
        return;
    }
    QVERIFY2(fits, qPrintable(QStringLiteral("b would stay: ") + why));
    QVERIFY(QFile::remove(b));
    d.be->dropFilesDone(p.id, true);
    checkDropped(d, p, aTime, before.checksDone, 0);
#endif
}

// [drop3-612] the piece b shares with a, completed by libtorrent after the edges were read (blocks asked for before the
// holds; MX_TEST_DROP_LATE_EDGE takes it for one not had then): the torrent that comes back cannot check it (b is set
// aside), and it was fetched again from a source that may not come back for a long time (engine_widen_files
// untickedFragmentsGo(late): 14649 bytes of a wanted file missing for 120 s, "Finding sources"). Here no source is left
// when the drop runs: a is whole again from the drop alone
void TstBtDrop::lateEdgeWrittenBack()
{
    const Pack p = makePack(QStringLiteral("drop-lateedge"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    qputenv("MX_TEST_DROP_LATE_EDGE", "1");
    const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_DROP_LATE_EDGE"); });
    Node d(p.dProfile);
    QVERIFY(startDownloader(d, *s, p));
    const mx::TorrentSnapshot before = d.snap(p.id);
    QCOMPARE(before.files.at(0).done, before.files.at(0).size);
    sp.reset();   // the only source is gone
    d.be->dropFiles(p.id, {1});
    const Answer a = playEngine(d, p, before.dropSerial);
    QVERIFY2(a.got, "no answer to the drop");
    QCOMPARE(a.released, QList<int>{1});
    QVERIFY2(waitIdle(d, p.id, 60000), "the drop ended");
    const bool whole = waitFor([&] {
        const mx::TorrentSnapshot x = d.snap(p.id);
        return x.files.at(0).done == x.files.at(0).size && x.state != mx::TransferState::Verifying;
    }, 30000);
    if (!whole) dump(d, p.id, "d");
    QVERIFY2(whole, "a is not whole after the drop without a source");
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("a.bin"))), sha1File(p.file(p.src, QStringLiteral("a.bin"))));
    QVERIFY(!QFileInfo::exists(p.file(p.dl, p.bName)));
}

// [drop-612] an HTTP tracker on 127.0.0.1 that answers a "stopped" only after holdStopMs, and notes when each ask came and
// when it was answered (ms of its own clock)
namespace {
class SlowStopTracker : public QTcpServer {
public:
    struct Ask { QString event; qint64 left = -1, cameMs = -1, answeredMs = -1; };
    QList<Ask> asks;
    int holdStopMs = 700;
    QElapsedTimer clock;
    SlowStopTracker()
    {
        clock.start();
        listen(QHostAddress::LocalHost);
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = nextPendingConnection()) {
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
                    a.left = arg("left").toLongLong();
                    a.cameMs = clock.elapsed();
                    const int i = int(asks.size());
                    asks << a;
                    QPointer<QTcpSocket> ps(s);
                    QTimer::singleShot(a.event == QLatin1String("stopped") ? holdStopMs : 0, this, [this, ps, i] {
                        if (!ps) return;
                        const QByteArray body = "d8:intervali1800e5:peers0:e";
                        ps->write("HTTP/1.0 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                        ps->disconnectFromHost();
                        asks[i].answeredMs = clock.elapsed();
                    });
                });
            }
        });
    }
    QString url() const { return QStringLiteral("http://127.0.0.1:%1/announce").arg(serverPort()); }
    QString text() const
    {
        QStringList o;
        for (const Ask &a : asks)
            o << QStringLiteral("[%1 left %2 came %3 answered %4]").arg(a.event.isEmpty() ? QStringLiteral("-") : a.event).arg(a.left).arg(a.cameMs).arg(a.answeredMs);
        return o.join(QLatin1Char(' '));
    }
};
} // namespace

// [drop-612] 4: a drop while it runs takes the torrent out of the session and back. Its tracker must have handled the
// "stopped" before the "started" of the torrent that came back reaches it: a tracker that keys peers by address and port
// would drop us on a late "stopped" until the next announce (often 30 minutes). Here the tracker answers a "stopped"
// 700 ms late; the "started" must come after that answer. slowStop: the tracker answers 1500 ms late, after libtorrent's
// time limit for a stop (1 s): the "started" comes 2 s after the stop or later (the tracker may still take the stop).
// lateStop [drop3-612]: slowStop, and the pause leaves 600 ms after the drop asked for it (MX_TEST_DROP_PAUSE_LATE; a busy
// machine: in a full run the start came 1.6 s after the stop, the 2 s were counted from the ask)
void TstBtDrop::trackerStopBeforeStart_data()
{
    QTest::addColumn<int>("holdStopMs");
    QTest::addColumn<int>("pauseLateMs");
    QTest::newRow("answered") << 700 << 0;
    QTest::newRow("slowStop") << 1500 << 0;
    QTest::newRow("lateStop") << 1500 << 600;
}

void TstBtDrop::trackerStopBeforeStart()
{
    QFETCH(int, holdStopMs);
    QFETCH(int, pauseLateMs);
    SlowStopTracker tracker;
    tracker.holdStopMs = holdStopMs;
    QVERIFY(tracker.isListening());
    Pack p = makePack(QStringLiteral("drop-tracker%1").arg(holdStopMs));
    {
        lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(p.src + QLatin1Char('/') + kTop).toStdString()), kPiece, lt::create_torrent::v1_only);
        lt::set_piece_hashes(ct, QDir::toNativeSeparators(p.src).toStdString());
        ct.add_tracker(tracker.url().toStdString());
        std::vector<char> out;
        lt::bencode(std::back_inserter(out), ct.generate());
        p.tor = QByteArray(out.data(), int(out.size()));
        QCOMPARE(infoHashOf(p.tor), p.id);
    }
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    downloadAB(*s, p);
    if (QTest::currentTestFailed()) return;
    const int asked = int(tracker.asks.size());
    Node d(p.dProfile);
    QVERIFY(startDownloader(d, *s, p));
    QVERIFY2(waitFor([&] {
        for (int i = asked; i < tracker.asks.size(); ++i)
            if (tracker.asks.at(i).left > 0 && tracker.asks.at(i).event == QLatin1String("started")) return true;
        return false;
    }, 30000), qPrintable(QStringLiteral("the tracker did not hear the start: ") + tracker.text()));
    // [load-612] libtorrent has the tracker's answer to a start (start_sent; after a check at the start it sends one
    // again): the drop waits for the stop of a start that was answered
    QVERIFY2(waitFor([&] {
        const mx::TorrentDiag dg = d.be->torrentDiagnostics(p.id);
        return !dg.trackers.isEmpty() && dg.trackers.first().working && !dg.trackers.first().updating;
    }, 30000), "the start was not answered");
    // [load-612] the asks are told apart by when the worker said it began the drop and paused the torrent for it (before,
    // by the asks counted 500 ms after the start was heard: on a busy machine libtorrent's second start after the check at
    // the start came later and was taken for the start of the torrent that came back, "the start came first")
    g_dropAt = -1;
    g_pausedAt = -1;
    g_markClock = &tracker.clock;
    const auto unmark = qScopeGuard([] { g_markClock = nullptr; });
    const mx::TorrentSnapshot x = d.snap(p.id);
    if (pauseLateMs > 0) qputenv("MX_TEST_DROP_PAUSE_LATE", QByteArray::number(pauseLateMs));
    const auto unlate = qScopeGuard([] { qunsetenv("MX_TEST_DROP_PAUSE_LATE"); });
    d.be->dropFiles(p.id, {1});
    const Answer a = playEngine(d, p, x.dropSerial, 30000);
    QVERIFY(a.got);
    QCOMPARE(a.released, QList<int>{1});
    // the stop of the torrent that leaves: the first after the drop began; the start of the one that comes back: the first
    // after the pause (libtorrent sends no start for a tracker that has answered one until the torrent stops announcing)
    int stopped = -1, started = -1;
    const bool both = waitFor([&] {
        const qint64 dropAt = g_dropAt, pausedAt = g_pausedAt;
        if (dropAt >= 0 && pausedAt < 0 && !d.snap(p.id).dropRunning) return true;   // no stop to wait for (below)
        if (dropAt < 0 || pausedAt < 0) return false;
        for (int i = 0; i < tracker.asks.size(); ++i) {
            const SlowStopTracker::Ask &k = tracker.asks.at(i);
            if (k.left <= 0) continue;   // the seeder's
            if (stopped < 0 && k.event == QLatin1String("stopped") && k.cameMs >= dropAt) stopped = i;
            else if (started < 0 && k.event == QLatin1String("started") && k.cameMs > pausedAt) started = i;
        }
        return stopped >= 0 && started >= 0 && (holdStopMs > 1000 || tracker.asks.at(stopped).answeredMs >= 0);
    }, 30000);
    qInfo("tracker: %s; the drop began at %lld, paused at %lld", qPrintable(tracker.text()), qint64(g_dropAt), qint64(g_pausedAt));
    if (g_dropAt >= 0 && g_pausedAt < 0 && both) {
        // libtorrent had no answer to a start when the drop paused the torrent (the tracker diagnostics are 5 s old at
        // most): it sends no stop then, and there is nothing to wait for. The order is not tested in this run
        qWarning("the drop had no stop to wait for (no answered start when it paused): the order is not tested in this run");
        QVERIFY2(waitIdle(d, p.id, 60000), "the drop ended");
        QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));
        return;
    }
    QVERIFY2(both, "no stop and start");
    QVERIFY2(started > stopped, "the start came first");
    if (holdStopMs > 1000)
        QVERIFY2(tracker.asks.at(started).cameMs - tracker.asks.at(stopped).cameMs >= 1900, "the start came less than 2 s after a stop that was not answered");
    else
        QVERIFY2(tracker.asks.at(started).cameMs >= tracker.asks.at(stopped).answeredMs, "the start came before the stop was answered");
    QVERIFY2(waitIdle(d, p.id, 60000), "the drop ended");
    QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));
}

// [stay-612] the seeder has every file; the downloader has a and b, then wants a and c at 50 KB/s and b goes while c
// downloads. The drop's synced writes take 3 s: c gets blocks meanwhile, after the resume data the drop edits
void TstBtDrop::stayingBlocksKnown()
{
    const Pack p = makePack(QStringLiteral("drop-stay"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    Node d(p.dProfile, true);   // its limits apply on the loopback
    d.create();
    QVERIFY(d.start());
    QString err;
    QCOMPARE(d.be->addTorrent(QString(), p.tor, p.dl, false, {0, 1}, &err), p.id);
    d.ctl->addPeer(p.id, s->endpoint());
    QVERIFY(waitFor([&] { return d.snap(p.id).finished; }, 60000));
    QVERIFY(waitIdle(d, p.id));
    QVERIFY2(waitOrigins(p, {1}), "b has an origin");   // [load-612] was a wait of 2.5 s
    qputenv("MX_TEST_DROP_SLOW_SYNC_MS", "3000");
    const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_DROP_SLOW_SYNC_MS"); });
    d.ctl->setRateLimits(50 * 1000, 0);
    d.be->setWantedFiles(p.id, {0, 2});
    QVERIFY(waitFor([&] { return !d.snap(p.id).finished; }, 10000));
    QTest::qWait(1000);
    const mx::TorrentSnapshot before = d.snap(p.id);
    d.be->dropFiles(p.id, {1});
    const Answer a = playEngine(d, p, before.dropSerial, 30000);
    QVERIFY2(a.got && a.released == QList<int>{1}, "b released");
    QVERIFY2(waitIdle(d, p.id, 60000), "the drop ended");
    d.ctl->setRateLimits(0, 0);
    QVERIFY2(waitFor([&] { return d.snap(p.id).finished; }, 60000), "c complete");
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("c.bin"))), sha1File(p.file(p.src, QStringLiteral("c.bin"))));
    QTest::qWait(1500);   // the seeder's counts
    const qint64 total = QFileInfo(p.file(p.src, QStringLiteral("a.bin"))).size() + QFileInfo(p.file(p.src, p.bName)).size()
                         + QFileInfo(p.file(p.src, QStringLiteral("c.bin"))).size();
    const qint64 sent = s->snap(p.id).uploadedBytes;
    qInfo("the seeder sent %lld bytes for a torrent of %lld", sent, total);
    QVERIFY2(sent <= total + kPiece, qPrintable(QStringLiteral("%1 bytes sent twice").arg(sent - total)));
    // what it claims is on the disk
    const mx::TorrentSnapshot x = d.snap(p.id);
    d.be->recheck(p.id);
    QVERIFY(waitFor([&] { return d.snap(p.id).checksDone > x.checksDone && d.snap(p.id).state != mx::TransferState::Verifying; }, 60000));
    QCOMPARE(d.snap(p.id).have, x.have);
}

// [stay-612] a finished torrent, c unticked and dropped: the piece b shares with c is read, c goes, the check takes the
// piece, and it is written back (add_piece) into b. That write is libtorrent's (OctoMX asked for it): b keeps its origin
// and the change time noted is the one after the write. MX_TEST_DROP_LOOK_AFTER_PUT: the rule looks at b 1 s after the
// write back (as a look that saw b's count the same before and after it does; once in 30 runs of tst_engine_widen's
// twice row: "file 1 was changed by another program")
void TstBtDrop::writtenBackKeepsOrigin()
{
    const Pack p = makePack(QStringLiteral("drop-putback"));
    std::unique_ptr<Node> sp;
    Node *s = startSeeder(sp, p);
    QVERIFY(s);
    Node d(p.dProfile);
    d.create();
    QVERIFY(d.start());
    QString err;
    QCOMPARE(d.be->addTorrent(QString(), p.tor, p.dl, false, {0, 1, 2}, &err), p.id);
    d.ctl->addPeer(p.id, s->endpoint());
    QVERIFY(waitFor([&] { return d.snap(p.id).finished; }, 60000));
    QVERIFY(waitIdle(d, p.id));
    QVERIFY2(waitOrigins(p, {1}), "b has an origin");   // [load-612] was a wait of 2.5 s
    const QString b = p.file(p.dl, p.bName);
    const qint64 bBefore = mx::fileIdentityOf(b).changed;
    d.be->setWantedFiles(p.id, {0, 1});
    QVERIFY(waitFor([&] { return d.snap(p.id).files.value(2).priority == 0; }, 10000));
    QVERIFY(d.snap(p.id).finished);
    qputenv("MX_TEST_DROP_LOOK_AFTER_PUT", "1000");
    const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_DROP_LOOK_AFTER_PUT"); });
    const mx::TorrentSnapshot before = d.snap(p.id);
    const int b1 = piecesOf(before, 1).second;   // a plain variable: a lambda below takes it (C++17)
    d.be->dropFiles(p.id, {2});
    const Answer a = playEngine(d, p, before.dropSerial, 30000);
    QVERIFY2(a.got && a.released == QList<int>{2}, "c released");
    QVERIFY2(waitIdle(d, p.id, 60000), "the drop ended");
    QVERIFY2(waitFor([&] { return d.snap(p.id).have.testBit(b1); }, 10000), "the piece b shares with c is back");
    QTest::qWait(4000);   // the seam's look, the flush and the look after it
    QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("c.bin"))));
    QCOMPARE(sha1File(b), sha1File(p.file(p.src, p.bName)));
    const qint64 bNow = mx::fileIdentityOf(b).changed;
    QVERIFY2(bNow != bBefore, "the write back did not reach b (nothing to look at)");
    d.destroy();   // the close writes what is noted
    const QVariantMap o = record(p).value(QStringLiteral("origins")).toMap();
    qInfo("b: changed %lld before the drop, %lld after; noted %s", bBefore, bNow,
          qPrintable(o.value(QStringLiteral("1")).toMap().value(QStringLiteral("changed")).toString()));
    QVERIFY2(o.contains(QStringLiteral("1")), "the write back into b was taken for another program's");
    QCOMPARE(o.value(QStringLiteral("1")).toMap().value(QStringLiteral("changed")).toString().toLongLong(), bNow);
}

#include "tst_bt_drop.moc"

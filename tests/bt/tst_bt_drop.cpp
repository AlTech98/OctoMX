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
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QElapsedTimer>
#include <QtCore/QProcess>
#include <QtCore/QScopeGuard>
#include <QtCore/QThread>
#include <functional>

#include <cstdio>
#include <cstring>

#include "bt_test_util.h"
#include "bt_common.h"
#include "mx/file_identity.h"

#include <libtorrent/load_torrent.hpp>

#ifdef MX_HAVE_CORE   // [frag-611] a scan of the library (partialNameTaken)
#include "core/database.h"
#include "core/library.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"
#include "mx/types.h"
#endif

using namespace bttest;

namespace {
constexpr int kPiece = 64 * 1024;
const QString kTop = QStringLiteral("Sample Show");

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

// the pieces of file i of the snapshot: [first, last]
QPair<int, int> piecesOf(const mx::TorrentSnapshot &s, int i)
{
    const mx::TorrentFile &f = s.files.at(i);
    return {int(f.offset / s.pieceLength), int((f.offset + f.size - 1) / s.pieceLength)};
}

bool waitIdle(Node &n, const QString &id, int ms = 30000)
{
    return QTest::qWaitFor([&] {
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
    if (!QTest::qWaitFor([&] { return n.snap(p.id).dropSerial > after; }, ms)) return a;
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
    const bool got = QTest::qWaitFor([&] { return d.snap(p.id).finished; }, 60000);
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
    QVERIFY(QTest::qWaitFor([&] { return s.snap(p.id).checksDone > checks && s.snap(p.id).state != mx::TransferState::Verifying; }, 30000));
    QVERIFY(!s.snap(p.id).finished);
    d.be->setWantedFiles(p.id, {0, 2});
    QVERIFY(QTest::qWaitFor([&] { return !d.snap(p.id).finished; }, 10000));
    QTest::qWait(2500);   // the origins of a and b are noted (looked at every 2 s)
    QVERIFY2(record(p).value(QStringLiteral("origins")).toMap().contains(QStringLiteral("1")), "b has an origin");
    d.destroy();
}

Node *startSeeder(std::unique_ptr<Node> &s, const Pack &p)
{
    s = std::make_unique<Node>(p.sProfile);
    s->create();
    if (!s->start()) return nullptr;
    QString err;
    if (s->be->addTorrent(QString(), p.tor, p.seedDir, false, {}, &err) != p.id) return nullptr;
    if (!QTest::qWaitFor([&] { const mx::TorrentSnapshot x = s->snap(p.id); return x.hasMetadata && x.state != mx::TransferState::Verifying && x.have.count(true) > 0; }, 30000))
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
    const bool checked = QTest::qWaitFor([&] { return d.snap(p.id).checksDone > s.checksDone && d.snap(p.id).state != mx::TransferState::Verifying; }, 60000);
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
    if (!QTest::qWaitFor([&] { const mx::TorrentSnapshot s = d.snap(id); return s.hasMetadata && s.state != mx::TransferState::Verifying; }, 30000)) return 4;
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
    if (!QTest::qWaitFor([&] { return n.snap(p.id).dropSerial > after; }, ms)) return a;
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
    if (!QTest::qWaitFor([&] { return child.state() == QProcess::NotRunning; }, 90000)) return false;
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
} // namespace

class TstBtDrop : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { mx::registerMetaTypes(); }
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
    QVERIFY(QTest::qWaitFor([&] { return d.snap(p.id).peers + d.snap(p.id).seeds > 0; }, 20000));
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
    const bool talk = QTest::qWaitFor([&] { return d.snap(p.id).peers + d.snap(p.id).seeds > 0; }, 20000);
    qInfo("peer again after %lld ms (from the end of the drop)", back.elapsed());
    if (!talk) dump(d, p.id, "d");
    QVERIFY2(talk, "the seeder did not come back");
    checkDropped(d, p, aTime, before.checksDone, 0);
    if (QTest::currentTestFailed()) return;

    // c comes: the torrent finishes, b is not made again
    // the piece it shares with b may have come from d. The seeder's files are closed first (Windows: libtorrent holds the
    // file open, it could not be replaced)
    s->be->pauseTorrent(p.id);
    QVERIFY(QTest::qWaitFor([&] {
        QFile::remove(p.file(p.seedDir, QStringLiteral("c.bin")));
        return !QFileInfo::exists(p.file(p.seedDir, QStringLiteral("c.bin")));
    }, 10000));
    QVERIFY(QFile::copy(p.file(p.src, QStringLiteral("c.bin")), p.file(p.seedDir, QStringLiteral("c.bin"))));
    s->be->resumeTorrent(p.id);
    s->be->recheck(p.id);
    QVERIFY(QTest::qWaitFor([&] { return s->snap(p.id).finished; }, 60000));
    d.ctl->addPeer(p.id, s->endpoint());
    if (!QTest::qWaitFor([&] { return d.snap(p.id).finished; }, 60000)) {
        dump(d, p.id, "d");
        dump(*s, p.id, "s");
        QFAIL("not finished with c");
    }
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("c.bin"))), sha1File(p.file(p.src, QStringLiteral("c.bin"))));
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("a.bin"))), sha1File(p.file(p.src, QStringLiteral("a.bin"))));
    QVERIFY(!QFileInfo::exists(p.file(p.dl, QStringLiteral("b.bin"))));
    const QBitArray have = d.snap(p.id).have;
    d.destroy();

    Node d2(p.dProfile);
    d2.create();
    QVERIFY(d2.start());
    QVERIFY(QTest::qWaitFor([&] { return d2.snap(p.id).finished; }, 30000));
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
    QVERIFY(QTest::qWaitFor([&] { return child.state() == QProcess::NotRunning; }, 90000));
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
    QVERIFY(QTest::qWaitFor([&] { return d.snap(p.id).dropSerial > before.dropSerial; }, 30000));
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
    QVERIFY(QTest::qWaitFor([&] { return d.snap(p.id).peers + d.snap(p.id).seeds > 0; }, 20000));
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
    const bool got = QTest::qWaitFor([&] { return d.snap(p.id).dropSerial > before.dropSerial; }, 30000);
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
    QVERIFY(QTest::qWaitFor([&] { return d.snap(p.id).dropSerial > before.dropSerial; }, 30000));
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
    QVERIFY(QTest::qWaitFor([&] { return !record(p).contains(QStringLiteral("drop")); }, 30000));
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
    QVERIFY(QTest::qWaitFor([&] { return !d.be->torrents().contains(p.id); }, 20000));
    QVERIFY2(QTest::qWaitFor([&] { return asideFiles(p).isEmpty(); }, 15000), "b is left under the aside name with nothing that knows it");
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
    QVERIFY(QTest::qWaitFor([&] { return !d.be->torrents().contains(p.id); }, 20000));
    QVERIFY2(QTest::qWaitFor([&] { return asideFiles(p).isEmpty() && !QFileInfo::exists(p.file(p.dl, QStringLiteral("a.bin"))); }, 15000), "files left");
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
    QVERIFY(QTest::qWaitFor([&] { return !d.be->torrents().contains(p.id); }, 20000));
    QVERIFY2(QTest::qWaitFor([&] { return asideFiles(p).isEmpty(); }, 15000), "b is left under the aside name with nothing that knows it");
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
    const bool whole = QTest::qWaitFor([&] { return sha1File(b) == sha1File(p.file(p.src, QStringLiteral("b.bin"))); }, 30000);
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
    const bool whole = QTest::qWaitFor([&] { return sha1File(b) == sha1File(p.file(p.src, QStringLiteral("b.bin"))); }, 30000);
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
    QVERIFY2(QTest::qWaitFor([&] { return QFileInfo::exists(to + QLatin1Char('/') + kTop + QStringLiteral("/a.bin")); }, 30000), "not moved");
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
    QVERIFY(QTest::qWaitFor([&] { return !record(p).contains(QStringLiteral("drop")); }, 30000));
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
    QVERIFY(QTest::qWaitFor([&] { return d.snap(p.id).dropSerial > before.dropSerial; }, 30000));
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
    QVERIFY(QTest::qWaitFor([&] { return d.snap(p.id).dropSerial > 0; }, 30000));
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
    QVERIFY2(QTest::qWaitFor([&] { const mx::TorrentSnapshot x = d->snap(p.id); return x.files.size() > 1 && x.files.value(0).done == x.files.value(0).size; }, 90000), "a did not complete");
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
    QVERIFY2(QTest::qWaitFor(partial, 90000), qPrintable(QStringLiteral("b has no whole piece and no block of another one: ") + seen));
    d->ctl->setRateLimits(100, 0);
    d->be->setWantedFiles(p.id, {0, 2});   // b unticked, c wanted (it never comes: the drop is one while it runs)
    QVERIFY2(QTest::qWaitFor([&] { return record(p).value(QStringLiteral("origins")).toMap().contains(QStringLiteral("1")); }, 20000), "b has no origin");
    QVERIFY(QTest::qWaitFor([&] { return d->snap(p.id).files.value(1).priority == 0; }, 10000));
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
        QVERIFY(QTest::qWaitFor([&] { return d2->snap(p.id).dropSerial > 0; }, 60000));
        rel = d2->snap(p.id);
    } else {
        qputenv("MX_TEST_DROP_NAME_TAKEN", "1");
        const qint64 serial = d->snap(p.id).dropSerial;
        d->be->dropFiles(p.id, {1});
        const bool got = QTest::qWaitFor([&] { return d->snap(p.id).dropSerial > serial; }, 30000);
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
    QVERIFY(QTest::qWaitFor([&] { return !record(p).contains(QStringLiteral("drop")); }, 20000));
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

#include "tst_bt_drop.moc"

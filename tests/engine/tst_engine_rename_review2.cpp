// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] The scenarios of the second review of Rename... (docs/briefs/iss-12-review2.md), as tests: the risks
// the fixes of the first review brought, and an older one next to them. Generated content, invented names,
// documentation addresses. Children are this program with --child <scenario> <arg>. The fallback cases need
// tests/engine/fallback_shim.c preloaded into the child (MX_TEST_FALLBACK_SHIM, Linux; skipped elsewhere).
//   pausedForRename_data/pausedForRename  a seed paused for a rename; the process stops (SIGKILL or a clean
//                                         stop) in the middle: does it seed again after the next start?
//   linkFallbackFile / linkFallbackTorrent the link()+unlink() fallback forced (fallback_shim.so), the process
//                                         killed between link() and unlink(); the next start
//   placeholderFile / placeholderTorrent  no hard links either (placeholder), killed between the placeholder
//                                         and the rename
//   removeThenStop                        remove asked during a rename, then the program closes at once
//   torrentOverRenamedFile                a finished eD2k file renamed; a torrent added later wants that name
//                                         (another size: a free name for the torrent's file)
//   torrentOverFinishedFileNoRename       the same without a rename (older than iss-12)
//   torrentSeedsWhatIsThere               a torrent added to a folder that holds its data: it seeds it, nothing is renamed
//   clashWayOut                           a torrent added later whose file another torrent has: what can the user do
//   slowMove                              [del-611] a Change Destination whose move takes long (fallback_shim): the
//                                         completion, a clean stop and kills in the middle of the move
//   originalNameBack                      a name of the form of our working files: refused, except the item's own
//   windowsRecordOneFile                  the repair of 5.15's Windows records leaves a download of one file of a torrent
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include <QtCore/QDirIterator>
#include <QtCore/QElapsedTimer>
#include <QtCore/QProcess>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/torrent_info.hpp>

#include <csignal>
#include <functional>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

#include "bt_node.h"
#include "../bt/sync_waits.h"   // [eng-1] the syncs of this program (Linux), one source file only
#include "torrent_files.h"   // [iss-12] the files in one order on every system
#include "engine_env.h"
#include "mx/file_names.h"
#include "core/dao.h"
#include "core/engine/download.h"

using namespace mx;
using namespace mx::etest;

namespace {

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(data);
}

QByteArray makeTorrent(const QString &path)
{
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(path).toStdString()), 16384, lt::create_torrent::v1_only);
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

// the index of the torrent's file whose name is `name` (the order of the files is not the test's business), -1: none
int fileIndexOf(const QByteArray &torrent, const QString &name)
{
    lt::error_code ec;
    const lt::add_torrent_params atp = lt::load_torrent_buffer(lt::span<char const>(torrent.constData(), torrent.size()), ec, lt::load_torrent_limits{});
    if (ec || !atp.ti)
        return -1;
    const lt::file_storage &fs = atp.ti->layout();
    for (const lt::file_index_t i : fs.file_range())
        if (QString::fromStdString(std::string(fs.file_name(i))) == name)
            return static_cast<int>(i);
    return -1;
}

int countFiles(const QString &dir)
{
    int n = 0;
    QDirIterator it(dir, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) { it.next(); ++n; }
    return n;
}

quint64 inodeOf(const QString &p)
{
    struct stat st {};
    return ::stat(QFile::encodeName(p).constData(), &st) == 0 ? quint64(st.st_ino) : 0;
}

struct Answer {
    bool got = false, ok = false, accepted = false;
    QString text;
};

Answer renameAndWait(Env &env, const QString &id, const QString &name, const QString &inner = QString(), int ms = 30000)
{
    auto a = std::make_shared<Answer>();
    QMetaObject::Connection c = QObject::connect(env.engine.get(), &TransferService::downloadRenamed, env.engine.get(),
                                                 [a, id](const QString &rid, bool ok, const QString &text) {
                                                     if (rid != id) return;
                                                     a->got = true;
                                                     a->ok = ok;
                                                     a->text = text;
                                                 });
    QString err;
    if (!env.engine->renameDownload(id, name, inner, &err)) {
        QObject::disconnect(c);
        return Answer{true, false, false, err};
    }
    a->accepted = true;
    (void)QTest::qWaitFor([a] { return a->got; }, ms);
    QObject::disconnect(c);
    return *a;
}

// a node's session up (its listening port known); more time than BtNode::start() gives, for a loaded machine
bool startNode(BtNode &n)
{
    return n.startWithin(60000);   // [eng-1] says what the status was when it fails
}

// [eng-1] one node's view of the torrent, for a setup that stops
QString nodeView(const char *who, BtNode &n, const QString &tid)
{
    const TorrentSnapshot sn = n.be->snapshot(tid);
    return QStringLiteral("%1: state %2 '%3' paused %4 finished %5 seeds %6 peers %7 done %8 of %9 check %10 '%11'")
        .arg(QLatin1String(who)).arg(int(sn.state)).arg(sn.statusText).arg(int(sn.paused)).arg(int(sn.finished)).arg(sn.seeds).arg(sn.peers)
        .arg(sn.totalDone).arg(sn.totalSize).arg(sn.checkPpm).arg(sn.notSeeding);
}

// [eng-1] waits for `done` while something moves: what `view` shows changes, or a thread of this program ends a sync
// to the disk (sync_waits.h, Linux). A node's session thread syncs every file of a torrent of 2,000 files once or
// twice when it is added or finished ([safe-1]); its status does not change meanwhile, and on a busy disk that took
// more than the 60 and 120 s these waits had. Fails after `quietMs` without either, and after `capMs` in all
bool waitMoving(const std::function<bool()> &done, const std::function<QString()> &view, int quietMs, int capMs, const char *what)
{
    QElapsedTimer all, quiet;
    all.start();
    quiet.start();
    QString last = view();
    qint64 syncs = syncwaits::calls();
    qint64 shown = 0;
    const bool trace = qEnvironmentVariableIsSet("MX_TEST_SETUP_TRACE");
    const bool ok = QTest::qWaitFor([&] {
        if (done()) return true;
        const QString v = view();
        const qint64 c = syncwaits::calls();
        if (v != last || c != syncs) {
            last = v;
            syncs = c;
            quiet.restart();
        }
        if (trace && all.elapsed() - shown >= 5000) {
            shown = all.elapsed();
            qInfo("setup %s %llds: %s; syncs %lld", what, shown / 1000, qPrintable(v), c);
        }
        return quiet.elapsed() > quietMs || all.elapsed() > capMs;
    }, capMs + 5000) && done();
    if (!ok)
        qWarning("setup: %s not done after %lld ms (%lld ms without a change or a sync); %s", what, all.elapsed(), quiet.elapsed(),
                 qPrintable(view()));
    return ok;
}

// a torrent of `n` files in 5 sub folders, seeded by S, downloaded by the engine on node E; the engine and
// E stopped cleanly afterwards (the profile stays for a child)
QString setupSeededFolder(const QString &envName, int n, QString *tidOut)
{
    Env env(envName);
    const QString top = env.root + QStringLiteral("/seed/Big");
    for (int i = 0; i < n; ++i)
        writeFile(top + QStringLiteral("/d%1/f%2.bin").arg(i % 5).arg(i, 4, 10, QLatin1Char('0')), randomBytes(1500 + i, 3000 + i));
    const QByteArray tor = makeTorrent(top);
    const QString tid = idOf(tor);
    *tidOut = tid;
    writeFile(env.root + QStringLiteral("/Big.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    if (!startNode(s)) return QString();
    QString err;
    QElapsedTimer phase;
    phase.start();
    const qint64 syncs0 = syncwaits::calls();
    s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err);
    if (!waitMoving([&] { return s.be->snapshot(tid).finished; }, [&] { return nodeView("S", s, tid); }, 120000, 600000, "the seed's check"))
        return QString();
    const qint64 seedMs = phase.restart(), seedSyncs = syncwaits::calls() - syncs0;
    BtNode e(env.root + QStringLiteral("/nodeE"));
    if (!startNode(e)) return QString();
    env.engineUp(e.be, e.plugin.get());
    DownloadRequest r;
    r.uri = env.root + QStringLiteral("/Big.torrent");
    const QString id = env.engine->download(r);
    if (!QTest::qWaitFor([&] { return !e.be->snapshot(tid).id.isEmpty(); }, 10000)) {
        qWarning("setup: the download's torrent was not in E's plugin after 10 s; row '%s'", qPrintable(env.info(id).statusText));
        return QString();
    }
    e.ctl->addPeer(tid, s.endpoint());
    phase.restart();
    const qint64 syncs1 = syncwaits::calls();
    // the transfer (5 MB over the loopback: well under a second), then E syncs the files of what it claims before
    // its resume data says so, then it reports the torrent finished
    if (!waitMoving([&] { return e.be->snapshot(tid).finished; },
                    [&] { return nodeView("E", e, tid) + QStringLiteral(" | ") + nodeView("S", s, tid); }, 120000, 600000, "the download"))
        return QString();
    qInfo("setup timing: seed checked in %lld ms (%lld syncs), downloaded and reported in %lld ms (%lld syncs)", seedMs, seedSyncs,
          phase.elapsed(), syncwaits::calls() - syncs1);
    // then the engine's completion, which waits for the torrent's flush (up to 15 s) and syncs each of the n files
    // to the disk ([safe-1]): 2,000 syncs took more than a minute on a busy disk. Its bound only catches a hang
    if (!env.waitDone(id, 600000)) {
        qWarning("setup: the finished torrent was not complete in the engine after 600 s; row '%s'", qPrintable(env.info(id).statusText));
        return QString();
    }
    QTest::qWait(1500);
    env.engineDown(true);
    return id;
}

// the run state before the rename (pausedForRename): "running", "queued" (no seed slot: paused and auto
// managed), "seedPaused" (its seeding paused by the user before), "pauseDuring" (paused by the user while the
// rename runs: a held pause)
bool startE(BtNode &e, const QString &before)
{
    if (before == QLatin1String("queued"))
        e.settings.setValue(QString(mx::keys::bt::MaxActiveSeeds), 0);
    return startNode(e);
}

// ---------------------------------------------------------------------------------------------- children
int childPaused(int ms, bool clean, const QString &before)
{
    Env env(QStringLiteral("r2-paused"), false, true);
    auto e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"));
    if (!startE(*e, before)) return 2;
    env.engineUp(e->be, e->plugin.get());
    const QList<TransferInfo> all = env.engine->downloads();
    if (all.size() != 1) return 3;
    const QString id = all.first().id;
    if (!QTest::qWaitFor([&] { return env.engine->canRenameDownload(id); }, 30000)) return 4;
    QString err;
    if (!env.engine->renameDownload(id, QStringLiteral("Big K"), QString(), &err)) return 5;
    if (before == QLatin1String("pauseDuring")) {
        env.engine->pause(id);
        qInfo("child: paused during the rename: renaming %d", int(env.engine->downloadObject(id) && env.engine->downloadObject(id)->isRenaming()));
    }
    QTest::qWait(ms);
#ifdef SIGKILL
    if (!clean) ::raise(SIGKILL);
#else
    if (!clean) std::_Exit(9);
#endif
    env.engineDown(true);
    e.reset();
    return 0;
}

int childRename(const QString &envName, const QString &newName, bool withEd2k)
{
    Env env(envName, false, true);
    if (withEd2k) env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    std::unique_ptr<BtNode> e;
    if (!withEd2k) {
        e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"));
        if (!startNode(*e)) return 2;
        env.engineUp(e->be, e->plugin.get());
    } else {
        env.engineUp();
    }
    const QList<TransferInfo> all = env.engine->downloads();
    if (all.isEmpty()) return 3;
    const QString id = all.first().id;
    if (!QTest::qWaitFor([&] { return env.engine->canRenameDownload(id); }, 30000)) return 4;
    QString err;
    const bool ok = env.engine->renameDownload(id, newName, QString(), &err);
    qInfo("child: rename %s %s", ok ? "started" : "refused", qPrintable(err));
    QTest::qWait(5000);   // the shim ends it before
    env.engineDown(true);
    return 7;
}

QString seedOneFile(const QString &envName, const QString &fileName, QString *tidOut, QByteArray *dataOut)
{
    Env env(envName);
    const QByteArray data = randomBytes(2 * 1024 * 1024 + 13, 4001);
    *dataOut = data;
    writeFile(env.root + QStringLiteral("/seed/") + fileName, data);
    const QByteArray tor = makeTorrent(env.root + QStringLiteral("/seed/") + fileName);
    const QString tid = idOf(tor);
    *tidOut = tid;
    writeFile(env.root + QStringLiteral("/T.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    if (!startNode(s)) return QString();
    QString err;
    s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err);
    if (!QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 30000)) return QString();
    BtNode e(env.root + QStringLiteral("/nodeE"));
    if (!startNode(e)) return QString();
    env.engineUp(e.be, e.plugin.get());
    DownloadRequest r;
    r.uri = env.root + QStringLiteral("/T.torrent");
    const QString id = env.engine->download(r);
    if (!QTest::qWaitFor([&] { return !e.be->snapshot(tid).id.isEmpty(); }, 10000)) return QString();
    e.ctl->addPeer(tid, s.endpoint());
    if (!env.waitDone(id, 60000)) return QString();
    QTest::qWait(1500);
    env.engineDown(true);
    return id;
}

QString finishEd2k(const QString &envName, const QString &name, QByteArray *dataOut)
{
    Env env(envName);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(700 * 1024 + 5, 4002);
    *dataOut = data;
    SourceConfig c;
    c.data = data;
    const SearchSource src = ed->addSource(QStringLiteral("ed2k://r2"), c, QStringLiteral("192.0.2.29:4662"));
    env.engineUp();
    DownloadRequest r;
    r.name = name;
    r.size = data.size();
    r.hashes = hashesOf(data, 2);
    r.sources = {src};
    const QString id = env.engine->download(r);
    if (!env.waitDone(id, 60000)) return QString();
    env.engineDown(true);
    return id;
}

int runChildProcess(const QStringList &args, const QStringList &env)
{
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedChannels);
    QProcessEnvironment pe = QProcessEnvironment::systemEnvironment();
    for (const QString &kv : env) pe.insert(kv.section(QLatin1Char('='), 0, 0), kv.section(QLatin1Char('='), 1));
    child.setProcessEnvironment(pe);
    child.start(QCoreApplication::applicationFilePath(), QStringList{QStringLiteral("--child")} + args);
    if (!child.waitForFinished(180000)) return -1;
    qInfo("child: exit status %d code %d", int(child.exitStatus()), child.exitCode());
    return child.exitStatus() == QProcess::CrashExit ? 9 : child.exitCode();
}

QString shimPath() { return qEnvironmentVariable("MX_TEST_FALLBACK_SHIM"); }

// [del-611] slowMove: C (a folder "Pack" of two files) is downloaded slowly from S; at a fifth of it Change
// Destination moves it to incoming/slow target, where fallback_shim makes each rename() wait 4 s
// (REVIEW_SLOW_RENAME). mode "complete": it completes (what the row says at that moment, 3 s later and the backend's
// folder go to slow.txt); "stop", "kill" and "killBetween": the program stops in the middle of the move (cleanly, killed
// before the first file moved, killed after the first and before the second). The row's id goes to ids.txt
const QByteArray &slowC1() { static const QByteArray c = randomBytes(450 * 1024 + 9, 4211); return c; }
const QByteArray &slowC2() { static const QByteArray c = randomBytes(470 * 1024 + 3, 4212); return c; }

int childSlowMove(const QString &mode)
{
    Env env(QStringLiteral("r2-slowmove"), true, true);
    const QString inc = env.root + QStringLiteral("/incoming");
    writeFile(env.root + QStringLiteral("/seedC/Pack/one.bin"), slowC1());
    writeFile(env.root + QStringLiteral("/seedC/Pack/two.bin"), slowC2());
    const QByteArray torC = makeTorrent(env.root + QStringLiteral("/seedC/Pack"));
    const QString tidC = idOf(torC);
    writeFile(env.root + QStringLiteral("/C.torrent"), torC);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    if (!startNode(s)) return 2;
    QString err;
    s.be->addTorrent(QString(), torC, env.root + QStringLiteral("/seedC"), false, {}, &err);
    if (!QTest::qWaitFor([&] { return s.be->snapshot(tidC).finished; }, 30000)) return 3;
    auto e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"), /*limitLan*/ true);
    if (!startNode(*e)) return 4;
    e->ctl->setRateLimits(150 * 1024, 0);   // about 6 s
    env.engineUp(e->be, e->plugin.get());
    DownloadRequest rc;
    rc.uri = env.root + QStringLiteral("/C.torrent");
    const QString idC = env.engine->download(rc);
    writeFile(env.root + QStringLiteral("/ids.txt"), idC.toUtf8());
    if (!QTest::qWaitFor([&] { return !e->be->snapshot(tidC).id.isEmpty(); }, 10000)) return 5;
    e->ctl->addPeer(tidC, s.endpoint());
    const qint64 total = slowC1().size() + slowC2().size();
    if (!QTest::qWaitFor([&] { return e->be->snapshot(tidC).totalDone > total / 5; }, 30000)) return 6;
    if (!env.engine->setDownloadTarget(idC, inc + QStringLiteral("/slow target"))) return 7;
    qInfo("child: moving at %lld of %lld bytes; C state %d '%s'", e->be->snapshot(tidC).totalDone, total, int(env.info(idC).state),
          qPrintable(env.info(idC).statusText));
    if (mode == QLatin1String("complete")) {
        if (!env.waitDone(idC, 60000)) return 11;
        const QString atDone = env.info(idC).savePath;
        QTest::qWait(3000);   // the next reports of the backend
        const QString later = env.info(idC).savePath, backend = e->be->snapshot(tidC).savePath;
        qInfo("child: at the completion '%s', 3 s later '%s', the backend's folder '%s'", qPrintable(atDone), qPrintable(later), qPrintable(backend));
        writeFile(env.root + QStringLiteral("/slow.txt"), (atDone + QLatin1Char('\n') + later + QLatin1Char('\n') + backend).toUtf8());
        env.engineDown(true);
        e.reset();
        return 0;
    }
    QTest::qWait(mode == QLatin1String("killBetween") ? 5500 : 1000);   // each rename waits 4 s
    qInfo("child: %s in the middle of the move; C state %d '%s'", qPrintable(mode), int(env.info(idC).state), qPrintable(env.info(idC).statusText));
    if (mode != QLatin1String("stop")) {
#ifdef SIGKILL
        ::raise(SIGKILL);
#else
        std::_Exit(9);
#endif
    }
    env.engineDown(true);
    e.reset();
    return 0;
}

} // namespace

class TstEngineRenameReview2 : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { registerMetaTypes(); }
    void pausedForRename_data();
    void pausedForRename();
    void linkFallbackFile();
    void linkFallbackTorrent();
    void placeholderFile();
    void placeholderTorrent();
    void removeThenStop();
    void torrentOverRenamedFile();
    void torrentOverFinishedFileNoRename();
    void clashWayOut();
    void slowMove_data();
    void slowMove();   // [del-611]
    void torrentSeedsWhatIsThere();
    void originalNameBack();
    void windowsRecordOneFile();
    void setupRepeat();
};

void TstEngineRenameReview2::pausedForRename_data()
{
    QTest::addColumn<int>("ms");
    QTest::addColumn<bool>("clean");
    QTest::addColumn<QString>("before");
    const QString run = QStringLiteral("running");
    QTest::newRow("kill at 0 ms") << 0 << false << run;
    QTest::newRow("kill at 150 ms") << 150 << false << run;
    QTest::newRow("clean stop at 0 ms") << 0 << true << run;
    QTest::newRow("clean stop at 150 ms") << 150 << true << run;
    // review 2, point 6: a queued torrent (no seed slot) is queued again, not running and not paused
    QTest::newRow("queued, kill at 150 ms") << 150 << false << QStringLiteral("queued");
    QTest::newRow("queued, clean stop at 0 ms") << 0 << true << QStringLiteral("queued");
    // its seeding paused by the user before: it stays so
    QTest::newRow("seeding paused, clean stop at 0 ms") << 0 << true << QStringLiteral("seedPaused");
    // review 2, point 2: paused by the user while the rename runs: the pause is kept over the stop
    QTest::newRow("paused during, clean stop at 0 ms") << 0 << true << QStringLiteral("pauseDuring");
    QTest::newRow("paused during, kill at 150 ms") << 150 << false << QStringLiteral("pauseDuring");
}

void TstEngineRenameReview2::pausedForRename()
{
    QFETCH(int, ms);
    QFETCH(bool, clean);
    QFETCH(QString, before);
    QString tid;
    const QString id = setupSeededFolder(QStringLiteral("r2-paused"), 2000, &tid);
    QVERIFY(!id.isEmpty());
    {
        // before: it seeds (or is queued, or its seeding is paused)
        Env env(QStringLiteral("r2-paused"), false, true);
        BtNode e(env.root + QStringLiteral("/nodeE"));
        QVERIFY(startE(e, before));
        env.engineUp(e.be, e.plugin.get());
        QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(tid).finished; }, 30000));
        if (before == QLatin1String("seedPaused")) {
            env.engine->pause(id);
            QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(tid).seedPaused; }, 10000));
        }
        QTest::qWait(1500);
        const TorrentSnapshot s0 = e.be->snapshot(tid);
        qInfo("before: paused %d state %d status '%s' notSeeding '%s'", int(s0.paused), int(s0.state), qPrintable(s0.statusText),
              qPrintable(s0.notSeeding));
        if (before == QLatin1String("queued"))   // [small-611] at libtorrent's next queue turn (2.1 s after the start under wine)
            QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(tid).statusText.contains(QLatin1String("queued")); }, 15000));
        env.engineDown(true);
    }
    QCOMPARE(runChildProcess({QStringLiteral("paused"), QString::number(ms), clean ? QStringLiteral("1") : QStringLiteral("0"), before}, {}),
             clean ? 0 : 9);
    Env env(QStringLiteral("r2-paused"), false, true);
    const QString inc = env.root + QStringLiteral("/incoming");
    qInfo("after the stop: %d files under Big, %d under Big K", countFiles(inc + QStringLiteral("/Big")), countFiles(inc + QStringLiteral("/Big K")));
    auto e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startE(*e, before));
    env.engineUp(e->be, e->plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    (void)QTest::qWaitFor([&] { return !e->be->snapshot(tid).renaming && e->be->snapshot(tid).finished; }, 60000);
    QTest::qWait(6000);
    const TorrentSnapshot s = e->be->snapshot(tid);
    const TransferInfo t = env.info(id);
    qInfo("after the start: %d files under Big, %d under Big K; snapshot paused %d state %d notSeeding '%s' name %s; row '%s' sharing %d",
          countFiles(inc + QStringLiteral("/Big")), countFiles(inc + QStringLiteral("/Big K")), int(s.paused), int(s.state),
          qPrintable(s.notSeeding), qPrintable(s.name), qPrintable(t.statusText), t.sharing);
    QCOMPARE(countFiles(inc + QStringLiteral("/Big")) + countFiles(inc + QStringLiteral("/Big K")), 2000);
    QVERIFY(countFiles(inc + QStringLiteral("/Big")) == 0 || countFiles(inc + QStringLiteral("/Big K")) == 0);
    if (before == QLatin1String("running")) {
        QVERIFY2(!s.paused && s.notSeeding.isEmpty(), "the seed paused for the rename stays paused after the next start");
        QVERIFY(!s.statusText.contains(QLatin1String("queued")));
    } else if (before == QLatin1String("queued")) {
        QVERIFY2(!s.paused && s.statusText.contains(QLatin1String("queued")), qPrintable(s.statusText));   // queued again
    } else {
        QVERIFY2(s.seedPaused, "the user's pause of its seeding is lost");
        QVERIFY(t.sharing == false || t.statusText.contains(QLatin1String("aused")));
    }
}

void TstEngineRenameReview2::linkFallbackFile()
{
    if (shimPath().isEmpty())
        QSKIP("needs MX_TEST_FALLBACK_SHIM (fallback_shim.c, Linux)");
    QByteArray data;
    const QString id = finishEd2k(QStringLiteral("r2-link-file"), QStringLiteral("River.mkv"), &data);
    QVERIFY(!id.isEmpty());
    const int code = runChildProcess({QStringLiteral("rename"), QStringLiteral("r2-link-file"), QStringLiteral("River (cut).mkv"), QStringLiteral("ed2k")},
                                     {QStringLiteral("LD_PRELOAD=") + shimPath(), QStringLiteral("REVIEW_NOREPLACE_EINVAL=1"),
                                      QStringLiteral("REVIEW_KILL_UNLINK=/River.mkv")});
    QCOMPARE(code, 9);
    Env env(QStringLiteral("r2-link-file"), false, true);
    const QString inc = env.root + QStringLiteral("/incoming");
    const QString a = inc + QStringLiteral("/River.mkv"), b = inc + QStringLiteral("/River (cut).mkv");
    qInfo("after the kill: old %d new %d same inode %d", int(QFileInfo::exists(a)), int(QFileInfo::exists(b)), int(inodeOf(a) && inodeOf(a) == inodeOf(b)));
    env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    env.engineUp();
    const TransferInfo t = env.info(id);
    qInfo("after the start: old %d new %d; row %s / %s", int(QFileInfo::exists(a)), int(QFileInfo::exists(b)), qPrintable(t.name), qPrintable(t.savePath));
    QCOMPARE(readFile(t.savePath), data);
    QVERIFY(!(QFileInfo::exists(a) && QFileInfo::exists(b)));
    QCOMPARE(t.name, QStringLiteral("River (cut).mkv"));
    env.engineDown(true);
}

void TstEngineRenameReview2::linkFallbackTorrent()
{
    if (shimPath().isEmpty())
        QSKIP("needs MX_TEST_FALLBACK_SHIM (fallback_shim.c, Linux)");
    QString tid;
    QByteArray data;
    const QString id = seedOneFile(QStringLiteral("r2-link-tor"), QStringLiteral("song.bin"), &tid, &data);
    QVERIFY(!id.isEmpty());
    const int code = runChildProcess({QStringLiteral("rename"), QStringLiteral("r2-link-tor"), QStringLiteral("song (live).bin"), QStringLiteral("bt")},
                                     {QStringLiteral("LD_PRELOAD=") + shimPath(), QStringLiteral("REVIEW_NOREPLACE_EINVAL=1"),
                                      QStringLiteral("REVIEW_KILL_UNLINK=/song.bin")});
    QCOMPARE(code, 9);
    Env env(QStringLiteral("r2-link-tor"), false, true);
    const QString inc = env.root + QStringLiteral("/incoming");
    const QString a = inc + QStringLiteral("/song.bin"), b = inc + QStringLiteral("/song (live).bin");
    qInfo("after the kill: old %d new %d same inode %d", int(QFileInfo::exists(a)), int(QFileInfo::exists(b)), int(inodeOf(a) && inodeOf(a) == inodeOf(b)));
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(tid).finished; }, 30000));
    // [eng-1] the start finishes the cut rename, the row follows when the plugin says it is done (see placeholderTorrent)
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).renaming && QFileInfo::exists(env.info(id).savePath); }, 60000));
    const TransferInfo t = env.info(id);
    qInfo("after the start: old %d new %d same inode %d; row %s / %s; plugin %s paused %d", int(QFileInfo::exists(a)), int(QFileInfo::exists(b)),
          int(inodeOf(a) && inodeOf(a) == inodeOf(b)), qPrintable(t.name), qPrintable(t.savePath), qPrintable(e.be->snapshot(tid).name),
          int(e.be->snapshot(tid).paused));
    QCOMPARE(readFile(t.savePath), data);
    QVERIFY2(!(QFileInfo::exists(a) && QFileInfo::exists(b)), "two names of the torrent's file stay after the next start");
    QCOMPARE(readFile(b), data);   // the rename is finished: the new name
    QVERIFY(!e.be->snapshot(tid).paused);
}

void TstEngineRenameReview2::placeholderFile()
{
    if (shimPath().isEmpty())
        QSKIP("needs MX_TEST_FALLBACK_SHIM (fallback_shim.c, Linux)");
    QByteArray data;
    const QString id = finishEd2k(QStringLiteral("r2-ph-file"), QStringLiteral("Lake.mkv"), &data);
    QVERIFY(!id.isEmpty());
    const int code = runChildProcess({QStringLiteral("rename"), QStringLiteral("r2-ph-file"), QStringLiteral("Lake (cut).mkv"), QStringLiteral("ed2k")},
                                     {QStringLiteral("LD_PRELOAD=") + shimPath(), QStringLiteral("REVIEW_NOREPLACE_EINVAL=1"),
                                      QStringLiteral("REVIEW_NO_HARDLINKS=1"), QStringLiteral("REVIEW_KILL_RENAME=/Lake (cut).mkv")});
    QCOMPARE(code, 9);
    Env env(QStringLiteral("r2-ph-file"), false, true);
    const QString inc = env.root + QStringLiteral("/incoming");
    const QString a = inc + QStringLiteral("/Lake.mkv"), b = inc + QStringLiteral("/Lake (cut).mkv");
    qInfo("after the kill: old %d (%lld B) new %d (%lld B)", int(QFileInfo::exists(a)), QFileInfo(a).size(), int(QFileInfo::exists(b)), QFileInfo(b).size());
    env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    env.engineUp();
    TransferInfo t = env.info(id);
    qInfo("after the start: old %d new %d (%lld B); row %s / %s", int(QFileInfo::exists(a)), int(QFileInfo::exists(b)), QFileInfo(b).size(),
          qPrintable(t.name), qPrintable(t.savePath));
    QCOMPARE(readFile(t.savePath), data);
    QString err;
    const bool again = env.engine->renameDownload(id, QStringLiteral("Lake (cut).mkv"), QString(), &err);
    qInfo("rename to the same name again: %s %s", again ? "done" : "refused", qPrintable(err));
    env.engineDown(true);
    QVERIFY2(!QFileInfo::exists(b) || QFileInfo(b).size() > 0 || again, "an empty placeholder stays under the new name and blocks it");
    QVERIFY2(again, qPrintable(err));
    QCOMPARE(readFile(b), data);
    QVERIFY(!QFileInfo::exists(a));
}

void TstEngineRenameReview2::placeholderTorrent()
{
    if (shimPath().isEmpty())
        QSKIP("needs MX_TEST_FALLBACK_SHIM (fallback_shim.c, Linux)");
    QString tid;
    QByteArray data;
    const QString id = seedOneFile(QStringLiteral("r2-ph-tor"), QStringLiteral("tune.bin"), &tid, &data);
    QVERIFY(!id.isEmpty());
    const int code = runChildProcess({QStringLiteral("rename"), QStringLiteral("r2-ph-tor"), QStringLiteral("tune (live).bin"), QStringLiteral("bt")},
                                     {QStringLiteral("LD_PRELOAD=") + shimPath(), QStringLiteral("REVIEW_NOREPLACE_EINVAL=1"),
                                      QStringLiteral("REVIEW_NO_HARDLINKS=1"), QStringLiteral("REVIEW_KILL_RENAME=/tune (live).bin")});
    QCOMPARE(code, 9);
    Env env(QStringLiteral("r2-ph-tor"), false, true);
    const QString inc = env.root + QStringLiteral("/incoming");
    const QString a = inc + QStringLiteral("/tune.bin"), b = inc + QStringLiteral("/tune (live).bin");
    qInfo("after the kill: old %d (%lld B) new %d (%lld B)", int(QFileInfo::exists(a)), QFileInfo(a).size(), int(QFileInfo::exists(b)), QFileInfo(b).size());
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    (void)QTest::qWaitFor([&] { return e.be->snapshot(tid).finished; }, 30000);
    // [eng-1] the start finishes the cut rename; the row follows once the plugin says it is done. Waited for (a fixed
    // 3 s was too short on a busy disk: the file was under its new name, the row still under the old one)
    const bool settled = QTest::qWaitFor([&] { return !e.be->snapshot(tid).renaming && QFileInfo::exists(env.info(id).savePath); }, 60000);
    const TorrentSnapshot s = e.be->snapshot(tid);
    const TransferInfo t = env.info(id);
    qInfo("after the start (settled %d): old %d (%lld B) new %d (%lld B); row %s / %s / %s; plugin %s paused %d finished %d", int(settled), int(QFileInfo::exists(a)),
          QFileInfo(a).size(), int(QFileInfo::exists(b)), QFileInfo(b).size(), qPrintable(t.name), qPrintable(t.savePath), qPrintable(t.statusText),
          qPrintable(s.name), int(s.paused), int(s.finished));
    QCOMPARE(readFile(t.savePath), data);
    QVERIFY2(!(QFileInfo::exists(b) && QFileInfo(b).size() == 0), "an empty placeholder stays under the new name");
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).renaming; }, 20000));
    QCOMPARE(readFile(b), data);   // the rest of the rename: done
    QVERIFY(!QFileInfo::exists(a));
}

void TstEngineRenameReview2::removeThenStop()
{
    QString tid;
    const QString id = setupSeededFolder(QStringLiteral("r2-remove"), 2000, &tid);
    QVERIFY(!id.isEmpty());
    {
        Env env(QStringLiteral("r2-remove"), false, true);
        auto e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"));
        QVERIFY(startNode(*e));
        env.engineUp(e->be, e->plugin.get());
        QVERIFY(QTest::qWaitFor([&] { return env.engine->canRenameDownload(id); }, 30000));
        QString err;
        QVERIFY2(env.engine->renameDownload(id, QStringLiteral("Big R"), QString(), &err), qPrintable(err));
        QTest::qWait(20);
        env.engine->removeDownload(id, FileRemoval::Keep);
        qInfo("rows right after the removal: %d", int(env.engine->downloads().size()));
        env.engineDown(true);   // the program closes at once
        e.reset();
    }
    Env env(QStringLiteral("r2-remove"), false, true);
    const QString inc = env.root + QStringLiteral("/incoming");
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    env.engineUp(e.be, e.plugin.get());
    QTest::qWait(4000);
    qInfo("after the start: rows %d, torrent in the session %d (paused %d), files under Big %d, under Big R %d", int(env.engine->downloads().size()),
          int(e.be->torrents().contains(tid)), int(e.be->snapshot(tid).paused), countFiles(inc + QStringLiteral("/Big")),
          countFiles(inc + QStringLiteral("/Big R")));
    QVERIFY(QTest::qWaitFor([&] { return env.engine->downloads().isEmpty() && !e.be->torrents().contains(tid); }, 60000));
    const bool back = !env.engine->downloads().isEmpty() || e.be->torrents().contains(tid);
    const int nOld = countFiles(inc + QStringLiteral("/Big")), nNew = countFiles(inc + QStringLiteral("/Big R"));
    env.engineDown(true);
    QVERIFY2(!back, "a download removed while its rename ran is back after the program closed and started");
    QCOMPARE(nOld + nNew, 2000);   // removed with "keep the files": all of them, under one name
    QVERIFY(nOld == 0 || nNew == 0);
}

// A finished eD2k file renamed to "beta.bin"; a torrent with a file beta.bin (other content) added later in that folder
void TstEngineRenameReview2::torrentOverRenamedFile()
{
    Env env(QStringLiteral("r2-over"));
    const QString inc = env.root + QStringLiteral("/incoming");
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    // [iss-12] review 3: of another size (a file of the torrent's name and size is taken as its data, docs/API.md)
    const QByteArray mine = randomBytes(900 * 1024 + 77, 4100), theirs = randomBytes(900 * 1024 + 1, 4101);
    writeFile(env.root + QStringLiteral("/seed/beta.bin"), theirs);
    const QByteArray tor = makeTorrent(env.root + QStringLiteral("/seed/beta.bin"));
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/B.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QString err;
    s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err);
    QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 30000));
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    SourceConfig c;
    c.data = mine;
    const SearchSource src = ed->addSource(QStringLiteral("ed2k://over"), c, QStringLiteral("192.0.2.31:4662"));
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    DownloadRequest r;
    r.name = QStringLiteral("alpha.bin");
    r.size = mine.size();
    r.hashes = hashesOf(mine, 2);
    r.sources = {src};
    const QString idA = env.engine->download(r);
    QVERIFY(env.waitDone(idA, 60000));
    QVERIFY2(env.engine->renameDownload(idA, QStringLiteral("beta.bin"), QString(), &err), qPrintable(err));
    QCOMPARE(readFile(inc + QStringLiteral("/beta.bin")), mine);
    DownloadRequest rb;
    rb.uri = env.root + QStringLiteral("/B.torrent");
    const QString idB = env.engine->download(rb);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).id.isEmpty(); }, 10000));
    e.ctl->addPeer(tid, s.endpoint());
    QTest::qWait(8000);
    const QByteArray now = readFile(inc + QStringLiteral("/beta.bin"));
    qInfo("B: %s; incoming/beta.bin is the renamed eD2k file: %d; is B's data: %d; B save %s", qPrintable(env.info(idB).statusText), int(now == mine),
          int(now == theirs), qPrintable(env.info(idB).savePath));
    QVERIFY2(now == mine, "the renamed finished file was overwritten by a torrent added later");
    QVERIFY2(env.waitDone(idB, 60000), qPrintable(env.info(idB).statusText));
    QCOMPARE(env.info(idB).name, QStringLiteral("beta (2).bin"));
    QCOMPARE(readFile(inc + QStringLiteral("/beta (2).bin")), theirs);
    QCOMPARE(readFile(inc + QStringLiteral("/beta.bin")), mine);
}

// The same without any rename (is it older behaviour?)
void TstEngineRenameReview2::torrentOverFinishedFileNoRename()
{
    Env env(QStringLiteral("r2-over-norename"));
    const QString inc = env.root + QStringLiteral("/incoming");
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    // [iss-12] review 3: of another size (a file of the torrent's name and size is taken as its data, docs/API.md)
    const QByteArray mine = randomBytes(900 * 1024 + 77, 4100), theirs = randomBytes(900 * 1024 + 1, 4101);
    writeFile(env.root + QStringLiteral("/seed/beta.bin"), theirs);
    const QByteArray tor = makeTorrent(env.root + QStringLiteral("/seed/beta.bin"));
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/B.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QString err;
    s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err);
    QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 30000));
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    SourceConfig c;
    c.data = mine;
    const SearchSource src = ed->addSource(QStringLiteral("ed2k://over"), c, QStringLiteral("192.0.2.31:4662"));
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    DownloadRequest r;
    r.name = QStringLiteral("beta.bin");
    r.size = mine.size();
    r.hashes = hashesOf(mine, 2);
    r.sources = {src};
    const QString idA = env.engine->download(r);
    QVERIFY(env.waitDone(idA, 60000));
    QCOMPARE(readFile(inc + QStringLiteral("/beta.bin")), mine);
    DownloadRequest rb;
    rb.uri = env.root + QStringLiteral("/B.torrent");
    const QString idB = env.engine->download(rb);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).id.isEmpty(); }, 10000));
    e.ctl->addPeer(tid, s.endpoint());
    QTest::qWait(8000);
    const QByteArray now = readFile(inc + QStringLiteral("/beta.bin"));
    qInfo("B: %s; incoming/beta.bin is the renamed eD2k file: %d; is B's data: %d; B save %s", qPrintable(env.info(idB).statusText), int(now == mine),
          int(now == theirs), qPrintable(env.info(idB).savePath));
    QVERIFY2(now == mine, "(no rename) a finished eD2k file was overwritten by a torrent added later: older behaviour");
    QVERIFY2(env.waitDone(idB, 60000), qPrintable(env.info(idB).statusText));
    QCOMPARE(env.info(idB).name, QStringLiteral("beta (2).bin"));
    QCOMPARE(readFile(inc + QStringLiteral("/beta (2).bin")), theirs);
    QCOMPARE(readFile(inc + QStringLiteral("/beta.bin")), mine);
    // a restart keeps it so
    env.engineDown(true);
    env.engineUp(e.be, e.plugin.get());
    QTest::qWait(2000);
    QCOMPARE(readFile(inc + QStringLiteral("/beta.bin")), mine);
    QCOMPARE(env.info(idB).name, QStringLiteral("beta (2).bin"));
}

// Torrent A seeds alpha.bin; torrent C (other content, file alpha.bin) is added later in that folder
void TstEngineRenameReview2::clashWayOut()
{
    Env env(QStringLiteral("r2-clash"));
    const QString inc = env.root + QStringLiteral("/incoming");
    const QByteArray a = randomBytes(600 * 1024 + 3, 4200), c = randomBytes(500 * 1024 + 9, 4201);
    writeFile(env.root + QStringLiteral("/seedA/alpha.bin"), a);
    writeFile(env.root + QStringLiteral("/seedC/alpha.bin"), c);
    const QByteArray torA = makeTorrent(env.root + QStringLiteral("/seedA/alpha.bin")), torC = makeTorrent(env.root + QStringLiteral("/seedC/alpha.bin"));
    const QString tidA = idOf(torA), tidC = idOf(torC);
    writeFile(env.root + QStringLiteral("/A.torrent"), torA);
    writeFile(env.root + QStringLiteral("/C.torrent"), torC);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QString err;
    s.be->addTorrent(QString(), torA, env.root + QStringLiteral("/seedA"), false, {}, &err);
    s.be->addTorrent(QString(), torC, env.root + QStringLiteral("/seedC"), false, {}, &err);
    QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tidA).finished && s.be->snapshot(tidC).finished; }, 30000));
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    DownloadRequest ra;
    ra.uri = env.root + QStringLiteral("/A.torrent");
    const QString idA = env.engine->download(ra);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tidA).id.isEmpty(); }, 10000));
    e.ctl->addPeer(tidA, s.endpoint());
    QVERIFY(env.waitDone(idA, 60000));
    DownloadRequest rc;
    rc.uri = env.root + QStringLiteral("/C.torrent");
    const QString idC = env.engine->download(rc);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tidC).id.isEmpty(); }, 10000));
    e.ctl->addPeer(tidC, s.endpoint());
    QTest::qWait(4000);
    QString why;
    const bool can = env.engine->canRenameDownload(idC, &why);
    qInfo("C: state %d '%s' error '%s'; can rename %d '%s'", int(env.info(idC).state), qPrintable(env.info(idC).statusText),
          qPrintable(env.info(idC).errorText), int(can), qPrintable(why));
    const Answer ren = renameAndWait(env, idC, QStringLiteral("alpha (C).bin"));
    qInfo("rename C: accepted %d ok %d '%s'", int(ren.accepted), int(ren.ok), qPrintable(ren.text));
    QDir().mkpath(env.root + QStringLiteral("/elsewhere"));
    const bool moved = env.engine->setDownloadTarget(idC, env.root + QStringLiteral("/elsewhere"));
    qInfo("Change Destination of C: %d", int(moved));
    env.engine->resume(idC);
    QTest::qWait(3000);
    qInfo("C after resume: state %d '%s'; alpha.bin is A's: %d", int(env.info(idC).state), qPrintable(env.info(idC).statusText),
          int(readFile(inc + QStringLiteral("/alpha.bin")) == a));
    // the way out the status names: rename A
    const Answer renA = renameAndWait(env, idA, QStringLiteral("alpha (A).bin"));
    qInfo("rename A: accepted %d ok %d '%s'", int(renA.accepted), int(renA.ok), qPrintable(renA.text));
    env.engine->resume(idC);
    const bool cDone = env.waitDone(idC, 30000);
    qInfo("C done %d ('%s'); A's file intact %d; C's file %d", int(cDone), qPrintable(env.info(idC).statusText),
          int(readFile(inc + QStringLiteral("/alpha (A).bin")) == a), int(readFile(inc + QStringLiteral("/alpha.bin")) == c));
    QVERIFY(readFile(inc + QStringLiteral("/alpha (A).bin")) == a || readFile(inc + QStringLiteral("/alpha.bin")) == a);
    QVERIFY2(renA.accepted && renA.ok, "the older torrent cannot be renamed while the newcomer exists");
    QCOMPARE(readFile(inc + QStringLiteral("/alpha (A).bin")), a);
    QVERIFY2(cDone, "the newcomer never gets its own name");
    QCOMPARE(readFile(env.info(idC).savePath), c);
    QVERIFY2(moved || ren.ok, "no way out works for the newcomer");
}

// [del-611] A Change Destination whose move takes long (each rename() waits 4 s): the row completes where the move
// put its file, and the row, the library and the backend name that folder (the completion used to take the folder
// the move left, from a status of the backend that was older than the move: clashWayOut on a loaded machine). And a
// stop in the middle of the move, clean or killed: after the next start one copy of the file, where the row, the
// library and the backend say it is, and the row completes from it (the seed is not there any more)
void TstEngineRenameReview2::slowMove_data()
{
    QTest::addColumn<QString>("mode");
    QTest::newRow("complete") << QStringLiteral("complete");
    QTest::newRow("clean stop") << QStringLiteral("stop");
    QTest::newRow("kill before a file moved") << QStringLiteral("kill");
    QTest::newRow("kill between the files") << QStringLiteral("killBetween");
    // [net-611] the order a row started late can see (a paused or queued one): the backend's move again ends before the
    // row takes the cut move up (the seam MX_ENGINE_TEST_CUT_TAKE_AFTER_REPORT: taken up only right after that report,
    // from a snapshot that still tells of the cut move). It stayed "Moving..." for ever
    QTest::newRow("kill between the files, the move ends before the row takes it up") << QStringLiteral("killBetween+late");
}

void TstEngineRenameReview2::slowMove()
{
    QFETCH(QString, mode);
    if (shimPath().isEmpty())
        QSKIP("needs fallback_shim (Linux)");
    const bool late = mode.endsWith(QLatin1String("+late"));
    if (late) mode.chop(5);
    { Env fresh(QStringLiteral("r2-slowmove")); }
    QCOMPARE(runChildProcess({QStringLiteral("slowmove"), mode},
                             {QStringLiteral("LD_PRELOAD=") + shimPath(), QStringLiteral("REVIEW_SLOW_RENAME=/slow target/"),
                              QStringLiteral("REVIEW_SLOW_RENAME_MS=4000")}),
             mode.startsWith(QLatin1String("kill")) ? 9 : 0);
    Env env(QStringLiteral("r2-slowmove"), true, true);
    const QString inc = env.root + QStringLiteral("/incoming");
    const QString oldTop = inc + QStringLiteral("/Pack"), newTop = inc + QStringLiteral("/slow target/Pack");
    const QString idC = QString::fromUtf8(readFile(env.root + QStringLiteral("/ids.txt")));
    const QByteArray torC = readFile(env.root + QStringLiteral("/C.torrent"));
    const QString tidC = idOf(torC);
    QVERIFY(!idC.isEmpty() && !tidC.isEmpty());
    if (mode == QLatin1String("complete")) {
        const QStringList seen = QString::fromUtf8(readFile(env.root + QStringLiteral("/slow.txt"))).split(QLatin1Char('\n'));
        QCOMPARE(seen.size(), 3);
        QCOMPARE(QDir::cleanPath(seen.at(0)), newTop);   // the row's path when it completed
        QCOMPARE(QDir::cleanPath(seen.at(1)), newTop);
        QCOMPARE(QDir::cleanPath(seen.at(2)), QFileInfo(newTop).absolutePath());
    }
    auto where = [&] {
        QString w;
        for (const QString &f : {QStringLiteral("one.bin"), QStringLiteral("two.bin")})
            w += QStringLiteral(" %1: old %2 new %3").arg(f).arg(QFileInfo(oldTop + QLatin1Char('/') + f).size()).arg(QFileInfo(newTop + QLatin1Char('/') + f).size());
        return w;
    };
    qInfo("after the stop:%s", qPrintable(where()));
    BtNode s(env.root + QStringLiteral("/nodeS2"));   // the seed again, for what is missing
    QVERIFY(startNode(s));
    QString err;
    s.be->addTorrent(QString(), torC, env.root + QStringLiteral("/seedC"), false, {}, &err);
    QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tidC).finished; }, 30000));
    struct Seam {
        bool on;
        explicit Seam(bool o) : on(o) { if (on) qputenv("MX_ENGINE_TEST_CUT_TAKE_AFTER_REPORT", "1"); }
        ~Seam() { if (on) qunsetenv("MX_ENGINE_TEST_CUT_TAKE_AFTER_REPORT"); }
    } seam(late);
    auto e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(*e));
    env.engineUp(e->be, e->plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    QVERIFY(QTest::qWaitFor([&] { return !e->be->snapshot(tidC).id.isEmpty(); }, 30000));
    e->ctl->addPeer(tidC, s.endpoint());
    const bool done = env.waitDone(idC, 60000);
    QTest::qWait(3000);
    const TransferInfo t = env.info(idC);
    const QString backend = e->be->snapshot(tidC).savePath;
    qInfo("after the start: done %d state %d '%s' path '%s' error '%s' move error '%s'; the backend's folder '%s';%s", int(done), int(t.state),
          qPrintable(t.statusText), qPrintable(t.savePath), qPrintable(t.errorText),
          qPrintable(env.engine->debugInfo(idC).value(QStringLiteral("moveError")).toString()), qPrintable(backend), qPrintable(where()));
    QVERIFY2(done, qPrintable(t.statusText));
    QCOMPARE(QDir::cleanPath(t.savePath), newTop);   // where the user moved it
    QCOMPARE(QDir::cleanPath(backend), QFileInfo(newTop).absolutePath());
    QCOMPARE(readFile(newTop + QStringLiteral("/one.bin")), slowC1());
    QCOMPARE(readFile(newTop + QStringLiteral("/two.bin")), slowC2());
    QVERIFY2(!QFileInfo::exists(oldTop + QStringLiteral("/one.bin")) && !QFileInfo::exists(oldTop + QStringLiteral("/two.bin")),
             "a copy of a file is left in the folder it left");
    Library *lib = env.library.get();
    auto shared = [&](const QString &p) {
        for (const SharedFile &sf : lib->sharedFiles())
            if (QDir::cleanPath(sf.path) == QDir::cleanPath(p)) return true;
        return false;
    };
    lib->rescan();
    QVERIFY2(QTest::qWaitFor([&] { return !lib->isScanning() && shared(newTop + QStringLiteral("/one.bin")) && shared(newTop + QStringLiteral("/two.bin")); }, 30000),
             "the finished files are not shared where they are");
}

// The legitimate case of the add: a torrent added to the folder that holds its data already (to seed it): its
// file is checked, never renamed, and it seeds
void TstEngineRenameReview2::torrentSeedsWhatIsThere()
{
    Env env(QStringLiteral("r2-seed-there"));
    const QString inc = env.root + QStringLiteral("/incoming");
    const QByteArray data = randomBytes(1200 * 1024 + 7, 4300);
    writeFile(inc + QStringLiteral("/gamma.bin"), data);
    const QByteArray tor = makeTorrent(inc + QStringLiteral("/gamma.bin"));
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/G.torrent"), tor);
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    DownloadRequest r;
    r.uri = env.root + QStringLiteral("/G.torrent");
    r.ifExists = int(IfExists::UseMine);   // [ask-612] to seed what is there (a new name is the default; the window asks)
    const QString id = env.engine->download(r);
    QVERIFY2(env.waitDone(id, 60000), qPrintable(env.info(id).statusText));
    QTest::qWait(2000);
    QCOMPARE(env.info(id).name, QStringLiteral("gamma.bin"));
    QCOMPARE(readFile(inc + QStringLiteral("/gamma.bin")), data);
    QVERIFY(!QFileInfo::exists(inc + QStringLiteral("/gamma (2).bin")));
    const TorrentSnapshot s = e.be->snapshot(tid);
    QVERIFY(s.finished && !s.paused);
    QCOMPARE(int(s.have.count(true)), s.numPieces);
    // and a second instance downloads it from there
    BtNode f(env.root + QStringLiteral("/nodeF"));
    QVERIFY(startNode(f));
    QString err;
    QCOMPARE(f.be->addTorrent(QString(), tor, env.root + QStringLiteral("/f"), false, {}, &err), tid);
    f.ctl->addPeer(tid, e.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return f.be->snapshot(tid).finished; }, 60000));
    QCOMPARE(readFile(env.root + QStringLiteral("/f/gamma.bin")), data);
}

// Point 8: a name of the form of our working files is refused, except the item's own (the name it had)
void TstEngineRenameReview2::originalNameBack()
{
    Env env(QStringLiteral("r2-own-name"));
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(300 * 1024 + 9, 4400);
    SourceConfig c;
    c.data = data;
    const SearchSource src = ed->addSource(QStringLiteral("ed2k://own"), c, QStringLiteral("192.0.2.44:4662"));
    env.engineUp();
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    DownloadRequest r;
    r.name = QStringLiteral("Recording.part");
    r.size = data.size();
    r.hashes = hashesOf(data, 2);
    r.sources = {src};
    const QString id = env.engine->download(r);
    QVERIFY(env.waitDone(id, 60000));
    const QString inc = env.root + QStringLiteral("/incoming");
    QString err;
    QVERIFY2(env.engine->renameDownload(id, QStringLiteral("Recording.wav"), QString(), &err), qPrintable(err));
    QVERIFY(!env.engine->renameDownload(id, QStringLiteral("Other.part"), QString(), &err));   // not its own name
    QVERIFY2(env.engine->renameDownload(id, QStringLiteral("Recording.part"), QString(), &err), qPrintable(err));   // its own
    QCOMPARE(env.info(id).name, QStringLiteral("Recording.part"));
    QCOMPARE(readFile(inc + QStringLiteral("/Recording.part")), data);
}

// Point 7: a download of one file of a torrent of two (as a promoted download of another network holds it: the
// file inside the torrent's folder), whose record holds '\\': no Windows record of 5.15 to repair, its save path
// stays the file (the other file of the torrent is not on the disk)
void TstEngineRenameReview2::windowsRecordOneFile()
{
    Env env(QStringLiteral("r2-winrec-one"), false);
    const QString incoming = env.root + QStringLiteral("/incoming");
    const QString top = env.root + QStringLiteral("/seed/Pack");
    writeFile(top + QStringLiteral("/one.bin"), randomBytes(300000, 4500));
    writeFile(top + QStringLiteral("/two.bin"), randomBytes(200000, 4501));
    const QByteArray tor = makeTorrent(top);
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/Pack.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(startNode(s));
    QString err;
    QCOMPARE(s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
    QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 30000));
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(startNode(e));
    env.engineUp(e.be, e.plugin.get());
    DownloadRequest r;
    r.uri = env.root + QStringLiteral("/Pack.torrent");
    const int one = fileIndexOf(tor, QStringLiteral("one.bin"));   // [iss-12 round 6] not "file 0": two.bin on the Mac
    QVERIFY(one >= 0);
    r.wantedFiles = {one};
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).id.isEmpty(); }, 10000));
    e.ctl->addPeer(tid, s.endpoint());
    QVERIFY2(env.waitDone(id, 60000), qPrintable(env.info(id).statusText));
    QTest::qWait(1000);
    const QString file = QDir::cleanPath(env.info(id).savePath);
    qInfo("the record: %s", qPrintable(file));
    env.engineDown(true);
    {   // the path as a Windows record holds it ('\\' inside), as 5.15 wrote it for a download of one file
        DownloadsDao dao(env.db.get());
        DownloadRecord rec;
        QVERIFY(dao.get(id, &rec));
        const QString rel = QDir(incoming).relativeFilePath(file);
        const QString first = QDir(incoming).relativeFilePath(file) + QStringLiteral("/one.bin");   // Pack/one.bin
        Q_UNUSED(rel)
        rec.savePath = incoming + QLatin1Char('/') + QString(first).replace(QLatin1Char('/'), QLatin1Char('\\'));
        rec.isBundle = false;   // as a download of one file (promoted from another network) holds it
        QVERIFY(dao.upsert(rec));
        env.db->flush();
    }
    env.engineUp(e.be, e.plugin.get());
    QTest::qWait(3000);
    const QString after = QDir::cleanPath(QString(env.info(id).savePath).replace(QLatin1Char('\\'), QLatin1Char('/')));
    env.engineDown(true);
    QVERIFY2(QFileInfo(after).isFile(), qPrintable(after));   // still the file, not turned into the folder
}

// [eng-1] by hand: MX_TEST_SETUP_RUNS=n repeats the set-up of the 2,000 file seed and counts the ones that stop
void TstEngineRenameReview2::setupRepeat()
{
    const int runs = qEnvironmentVariableIntValue("MX_TEST_SETUP_RUNS");
    if (runs <= 0)
        QSKIP("set MX_TEST_SETUP_RUNS=n");
    int failed = 0;
    for (int i = 0; i < runs; ++i) {
        QElapsedTimer t;
        t.start();
        QString tid;
        const bool ok = !setupSeededFolder(QStringLiteral("r2-repeat"), 2000, &tid).isEmpty();
        if (!ok) ++failed;
        qInfo("setup run %d: %s in %lld ms (%d of %d failed so far)", i, ok ? "ok" : "FAILED", t.elapsed(), failed, i + 1);
    }
    qInfo("setup: %d of %d failed", failed, runs);
    QCOMPARE(failed, 0);
}

int main(int argc, char **argv)
{
    if (argc >= 3 && std::strcmp(argv[1], "--child") == 0) {
        QCoreApplication app(argc, argv);
        registerMetaTypes();
        const QString what = QString::fromLocal8Bit(argv[2]);
        if (what == QLatin1String("paused") && argc >= 6)
            return childPaused(std::atoi(argv[3]), std::atoi(argv[4]) != 0, QString::fromLocal8Bit(argv[5]));
        if (what == QLatin1String("slowmove") && argc >= 4)   // [del-611]
            return childSlowMove(QString::fromLocal8Bit(argv[3]));
        if (what == QLatin1String("rename") && argc >= 6)
            return childRename(QString::fromLocal8Bit(argv[3]), QString::fromLocal8Bit(argv[4]), std::strcmp(argv[5], "ed2k") == 0);
        return 2;
    }
    QCoreApplication app(argc, argv);
    TstEngineRenameReview2 tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "tst_engine_rename_review2.moc"

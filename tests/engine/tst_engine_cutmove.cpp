// SPDX-License-Identifier: GPL-3.0-or-later
// [net-611] A Change Destination of a torrent to another drive, cut by a stop in the middle of the copy of its second file
// (taken over from the second review of 6.11). cutmove_shim (Linux) makes rename() into ".../otherdrive/" fail with
// EXDEV in the child, so libtorrent copies: it gives a copy its full size first, copies, and deletes the sources only
// after all copies. At the next start (in this process, without the shim), the new folder shared:
//   old folder deleted           the files are in the new folder only and the folder it left is gone from a drive that
//                                is there: taken there (each is the move's own: born after the move began, of the
//                                torrent's size), checked in full before it counts as complete
//   old drive there              the files are in both: the copies are the move's own (and their content is the old
//                                files' or zeros), deleted by the engine's rules and the move done again
//   clean stop, old folder deleted   as the first, the stop waits in the copy
//   late clean stop, old folder deleted   the move begins when most pieces are there and the stop is a clean one: the
//                                resume data claims pieces of the cut copy (libtorrent looks at sizes only, and no
//                                check after an unclean stop runs); the full check finds them missing
//   unproven copy                a copy in the new folder that is not of the torrent's size (cut by something else):
//                                nothing deleted, it stays in the old folder, the files there are never offered
//   user's file at the new place a file of the user's (older than the move) put where a copy was, the old folder
//                                deleted: not taken as the torrent's, nothing written into it
//   old drive away               the drive of the folder it left is not mounted (the drive the child notes is one that
//                                is not there: MX_BT_TEST_MOVE_FROM_ROOT): nothing is decided, it waits paused in the
//                                old folder, the files in the new one are not offered. Until the third review this row
//                                expected "done"; libtorrent deletes the sources only after all copies, so with the
//                                drive away that cannot be told
//                                Once the drive is back (a later start) it is settled: the copies proven, deleted, moved
//                                again, complete in the new folder, nothing withheld there
//   the user's own file at the place, old drive there   after the crash the user deletes the cut copy and puts a file
//                                of the same size there (born after the move began): its content is neither the old
//                                file's nor zeros: not deleted, not written into, not offered, it stays in the old folder
//   the user's own file at the place, old drive away   the same with the drive away: it waits, nothing touched
#include <QtTest/QTest>

#include <QtCore/QProcess>
#include <QtCore/QElapsedTimer>
#include <QtCore/QCborValue>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/torrent_info.hpp>

#include <cstring>

#include "bt_node.h"
#include "torrent_files.h"
#include "engine_env.h"
#include "core/dao.h"
#include "mx/file_fate.h"

#include <QtCore/QJsonDocument>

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
const QByteArray &c1() { static const QByteArray c = randomBytes(450 * 1024 + 9, 5211); return c; }
const QByteArray &c2() { static const QByteArray c = randomBytes(470 * 1024 + 3, 5212); return c; }

int childMove(bool clean, bool late, bool away)
{
    if (away) qputenv("MX_BT_TEST_MOVE_FROM_ROOT", "/nonexistent-drive-611|uuid:0000-611");   // noted as the drive it leaves
    Env env(QStringLiteral("rev2-cutmove"), true, true);
    writeFile(env.root + QStringLiteral("/seedC/Pack/one.bin"), c1());
    writeFile(env.root + QStringLiteral("/seedC/Pack/two.bin"), c2());
    const QByteArray tor = makeTorrent(env.root + QStringLiteral("/seedC/Pack"));
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/C.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    if (!s.startWithin(60000)) return 2;
    QString err;
    s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seedC"), false, {}, &err);
    if (!QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 30000)) return 3;
    auto e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"), /*limitLan*/ true);
    if (!e->startWithin(60000)) return 4;
    e->ctl->setRateLimits(150 * 1024, 0);
    env.engineUp(e->be, e->plugin.get());
    DownloadRequest rc;
    rc.uri = env.root + QStringLiteral("/C.torrent");
    const QString id = env.engine->download(rc);
    writeFile(env.root + QStringLiteral("/ids.txt"), id.toUtf8());
    if (!QTest::qWaitFor([&] { return !e->be->snapshot(tid).id.isEmpty(); }, 10000)) return 5;
    e->ctl->addPeer(tid, s.endpoint());
    const qint64 total = c1().size() + c2().size();
    if (!QTest::qWaitFor([&] { return e->be->snapshot(tid).totalDone > total * (late ? 75 : 70) / 100; }, 60000)) return 6;
    if (late) {   // the seed stops: it stays incomplete, and its resume data claims what it got (saved every 30 s)
        s.be->pauseTorrent(tid);
        QTest::qWait(35000);
    }
    qInfo("child: %lld of %lld bytes; moving to the other drive", e->be->snapshot(tid).totalDone, total);
    if (!clean) qputenv("REV2_KILL_TRUNC_AT", "2");   // the copy of the second file has its size, then the kill
    else {
        qputenv("REV2_SLOW_AFTER_TRUNC", "2");   // the copy of the second file is slow
        qputenv("REV2_SLOW_COPY_MS", "15000");
    }
    if (qEnvironmentVariableIsSet("REV2_PAUSE_BEFORE_MOVE")) env.engine->pause(id);   // [net-611] the user paused it
    if (!env.engine->setDownloadTarget(id, env.root + QStringLiteral("/otherdrive/target"))) return 7;
    if (clean) {
        QTest::qWait(3000);
        QElapsedTimer t;
        t.start();
        qInfo("child: a clean stop in the middle of the copy");
        env.engineDown(true);
        e.reset();
        qInfo("child: stopped after %lld ms", t.elapsed());
        return 0;
    }
    QTest::qWait(10000);
    return 8;   // not killed: the move did not copy
}

// [net-611] A row whose torrent's files are being moved to another drive (slow copies) is removed in the middle of the
// move (taken over from the third review: removedWhileMoving). The removal waits for the end of the move:
//   keep      kept with its files where they are then (the new folder): its incomplete files are withheld there, its
//             kept record notes them there; nothing incomplete is offered
//   delete    its files go where they are then; nothing of the move stays in the new folder, a file of the user's
//             there stays
//   complete  the torrent completes while it moves: afterwards nothing is in the old folder, the files are complete in
//             the new one, and where a note of it is kept (the backend's, without its row, or a kept record) it says the
//             new folder
// Runs in a child under the shim (renames into .../otherdrive/ fail with EXDEV); 0 when every check held
#define CHILD_CHECK(cond, what)                                                                                                     \
    do {                                                                                                                            \
        if (!(cond)) {                                                                                                              \
            qWarning("child check failed: %s", what);                                                                               \
            ++failed;                                                                                                               \
        }                                                                                                                           \
    } while (0)
int childRemove(const QString &mode)
{
    Env env(QStringLiteral("cutmove-rm-") + mode, true);
    writeFile(env.root + QStringLiteral("/seedC/Pack/one.bin"), c1());
    writeFile(env.root + QStringLiteral("/seedC/Pack/two.bin"), c2());
    const QByteArray tor = makeTorrent(env.root + QStringLiteral("/seedC/Pack"));
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/C.torrent"), tor);
    const QString to = env.root + QStringLiteral("/otherdrive/target");
    const QString mine = to + QStringLiteral("/mine.txt");   // the user's, in the folder it goes to
    writeFile(mine, "the user's own note");
    BtNode s(env.root + QStringLiteral("/nodeS"));
    if (!s.startWithin(60000)) return 2;
    QString err;
    s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seedC"), false, {}, &err);
    if (!QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 30000)) return 3;
    auto e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"), true);
    if (!e->startWithin(60000)) return 4;
    e->ctl->setRateLimits(150 * 1024, 0);
    LibraryDao(env.db.get()).addFolder(env.root + QStringLiteral("/otherdrive"), true);
    env.engineUp(e->be, e->plugin.get());
    DownloadRequest rc;
    rc.uri = env.root + QStringLiteral("/C.torrent");
    const QString id = env.engine->download(rc);
    if (!QTest::qWaitFor([&] { return !e->be->snapshot(tid).id.isEmpty(); }, 10000)) return 5;
    e->ctl->addPeer(tid, s.endpoint());
    const qint64 total = c1().size() + c2().size();
    if (!QTest::qWaitFor([&] { return e->be->snapshot(tid).totalDone > total * 6 / 10; }, 60000)) return 6;
    if (mode != QLatin1String("complete")) {
        s.be->pauseTorrent(tid);   // nothing more arrives
        QTest::qWait(1000);
    }
    qInfo() << "child: before the move" << e->be->snapshot(tid).totalDone << "of" << total;
    qputenv("REV2_SLOW_AFTER_TRUNC", "1");
    qputenv("REV2_SLOW_COPY_MS", "700");
    if (!env.engine->setDownloadTarget(id, to)) return 7;
    QTest::qWait(300);
    env.engine->removeDownload(id, mode == QLatin1String("delete") ? FileRemoval::Delete : FileRemoval::Keep);
    // the move ends, then the removal: the row goes, and its torrent leaves the session (or goes on without its row)
    const bool gone = QTest::qWaitFor([&] { return env.engine->transfer(id).id.isEmpty(); }, 120000);
    qunsetenv("REV2_SLOW_COPY_MS");
    int failed = 0;
    CHILD_CHECK(gone, "the row did not go");
    CHILD_CHECK(QTest::qWaitFor([&] { return !e->be->torrents().contains(tid) || e->be->snapshot(tid).noRow; }, 60000),   // [small-612] was not looked at
                "the torrent neither left the session nor went on without its row");
    QTest::qWait(3000);   // a delete runs when the torrent has left
    env.library->rescan();
    CHILD_CHECK(QTest::qWaitFor([&] { return !env.library->isScanning(); }, 30000), "the library's scan did not end");
    env.library->waitIdle(30000);
    QTest::qWait(2000);
    const QString o1 = env.root + QStringLiteral("/incoming/Pack/one.bin"), o2 = env.root + QStringLiteral("/incoming/Pack/two.bin");
    const QString n1 = to + QStringLiteral("/Pack/one.bin"), n2 = to + QStringLiteral("/Pack/two.bin");
    qInfo() << "child: after: new" << QFileInfo(n1).size() << (readFile(n1) == c1()) << QFileInfo(n2).size() << (readFile(n2) == c2())
            << "| old" << QFileInfo::exists(o1) << QFileInfo::exists(o2);
    QStringList offeredIncomplete;
    for (const SharedFile &f : env.library->sharedFiles()) {
        const QString p = QDir::cleanPath(f.path);
        if ((p.endsWith(QLatin1String("/one.bin")) && readFile(p) != c1()) || (p.endsWith(QLatin1String("/two.bin")) && readFile(p) != c2()))
            offeredIncomplete << p;
    }
    qInfo() << "child: offered incomplete:" << offeredIncomplete;
    CHILD_CHECK(offeredIncomplete.isEmpty(), "an incomplete file of the removed row is offered");
    CHILD_CHECK(readFile(mine) == "the user's own note", "the user's file in the new folder was touched");
    CHILD_CHECK(!QFileInfo::exists(o1) && !QFileInfo::exists(o2), "files stay in the folder it left");
    const QByteArray withheldList = readFile(env.root + QStringLiteral("/withheld-files.json"));
    if (mode == QLatin1String("keep")) {
        CHILD_CHECK(QFileInfo::exists(n1) && QFileInfo::exists(n2), "the kept files are not in the new folder");
        QStringList keptAt;
        for (const TransferInfo &k : env.engine->keptDownloads())
            if (k.id == id) keptAt << k.savePath;
        qInfo() << "child: kept at" << keptAt;
        CHILD_CHECK(keptAt.size() == 1 && keptAt.first().startsWith(to), "the kept record does not note the new folder");
        if (readFile(n2) != c2()) CHILD_CHECK(withheldList.contains("otherdrive/target/Pack/two.bin"), "the incomplete file is not withheld in the new folder");
    } else if (mode == QLatin1String("delete")) {
        CHILD_CHECK(!QFileInfo::exists(n1) && !QFileInfo::exists(n2), "a file of the deleted row stays in the new folder");
    } else {
        CHILD_CHECK(readFile(n1) == c1() && readFile(n2) == c2(), "the files are not complete in the new folder");
        if (e->be->torrents().contains(tid))
            CHILD_CHECK(QDir::cleanPath(e->be->snapshot(tid).savePath) == QDir::cleanPath(to), "its note without a row is not the new folder");
        for (const TransferInfo &k : env.engine->keptDownloads())
            if (k.id == id) CHILD_CHECK(k.savePath.startsWith(to), "the kept record does not note the new folder");
    }
    env.engineDown(true);
    return failed == 0 ? 0 : 20 + failed;
}

} // namespace

class TstEngineCutMove : public QObject {
    Q_OBJECT
private slots:
    void removedWhileMoving_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::newRow("kept") << QStringLiteral("keep");
        QTest::newRow("deleted") << QStringLiteral("delete");
        QTest::newRow("complete during the move, kept") << QStringLiteral("complete");
    }
    void removedWhileMoving()
    {
        QFETCH(QString, mode);
        const QString shim = qEnvironmentVariable("MX_TEST_MOVE_SHIM");
        if (shim.isEmpty()) QSKIP("needs cutmove_shim");
        QProcess child;
        child.setProcessChannelMode(QProcess::ForwardedChannels);
        QProcessEnvironment pe = QProcessEnvironment::systemEnvironment();
        pe.insert(QStringLiteral("LD_PRELOAD"), shim + QStringLiteral(":") + pe.value(QStringLiteral("LD_PRELOAD")));
        pe.insert(QStringLiteral("REV2_EXDEV"), QStringLiteral("/otherdrive/"));
        child.setProcessEnvironment(pe);
        child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--child-remove"), mode});
        QVERIFY(child.waitForFinished(300000));
        QCOMPARE(int(child.exitStatus()), int(QProcess::NormalExit));
        QCOMPARE(child.exitCode(), 0);
    }
    void cutCopyOldDriveAway_data()
    {
        QTest::addColumn<QString>("old");   // there, deleted (its folder gone, the drive there), away (the drive)
        QTest::addColumn<bool>("clean");
        QTest::addColumn<bool>("late");
        QTest::addColumn<QString>("tamper");
        QTest::addColumn<QString>("during");   // [net-611] what the user does while it waits for the drive (old: away)
        const QString there = QStringLiteral("there"), deleted = QStringLiteral("deleted"), away = QStringLiteral("away");
        QTest::newRow("old folder deleted") << deleted << false << false << QString() << QString();
        QTest::newRow("old drive there") << there << false << false << QString() << QString();
        QTest::newRow("clean stop, old folder deleted") << deleted << true << false << QString() << QString();
        QTest::newRow("late clean stop, old folder deleted") << deleted << true << true << QString() << QString();
        QTest::newRow("unproven copy, old drive there") << there << false << false << QStringLiteral("truncate") << QString();
        QTest::newRow("user's file at the new place, old folder deleted") << deleted << false << false << QStringLiteral("userfile") << QString();
        QTest::newRow("old drive away") << away << false << false << QString() << QString();
        QTest::newRow("the user's own file at the place, old drive there") << there << false << false << QStringLiteral("ownfile") << QString();
        QTest::newRow("the user's own file at the place, old drive away") << away << false << false << QStringLiteral("ownfile") << QString();
        // [net-611] the fourth review: the user's Pause holds over the wait, Change Destination is refused while it waits,
        // and Remove is the way out when the drive never comes back (the copies of the move stay, withheld)
        QTest::newRow("old drive away, paused by the user before") << away << false << false << QString() << QStringLiteral("pausedBefore");
        QTest::newRow("old drive away, paused by the user while it waits") << away << false << false << QString() << QStringLiteral("pausedDuring");
        // [net-612] paused by the program before (with its reason): not the user's Pause, paused for that reason after the wait
        QTest::newRow("old drive away, paused by the program before") << away << false << false << QString() << QStringLiteral("programPausedBefore");
        QTest::newRow("old drive away, Change Destination while it waits") << away << false << false << QString() << QStringLiteral("changeDest");
        QTest::newRow("old drive away, removed while it waits, kept") << away << false << false << QString() << QStringLiteral("removeKeep");
        QTest::newRow("old drive away, removed while it waits, deleted") << away << false << false << QString() << QStringLiteral("removeDelete");
    }
    void cutCopyOldDriveAway()
    {
        QFETCH(QString, old);
        QFETCH(bool, clean);
        QFETCH(bool, late);
        QFETCH(QString, tamper);
        QFETCH(QString, during);
        const QString shim = qEnvironmentVariable("MX_TEST_MOVE_SHIM");
        if (shim.isEmpty()) QSKIP("needs rev2_move_shim");
        QString userFile;
        const QByteArray userData = randomBytes(c2().size(), 5213);
        {
            Env fresh(QStringLiteral("rev2-cutmove"));
            if (tamper == QLatin1String("userfile")) {   // the user's file, made before the move began (on the drive it goes to)
                userFile = fresh.root + QStringLiteral("/otherdrive/mine/two.bin");
                writeFile(userFile, userData);
            }
        }
        QProcess child;
        child.setProcessChannelMode(QProcess::ForwardedChannels);
        QProcessEnvironment pe = QProcessEnvironment::systemEnvironment();
        pe.insert(QStringLiteral("LD_PRELOAD"), shim + QStringLiteral(":") + pe.value(QStringLiteral("LD_PRELOAD")));
        pe.insert(QStringLiteral("REV2_EXDEV"), QStringLiteral("/otherdrive/"));
        if (during == QLatin1String("pausedBefore")) pe.insert(QStringLiteral("REV2_PAUSE_BEFORE_MOVE"), QStringLiteral("1"));
        child.setProcessEnvironment(pe);
        child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--child"), clean ? QStringLiteral("clean") : QStringLiteral("kill"),
                                                              late ? QStringLiteral("late") : QStringLiteral("early"), old});
        QVERIFY(child.waitForFinished(180000));
        qInfo() << "child status" << int(child.exitStatus()) << "code" << child.exitCode();
        if (!clean) QCOMPARE(int(child.exitStatus()), int(QProcess::CrashExit));
        Env env(QStringLiteral("rev2-cutmove"), true, true);
        const QString inc = env.root + QStringLiteral("/incoming");
        const QString oldTop = inc + QStringLiteral("/Pack"), newTop = env.root + QStringLiteral("/otherdrive/target/Pack");
        auto sizes = [&](const QString &top) {
            return QStringLiteral("one %1 two %2").arg(QFileInfo(top + QStringLiteral("/one.bin")).size()).arg(QFileInfo(top + QStringLiteral("/two.bin")).size());
        };
        const QByteArray two = readFile(newTop + QStringLiteral("/two.bin"));
        qInfo() << "after the kill: old" << sizes(oldTop) << "new" << sizes(newTop) << "new two.bin == data" << (two == c2())
                << "zero bytes in it" << two.count('\0');
        if (tamper == QLatin1String("truncate")) {   // cut by something else: not the size libtorrent gives its copy
            QFile f(newTop + QStringLiteral("/two.bin"));
            QVERIFY(f.resize(c2().size() / 2));
        } else if (tamper == QLatin1String("userfile")) {
            QFile::remove(newTop + QStringLiteral("/two.bin"));
            QVERIFY(QFile::rename(userFile, newTop + QStringLiteral("/two.bin")));
        }
        QByteArray own;
        if (tamper == QLatin1String("ownfile")) {   // the reviewer's: the copy deleted, a file of the user's of its size made there
            const QString at = newTop + QStringLiteral("/two.bin");
            const qint64 sz = QFileInfo(at).size();
            QVERIFY(QFile::remove(at));
            QTest::qWait(1100);
            own = QByteArray(int(sz), 'M');
            own.replace(0, 24, "the user's own document.");
            writeFile(at, own);
        }
        // the folder it left is gone at the next start (from its drive, or the drive is away: noted by the child)
        if (old != QLatin1String("there")) QVERIFY(QDir().rename(oldTop, env.root + QStringLiteral("/away-Pack")));
        LibraryDao(env.db.get()).addFolder(env.root + QStringLiteral("/otherdrive"), true);
        const QString id = QString::fromUtf8(readFile(env.root + QStringLiteral("/ids.txt")));
        const QString tid = idOf(readFile(env.root + QStringLiteral("/C.torrent")));
        if (during == QLatin1String("programPausedBefore")) {   // the program had paused it with its reason before the stop
            DownloadsDao dao(env.db.get());
            DownloadRecord r;
            QVERIFY(dao.get(id, &r));
            r.state = int(TransferState::Paused);
            r.errorText = ShownText::untyped(QStringLiteral("Disk full"));
            QVariantMap m = QCborValue::fromCbor(r.engineState).toVariant().toMap();
            m.insert(QStringLiteral("errorPaused"), true);
            r.engineState = QCborValue::fromVariant(m).toCbor();
            QVERIFY(dao.upsert(r));
        }
        auto e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"));
        QVERIFY(e->startWithin(60000));
        env.engineUp(e->be, e->plugin.get());
        QVERIFY(QTest::qWaitFor([&] { return !e->be->snapshot(tid).id.isEmpty(); }, 30000));
        BtNode s(env.root + QStringLiteral("/nodeS2"));   // the seed again, for what is missing
        QVERIFY(s.startWithin(60000));
        QString err;
        s.be->addTorrent(QString(), readFile(env.root + QStringLiteral("/C.torrent")), env.root + QStringLiteral("/seedC"), false, {}, &err);
        QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 30000));
        e->ctl->addPeer(tid, s.endpoint());
        const bool waits = old == QLatin1String("away");
        const bool done = env.waitDone(id, waits ? 15000 : 60000);
        QTest::qWait(3000);
        qInfo() << "completed:" << done;
        const TorrentSnapshot sn = e->be->snapshot(tid);
        const TransferInfo t = env.info(id);
        qInfo() << "after the start: backend folder" << sn.savePath << "finished" << sn.finished << "done" << sn.totalDone << "of" << sn.totalSize
                << "check ppm" << sn.checkPpm << "row state" << int(t.state) << t.statusText << "row path" << t.savePath;
        env.library->rescan();
        QVERIFY2(QTest::qWaitFor([&] { return !env.library->isScanning(); }, 30000), "the library's scan did not end");   // [small-612]
        QTest::qWait(5000);
        env.library->waitIdle(30000);
        qInfo() << "files now: old" << sizes(oldTop) << "new" << sizes(newTop);
        // what the library offers in the new folder: only the torrent's data
        QStringList offeredWrong;
        for (const SharedFile &f : env.library->sharedFiles()) {
            const QString p = QDir::cleanPath(f.path);
            if (p == QDir::cleanPath(newTop + QStringLiteral("/two.bin")) && readFile(p) != c2()) offeredWrong << p;
            if (p == QDir::cleanPath(newTop + QStringLiteral("/one.bin")) && readFile(p) != c1()) offeredWrong << p;
        }
        const bool atNew = QDir::cleanPath(sn.savePath) == QDir::cleanPath(env.root + QStringLiteral("/otherdrive/target"));
        const QByteArray newTwo = readFile(newTop + QStringLiteral("/two.bin"));
        qInfo() << "offered with other data:" << offeredWrong << "; the new two.bin holds the data:" << (newTwo == c2());
        // [net-611] what the user does while it waits
        const QString third = env.root + QStringLiteral("/otherdrive/third");
        bool changeTaken = false, removedGone = false;
        QString backendAfterChange;
        QStringList sharedAfterRemove;
        const QString errorWhileWaiting = t.errorText;
        if (waits && during == QLatin1String("pausedDuring")) env.engine->pause(id);
        if (waits && during == QLatin1String("changeDest")) {
            changeTaken = env.engine->setDownloadTarget(id, third);
            QTest::qWait(3000);
            backendAfterChange = e->be->snapshot(tid).savePath;
            qInfo() << "Change Destination while it waits:" << (changeTaken ? "taken" : "refused") << "; the backend's folder" << backendAfterChange
                    << "; the row" << env.info(id).statusText;
        }
        if (waits && during.startsWith(QLatin1String("remove"))) {
            env.engine->removeDownload(id, during == QLatin1String("removeDelete") ? FileRemoval::Delete : FileRemoval::Keep);
            removedGone = QTest::qWaitFor([&] { return env.engine->transfer(id).id.isEmpty(); }, 60000);
            QTest::qWait(3000);
            env.library->rescan();
            QVERIFY2(QTest::qWaitFor([&] { return !env.library->isScanning(); }, 30000), "the library's scan did not end");   // [small-612]
            QTest::qWait(3000);
            env.library->waitIdle(30000);
            for (const SharedFile &f : env.library->sharedFiles())
                if (QDir::cleanPath(f.path).startsWith(QDir::cleanPath(newTop) + QLatin1Char('/'))) sharedAfterRemove << f.path;
            qInfo() << "removed while it waits:" << removedGone << "; shared in the new folder:" << sharedAfterRemove
                    << "; files there:" << sizes(newTop);
        }
        env.engineDown(true);
        QVERIFY2(offeredWrong.isEmpty(), "a cut copy is offered by the library");
        QVERIFY2(!(atNew && sn.finished && sn.totalDone == sn.totalSize && newTwo != c2()),
                 "the torrent counts as complete in the new folder while two.bin there is a cut copy");
        if (waits) {   // nothing decided: paused in the folder it left, nothing in the new one touched
            QVERIFY2(!done, "completed while the drive it left is away");
            QVERIFY(!atNew);
            QCOMPARE(int(t.state), int(TransferState::Paused));
            if (tamper == QLatin1String("ownfile")) QVERIFY2(newTwo == own, "the user's file at the new place was touched");
            else QVERIFY2(newTwo == two, "the file at the new place was touched");
            QVERIFY(QFileInfo::exists(newTop + QStringLiteral("/one.bin")));
            if (during == QLatin1String("changeDest")) {
                QVERIFY2(!changeTaken, "Change Destination taken while it waits for the drive it left");
                QVERIFY(!QFileInfo::exists(third));
                QVERIFY(QDir::cleanPath(backendAfterChange) == QDir::cleanPath(sn.savePath));
            }
            if (during.startsWith(QLatin1String("remove"))) {   // the way out when the drive never comes back
                QVERIFY2(removedGone, "a row that waits for its drive cannot be removed");
                QVERIFY2(sharedAfterRemove.isEmpty(), "a copy of the move is offered after the removal");
                // the copies of the move cannot be proven without the folder they were copied from: they stay, withheld
                QVERIFY2(readFile(newTop + QStringLiteral("/two.bin")) == two, "a copy of the move was changed or deleted");
                QVERIFY(QFileInfo::exists(newTop + QStringLiteral("/one.bin")));
                const QByteArray list = readFile(env.root + QStringLiteral("/withheld-files.json"));
                QVERIFY2(list.contains("otherdrive/target/Pack/two.bin") && list.contains("otherdrive/target/Pack/one.bin"),
                         "the copies of the move are not withheld after the removal");
                // the folder it left (on the drive that is away) is not touched
                QVERIFY(QFileInfo::exists(env.root + QStringLiteral("/away-Pack/one.bin")));
                return;
            }
            if (tamper.isEmpty()) {   // the drive is back at a later start: the move is settled then (copies, moved again)
                e.reset();
                QVERIFY(QDir().rename(env.root + QStringLiteral("/away-Pack"), oldTop));
                const QString rec = env.root + QStringLiteral("/nodeE/bt/torrents/") + tid + QStringLiteral(".json");
                QVariantMap m = QJsonDocument::fromJson(readFile(rec)).toVariant().toMap();
                QVERIFY2(m.contains(QStringLiteral("movingFromRoot")), readFile(rec).constData());
                m.insert(QStringLiteral("movingFromRoot"), storageRootOf(inc));   // the drive it noted is the one there now
                writeFile(rec, QJsonDocument::fromVariant(m).toJson());
                e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"));
                QVERIFY(e->startWithin(60000));
                env.engineUp(e->be, e->plugin.get());
                QVERIFY(QTest::qWaitFor([&] { return !e->be->snapshot(tid).id.isEmpty(); }, 30000));
                e->ctl->addPeer(tid, s.endpoint());
                if (during.startsWith(QLatin1String("paused"))) {   // the user's Pause holds: the wait's reason goes
                    const bool ranByItself = env.waitDone(id, 20000);
                    const TransferInfo tp = env.info(id);
                    qInfo() << "the drive back, paused by the user: completed" << ranByItself << "state" << int(tp.state) << tp.statusText
                            << "error" << tp.errorText << "(while it waited:" << errorWhileWaiting << ")";
                    QVERIFY2(!ranByItself, "a row the user paused started by itself when the wait ended");
                    QCOMPARE(int(tp.state), int(TransferState::Paused));
                    QVERIFY2(tp.errorText.isEmpty(), "the reason of the wait stays on the row");
                    env.engine->resume(id);
                }
                if (during == QLatin1String("programPausedBefore")) {   // the program's Pause holds, with its reason again
                    const bool ranByItself = env.waitDone(id, 20000);
                    const TransferInfo tp = env.info(id);
                    qInfo() << "the drive back, paused by the program before: completed" << ranByItself << "state" << int(tp.state)
                            << tp.statusText << "error" << tp.errorText << "(while it waited:" << errorWhileWaiting << ")";
                    QVERIFY2(!ranByItself, "a row the program had paused started by itself when the wait ended");
                    QCOMPARE(int(tp.state), int(TransferState::Paused));
                    QCOMPARE(QString(tp.errorText), QStringLiteral("Disk full"));
                    env.engine->resume(id);
                }
                const bool doneLater = env.waitDone(id, 90000);
                const TransferInfo t2 = env.info(id);
                qInfo() << "the drive back: completed" << doneLater << "row path" << t2.savePath << t2.statusText;
                env.engineDown(true);
                QVERIFY2(doneLater, "not completed once the drive it left is back");
                QCOMPARE(QDir::cleanPath(t2.savePath), QDir::cleanPath(newTop));
                QVERIFY(readFile(newTop + QStringLiteral("/one.bin")) == c1());
                QVERIFY(readFile(newTop + QStringLiteral("/two.bin")) == c2());
                QVERIFY(!QFileInfo::exists(oldTop + QStringLiteral("/one.bin")) && !QFileInfo::exists(oldTop + QStringLiteral("/two.bin")));
                QVERIFY2(!readFile(env.root + QStringLiteral("/withheld-files.json")).contains("otherdrive/target"),
                         "files of the settled move stay withheld");
            }
        } else if (tamper.isEmpty()) {   // the move as the user asked for it, complete and right
            QVERIFY2(done, "not completed");
            QCOMPARE(QDir::cleanPath(t.savePath), QDir::cleanPath(newTop));
            QVERIFY(readFile(newTop + QStringLiteral("/one.bin")) == c1());
            QVERIFY(newTwo == c2());
            QVERIFY2(!QFileInfo::exists(oldTop + QStringLiteral("/two.bin")) && !QFileInfo::exists(oldTop + QStringLiteral("/one.bin")),
                     "the files stay in the folder it left");
        } else if (tamper == QLatin1String("truncate")) {   // nothing deleted, it stays where its files are
            QCOMPARE(QFileInfo(newTop + QStringLiteral("/two.bin")).size(), c2().size() / 2);
            QVERIFY(QFileInfo::exists(newTop + QStringLiteral("/one.bin")));
            QVERIFY(!atNew);
            QVERIFY2(done, "not completed in the folder it stays in");
            QCOMPARE(QDir::cleanPath(t.savePath), QDir::cleanPath(oldTop));
        } else if (tamper == QLatin1String("userfile")) {   // the user's file: not the torrent's, nothing written into it
            QVERIFY2(newTwo == userData, "the user's file at the new place was written to");
            QVERIFY(!atNew);
        } else if (tamper == QLatin1String("ownfile")) {   // its content is not a copy's: it stays, untouched, not offered
            QVERIFY2(newTwo == own, "the user's own file at the place of a cut copy was deleted or written to");
            QVERIFY(!atNew);
            QVERIFY2(done, "not completed in the folder it stays in");
            QCOMPARE(QDir::cleanPath(t.savePath), QDir::cleanPath(oldTop));
        }
    }
};

int main(int argc, char **argv)
{
    if (argc >= 3 && std::strcmp(argv[1], "--child-remove") == 0) {
        QCoreApplication app(argc, argv);
        registerMetaTypes();
        return childRemove(QString::fromLatin1(argv[2]));
    }
    if (argc >= 2 && std::strcmp(argv[1], "--child") == 0) {
        QCoreApplication app(argc, argv);
        registerMetaTypes();
        return childMove(argc >= 3 && std::strcmp(argv[2], "clean") == 0, argc >= 4 && std::strcmp(argv[3], "late") == 0,
                         argc >= 5 && std::strcmp(argv[4], "away") == 0);
    }
    QCoreApplication app(argc, argv);
    TstEngineCutMove tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "tst_engine_cutmove.moc"

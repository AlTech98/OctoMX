// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] The scenarios of the review of Rename... (issue #43, docs/briefs/iss-12-review.md), kept as tests.
// Generated content, invented names, everything under the engine test folder (MX_ENGINE_TEST_DIR).
//   crossTorrentCollision   a seeding torrent renamed to the name of another torrent's file: held, that file is not
//                           on the disk yet ("Another download"), then the other torrent downloads; onDisk: that
//                           torrent's file is there (complete): the disk's refusal
//   raceFinishedFile        the target appears between the check and the rename (needs LD_PRELOAD=race_shim.so)
//   raceTorrentFile         the same for a torrent's file (libtorrent's rename_file)
//   pluginAheadOfEngine     the plugin's record has the new names, the engine's record the old ones (a stop
//                           between the two writes): the next start
//   evilNames               mx::names::problem() of names from outside
//   removeWhileRenaming     Remove during the rename of 400 files: nothing split, no record comes back
//   killDuringFolderRename  SIGKILL at 0 / 15 / 60 / 250 ms into a folder rename
//   oldFolderWithTwoSubfolders, ourFileNamesInIncomplete, unstartedSameName, keepNameAfterPromotion,
//   windowsRecordRepair, noReplaceRename (the race tests run in the ctest engine_engine_rename_race, with
//   LD_PRELOAD=race_shim)
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include <filesystem>
#include <system_error>

#include <QtCore/QProcess>
#include <QtCore/QDirIterator>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/torrent_info.hpp>

#include <cstdlib>
#include <cstring>
#include <csignal>

#include "bt_node.h"
#include "torrent_files.h"   // [iss-12] the files in one order on every system
#include "engine_env.h"
#include "mx/file_names.h"
#include "core/dao.h"
#include "mxhash/ed2k.h"

using namespace mx;
using namespace mx::etest;

namespace {
constexpr int kWaitMs = 180000;   // for a download of many small files or a notice on a busy disk (36 s measured)

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(data);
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

} // namespace

class TstEngineRenameReview : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { registerMetaTypes(); }
    void evilNames();
    void noReplaceRename();
    void unstartedSameName();
    void keepNameAfterPromotion();
    void windowsRecordRepair();
    void addedLaterSameName();
    void linkLeftover();
    void crossTorrentCollision_data();
    void crossTorrentCollision();
    void raceFinishedFile();
    void raceTorrentFile();
    void pluginAheadOfEngine();
    void removeWhileRenaming();
    void killDuringFolderRename_data();
    void killDuringFolderRename();
    void oldFolderWithTwoSubfolders();
    void ourFileNamesInIncomplete();
};

void TstEngineRenameReview::evilNames()
{
    using names::Problem;
    const QStringList names{QStringLiteral("a/b"), QStringLiteral("a\\b"), QStringLiteral(".."), QStringLiteral(" .. "), QStringLiteral("..."),
                            QStringLiteral("/etc/passwd"), QStringLiteral("C:x"), QStringLiteral("C:\\x"), QStringLiteral("\\\\srv\\share"),
                            QStringLiteral("a:b"), QStringLiteral("CON"), QStringLiteral("con.tar.gz"), QStringLiteral("x."), QStringLiteral("x "),
                            QString(QChar(0)) + QStringLiteral("x"), QStringLiteral("x\ny"), QStringLiteral("%2e%2e"), QStringLiteral("a\u2215b"),
                            QStringLiteral("a\uFF0Fb"), QStringLiteral("e\u0301.mkv"), QStringLiteral(".pad"), QStringLiteral("COM\u00B9"),
                            QString(300, QLatin1Char('n')) + QStringLiteral(".mkv"), QStringLiteral("x\u3000")};
    for (const QString &n : names) {
        const Problem p = names::problem(n);
        qInfo("%-40s problem=%d repaired=\"%s\"", qPrintable(n.left(40).toUtf8().toPercentEncoding(" ./\\:")), int(p),
              qPrintable(names::repaired(n).left(60)));
        // never usable as it is unless it is a plain name every system takes
        if (p == Problem::None) {
            QVERIFY2(!n.contains(QLatin1Char('/')) && !n.contains(QLatin1Char('\\')) && names::repaired(n) == n, qPrintable(n));
        }
    }
    QCOMPARE(names::problem(QStringLiteral("COM\u00B9")), Problem::Repaired);   // L3: Windows reserves COM¹ to COM³
    QCOMPARE(names::problem(QStringLiteral("lpt\u00B3.txt")), Problem::Repaired);
    QCOMPARE(names::repaired(QStringLiteral("COM\u00B2")), QStringLiteral("COM\u00B2_"));
    QCOMPARE(names::problem(QStringLiteral("COM10")), Problem::None);
    // H2: the forms of our own working files
    for (const char *n : {"Holiday notes.renaming", "Concert.part.moving", "a.part", "x.PART", ".abc.octomx-copy", ".0123.parts", "x.part.met", "y.!mx"})
        QVERIFY2(names::problem(QString::fromUtf8(n)) == Problem::Ours, n);
    QCOMPARE(names::problem(QStringLiteral("party.mkv")), Problem::None);
    QCOMPARE(names::problem(QStringLiteral("a.partial")), Problem::None);
    // L3: the same name in another Unicode form is taken
    Env env(QStringLiteral("review-names"));
    const QString dir = env.root + QStringLiteral("/n");
    writeFile(dir + QStringLiteral("/Cafe\u0301.mkv"), "nfd");
    writeFile(dir + QStringLiteral("/other.mkv"), "o");
    QCOMPARE(names::checkTarget(dir, QStringLiteral("other.mkv"), QStringLiteral("Caf\u00E9.mkv")), Problem::Exists);
    QCOMPARE(readFile(dir + QStringLiteral("/Cafe\u0301.mkv")), QByteArray("nfd"));
}

// H3, every system (under wine the Windows call): never over an existing file or folder, never a copy
void TstEngineRenameReview::noReplaceRename()
{
    using names::MoveResult;
    Env env(QStringLiteral("review-noreplace"));
    const QString d = env.root;
    writeFile(d + QStringLiteral("/a.bin"), "AAAA");
    writeFile(d + QStringLiteral("/b.bin"), "BBBB");
    QCOMPARE(names::renameNoReplace(d + QStringLiteral("/a.bin"), d + QStringLiteral("/b.bin")), MoveResult::Exists);
    QCOMPARE(readFile(d + QStringLiteral("/a.bin")), QByteArray("AAAA"));
    QCOMPARE(readFile(d + QStringLiteral("/b.bin")), QByteArray("BBBB"));
    QCOMPARE(names::renameNoReplace(d + QStringLiteral("/a.bin"), d + QStringLiteral("/c.bin")), MoveResult::Done);
    QVERIFY(!QFileInfo::exists(d + QStringLiteral("/a.bin")));
    QCOMPARE(readFile(d + QStringLiteral("/c.bin")), QByteArray("AAAA"));
    QCOMPARE(names::renameNoReplace(d + QStringLiteral("/gone.bin"), d + QStringLiteral("/x.bin")), MoveResult::Missing);
    // folders: over a folder (empty or not) and over a file it is refused; to a free name it moves
    QDir().mkpath(d + QStringLiteral("/F1/sub"));
    writeFile(d + QStringLiteral("/F1/sub/f.bin"), "F");
    QDir().mkpath(d + QStringLiteral("/Empty"));
    QCOMPARE(names::renameNoReplace(d + QStringLiteral("/F1"), d + QStringLiteral("/Empty")), MoveResult::Exists);
    QCOMPARE(names::renameNoReplace(d + QStringLiteral("/F1"), d + QStringLiteral("/b.bin")), MoveResult::Exists);
    QCOMPARE(readFile(d + QStringLiteral("/b.bin")), QByteArray("BBBB"));
    QCOMPARE(names::renameNoReplace(d + QStringLiteral("/F1"), d + QStringLiteral("/F2")), MoveResult::Done);
    QCOMPARE(readFile(d + QStringLiteral("/F2/sub/f.bin")), QByteArray("F"));
    QVERIFY(QDir(d + QStringLiteral("/Empty")).exists());
}

// Torrent A (alpha.bin, finished, seeding) and torrent B (beta.bin, added, no peer yet: no file on the disk) in
// one folder. A is renamed to "beta.bin": nothing on the disk has that name, so the checks pass. Then B gets
// its peer and writes its pieces into the file A seeds.
void TstEngineRenameReview::crossTorrentCollision_data()
{
    QTest::addColumn<bool>("held");
    QTest::newRow("held") << true;
    QTest::newRow("onDisk") << false;
}

void TstEngineRenameReview::crossTorrentCollision()
{
    QFETCH(bool, held);
    Env env(QStringLiteral("review-collision-%1").arg(held ? QStringLiteral("held") : QStringLiteral("disk")));
    const QString incoming = env.root + QStringLiteral("/incoming");
    QDir().mkpath(incoming);
    const QByteArray dataA = randomBytes(3 * 1024 * 1024 + 11, 501), dataB = randomBytes(1 * 1024 * 1024 + 7, 502);
    writeFile(env.root + QStringLiteral("/seedA/alpha.bin"), dataA);
    writeFile(env.root + QStringLiteral("/seedB/beta.bin"), dataB);
    const QByteArray torA = makeTorrent(env.root + QStringLiteral("/seedA/alpha.bin"));
    const QByteArray torB = makeTorrent(env.root + QStringLiteral("/seedB/beta.bin"));
    const QString tidA = idOf(torA), tidB = idOf(torB);
    writeFile(env.root + QStringLiteral("/A.torrent"), torA);
    writeFile(env.root + QStringLiteral("/B.torrent"), torB);

    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(s.start());
    QString err;
    QCOMPARE(s.be->addTorrent(QString(), torA, env.root + QStringLiteral("/seedA"), false, {}, &err), tidA);
    QCOMPARE(s.be->addTorrent(QString(), torB, env.root + QStringLiteral("/seedB"), false, {}, &err), tidB);
    QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tidA).finished && s.be->snapshot(tidB).finished; }, 30000));

    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(e.start());
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    DownloadRequest ra;
    ra.uri = env.root + QStringLiteral("/A.torrent");
    const QString idA = env.engine->download(ra);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tidA).id.isEmpty(); }, 10000));
    e.ctl->addPeer(tidA, s.endpoint());
    QVERIFY2(env.waitDone(idA, kWaitMs), qPrintable(env.info(idA).statusText));
    QCOMPARE(readFile(incoming + QStringLiteral("/alpha.bin")), dataA);

    // [ask-612] held: B's names wait while its folder is looked at (the look made 8 s long by the seam), nothing of it is
    // on the disk; onDisk: B downloads first, its file is there
    if (held) qputenv("MX_TEST_EXIST_LOOK_MS", "8000");
    struct Unset {
        ~Unset() { qunsetenv("MX_TEST_EXIST_LOOK_MS"); }
    } unset;
    DownloadRequest rb;
    rb.uri = env.root + QStringLiteral("/B.torrent");
    const QString idB = env.engine->download(rb);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tidB).id.isEmpty() && e.be->snapshot(tidB).hasMetadata; }, 10000));
    if (held) {
#ifdef MX_BT_NAMES_GATE
        QVERIFY(e.be->namesWait(tidB));
#endif
        QTest::qWait(1000);
    } else {
        e.ctl->addPeer(tidB, s.endpoint());
        QVERIFY2(env.waitDone(idB, kWaitMs), qPrintable(env.info(idB).statusText));
    }
    qunsetenv("MX_TEST_EXIST_LOOK_MS");
    qInfo("before: beta.bin on the disk: %d; B state %s", int(QFileInfo::exists(incoming + QStringLiteral("/beta.bin"))),
          qPrintable(env.info(idB).statusText));
    QCOMPARE(QFileInfo::exists(incoming + QStringLiteral("/beta.bin")), !held);

    const Answer ans = renameAndWait(env, idA, QStringLiteral("beta.bin"));
    qInfo("rename of A to the name of B's file: accepted=%d ok=%d text=%s", int(ans.accepted), int(ans.ok), qPrintable(ans.text));
    QVERIFY2(!ans.accepted && !ans.ok, "A was renamed to the name B's file is going to have");
    if (held)   // the name another download WILL use
        QVERIFY2(ans.text.contains(QLatin1String("Another download")), qPrintable(ans.text));
    else
        QVERIFY2(ans.text.contains(QLatin1String("is there already: it is never overwritten")), qPrintable(ans.text));
    QVERIFY2(!ans.text.contains(QChar(0xAB)) && !ans.text.contains(QChar(0xBB)), qPrintable(ans.text));   // shown: no log mark
    QCOMPARE(readFile(incoming + QStringLiteral("/alpha.bin")), dataA);
    if (!held) {
        QCOMPARE(readFile(incoming + QStringLiteral("/beta.bin")), dataB);
        return;
    }
    // B gets its peer now and writes into the same path
    e.ctl->addPeer(tidB, s.endpoint());
    const bool bDone = env.waitDone(idB, kWaitMs);
    QTest::qWait(2000);
    QVERIFY(bDone);
    QCOMPARE(readFile(incoming + QStringLiteral("/beta.bin")), dataB);
    const QByteArray now = readFile(incoming + QStringLiteral("/alpha.bin"));
    qInfo("B done=%d; the file A seeds (incoming/beta.bin): size %lld (A's size %lld); equals A's data: %d; equals B's data: %d; "
          "first MiB is B's: %d",
          int(bDone), qint64(now.size()), qint64(dataA.size()), int(now == dataA), int(now == dataB),
          int(now.left(dataB.size()) == dataB));
    qInfo("A row: %s / %s ; B row: %s / %s", qPrintable(env.info(idA).statusText), qPrintable(env.info(idA).savePath),
          qPrintable(env.info(idB).statusText), qPrintable(env.info(idB).savePath));
    // A's recheck
    e.be->recheck(tidA);
    QTest::qWait(500);
    (void)QTest::qWaitFor([&] { return e.be->snapshot(tidA).state != TransferState::Verifying; }, 30000);
    QTest::qWait(1000);
    const TorrentSnapshot sa = e.be->snapshot(tidA);
    qInfo("A after recheck: %lld of %d pieces", qint64(sa.have.count(true)), sa.numPieces);
    QCOMPARE(int(sa.have.count(true)), sa.numPieces);
    QVERIFY2(now == dataA, "the file torrent A seeds was overwritten by torrent B");
}

// The finished file's rename: another file appears under the new name between the check and the rename.
void TstEngineRenameReview::raceFinishedFile()
{
    if (qEnvironmentVariable("LD_PRELOAD").indexOf(QLatin1String("race_shim")) < 0)
        QSKIP("needs LD_PRELOAD=race_shim.so");
    Env env(QStringLiteral("review-race-file"));
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(700 * 1024 + 5, 503);
    SourceConfig c;
    c.data = data;
    const SearchSource src = ed->addSource(QStringLiteral("ed2k://race"), c, QStringLiteral("192.0.2.9:4662"));
    env.engineUp();
    DownloadRequest r;
    r.name = QStringLiteral("River.mkv");
    r.size = data.size();
    r.hashes = hashesOf(data, 2);
    r.sources = {src};
    const QString id = env.engine->download(r);
    QVERIFY(env.waitDone(id, kWaitMs));
    const QString incoming = env.root + QStringLiteral("/incoming");
    // first: QFile::rename (what PartStore uses) under the same race, for comparison
    writeFile(incoming + QStringLiteral("/probe.bin"), "probe");
    qputenv("REVIEW_RACE_TARGET", "/probe-target.bin");
    qputenv("REVIEW_RACE_CONTENT", "VICTIM: another download's finished file");
    const bool qtOk = QFile::rename(incoming + QStringLiteral("/probe.bin"), incoming + QStringLiteral("/probe-target.bin"));
    qInfo("QFile::rename under the race: %s; target holds: %s", qtOk ? "renamed" : "refused",
          readFile(incoming + QStringLiteral("/probe-target.bin")).constData());
    // the engine's rename
    qputenv("REVIEW_RACE_TARGET", "/River (2).mkv");
    QString err;
    const bool ok = env.engine->renameDownload(id, QStringLiteral("River (2).mkv"), QString(), &err);
    qunsetenv("REVIEW_RACE_TARGET");
    const QByteArray got = readFile(incoming + QStringLiteral("/River (2).mkv"));
    qInfo("engine rename under the race: %s %s; River (2).mkv is the download: %d; is the other file: %d", ok ? "done" : "refused",
          qPrintable(err), int(got == data), int(got.startsWith("VICTIM")));
    QVERIFY2(!got.isEmpty() && got.startsWith("VICTIM"), "the file that appeared under the new name was overwritten");
    QVERIFY(!ok);
    QCOMPARE(readFile(incoming + QStringLiteral("/River.mkv")), data);   // the download keeps its name and its data
    QCOMPARE(env.info(id).name, QStringLiteral("River.mkv"));
}

// The same for a torrent's file: libtorrent's rename_file checks exists() and then calls rename().
void TstEngineRenameReview::raceTorrentFile()
{
    if (qEnvironmentVariable("LD_PRELOAD").indexOf(QLatin1String("race_shim")) < 0)
        QSKIP("needs LD_PRELOAD=race_shim.so");
    Env env(QStringLiteral("review-race-torrent"));
    const QString incoming = env.root + QStringLiteral("/incoming");
    const QByteArray data = randomBytes(2 * 1024 * 1024 + 13, 504);
    writeFile(env.root + QStringLiteral("/seed/song.bin"), data);
    const QByteArray tor = makeTorrent(env.root + QStringLiteral("/seed/song.bin"));
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/T.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(s.start());
    QString err;
    QCOMPARE(s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
    QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 30000));
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(e.start());
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    DownloadRequest r;
    r.uri = env.root + QStringLiteral("/T.torrent");
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).id.isEmpty(); }, 10000));
    e.ctl->addPeer(tid, s.endpoint());
    QVERIFY(env.waitDone(id, kWaitMs));
    qputenv("REVIEW_RACE_TARGET", "/song (live).bin");
    qputenv("REVIEW_RACE_CONTENT", "VICTIM: a file that appeared meanwhile");
    const Answer ans = renameAndWait(env, id, QStringLiteral("song (live).bin"));
    qunsetenv("REVIEW_RACE_TARGET");
    const QByteArray got = readFile(incoming + QStringLiteral("/song (live).bin"));
    qInfo("torrent rename under the race: accepted=%d ok=%d %s; the new name holds the torrent's data: %d; the other file: %d",
          int(ans.accepted), int(ans.ok), qPrintable(ans.text), int(got == data), int(got.startsWith("VICTIM")));
    QVERIFY2(got.startsWith("VICTIM"), "the file that appeared under the new name was overwritten");
    QVERIFY(!ans.ok);
    QCOMPARE(readFile(incoming + QStringLiteral("/song.bin")), data);
    QCOMPARE(env.info(id).name, QStringLiteral("song.bin"));
    QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(tid).state == TransferState::Seeding || e.be->snapshot(tid).finished; }, 20000));
}

// A stop after the plugin wrote its record with the new names, before the engine stored its own: emulated by
// renaming through the backend while the engine is down. The next start must follow the plugin.
void TstEngineRenameReview::pluginAheadOfEngine()
{
    Env env(QStringLiteral("review-ahead"), true);
    const QString incoming = env.root + QStringLiteral("/incoming");
    QDir().mkpath(incoming);
    env.library->addFolder(incoming, true);
    const QString top = env.root + QStringLiteral("/seed/Album");
    QList<QByteArray> data;
    const QStringList files{QStringLiteral("one.bin"), QStringLiteral("sub/two.bin")};
    for (int i = 0; i < files.size(); ++i) {
        data << randomBytes(1024 * 1024 + 100 * i, 510 + i);
        writeFile(top + QLatin1Char('/') + files.at(i), data.last());
    }
    const QByteArray tor = makeTorrent(top);
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/Album.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(s.start());
    QString err;
    QCOMPARE(s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
    QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 30000));
    auto e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"));
    QVERIFY(e->start());
    env.engineUp(e->be, e->plugin.get());
    DownloadRequest r;
    r.uri = env.root + QStringLiteral("/Album.torrent");
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !e->be->snapshot(tid).id.isEmpty(); }, 10000));
    e->ctl->addPeer(tid, s.endpoint());
    QVERIFY(env.waitDone(id, kWaitMs));
    QTest::qWait(1000);
    env.engineDown(true);
    // the plugin renames on its own (the engine's record keeps "Album")
    QSignalSpy done(e->ev, &TorrentEvents::torrentRenamed);
    const TorrentSnapshot sn = e->be->snapshot(tid);
    QMap<int, QString> m;
    for (int i = 0; i < sn.files.size(); ++i) {
        const QString p = QDir::fromNativeSeparators(sn.files.at(i).path);
        m.insert(i, QStringLiteral("Album (remaster)") + p.mid(p.indexOf(QLatin1Char('/'))));
    }
    QVERIFY(e->be->renameTorrentFiles(tid, m, &err));
    QVERIFY(QTest::qWaitFor([&] { return !done.isEmpty(); }, 10000));
    QVERIFY(done.first().at(1).toBool());
    e.reset();   // the plugin stops (its record holds the new names)
    e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"));
    QVERIFY(e->start());
    env.engineUp(e->be, e->plugin.get());
    QVERIFY(QTest::qWaitFor([&] { return e->be->snapshot(tid).finished; }, 30000));
    QTest::qWait(1500);
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};   // before the plugin goes
    TransferInfo t = env.info(id);
    qInfo("after the start: row name %s, originalName %s, savePath %s, state %s; plugin's name %s", qPrintable(t.name), qPrintable(t.originalName),
          qPrintable(t.savePath), qPrintable(t.statusText), qPrintable(e->be->snapshot(tid).name));
    QTest::qWait(5000);
    t = env.info(id);
    qInfo("5 s later: row name %s, savePath %s, state %d %s, files[0] %s", qPrintable(t.name), qPrintable(t.savePath), int(t.state),
          qPrintable(t.statusText), qPrintable(t.files.value(0).path));
    SharedFile sf;
    qInfo("library: old path listed %d, new path listed %d", int(env.library->sharedFileAt(incoming + QStringLiteral("/Album/one.bin"), &sf)),
          int(env.library->sharedFileAt(incoming + QStringLiteral("/Album (remaster)/one.bin"), &sf)));
    QCOMPARE(t.name, QStringLiteral("Album (remaster)"));   // M1: the row follows the plugin
    QCOMPARE(QDir::cleanPath(t.savePath), QDir::cleanPath(incoming + QStringLiteral("/Album (remaster)")));
    QVERIFY(QTest::qWaitFor([&] { return !env.library->sharedFileAt(incoming + QStringLiteral("/Album/one.bin"), &sf); }, 10000));
    QString why;
    qInfo("can rename now: %d %s", int(env.engine->canRenameDownload(id, &why)), qPrintable(why));
    const Answer again = renameAndWait(env, id, QStringLiteral("Album 2"));
    qInfo("rename again: accepted %d ok %d %s; row savePath %s", int(again.accepted), int(again.ok), qPrintable(again.text), qPrintable(env.info(id).savePath));
    QSignalSpy notice(env.engine.get(), &TransferService::downloadNotice);
    qInfo("can verify: %d", int(env.engine->canVerifyDownload(id)));
    if (env.engine->verifyDownload(id) && QTest::qWaitFor([&] { return !notice.isEmpty(); }, kWaitMs))
        qInfo("verify: %s", qPrintable(notice.last().at(1).toString()));
    t = env.info(id);
    qInfo("end: row name %s, savePath %s, state %s", qPrintable(t.name), qPrintable(t.savePath), qPrintable(t.statusText));
    QCOMPARE(QDir::cleanPath(t.savePath), QFileInfo(QDir::cleanPath(t.savePath)).exists() ? QDir::cleanPath(t.savePath) : QStringLiteral("<a path that exists>"));
    QCOMPARE(t.name, QStringLiteral("Album 2"));
    QVERIFY(again.ok);
    QVERIFY(notice.last().at(1).toString().contains(QLatin1String("intact")));
}

// Remove (keep files) while a rename of a torrent of many files runs: the worker deletes the record at once,
// the rename's next alert (finishRename) writes it again. After a restart of the plugin: is the torrent back?
void TstEngineRenameReview::removeWhileRenaming()
{
    Env env(QStringLiteral("review-remove"));
    const QString incoming = env.root + QStringLiteral("/incoming");
    const QString top = env.root + QStringLiteral("/seed/Many");
    for (int i = 0; i < 400; ++i)
        writeFile(top + QStringLiteral("/f%1.bin").arg(i, 3, 10, QLatin1Char('0')), randomBytes(2000 + i, 600 + i));
    const QByteArray tor = makeTorrent(top);
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/Many.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(s.start());
    QString err;
    QCOMPARE(s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
    QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 30000));
    auto e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"));
    QVERIFY(e->start());
    env.engineUp(e->be, e->plugin.get());
    DownloadRequest r;
    r.uri = env.root + QStringLiteral("/Many.torrent");
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !e->be->snapshot(tid).id.isEmpty(); }, 10000));
    e->ctl->addPeer(tid, s.endpoint());
    QVERIFY(env.waitDone(id, kWaitMs));
    QTest::qWait(1500);
    const QString rec = env.root + QStringLiteral("/nodeE/bt/torrents/") + tid + QStringLiteral(".json");
    qInfo("record before: %d", int(QFileInfo::exists(rec)));
    QVERIFY2(env.engine->renameDownload(id, QStringLiteral("Many Renamed"), QString(), &err), qPrintable(err));
    QTest::qWait(30);   // a few files renamed
    env.engine->removeDownload(id, FileRemoval::Keep);
    QVERIFY(QTest::qWaitFor([&] { return !e->be->torrents().contains(tid); }, 20000));
    QTest::qWait(3000);
    const int inOld = QDir(incoming + QStringLiteral("/Many")).entryList(QDir::Files).size();
    const int inNew = QDir(incoming + QStringLiteral("/Many Renamed")).entryList(QDir::Files).size();
    qInfo("after the removal: record on the disk: %d; files under Many: %d, under Many Renamed: %d; engine rows: %d", int(QFileInfo::exists(rec)), inOld,
          inNew, int(env.engine->downloads().size()));
    env.engineDown(true);
    e.reset();
    e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"));
    QVERIFY(e->start());
    QTest::qWait(3000);
    qInfo("plugin restarted: the removed torrent is in the session again: %d (state %d, name %s)", int(e->be->torrents().contains(tid)),
          int(e->be->snapshot(tid).state), qPrintable(e->be->snapshot(tid).name));
    env.engineUp(e->be, e->plugin.get());
    QTest::qWait(2000);
    qInfo("engine rows after the start: %d; torrent still in the session: %d", int(env.engine->downloads().size()), int(e->be->torrents().contains(tid)));
    const bool back = e->be->torrents().contains(tid);
    env.engineDown(true);
    e.reset();
    QVERIFY2(!back, "a torrent removed while its rename ran is back after a restart");
    QCOMPARE(inOld + inNew, 400);
    QVERIFY2(inOld == 0 || inNew == 0, "the files of the removed torrent are split between two folders");
    QVERIFY(!QFileInfo::exists(rec));
}

namespace {
const QString kKillEnv = QStringLiteral("review-kill");
// child: the engine and the plugin on the kept profile, a rename of the folder, SIGKILL after `ms`
int killChild(int ms)
{
    Env env(kKillEnv, false, true);
    BtNode e(env.root + QStringLiteral("/nodeE"));
    if (!e.start()) return 2;
    env.engineUp(e.be, e.plugin.get());
    const QList<TransferInfo> all = env.engine->downloads();
    if (all.size() != 1) return 3;
    const QString id = all.first().id;
    if (!QTest::qWaitFor([&] { return env.engine->canRenameDownload(id); }, 30000)) return 4;
    QString err;
    if (!env.engine->renameDownload(id, QStringLiteral("Many K"), QString(), &err)) return 5;
    QTest::qWait(ms);
#ifdef SIGKILL
    ::raise(SIGKILL);
#else
    std::_Exit(9);   // Windows: no SIGKILL; ends at once, nothing cleaned up
#endif
    return 6;
}
} // namespace

void TstEngineRenameReview::killDuringFolderRename_data()
{
    QTest::addColumn<int>("ms");
    QTest::newRow("0 ms") << 0;
    QTest::newRow("15 ms") << 15;
    QTest::newRow("60 ms") << 60;
    QTest::newRow("250 ms") << 250;
    // [eng-1] the seam MX_TEST_RENAME_CRASH_AT_END ends the child right after the record that ends the rename: the
    // window of the 60 ms row on a fast start (all 400 files renamed, the old folder still there)
    QTest::newRow("at the record of its end") << -1;
}

// A real SIGKILL at several moments of the rename of a folder of 400 files; the next start must find every
// file, under one folder, linked and verified
void TstEngineRenameReview::killDuringFolderRename()
{
    QFETCH(int, ms);
    QString tid;
    {
        Env env(kKillEnv);
        const QString top = env.root + QStringLiteral("/seed/Many");
        for (int i = 0; i < 400; ++i)
            writeFile(top + QStringLiteral("/d%1/f%2.bin").arg(i % 7).arg(i, 3, 10, QLatin1Char('0')), randomBytes(3000 + i, 700 + i));
        const QByteArray tor = makeTorrent(top);
        tid = idOf(tor);
        writeFile(env.root + QStringLiteral("/Many.torrent"), tor);
        BtNode s(env.root + QStringLiteral("/nodeS"));
        QVERIFY(s.start());
        QString err;
        QCOMPARE(s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
        QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 180000));   // 400 files are checked first (slow on a loaded machine)
        BtNode e(env.root + QStringLiteral("/nodeE"));
        QVERIFY(e.start());
        env.engineUp(e.be, e.plugin.get());
        DownloadRequest r;
        r.uri = env.root + QStringLiteral("/Many.torrent");
        const QString id = env.engine->download(r);
        QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).id.isEmpty(); }, 10000));
        e.ctl->addPeer(tid, s.endpoint());
        QVERIFY(env.waitDone(id, 180000));
        QTest::qWait(1500);
        env.engineDown(true);
    }
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    if (ms < 0) {
        QProcessEnvironment pe = QProcessEnvironment::systemEnvironment();
        pe.insert(QStringLiteral("MX_TEST_RENAME_CRASH_AT_END"), QStringLiteral("1"));
        child.setProcessEnvironment(pe);
    }
    child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--kill-child"), QString::number(ms < 0 ? 60000 : ms)});
    QVERIFY(child.waitForFinished(120000));
    qInfo("child: exit status %d code %d", int(child.exitStatus()), child.exitCode());
    Env env(kKillEnv, false, true);
    const QString incoming = env.root + QStringLiteral("/incoming");
    QDirIterator itOld(incoming + QStringLiteral("/Many"), QDir::Files, QDirIterator::Subdirectories);
    int nOld = 0, nNew = 0;
    while (itOld.hasNext()) { itOld.next(); ++nOld; }
    QDirIterator itNew(incoming + QStringLiteral("/Many K"), QDir::Files, QDirIterator::Subdirectories);
    while (itNew.hasNext()) { itNew.next(); ++nNew; }
    qInfo("after the kill: %d files under Many, %d under Many K; folder Many there: %d", nOld, nNew, int(QFileInfo::exists(incoming + QStringLiteral("/Many"))));
    if (ms < 0) {
        QCOMPARE(child.exitCode(), 3);   // the seam, not the kill
        QCOMPARE(nNew, 400);
        QVERIFY2(!QFileInfo::exists(incoming + QStringLiteral("/Many")), "the rename's end is recorded, its emptied folder is still there");
    }
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(e.start());
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    QVERIFY(QTest::qWaitFor([&] { return e.be->snapshot(tid).finished; }, 30000));
    QTest::qWait(3000);
    // a rename the kill cut is finished by the start: wait until it ended
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).renaming && !env.engine->downloads().value(0).name.isEmpty(); }, 30000));
    QTest::qWait(500);
    nOld = nNew = 0;
    QDirIterator a(incoming + QStringLiteral("/Many"), QDir::Files, QDirIterator::Subdirectories);
    while (a.hasNext()) { a.next(); ++nOld; }
    QDirIterator b(incoming + QStringLiteral("/Many K"), QDir::Files, QDirIterator::Subdirectories);
    while (b.hasNext()) { b.next(); ++nNew; }
    const TransferInfo t = env.engine->downloads().value(0);
    qInfo("after the start: %d files under Many (folder there: %d), %d under Many K; row %s / %s / %s; plugin name %s", nOld,
          int(QFileInfo::exists(incoming + QStringLiteral("/Many"))), nNew, qPrintable(t.name), qPrintable(t.savePath), qPrintable(t.statusText),
          qPrintable(e.be->snapshot(tid).name));
    QCOMPARE(nOld + nNew, 400);
    QSignalSpy notice(env.engine.get(), &TransferService::downloadNotice);
    QVERIFY(env.engine->verifyDownload(t.id));
    QVERIFY(QTest::qWaitFor([&] { return !notice.isEmpty(); }, kWaitMs));
    qInfo("verify: %s", qPrintable(notice.last().at(1).toString()));
    QVERIFY(notice.last().at(1).toString().contains(QLatin1String("intact")));
    QVERIFY(QFileInfo::exists(env.info(t.id).savePath));
    QVERIFY(nOld == 0 || nNew == 0);
    QVERIFY(nOld == 0 ? !QFileInfo::exists(incoming + QStringLiteral("/Many")) : !QFileInfo::exists(incoming + QStringLiteral("/Many K")));   // L1
}

// A plain rename (no stop) of the top folder of a torrent with two subfolders: is the old folder removed?
void TstEngineRenameReview::oldFolderWithTwoSubfolders()
{
    Env env(QStringLiteral("review-prune"));
    const QString incoming = env.root + QStringLiteral("/incoming");
    const QString top = env.root + QStringLiteral("/seed/Disc");
    writeFile(top + QStringLiteral("/cd1/a.bin"), randomBytes(40000, 801));
    writeFile(top + QStringLiteral("/cd2/b.bin"), randomBytes(50000, 802));
    const QByteArray tor = makeTorrent(top);
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/Disc.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(s.start());
    QString err;
    QCOMPARE(s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
    QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 30000));
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(e.start());
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    DownloadRequest r;
    r.uri = env.root + QStringLiteral("/Disc.torrent");
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tid).id.isEmpty(); }, 10000));
    e.ctl->addPeer(tid, s.endpoint());
    QVERIFY(env.waitDone(id, kWaitMs));
    const Answer ans = renameAndWait(env, id, QStringLiteral("Disc (2001)"));
    QVERIFY2(ans.ok, qPrintable(ans.text));
    qInfo("old folder Disc still there: %d (entries: %s)", int(QFileInfo::exists(incoming + QStringLiteral("/Disc"))),
          qPrintable(QDir(incoming + QStringLiteral("/Disc")).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).join(QLatin1Char(','))));
    QVERIFY2(!QFileInfo::exists(incoming + QStringLiteral("/Disc")), "the old (empty) top folder stays");
}

// The finished files are in the folder for unfinished files (Incoming = Incomplete, which the settings allow):
// a finished file renamed to a name of the form of our marker files. Then a restart.
void TstEngineRenameReview::ourFileNamesInIncomplete()
{
    Env env(QStringLiteral("review-markers"));
    const QString inc = env.root + QStringLiteral("/incomplete");
    env.settings.setValue(QString(keys::transfers::IncomingDir), inc);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    QStringList ids;
    QList<QByteArray> datas;
    const QStringList newNames{QStringLiteral("Holiday notes.renaming"), QStringLiteral("Concert.part.moving")};
    env.engineUp();
    for (int i = 0; i < newNames.size(); ++i) {
        datas << randomBytes(300 * 1024 + i, 900 + i);
        SourceConfig c;
        c.data = datas.last();
        const SearchSource src = ed->addSource(QStringLiteral("ed2k://m%1").arg(i), c, QStringLiteral("192.0.2.%1:4662").arg(i + 1));
        DownloadRequest r;
        r.name = QStringLiteral("file%1.bin").arg(i);
        r.size = datas.last().size();
        r.hashes = hashesOf(datas.last(), 2);
        r.sources = {src};
        ids << env.engine->download(r);
    }
    for (const QString &id : ids) QVERIFY(env.waitDone(id, kWaitMs));
    for (int i = 0; i < ids.size(); ++i) {
        QString err;
        const bool ok = env.engine->renameDownload(ids.at(i), newNames.at(i), QString(), &err);
        qInfo("rename to %s: %s %s; savePath %s", qPrintable(newNames.at(i)), ok ? "done" : "refused", qPrintable(err), qPrintable(env.info(ids.at(i)).savePath));
    }
    for (int i = 0; i < ids.size(); ++i)
        QCOMPARE(env.info(ids.at(i)).name, QStringLiteral("file%1.bin").arg(i));   // refused: the form of our files
    // the user's own files of these forms in a folder that is also the incomplete folder (no rename)
    writeFile(inc + QStringLiteral("/Mine.part.moving"), "user file 1");
    writeFile(inc + QStringLiteral("/Mine.renaming"), "user file 2");
    writeFile(inc + QStringLiteral("/d0123456789abcdef.renaming"), "user file 3");
    env.engineDown(true);
    env.engineUp();
    QCOMPARE(readFile(inc + QStringLiteral("/Mine.part.moving")), QByteArray("user file 1"));
    QCOMPARE(readFile(inc + QStringLiteral("/Mine.renaming")), QByteArray("user file 2"));
    QCOMPARE(readFile(inc + QStringLiteral("/d0123456789abcdef.renaming")), QByteArray("user file 3"));
    for (int i = 0; i < ids.size(); ++i) {
        const TransferInfo t = env.info(ids.at(i));
        qInfo("after a restart: %s exists %d (row %s, state %s)", qPrintable(newNames.at(i)), int(QFileInfo::exists(inc + QLatin1Char('/') + newNames.at(i))),
              qPrintable(t.savePath), qPrintable(t.statusText));
    }
    bool lost = false;
    for (int i = 0; i < ids.size(); ++i)
        lost = lost || readFile(env.info(ids.at(i)).savePath) != datas.at(i);
    env.engineDown(true);
    QVERIFY2(!lost, "a renamed finished file was deleted at the next start");
}

// H1 for downloads of other networks: two unfinished downloads in one folder cannot be given one name
void TstEngineRenameReview::unstartedSameName()
{
    Env env(QStringLiteral("review-unstarted"));
    env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    env.engineUp();
    QStringList ids;
    for (int i = 0; i < 3; ++i) {
        const QByteArray d = randomBytes(100000 + i, 950 + i);
        DownloadRequest r;
        r.name = QStringLiteral("clip%1.mkv").arg(i);
        r.size = d.size();
        r.hashes = hashesOf(d, 2);
        ids << env.engine->download(r);
    }
    QString err;
    QVERIFY2(env.engine->renameDownload(ids.at(0), QStringLiteral("Same.mkv"), QString(), &err), qPrintable(err));
    QVERIFY(!env.engine->renameDownload(ids.at(1), QStringLiteral("Same.mkv"), QString(), &err));
    QVERIFY2(err.contains(QLatin1String("Another download")), qPrintable(err));
    QVERIFY(!env.engine->renameDownload(ids.at(1), QStringLiteral("clip2.mkv"), QString(), &err));   // the name the third gets
    QVERIFY2(env.engine->renameDownload(ids.at(1), QStringLiteral("Other.mkv"), QString(), &err), qPrintable(err));
    env.engineDown(true);
}

// M4: while the name a promoted download keeps is tried again (Windows: the check holds the file), a rename
// of the user's wins, is answered, and is not undone by the next try
void TstEngineRenameReview::keepNameAfterPromotion()
{
    constexpr qint64 P = hash::Ed2kHasher::PartSize;
    qputenv("MX_TEST_KEEP_NAME_LATER", "1");
    struct Unset { ~Unset() { qunsetenv("MX_TEST_KEEP_NAME_LATER"); } } unset;
    Env env(QStringLiteral("review-keep"));
    const QByteArray data = randomBytes(3 * P + 555, 960);
    const QString src = env.root + QStringLiteral("/seed/Lecture Notes.mkv");
    writeFile(src, data);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QSignalSpy ready(a.ev, &BitTorrentEvents::seedReady);
    QString err;
    QVERIFY2(a.be->seedLocalFile(src, &err), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return !ready.isEmpty(); }, kWaitMs));
    const QString tid = ready.first().at(1).toString();
    BtNode b(env.root + QStringLiteral("/nodeB"));
    QVERIFY(b.start());
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    auto *links = env.addPlugin(Net::Overlay, NetworkPlugin::CanHashLinks);
    SourceConfig c;
    c.data = data;
    c.bytesPerSec = 3 << 20;
    c.stallAfterBytes = true;
    c.stallAt = P + 2 * 1024 * 1024;
    const SearchSource s = ed->addSource(QStringLiteral("ed2k://keep"), c, QStringLiteral("192.0.2.4:4662"));
    env.engineUp(b.be, b.plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
    DownloadRequest r;
    r.name = QStringLiteral("Lecture Notes.mkv");
    r.size = data.size();
    r.hashes = hashesOf(data, 2);
    r.sources = {s};
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return env.info(id).done >= P; }, 30000));
    QVERIFY2(env.engine->renameDownload(id, QStringLiteral("Lecture Notes (week 3).mkv"), QString(), &err), qPrintable(err));
    FileHashes all = r.hashes;
    all.btih = QByteArray::fromHex(tid.toLatin1());
    links->emitHashLinks(r.hashes, all, data.size());
    QVERIFY(QTest::qWaitFor([&] { return b.be->torrents().contains(tid); }, 10000));
    b.ctl->addPeer(tid, a.endpoint());
    // promoted; the kept name waits for its next try (3 s)
    QVERIFY(QTest::qWaitFor([&] { return !env.info(id).hashes.btih.isEmpty() && env.engine->canRenameDownload(id); }, 30000));
    const Answer ans = renameAndWait(env, id, QStringLiteral("Lecture Notes (final).mkv"));
    QVERIFY2(ans.accepted && ans.got && ans.ok, qPrintable(ans.text));
    QTest::qWait(7000);   // two tries of the kept name would have come
    QVERIFY2(env.waitDone(id, 120000), qPrintable(env.info(id).statusText));
    QCOMPARE(env.info(id).name, QStringLiteral("Lecture Notes (final).mkv"));
    QCOMPARE(QFileInfo(env.info(id).savePath).fileName(), QStringLiteral("Lecture Notes (final).mkv"));
    QCOMPARE(readFile(env.info(id).savePath), data);
    // [own-612] the promoted file under the name it keeps is the download's own: a delete takes it, nothing is kept
    const DownloadDiskInfo di = env.engine->diskInfo(id);
    QVERIFY2(di.kept.isEmpty(), qPrintable(di.kept.join(QLatin1Char('|')) + QStringLiteral(" / ") + di.keptWhy));
    QVERIFY2(di.paths.contains(env.info(id).savePath), qPrintable(di.paths.join(QLatin1Char('|'))));
}

// The record OctoMX 5.2 to 5.15 wrote on Windows for a finished torrent of several files: its save path was the
// first file ("...\\incoming/Pack\\one.bin"). Repaired when the download is loaded.
void TstEngineRenameReview::windowsRecordRepair()
{
    Env env(QStringLiteral("review-winrec"), false);
    const QString incoming = env.root + QStringLiteral("/incoming");
    const QString top = env.root + QStringLiteral("/seed/Pack");
    writeFile(top + QStringLiteral("/one.bin"), randomBytes(300000, 970));
    writeFile(top + QStringLiteral("/sub/two.bin"), randomBytes(200000, 971));
    const QByteArray tor = makeTorrent(top);
    const QString tid = idOf(tor);
    writeFile(env.root + QStringLiteral("/Pack.torrent"), tor);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(s.start());
    QString err;
    QCOMPARE(s.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
    QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tid).finished; }, 30000));
    auto e = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeE"));
    QVERIFY(e->start());
    env.engineUp(e->be, e->plugin.get());
    DownloadRequest r;
    r.uri = env.root + QStringLiteral("/Pack.torrent");
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !e->be->snapshot(tid).id.isEmpty(); }, 10000));
    e->ctl->addPeer(tid, s.endpoint());
    QVERIFY(env.waitDone(id, kWaitMs));
    QTest::qWait(1000);
    const QString first = QDir::fromNativeSeparators(e->be->snapshot(tid).files.first().path);   // the torrent's first file
    env.engineDown(true);
    // as 5.15 on Windows wrote it: the folder of the save path, then the first file's path with '\\'
    {
        DownloadsDao dao(env.db.get());
        DownloadRecord rec;
        QVERIFY(dao.get(id, &rec));
        rec.savePath = incoming + QLatin1Char('/') + QString(first).replace(QLatin1Char('/'), QLatin1Char('\\'));
        QVERIFY(dao.upsert(rec));
        env.db->flush();
    }
    env.engineUp(e->be, e->plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    QVERIFY(QTest::qWaitFor([&] { return QDir::cleanPath(env.info(id).savePath) == QDir::cleanPath(incoming + QStringLiteral("/Pack")); }, 10000));
    // and it stays so (stored)
    env.engineDown(true);
    env.engineUp(e->be, e->plugin.get());
    QCOMPARE(QDir::cleanPath(env.info(id).savePath), QDir::cleanPath(incoming + QStringLiteral("/Pack")));
}

// The other way round (beyond the review): A is renamed to a free name, then a torrent B whose file has that name
// is added to the same folder. [review 2, points 3 and 9] B writes under a free name of its own ("beta (2).bin")
// and says so; A's file stays A's, B can be moved (Change Destination, before it is finished) and both renamed
void TstEngineRenameReview::addedLaterSameName()
{
    Env env(QStringLiteral("review-added-later"));
    const QString incoming = env.root + QStringLiteral("/incoming");
    const QByteArray dataA = randomBytes(2 * 1024 * 1024 + 11, 980), dataB = randomBytes(1 * 1024 * 1024 + 7, 981);
    writeFile(env.root + QStringLiteral("/seedA/alpha.bin"), dataA);
    writeFile(env.root + QStringLiteral("/seedB/beta.bin"), dataB);
    const QByteArray torA = makeTorrent(env.root + QStringLiteral("/seedA/alpha.bin"));
    const QByteArray torB = makeTorrent(env.root + QStringLiteral("/seedB/beta.bin"));
    const QString tidA = idOf(torA), tidB = idOf(torB);
    writeFile(env.root + QStringLiteral("/A.torrent"), torA);
    writeFile(env.root + QStringLiteral("/B.torrent"), torB);
    BtNode s(env.root + QStringLiteral("/nodeS"));
    QVERIFY(s.start());
    QString err;
    QCOMPARE(s.be->addTorrent(QString(), torA, env.root + QStringLiteral("/seedA"), false, {}, &err), tidA);
    QCOMPARE(s.be->addTorrent(QString(), torB, env.root + QStringLiteral("/seedB"), false, {}, &err), tidB);
    QVERIFY(QTest::qWaitFor([&] { return s.be->snapshot(tidA).finished && s.be->snapshot(tidB).finished; }, 30000));
    BtNode e(env.root + QStringLiteral("/nodeE"));
    QVERIFY(e.start());
    env.engineUp(e.be, e.plugin.get());
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    DownloadRequest ra;
    ra.uri = env.root + QStringLiteral("/A.torrent");
    const QString idA = env.engine->download(ra);
    QVERIFY(QTest::qWaitFor([&] { return !e.be->snapshot(tidA).id.isEmpty(); }, 10000));
    e.ctl->addPeer(tidA, s.endpoint());
    QVERIFY2(env.waitDone(idA, kWaitMs), qPrintable(env.info(idA).statusText));
    const Answer ans = renameAndWait(env, idA, QStringLiteral("beta.bin"));
    QVERIFY2(ans.accepted && ans.ok, qPrintable(ans.text));
    QCOMPARE(readFile(incoming + QStringLiteral("/beta.bin")), dataA);
    QSignalSpy told(env.engine.get(), &TransferService::downloadNotice);
    DownloadRequest rb;
    rb.uri = env.root + QStringLiteral("/B.torrent");
    const QString idB = env.engine->download(rb);
    QVERIFY(QTest::qWaitFor([&] { return env.info(idB).name == QStringLiteral("beta (2).bin"); }, 15000));
    QCOMPARE(readFile(incoming + QStringLiteral("/beta.bin")), dataA);   // A's file is A's
    // [iss-12] review 3: the name shows at the add, the notice comes once the session has the torrent
    const auto said = [&told] {
        for (const QList<QVariant> &n : std::as_const(told))
            for (const QVariant &v : n)
                if (v.toString().contains(QLatin1String("beta (2).bin"))) return true;
        return false;
    };
    QVERIFY2(QTest::qWaitFor(said, 15000), "the user is not told why the torrent's file has another name");
    // B (unfinished) moved to another folder takes only its own file along, A's stays
    QVERIFY(env.engine->setDownloadTarget(idB, env.root + QStringLiteral("/elsewhere"), QString()));
    QVERIFY(QTest::qWaitFor([&] { return QDir::cleanPath(e.be->snapshot(tidB).savePath) == QDir::cleanPath(env.root + QStringLiteral("/elsewhere")); }, 20000));
    e.ctl->addPeer(tidB, s.endpoint());
    QVERIFY2(env.waitDone(idB, kWaitMs), qPrintable(env.info(idB).statusText));
    QCOMPARE(readFile(env.root + QStringLiteral("/elsewhere/beta (2).bin")), dataB);
    QCOMPARE(readFile(incoming + QStringLiteral("/beta.bin")), dataA);
    // both can be renamed
    const Answer a2 = renameAndWait(env, idA, QStringLiteral("alpha again.bin"));
    QVERIFY2(a2.accepted && a2.ok, qPrintable(a2.text));
    QCOMPARE(readFile(incoming + QStringLiteral("/alpha again.bin")), dataA);
    const Answer b2 = renameAndWait(env, idB, QStringLiteral("beta.bin"));
    QVERIFY2(b2.accepted && b2.ok, qPrintable(b2.text));
    QCOMPARE(readFile(env.root + QStringLiteral("/elsewhere/beta.bin")), dataB);
    QVERIFY(!QFileInfo::exists(incoming + QStringLiteral("/beta.bin")));
    QCOMPARE(int(e.be->snapshot(tidA).have.count(true)), e.be->snapshot(tidA).numPieces);
}

// A stop between link() and unlink() (the no-replace rename on a file system without RENAME_NOREPLACE) leaves
// one file under two names and the marker: the next start keeps the new name only
void TstEngineRenameReview::linkLeftover()
{
    Env env(QStringLiteral("review-link"));
    const QString incoming = env.root + QStringLiteral("/incoming");
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    env.engineUp();
    const QByteArray data = randomBytes(200 * 1024 + 3, 990);
    SourceConfig c;
    c.data = data;
    DownloadRequest r;
    r.name = QStringLiteral("Field Recording.wav");
    r.size = data.size();
    r.hashes = hashesOf(data, 2);
    r.sources = {ed->addSource(QStringLiteral("ed2k://link"), c, QStringLiteral("192.0.2.20:4662"))};
    const QString id = env.engine->download(r);
    QVERIFY(env.waitDone(id, kWaitMs));
    env.engineDown(true);
    const QString from = incoming + QStringLiteral("/Field Recording.wav"), to = incoming + QStringLiteral("/Field Recording 2.wav");
    std::error_code ec;
    std::filesystem::create_hard_link(std::filesystem::path(from.toStdWString()), std::filesystem::path(to.toStdWString()), ec);
    if (ec)
        QSKIP("no hard links on this disk");
    QDir().mkpath(env.root + QStringLiteral("/renames"));
    writeFile(env.root + QStringLiteral("/renames/") + id + QStringLiteral(".renaming"),
              QStringLiteral("OctoMX rename marker 1\n%1\n%2\n%3\n").arg(id, from, to).toUtf8());
    env.engineUp();
    struct Down { Env &x; ~Down() { x.engineDown(true); } } down{env};
    QVERIFY(!QFileInfo::exists(from));
    QCOMPARE(readFile(to), data);
    QCOMPARE(env.info(id).name, QStringLiteral("Field Recording 2.wav"));
    QCOMPARE(QDir::cleanPath(env.info(id).savePath), to);
    QVERIFY(!QFileInfo::exists(env.root + QStringLiteral("/renames/") + id + QStringLiteral(".renaming")));
}

int main(int argc, char **argv)
{
    if (argc >= 3 && std::strcmp(argv[1], "--kill-child") == 0) {
        QCoreApplication app(argc, argv);
        registerMetaTypes();
        return killChild(std::atoi(argv[2]));
    }
    QCoreApplication app(argc, argv);
    TstEngineRenameReview tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "tst_engine_rename_review.moc"

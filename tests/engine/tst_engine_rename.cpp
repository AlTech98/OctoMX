// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] Rename... of a download (issue #43) through the engine (TransferService::renameDownload):
//   * a download of a part file (eD2k fake) renamed while it runs (only the name it gets changes, the
//     name searches keep the name the network knows) and once finished (the file is renamed, the
//     library entry follows without hashing, the name holds over a restart); names the systems cannot
//     store, a name that is taken, a read-only folder: refused, nothing changed;
//   * a crash between the steps of a finished file's rename (MX_TEST_RENAME_CRASH_AFTER in a child);
//   * a torrent renamed while downloading and while seeding with the REAL BitTorrent plugin, a file
//     inside it, and a restart of the engine and of the plugin;
//   * a download from eD2k and BitTorrent renamed mid-way: the torrent's file takes the new name;
//   * the name rules (mx::names) on this system.
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include <QtCore/QElapsedTimer>
#include <QtCore/QMutex>
#include <QtCore/QProcess>
#include <QtCore/QThread>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/torrent_info.hpp>

#include <cstring>
#ifndef Q_OS_WIN
#include <unistd.h>
#endif

#include "bt_node.h"
#include "torrent_files.h"   // [iss-12] the files in one order on every system
#include "engine_env.h"
#include "mx/background.h"
#include "mx/file_names.h"

using namespace mx;
using namespace mx::etest;

namespace {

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
    bool got = false, ok = false;
    QString text;
};

// renameDownload and, for a torrent, its answer (downloadRenamed)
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
        return Answer{true, false, err};
    }
    (void)QTest::qWaitFor([a] { return a->got; }, ms);
    QObject::disconnect(c);
    return *a;
}

QString refused(Env &env, const QString &id, const QString &name)
{
    QString err;
    return env.engine->renameDownload(id, name, QString(), &err) ? QString() : (err.isEmpty() ? QStringLiteral("?") : err);
}

// [hash-614] the file gets another time: the library reads it again at its next scan
void touch(const QString &path, qint64 secs)
{
    QFile f(path);
    QVERIFY(f.open(QIODevice::ReadWrite));
    QVERIFY(f.setFileTime(QDateTime::currentDateTime().addSecs(secs), QFileDevice::FileModificationTime));
}

bool isRoot()
{
#ifdef Q_OS_WIN
    return false;
#else
    return ::geteuid() == 0;
#endif
}

// child of crashFinishedFile: a finished download, then a rename the seam ends
int runChild(const QString &envName)
{
    Env env(envName);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(700 * 1024 + 5, 77);
    SourceConfig c;
    c.data = data;
    const SearchSource s = ed->addSource(QStringLiteral("ed2k://crash"), c, QStringLiteral("30.0.0.2:4662"));
    env.engineUp();
    DownloadRequest r;
    r.name = QStringLiteral("Night Sounds.mkv");
    r.size = data.size();
    r.hashes = hashesOf(data, 2);
    r.sources = {s};
    const QString id = env.engine->download(r);
    if (!env.waitDone(id, 60000)) return 4;
    env.engineDown(true);   // the finished record is stored
    env.engineUp();
    QString err;
    env.engine->renameDownload(id, QStringLiteral("Night Sounds (edited).mkv"), QString(), &err);   // the seam ends it here
    return 5;
}

} // namespace

class TstEngineRename : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { registerMetaTypes(); }
    void nameRules();
    void partFileDownload();
    void crashFinishedFile_data();
    void crashFinishedFile();
    void torrentDownloadingAndSeeding();
    void multiNetworkRenamedMidway();
    void finishedFileWhileHashed();
    void torrentFolderWhileHashed();
    // [rev-hash-614] the reviewer's rows
    void revDeleteUnderHold();
    void revRemoveDuringWait();
    void revQuitDuringWait();
    void revRenameBackWhileHashed();
    void revUserFileInTorrentFolder();
    void revRenameAsHashEnds();
    void torrentRenameHoldEnds();
};

void TstEngineRename::nameRules()
{
    using namespace mx::names;
    QCOMPARE(problem(QStringLiteral("Garden Birds.mkv")), Problem::None);
    QCOMPARE(problem(QString()), Problem::Empty);
    QCOMPARE(problem(QStringLiteral("   ")), Problem::Empty);
    QCOMPARE(problem(QStringLiteral("..")), Problem::Dots);
    QCOMPARE(problem(QStringLiteral("a/b.mkv")), Problem::Folder);
    QCOMPARE(problem(QStringLiteral("a\\b.mkv")), Problem::Folder);
    QCOMPARE(problem(QStringLiteral("What? Now.mkv")), Problem::Repaired);
    QCOMPARE(repaired(QStringLiteral("What? <Now>: \"x\" | y*.mkv")), QStringLiteral("What_ _Now__ _x_ _ y_.mkv"));
    QCOMPARE(repaired(QStringLiteral("trailing dots...")), QStringLiteral("trailing dots"));
    QCOMPARE(repaired(QStringLiteral("  spaces  ")), QStringLiteral("spaces"));
    QCOMPARE(repaired(QStringLiteral("CON")), QStringLiteral("CON_"));
    QCOMPARE(repaired(QStringLiteral("com1.txt")), QStringLiteral("com1_.txt"));
    QCOMPARE(repaired(QStringLiteral("lpt9.tar.gz")), QStringLiteral("lpt9_.tar.gz"));
    QCOMPARE(problem(QStringLiteral("CONSOLE.txt")), Problem::None);   // only the device names themselves
    QCOMPARE(repaired(QStringLiteral("tab\there")), QStringLiteral("tab_here"));
    const QString longName = QString(300, QLatin1Char('x')) + QStringLiteral(".mkv");
    QCOMPARE(problem(longName), Problem::Repaired);
    QVERIFY(repaired(longName).size() <= kMaxNameChars);
    QVERIFY(repaired(longName).endsWith(QLatin1String(".mkv")));
    const QString wide = QString(200, QChar(0x00e8)) + QStringLiteral(".mkv");   // 2 bytes each in UTF-8
    QVERIFY(repaired(wide).toUtf8().size() <= kMaxNameBytes);
    QVERIFY(repaired(wide).endsWith(QLatin1String(".mkv")));

    // the disk
    Env env(QStringLiteral("rename-names"));
    const QString dir = env.root + QStringLiteral("/d");
    writeFile(dir + QStringLiteral("/Clip One.mkv"), "a");
    writeFile(dir + QStringLiteral("/Clip Two.mkv"), "b");
    QCOMPARE(checkTarget(dir, QStringLiteral("Clip One.mkv"), QStringLiteral("Clip One.mkv")), Problem::Unchanged);
    QCOMPARE(checkTarget(dir, QStringLiteral("Clip One.mkv"), QStringLiteral("Clip Two.mkv")), Problem::Exists);
    QCOMPARE(checkTarget(dir, QStringLiteral("Clip One.mkv"), QStringLiteral("Clip Three.mkv")), Problem::None);
    const bool sensitive = caseSensitiveAt(dir, QStringLiteral("Clip One.mkv"));
    qInfo("the test folder tells upper and lower case apart: %s", sensitive ? "yes" : "no");
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    QVERIFY(!sensitive);
#endif
    QCOMPARE(checkTarget(dir, QStringLiteral("Clip One.mkv"), QStringLiteral("CLIP ONE.mkv")), sensitive ? Problem::None : Problem::CaseOnly);
    QCOMPARE(checkTarget(dir, QStringLiteral("Clip One.mkv"), QStringLiteral("clip two.mkv")), sensitive ? Problem::None : Problem::Exists);
    QCOMPARE(freeName(dir, QStringLiteral("Clip Two.mkv")), QStringLiteral("Clip Two (2).mkv"));
    writeFile(dir + QStringLiteral("/Clip Two (2).mkv"), "c");
    QCOMPARE(freeName(dir, QStringLiteral("Clip Two.mkv")), QStringLiteral("Clip Two (3).mkv"));
    QCOMPARE(freeName(dir, QStringLiteral("Clip Two.mkv"), {QStringLiteral("Clip Two (3).mkv")}), QStringLiteral("Clip Two (4).mkv"));
    // a path that gets too long: the longest path inside the renamed folder counts
    const QString deep(maxPathLength() - pathLength(dir) - 10, QLatin1Char('d'));
    QCOMPARE(checkTarget(dir, QStringLiteral("Clip One.mkv"), QStringLiteral("A folder name longer than before"), QLatin1Char('/') + deep), Problem::PathTooLong);
    QCOMPARE(checkTarget(dir, QStringLiteral("Clip One.mkv"), QStringLiteral("Short"), QLatin1Char('/') + deep), Problem::None);   // not longer than now
    for (Problem p : {Problem::Empty, Problem::Dots, Problem::Folder, Problem::Repaired, Problem::Unchanged, Problem::Exists,
                      Problem::CaseOnly, Problem::PathTooLong})
        QVERIFY(!problemText(p, QStringLiteral("x")).isEmpty());
}

void TstEngineRename::partFileDownload()
{
    Env env(QStringLiteral("rename-part"), /*withLibrary*/ true);
    const QString incoming = env.root + QStringLiteral("/incoming");
    QDir().mkpath(incoming);
    env.library->addFolder(incoming, true);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(3 * 1024 * 1024 + 321, 61);
    SourceConfig c;
    c.data = data;
    c.bytesPerSec = 768 * 1024;
    // [i2p-2] it stops sending at 2 MiB: the download still runs when the rename below is asked for. The test waited for
    // done >= 512 KiB, but done counts verified data, and the file is one eD2k part: done came only with the whole file,
    // at its end, and on a busy machine "being finished" refused the rename. The rest comes from a second source, given
    // once the rename while it runs is done
    c.stallAfterBytes = true;
    c.stallAt = 2 * 1024 * 1024;
    const SearchSource s = ed->addSource(QStringLiteral("ed2k://part"), c, QStringLiteral("30.0.0.1:4662"));
    SourceConfig rest;
    rest.data = data;
    const SearchSource s2 = ed->addSource(QStringLiteral("ed2k://part-rest"), rest, QStringLiteral("30.0.0.2:4662"));
    env.engineUp();
    DownloadRequest r;
    r.name = QStringLiteral("Field Recording.mkv");
    r.size = data.size();
    r.hashes = hashesOf(data, 2);
    r.sources = {s};
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return ed->served(QStringLiteral("ed2k://part")) >= 512 * 1024; }, 30000));   // received, not verified yet
    QVERIFY(env.info(id).state != TransferState::Completed);

    // while it runs: only the name it gets changes
    QString err;
    QVERIFY2(env.engine->canRenameDownload(id, &err), qPrintable(err));
    QVERIFY2(env.engine->renameDownload(id, QStringLiteral("Garden Birds.mkv"), QString(), &err), qPrintable(err));
    QCOMPARE(env.info(id).name, QStringLiteral("Garden Birds.mkv"));
    QCOMPARE(env.info(id).originalName, QStringLiteral("Field Recording.mkv"));
    // names no system can store, another folder, the name it has: refused, nothing changes
    for (const QString &bad : {QStringLiteral("a/b.mkv"), QStringLiteral(".."), QStringLiteral(""), QStringLiteral("x?.mkv"),
                               QStringLiteral("CON"), QStringLiteral("dots."), QStringLiteral("Garden Birds.mkv")})
        QVERIFY2(!refused(env, id, bad).isEmpty(), qPrintable(bad));
    QCOMPARE(env.info(id).name, QStringLiteral("Garden Birds.mkv"));
    // the networks are asked under the name they know
    ed->findNames.clear();
    // [i2p-2] asked again until it goes out: a second ask within 2 s of the last one is not sent (the download is only
    // a moment old now)
    QVERIFY(QTest::qWaitFor([&] {
        if (ed->findNames.isEmpty()) env.engine->findMoreSources(id);
        return !ed->findNames.isEmpty();
    }, 30000));
    QCOMPARE(ed->findNames.last(), QStringLiteral("Field Recording.mkv"));

    QVERIFY(env.info(id).state != TransferState::Completed);
    ed->emitSources(id, {s2});
    QVERIFY2(env.waitDone(id, 60000), qPrintable(env.info(id).statusText));
    const QString done1 = incoming + QStringLiteral("/Garden Birds.mkv");
    QCOMPARE(QDir::cleanPath(env.info(id).savePath), done1);
    QCOMPARE(readFile(done1), data);
    SharedFile sf;
    QVERIFY(QTest::qWaitFor([&] { return env.library->sharedFileAt(done1, &sf) && sf.hashed; }, 30000));
    const QByteArray ed2k = sf.hashes.ed2k;

    // finished: the file is renamed; the library entry follows at once (no hashing)
    const QString done2 = incoming + QStringLiteral("/Garden Birds (dawn).mkv");
    QVERIFY2(env.engine->renameDownload(id, QStringLiteral("Garden Birds (dawn).mkv"), QString(), &err), qPrintable(err));
    QVERIFY(!QFileInfo::exists(done1));
    QCOMPARE(readFile(done2), data);
    QCOMPARE(QDir::cleanPath(env.info(id).savePath), done2);
    QVERIFY(env.library->sharedFileAt(done2, &sf));
    QVERIFY(sf.hashed);
    QCOMPARE(sf.hashes.ed2k, ed2k);
    QVERIFY(!env.library->sharedFileAt(done1, &sf));
    QCOMPARE(env.info(id).originalName, QStringLiteral("Field Recording.mkv"));

    // a name that is taken: never overwritten
    writeFile(incoming + QStringLiteral("/Taken.mkv"), "keep me");
    QVERIFY(!refused(env, id, QStringLiteral("Taken.mkv")).isEmpty());
    QCOMPARE(readFile(incoming + QStringLiteral("/Taken.mkv")), QByteArray("keep me"));
    QCOMPARE(readFile(done2), data);

    // a read-only folder: a clear message, nothing changed
    if (!isRoot()) {
#ifndef Q_OS_WIN
        QFile::setPermissions(incoming, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        const QString why = refused(env, id, QStringLiteral("Cannot Be.mkv"));
        QFile::setPermissions(incoming, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        qInfo("read-only folder: %s", qPrintable(why));
        QVERIFY(why.contains(QLatin1String("access denied")) || why.contains(QLatin1String("read-only")));
        QCOMPARE(readFile(done2), data);
        QCOMPARE(QDir::cleanPath(env.info(id).savePath), done2);
#endif
    }
#ifdef Q_OS_WIN
    {
        // a file open in a player (no sharing of delete): refused with a clear message, nothing changed
        QFile open(done2);
        QVERIFY(open.open(QIODevice::ReadOnly));
        const QString why = refused(env, id, QStringLiteral("In Use.mkv"));
        qInfo("open file: %s", qPrintable(why));
        QVERIFY(!why.isEmpty());
        open.close();
        QCOMPARE(QDir::cleanPath(env.info(id).savePath), done2);
    }
#endif

    // a restart: the name and the place hold, the marker of the rename is gone
    env.engineDown(true);
    env.engineUp();
    QCOMPARE(env.info(id).name, QStringLiteral("Garden Birds (dawn).mkv"));
    QCOMPARE(QDir::cleanPath(env.info(id).savePath), done2);
    QCOMPARE(env.info(id).originalName, QStringLiteral("Field Recording.mkv"));
    QVERIFY(QDir(env.root + QStringLiteral("/renames")).entryList({QStringLiteral("*.renaming")}, QDir::Files).isEmpty());
}

void TstEngineRename::crashFinishedFile_data()
{
    QTest::addColumn<int>("after");
    QTest::newRow("after the marker") << 0;
    QTest::newRow("after the file, before the record") << 1;
}

void TstEngineRename::crashFinishedFile()
{
    QFETCH(int, after);
    const QString name = QStringLiteral("rename-crash-%1").arg(after);
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedChannels);
    QProcessEnvironment pe = QProcessEnvironment::systemEnvironment();
    pe.insert(QStringLiteral("MX_TEST_RENAME_CRASH_AFTER"), QString::number(after));
    child.setProcessEnvironment(pe);
    child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--child"), name});
    QVERIFY(child.waitForFinished(120000));
    QCOMPARE(child.exitCode(), 3);
    Env env(name, false, /*keep*/ true);
    const QString incoming = env.root + QStringLiteral("/incoming");
    const QString oldPath = incoming + QStringLiteral("/Night Sounds.mkv"), newPath = incoming + QStringLiteral("/Night Sounds (edited).mkv");
    QCOMPARE(QFileInfo::exists(newPath), after >= 1);
    QVERIFY(!QDir(env.root + QStringLiteral("/renames")).entryList({QStringLiteral("*.renaming")}, QDir::Files).isEmpty());
    env.engineUp();
    const QList<TransferInfo> all = env.engine->downloads();
    QCOMPARE(all.size(), 1);
    const TransferInfo t = all.first();
    const QString expect = after >= 1 ? newPath : oldPath;
    QCOMPARE(QDir::cleanPath(t.savePath), expect);
    QCOMPARE(t.name, QFileInfo(expect).fileName());
    QVERIFY(QFileInfo(expect).isFile());
    QCOMPARE(QFileInfo(expect).size(), qint64(700 * 1024 + 5));
    QVERIFY(QDir(env.root + QStringLiteral("/renames")).entryList({QStringLiteral("*.renaming")}, QDir::Files).isEmpty());
    // and it can be renamed again
    QString err;
    QVERIFY2(env.engine->renameDownload(t.id, QStringLiteral("Night Sounds 2.mkv"), QString(), &err), qPrintable(err));
    QVERIFY(QFileInfo(incoming + QStringLiteral("/Night Sounds 2.mkv")).isFile());
}

void TstEngineRename::torrentDownloadingAndSeeding()
{
    Env env(QStringLiteral("rename-torrent"), /*withLibrary*/ true);
    const QString incoming = env.root + QStringLiteral("/incoming");
    QDir().mkpath(incoming);
    env.library->addFolder(incoming, true);
    const QString top = env.root + QStringLiteral("/seed/Pack");
    QList<QByteArray> data;
    const QStringList files{QStringLiteral("alpha.mkv"), QStringLiteral("sub/beta.mkv"), QStringLiteral("gamma.mkv")};
    for (int i = 0; i < files.size(); ++i) {
        data << randomBytes(2 * 1024 * 1024 + 1000 * i, 90 + i);
        writeFile(top + QLatin1Char('/') + files.at(i), data.last());
    }
    const QByteArray tor = makeTorrent(top);
    const QString tid = idOf(tor);
    const QString tfile = env.root + QStringLiteral("/Pack.torrent");
    writeFile(tfile, tor);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QString err;
    QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
    QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 30000));

    auto b = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeB"), /*limitLan*/ true);
    QVERIFY(b->start());
    b->ctl->setRateLimits(1024 * 1024, 0);
    env.engineUp(b->be, b->plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};   // before the plugin goes
    DownloadRequest r;
    r.uri = tfile;
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !b->be->snapshot(tid).id.isEmpty(); }, 10000));
    b->ctl->addPeer(tid, a.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return b->be->snapshot(tid).totalDone > 1024 * 1024; }, 30000));
    QVERIFY(env.info(id).state != TransferState::Completed);

    // while downloading: the folder gets another name, the torrent stays the same
    Answer ans = renameAndWait(env, id, QStringLiteral("Holiday Clips"));
    QVERIFY2(ans.got && ans.ok, qPrintable(ans.text));
    QCOMPARE(env.info(id).name, QStringLiteral("Holiday Clips"));
    QCOMPARE(env.info(id).originalName, QStringLiteral("Pack"));
    QCOMPARE(b->be->snapshot(tid).id, tid);
    QCOMPARE(QString::fromLatin1(env.info(id).hashes.btih.toHex()), tid);
    b->ctl->setRateLimits(0, 0);
    QVERIFY2(env.waitDone(id, 120000), qPrintable(env.info(id).statusText));
    const QString folder = incoming + QStringLiteral("/Holiday Clips");
    QCOMPARE(QDir::cleanPath(env.info(id).savePath), folder);
    for (int i = 0; i < files.size(); ++i)
        QVERIFY2(QTest::qWaitFor([&] { return readFile(folder + QLatin1Char('/') + files.at(i)) == data.at(i); }, 10000), qPrintable(files.at(i)));
    QVERIFY(!QFileInfo::exists(incoming + QStringLiteral("/Pack")));
    SharedFile sf;
    // [mine-614-rename] every file of it hashed by the library before the renames: the library reads a file to hash it,
    // and on Windows a file that is read cannot be renamed (a sharing violation), so a rename of the folder while beta.mkv
    // was still being read failed there now and then (the test waited for gamma.mkv alone)
    for (const QString &f : files)
        QVERIFY2(QTest::qWaitFor([&] { return env.library->sharedFileAt(folder + QLatin1Char('/') + f, &sf) && sf.hashed; }, 60000), qPrintable(f));
    QVERIFY(QTest::qWaitFor([&] { return env.library->sharedFileAt(folder + QStringLiteral("/gamma.mkv"), &sf) && sf.hashed; }, 60000));
    const QByteArray ed2k = sf.hashes.ed2k;

    // while seeding: a file inside, then the folder again; the library follows without hashing
    ans = renameAndWait(env, id, QStringLiteral("gamma (cut).mkv"), QStringLiteral("Holiday Clips/gamma.mkv"));
    QVERIFY2(ans.got && ans.ok, qPrintable(ans.text));
    QVERIFY(QFileInfo::exists(folder + QStringLiteral("/gamma (cut).mkv")));
    QVERIFY(env.library->sharedFileAt(folder + QStringLiteral("/gamma (cut).mkv"), &sf) && sf.hashed && sf.hashes.ed2k == ed2k);
    ans = renameAndWait(env, id, QStringLiteral("Holiday Clips 2026"));
    QVERIFY2(ans.got && ans.ok, qPrintable(ans.text));
    const QString folder2 = incoming + QStringLiteral("/Holiday Clips 2026");
    QCOMPARE(QDir::cleanPath(env.info(id).savePath), folder2);
    QVERIFY(env.library->sharedFileAt(folder2 + QStringLiteral("/gamma (cut).mkv"), &sf) && sf.hashed && sf.hashes.ed2k == ed2k);
    QVERIFY(!QFileInfo::exists(folder));
    // a name that is taken inside the torrent: refused
    ans = renameAndWait(env, id, QStringLiteral("alpha.mkv"), QStringLiteral("Holiday Clips 2026/gamma (cut).mkv"));
    QVERIFY(ans.got && !ans.ok);
    // the seed still serves: another instance gets every file under the torrent's own names
    {
        BtNode c(env.root + QStringLiteral("/nodeC"));
        QVERIFY(c.start());
        QCOMPARE(c.be->addTorrent(QString(), tor, env.root + QStringLiteral("/c-dl"), false, {}, &err), tid);
        c.ctl->addPeer(tid, b->endpoint());
        QVERIFY(QTest::qWaitFor([&] { return c.be->snapshot(tid).finished; }, 60000));
        QVERIFY(c.be->snapshot(tid).uploadedBytes >= 0);
        QCOMPARE(c.be->snapshot(tid).name, QStringLiteral("Pack"));
        c.plugin.reset();
        QCOMPARE(readFile(env.root + QStringLiteral("/c-dl/Pack/gamma.mkv")), data.at(2));
    }
    // a restart of the engine and of the plugin: the names hold
    env.engineDown(true);
    b.reset();
    b = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeB"));
    QVERIFY(b->start());
    env.engineUp(b->be, b->plugin.get());
    QVERIFY(QTest::qWaitFor([&] { return b->be->snapshot(tid).finished; }, 30000));
    QCOMPARE(env.info(id).name, QStringLiteral("Holiday Clips 2026"));
    QCOMPARE(env.info(id).originalName, QStringLiteral("Pack"));
    QCOMPARE(QDir::cleanPath(env.info(id).savePath), folder2);
    QCOMPARE(b->be->snapshot(tid).name, QStringLiteral("Holiday Clips 2026"));
    // Verify File finds every piece under the new names
    QVERIFY(env.engine->canVerifyDownload(id));
    QSignalSpy notice(env.engine.get(), &TransferService::downloadNotice);
    QVERIFY(env.engine->verifyDownload(id));
    QVERIFY(QTest::qWaitFor([&] {
        for (const QList<QVariant> &n : std::as_const(notice))
            if (n.at(0).toString() == id) return true;
        return false;
    }, 60000));
    const QString text = notice.last().at(1).toString();
    qInfo("verify: %s", qPrintable(text));
    QVERIFY2(text.contains(QLatin1String("no damage")) || text.contains(QLatin1String("intact")) || text.contains(QLatin1String("is complete"))
                 || text.contains(QLatin1String("OK")) || text.contains(QLatin1String("all ")),
             qPrintable(text));
    env.engineDown(true);
}

void TstEngineRename::multiNetworkRenamedMidway()
{
    constexpr qint64 P = hash::Ed2kHasher::PartSize;
    Env env(QStringLiteral("rename-multi"));
    const QByteArray data = randomBytes(3 * P + 777, 63);
    const QString src = env.root + QStringLiteral("/seed/Lecture Notes.mkv");
    writeFile(src, data);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QSignalSpy ready(a.ev, &BitTorrentEvents::seedReady);
    QString err;
    QVERIFY2(a.be->seedLocalFile(src, &err), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return !ready.isEmpty(); }, 60000));
    const QString tid = ready.first().at(1).toString();

    BtNode b(env.root + QStringLiteral("/nodeB"));
    QVERIFY(b.start());
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    auto *links = env.addPlugin(Net::Overlay, NetworkPlugin::CanHashLinks);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig c;
    c.data = data;
    c.bytesPerSec = 3 << 20;
    c.stallAfterBytes = true;   // silent after a part: BitTorrent finishes it
    c.stallAt = P + 2 * 1024 * 1024;
    const SearchSource s = ed->addSource(QStringLiteral("ed2k://multi"), c, QStringLiteral("30.0.0.3:4662"));
    env.engineUp(b.be, b.plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};   // before the plugin goes
    DownloadRequest r;
    r.name = QStringLiteral("Lecture Notes.mkv");
    r.size = data.size();
    r.hashes = hashesOf(data, 2);
    r.sources = {s};
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return env.info(id).done >= P; }, 30000));
    // renamed mid-way, while eD2k fetches it
    QVERIFY2(env.engine->renameDownload(id, QStringLiteral("Lecture Notes (week 3).mkv"), QString(), &err), qPrintable(err));
    QCOMPARE(env.info(id).name, QStringLiteral("Lecture Notes (week 3).mkv"));
    // BitTorrent joins (the hash links name the torrent): its file takes the new name
    FileHashes all = r.hashes;
    all.btih = QByteArray::fromHex(tid.toLatin1());
    links->emitHashLinks(r.hashes, all, data.size());
    QVERIFY(QTest::qWaitFor([&] { return b.be->torrents().contains(tid); }, 10000));
    b.ctl->addPeer(tid, a.endpoint());
    QVERIFY2(env.waitDone(id, 120000), qPrintable(env.info(id).statusText));
    QVERIFY(QTest::qWaitFor([&] { return QFileInfo(env.info(id).savePath).fileName() == QLatin1String("Lecture Notes (week 3).mkv"); }, 30000));
    QCOMPARE(env.info(id).name, QStringLiteral("Lecture Notes (week 3).mkv"));
    QCOMPARE(readFile(env.info(id).savePath), data);
    QCOMPARE(QString::fromLatin1(env.info(id).hashes.btih.toHex()), tid);   // the same torrent
    QVERIFY(!QFileInfo::exists(env.root + QStringLiteral("/incoming/Lecture Notes.mkv")));
    env.engineDown(true);
}

// [hash-614] the library reads a finished download's file (hashing it, slowly: its limit) when the user renames it. On
// Windows a file that is read cannot be renamed (QFile opens it without FILE_SHARE_DELETE): the rename failed with
// "access denied ... Nothing was changed". Now the library lets go first, and reads on under the new name from where it
// was: the file is read once, its hashes are those of the new name
void TstEngineRename::finishedFileWhileHashed()
{
    Env env(QStringLiteral("rename-hashed"), /*withLibrary*/ true);
    const QString incoming = env.root + QStringLiteral("/incoming");
    QDir().mkpath(incoming);
    env.library->addFolder(incoming, true);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(6 * 1024 * 1024 + 123, 64);
    SourceConfig c;
    c.data = data;
    const SearchSource s = ed->addSource(QStringLiteral("ed2k://hashed"), c, QStringLiteral("30.0.0.3:4662"));
    env.engineUp();
    DownloadRequest r;
    r.name = QStringLiteral("Harbour Walk.mkv");
    r.size = data.size();
    r.hashes = hashesOf(data, 2);
    r.sources = {s};
    const QString id = env.engine->download(r);
    QVERIFY2(env.waitDone(id, 60000), qPrintable(env.info(id).statusText));
    const QString done1 = incoming + QStringLiteral("/Harbour Walk.mkv");
    SharedFile sf;
    QVERIFY(QTest::qWaitFor([&] { return env.library->sharedFileAt(done1, &sf) && sf.hashed; }, 30000));
    const QByteArray ed2k = sf.hashes.ed2k;

    // read again, slowly: a block of 2 MiB, then the gate rests 4 s with the file open
    env.library->hashGate()->setLimit(512 * 1024);
    touch(done1, 120);
    const qint64 mtime = QFileInfo(done1).lastModified().toMSecsSinceEpoch();
    const int runs = env.library->hashRuns();
    env.library->rescan();
    QVERIFY(QTest::qWaitFor([&] { return background::openUnder(done1) > 0; }, 30000));
    QTest::qWait(300);   // its first block is read: it rests with the file open
    QCOMPARE(background::openUnder(done1), 1);

    const QString done2 = incoming + QStringLiteral("/Harbour Walk (cut).mkv");
    const Answer ans = renameAndWait(env, id, QStringLiteral("Harbour Walk (cut).mkv"));
    qInfo("rename while the library reads it: %s %s", ans.ok ? "ok" : "failed", qPrintable(ans.text));
    QVERIFY2(ans.got && ans.ok, qPrintable(ans.text));
    QVERIFY(!QFileInfo::exists(done1));
    QCOMPARE(readFile(done2), data);
    QCOMPARE(QDir::cleanPath(env.info(id).savePath), done2);
    env.library->hashGate()->setLimit(0);
    // the read goes on under the new name and ends there: once, with the file's new time
    QVERIFY2(QTest::qWaitFor([&] {
        return env.library->sharedFileAt(done2, &sf) && sf.hashed && sf.mtime.toMSecsSinceEpoch() == mtime && env.library->hashingNow() == 0;
    }, 60000), qPrintable(QStringLiteral("hashed %1, runs %2").arg(sf.hashed).arg(env.library->hashRuns() - runs)));
    QCOMPARE(sf.hashes.ed2k, ed2k);
    QCOMPARE(env.library->hashRuns() - runs, 1);
    QVERIFY(!env.library->sharedFileAt(done1, &sf));
    QCOMPARE(background::openUnder(incoming), 0);
}

// [hash-614] the same for a finished torrent's folder (Transfers, Rename...): BitTorrent renames its files one by one,
// one of them is being read by the library
void TstEngineRename::torrentFolderWhileHashed()
{
    Env env(QStringLiteral("rename-torrent-hashed"), /*withLibrary*/ true);
    const QString incoming = env.root + QStringLiteral("/incoming");
    QDir().mkpath(incoming);
    env.library->addFolder(incoming, true);
    const QString top = env.root + QStringLiteral("/seed/Trip");
    QList<QByteArray> data;
    const QStringList files{QStringLiteral("one.mkv"), QStringLiteral("two.mkv")};
    for (int i = 0; i < files.size(); ++i) {
        data << randomBytes(6 * 1024 * 1024 + 1000 * i, 70 + i);
        writeFile(top + QLatin1Char('/') + files.at(i), data.last());
    }
    const QByteArray tor = makeTorrent(top);
    const QString tid = idOf(tor);
    const QString tfile = env.root + QStringLiteral("/Trip.torrent");
    writeFile(tfile, tor);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QString err;
    QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
    QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 30000));
    auto b = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeB"), /*limitLan*/ true);
    QVERIFY(b->start());
    env.engineUp(b->be, b->plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};   // before the plugin goes
    DownloadRequest r;
    r.uri = tfile;
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !b->be->snapshot(tid).id.isEmpty(); }, 10000));
    b->ctl->addPeer(tid, a.endpoint());
    QVERIFY2(env.waitDone(id, 120000), qPrintable(env.info(id).statusText));
    const QString folder = incoming + QStringLiteral("/Trip");
    SharedFile sf;
    for (const QString &f : files)
        QVERIFY2(QTest::qWaitFor([&] { return env.library->sharedFileAt(folder + QLatin1Char('/') + f, &sf) && sf.hashed; }, 60000), qPrintable(f));
    const QByteArray ed2k = sf.hashes.ed2k;   // two.mkv

    env.library->hashGate()->setLimit(512 * 1024);
    const QString two = folder + QStringLiteral("/two.mkv");
    touch(two, 120);
    const qint64 mtime = QFileInfo(two).lastModified().toMSecsSinceEpoch();
    const int runs = env.library->hashRuns();
    env.library->rescan();
    QVERIFY(QTest::qWaitFor([&] { return background::openUnder(two) > 0; }, 30000));
    QTest::qWait(300);
    QCOMPARE(background::openUnder(folder), 1);

    const Answer ans = renameAndWait(env, id, QStringLiteral("Trip 2026"));
    qInfo("rename of the folder while the library reads a file of it: %s %s", ans.ok ? "ok" : "failed", qPrintable(ans.text));
    QVERIFY2(ans.got && ans.ok, qPrintable(ans.text));
    const QString folder2 = incoming + QStringLiteral("/Trip 2026");
    QCOMPARE(QDir::cleanPath(env.info(id).savePath), folder2);
    for (int i = 0; i < files.size(); ++i)
        QCOMPARE(readFile(folder2 + QLatin1Char('/') + files.at(i)), data.at(i));
    QVERIFY(!QFileInfo::exists(folder));
    env.library->hashGate()->setLimit(0);
    const QString two2 = folder2 + QStringLiteral("/two.mkv");
    QVERIFY2(QTest::qWaitFor([&] {
        return env.library->sharedFileAt(two2, &sf) && sf.hashed && sf.mtime.toMSecsSinceEpoch() == mtime && env.library->hashingNow() == 0;
    }, 60000), qPrintable(QStringLiteral("hashed %1, runs %2").arg(sf.hashed).arg(env.library->hashRuns() - runs)));
    QCOMPARE(sf.hashes.ed2k, ed2k);
    QCOMPARE(env.library->hashRuns() - runs, 1);
    QCOMPARE(background::openUnder(incoming), 0);
}

// ------------------------------------------------------------------------------------------ [rev-hash-614] review rows
namespace {
QMutex g_revLogMutex;
QStringList g_revLog;
QtMessageHandler g_revPrevious = nullptr;
void revLogHandler(QtMsgType t, const QMessageLogContext &c, const QString &m)
{
    {
        QMutexLocker l(&g_revLogMutex);
        g_revLog << m;
    }
    if (g_revPrevious) g_revPrevious(t, c, m);
}
int revSeen(const QString &needle)
{
    QMutexLocker l(&g_revLogMutex);
    int n = 0;
    for (const QString &m : std::as_const(g_revLog))
        if (m.contains(needle)) ++n;
    return n;
}
struct RevLog {
    RevLog()
    {
        QMutexLocker l(&g_revLogMutex);
        g_revLog.clear();
        g_revPrevious = qInstallMessageHandler(revLogHandler);
    }
    ~RevLog() { qInstallMessageHandler(g_revPrevious); }
};

// a finished ed2k download in a shared folder, hashed by the library; a file of the user's beside it
struct Finished {
    QString id, incoming, path, mine;
    QByteArray data, ed2k;
};
bool finishedShared(Env &env, Finished *f, const QString &name, int seed)
{
    f->incoming = env.root + QStringLiteral("/incoming");
    QDir().mkpath(f->incoming);
    f->mine = f->incoming + QStringLiteral("/my own notes.txt");
    writeFile(f->mine, QByteArrayLiteral("the user's own notes"));
    env.library->addFolder(f->incoming, true);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    f->data = randomBytes(6 * 1024 * 1024 + 321, seed);
    SourceConfig c;
    c.data = f->data;
    const SearchSource s = ed->addSource(QStringLiteral("ed2k://rev"), c, QStringLiteral("30.0.0.4:4662"));
    env.engineUp();
    DownloadRequest r;
    r.name = name;
    r.size = f->data.size();
    r.hashes = hashesOf(f->data, 2);
    r.sources = {s};
    f->id = env.engine->download(r);
    if (!env.waitDone(f->id, 60000)) return false;
    f->path = f->incoming + QLatin1Char('/') + name;
    SharedFile sf;
    if (!QTest::qWaitFor([&] { return env.library->sharedFileAt(f->path, &sf) && sf.hashed; }, 30000)) return false;
    f->ed2k = sf.hashes.ed2k;
    return true;
}
// the library reads `path` again, slowly (a block of 2 MiB, then rests with it open)
bool slowRehash(Env &env, const QString &path)
{
    env.library->hashGate()->setLimit(512 * 1024);
    QFile f(path);
    if (!f.open(QIODevice::ReadWrite)) return false;
    f.setFileTime(QDateTime::currentDateTime().addSecs(120), QFileDevice::FileModificationTime);
    f.close();
    env.library->rescan();
    if (!QTest::qWaitFor([&] { return background::openUnder(path) > 0; }, 30000)) return false;
    QTest::qWait(300);
    return true;
}
} // namespace

// A: a delete under a hold. The delete's own reads (its proofs, the content check) do not go through
// background::Reader: a file the library was reading (it stands still, its file closed) is deleted as before, the
// user's file beside it stays, the library's read ends without a result
void TstEngineRename::revDeleteUnderHold()
{
    Env env(QStringLiteral("rev-delete-hold"), true);
    Finished f;
    QVERIFY(finishedShared(env, &f, QStringLiteral("Quiet Harbour.mkv"), 81));
    const int runs = env.library->hashRuns();
    QVERIFY(slowRehash(env, f.path));
    const quint64 tok = env.library->hashGate()->hold(f.incoming);   // as a torrent folder's rename would
    QVERIFY2(QTest::qWaitFor([&] { return background::openUnder(f.incoming) == 0; }, 10000), "the library kept the file open");
    env.engine->removeDownload(f.id, FileRemoval::Delete);
    const bool gone = QTest::qWaitFor([&] { return !QFileInfo::exists(f.path); }, 30000);
    env.library->hashGate()->release(tok);
    env.library->hashGate()->setLimit(0);
    QVERIFY2(gone, "the delete did not take the file under a hold");
    QCOMPARE(readFile(f.mine), QByteArrayLiteral("the user's own notes"));
    QVERIFY(QTest::qWaitFor([&] { return env.library->hashingNow() == 0; }, 30000));
    QTest::qWait(500);
    SharedFile sf;
    QVERIFY2(!env.library->sharedFileAt(f.path, &sf), "the deleted file is still listed");
    qInfo("delete under a hold: gone, %d reads finished meanwhile", env.library->hashRuns() - runs);
    env.engineDown(true);
}

// A/E: a reader the gate does not stop keeps the file open (the rename waits its 10 s); meanwhile a second Rename is
// refused and Remove with Delete waits behind the rename: then the file is renamed and deleted under its new name
void TstEngineRename::revRemoveDuringWait()
{
    RevLog log;
    Env env(QStringLiteral("rev-remove-wait"), true);
    Finished f;
    QVERIFY(finishedShared(env, &f, QStringLiteral("Long Pier.mkv"), 82));
    background::Reader foreign(2 * 1024 * 1024);   // no gate job: it never lets go by itself
    QVERIFY(foreign.open(f.path));
    QElapsedTimer t;
    t.start();
    auto a = std::make_shared<Answer>();
    QObject::connect(env.engine.get(), &TransferService::downloadRenamed, env.engine.get(), [a](const QString &, bool ok, const QString &text) {
        a->got = true;
        a->ok = ok;
        a->text = text;
    });
    QString err;
    QVERIFY(env.engine->renameDownload(f.id, QStringLiteral("Long Pier (2).mkv"), QString(), &err));
    QVERIFY2(!a->got, "answered at once although a reader has the file open");
    QVERIFY(background::heldFile(f.path));
    const QString second = refused(env, f.id, QStringLiteral("Long Pier (3).mkv"));
    qInfo("a second rename meanwhile: %s", qPrintable(second));
    QVERIFY(!second.isEmpty());
    env.engine->removeDownload(f.id, FileRemoval::Delete);
    QVERIFY(revSeen(QStringLiteral("removed while a rename of it runs")) == 1);
    QVERIFY2(QTest::qWaitFor([&] { return a->got; }, 30000), "no answer to the rename");
    const qint64 answerMs = t.elapsed();
    foreign.close();
    const QString renamed = f.incoming + QStringLiteral("/Long Pier (2).mkv");
    QVERIFY(QTest::qWaitFor([&] { return !QFileInfo::exists(f.path) && !QFileInfo::exists(renamed); }, 30000));
    qInfo("answer after %lld ms: %s %s; renamed anyway logged %d", answerMs, a->ok ? "ok" : "failed", qPrintable(a->text),
          revSeen(QStringLiteral("renamed anyway")));
    QVERIFY(answerMs >= 9000);
    QCOMPARE(readFile(f.mine), QByteArrayLiteral("the user's own notes"));
    QVERIFY(!background::heldFile(f.path) && !background::heldFile(renamed));
    env.engineDown(true);
}

// A/E: a quit while the rename waits for a reader: nothing renamed, the hold ends with the download, the next start
// has the old name and the library reads the file again
void TstEngineRename::revQuitDuringWait()
{
    Env env(QStringLiteral("rev-quit-wait"), true, /*keep*/ false);
    Finished f;
    QVERIFY(finishedShared(env, &f, QStringLiteral("Night Ferry.mkv"), 83));
    background::Reader foreign(2 * 1024 * 1024);
    QVERIFY(foreign.open(f.path));
    QString err;
    QVERIFY(env.engine->renameDownload(f.id, QStringLiteral("Night Ferry (2).mkv"), QString(), &err));
    QTest::qWait(300);
    QVERIFY(background::heldFile(f.path));
    QElapsedTimer t;
    t.start();
    env.engineDown(true);
    const qint64 downMs = t.elapsed();
    foreign.close();
    qInfo("quit during the wait: %lld ms; held after %d", downMs, int(background::heldFile(f.path)));
    QVERIFY(!background::heldFile(f.path));
    QVERIFY(downMs < 5000);
    QCOMPARE(readFile(f.path), f.data);
    QVERIFY(!QFileInfo::exists(f.incoming + QStringLiteral("/Night Ferry (2).mkv")));
    env.engineUp();
    QCOMPARE(QDir::cleanPath(env.info(f.id).savePath), f.path);
    env.engineDown(true);
}

// B: renamed while read, and at once back: the read goes on under each name from where it was; the hashes are the
// file's, once, under the name it has at the end; nothing listed under the other name
void TstEngineRename::revRenameBackWhileHashed()
{
    Env env(QStringLiteral("rev-rename-back"), true);
    Finished f;
    QVERIFY(finishedShared(env, &f, QStringLiteral("Tide Table.mkv"), 84));
    const int runs = env.library->hashRuns();
    QVERIFY(slowRehash(env, f.path));
    const qint64 mtime = QFileInfo(f.path).lastModified().toMSecsSinceEpoch();
    const QString other = f.incoming + QStringLiteral("/Tide Table (b).mkv");
    const Answer one = renameAndWait(env, f.id, QStringLiteral("Tide Table (b).mkv"));
    QVERIFY2(one.got && one.ok, qPrintable(one.text));
    const Answer two = renameAndWait(env, f.id, QStringLiteral("Tide Table.mkv"));
    QVERIFY2(two.got && two.ok, qPrintable(two.text));
    QCOMPARE(readFile(f.path), f.data);
    env.library->hashGate()->setLimit(0);
    SharedFile sf;
    QVERIFY2(QTest::qWaitFor([&] {
        return env.library->sharedFileAt(f.path, &sf) && sf.hashed && sf.mtime.toMSecsSinceEpoch() == mtime && env.library->hashingNow() == 0;
    }, 60000), "not read to its end under its name");
    QCOMPARE(sf.hashes.ed2k, f.ed2k);
    QCOMPARE(env.library->hashRuns() - runs, 1);
    QVERIFY(!env.library->sharedFileAt(other, &sf));
    env.engineDown(true);
}

// B/F: a file of the user's in a finished torrent's folder, being read by the library, when the folder is renamed:
// BitTorrent moves only the torrent's files, the user's stays in the old folder. Nothing may be listed (with hashes)
// at a path where no file is, and the user's file is listed again with its own hashes
void TstEngineRename::revUserFileInTorrentFolder()
{
    Env env(QStringLiteral("rev-user-in-folder"), true);
    const QString incoming = env.root + QStringLiteral("/incoming");
    QDir().mkpath(incoming);
    env.library->addFolder(incoming, true);
    const QString top = env.root + QStringLiteral("/seed/Coast");
    const QByteArray one = randomBytes(3 * 1024 * 1024, 90);
    writeFile(top + QStringLiteral("/one.mkv"), one);
    writeFile(top + QStringLiteral("/two.mkv"), randomBytes(3 * 1024 * 1024 + 7, 91));
    const QByteArray tor = makeTorrent(top);
    const QString tid = idOf(tor);
    const QString tfile = env.root + QStringLiteral("/Coast.torrent");
    writeFile(tfile, tor);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QString err;
    QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
    QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 30000));
    auto b = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeB"), true);
    QVERIFY(b->start());
    env.engineUp(b->be, b->plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
    DownloadRequest r;
    r.uri = tfile;
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !b->be->snapshot(tid).id.isEmpty(); }, 10000));
    b->ctl->addPeer(tid, a.endpoint());
    QVERIFY2(env.waitDone(id, 120000), qPrintable(env.info(id).statusText));
    const QString folder = incoming + QStringLiteral("/Coast");
    const QString mine = folder + QStringLiteral("/my notes.bin");
    const QByteArray mineData = randomBytes(6 * 1024 * 1024 + 11, 92);
    writeFile(mine, mineData);
    env.library->rescan();
    SharedFile sf;
    QVERIFY(QTest::qWaitFor([&] { return env.library->sharedFileAt(mine, &sf) && sf.hashed; }, 60000));
    const QByteArray mineEd2k = sf.hashes.ed2k;
    QVERIFY(slowRehash(env, mine));
    const Answer ans = renameAndWait(env, id, QStringLiteral("Coast 2026"));
    qInfo("folder rename while the user's file in it is read: %s %s", ans.ok ? "ok" : "failed", qPrintable(ans.text));
    QVERIFY2(ans.got && ans.ok, qPrintable(ans.text));
    const QString folder2 = incoming + QStringLiteral("/Coast 2026");
    const QString mine2 = folder2 + QStringLiteral("/my notes.bin");
    qInfo("the user's file: old folder %d, new folder %d", int(QFileInfo::exists(mine)), int(QFileInfo::exists(mine2)));
    env.library->hashGate()->setLimit(0);
    QVERIFY(QTest::qWaitFor([&] { return env.library->hashingNow() == 0; }, 60000));
    QTest::qWait(1000);
    const bool listedNew = env.library->sharedFileAt(mine2, &sf) && sf.hashed;
    const bool listedOld = env.library->sharedFileAt(mine, &sf) && sf.hashed;
    qInfo("after the read: listed with hashes at the new path %d (file there %d), at the old path %d (file there %d)", int(listedNew),
          int(QFileInfo::exists(mine2)), int(listedOld), int(QFileInfo::exists(mine)));
    QVERIFY2(!listedNew || QFileInfo::exists(mine2), "listed with hashes where no file is");
    env.library->rescan();
    QVERIFY2(QTest::qWaitFor([&] {
        const QString where = QFileInfo::exists(mine) ? mine : mine2;
        return env.library->sharedFileAt(where, &sf) && sf.hashed && env.library->hashingNow() == 0;
    }, 60000), "the user's file is not listed again");
    QCOMPARE(sf.hashes.ed2k, mineEd2k);
}

// B/F: the read of a file ends and its result waits for the main thread while the user renames the file. The result
// comes under the old name; the library must still read the file under its new name later (a changed file found by
// a scan, or one asked for). Without processing events between the read's end and the rename: deterministic
void TstEngineRename::revRenameAsHashEnds()
{
    Env env(QStringLiteral("rev-rename-as-ends"), true);
    Finished f;
    QVERIFY(finishedShared(env, &f, QStringLiteral("Salt Marsh.mkv"), 85));
    QVERIFY(slowRehash(env, f.path));
    env.library->hashGate()->setLimit(0);
    QElapsedTimer t;
    t.start();
    while (env.library->hashingNow() > 0 && t.elapsed() < 30000) QThread::msleep(5);   // no events: the result waits
    QThread::msleep(300);
    QString err;
    QVERIFY2(env.engine->renameDownload(f.id, QStringLiteral("Salt Marsh (cut).mkv"), QString(), &err), qPrintable(err));
    const QString renamed = f.incoming + QStringLiteral("/Salt Marsh (cut).mkv");
    QVERIFY(QFileInfo::exists(renamed));
    QTest::qWait(1000);   // the result under the old name, the answer of the rename
    // the file changes (as a user's edit would) and a scan finds it: it must be read again under its new name
    const QByteArray changed = randomBytes(f.data.size() + 4096, 86);
    writeFile(renamed, changed);
    env.library->rescan();
    SharedFile sf;
    const bool hashed = QTest::qWaitFor([&] { return env.library->sharedFileAt(renamed, &sf) && sf.hashed && sf.size == changed.size(); }, 30000);
    const bool oldListed = env.library->sharedFileAt(f.path, &sf) && sf.hashed;
    qInfo("after the rename as the read ended: the changed file hashed under its new name %d; the old name listed with hashes %d (file there %d)",
          int(hashed), int(oldListed), int(QFileInfo::exists(f.path)));
    QVERIFY2(hashed, "the renamed file is never read again: the library thinks it is being read");
    env.engineDown(true);
}

// [hash-614b] L2: BitTorrent's answer to a folder rename never comes (its worker stuck on a slow disk; a stop is not
// it: a stop cuts the rename and answers): the rename's hold ends at its ceiling (MX_TEST_RENAME_HOLD_MS here, 60 s in
// the program) and the hashing goes on; before, nothing under the folder (and, with a held prompt job, nothing in the
// library) was read again until the download went away
void TstEngineRename::torrentRenameHoldEnds()
{
    Env env(QStringLiteral("rename-hold-ends"), /*withLibrary*/ true);
    const QString incoming = env.root + QStringLiteral("/incoming");
    QDir().mkpath(incoming);
    env.library->addFolder(incoming, true);
    const QString top = env.root + QStringLiteral("/seed/Dunes");
    writeFile(top + QStringLiteral("/one.mkv"), randomBytes(3 * 1024 * 1024, 95));
    writeFile(top + QStringLiteral("/two.mkv"), randomBytes(6 * 1024 * 1024 + 9, 96));
    const QByteArray tor = makeTorrent(top);
    const QString tid = idOf(tor);
    const QString tfile = env.root + QStringLiteral("/Dunes.torrent");
    writeFile(tfile, tor);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QString err;
    QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
    QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 30000));
    auto b = std::make_unique<BtNode>(env.root + QStringLiteral("/nodeB"), /*limitLan*/ true);
    QVERIFY(b->start());
    env.engineUp(b->be, b->plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};   // before the plugin goes
    DownloadRequest r;
    r.uri = tfile;
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !b->be->snapshot(tid).id.isEmpty(); }, 10000));
    b->ctl->addPeer(tid, a.endpoint());
    QVERIFY2(env.waitDone(id, 120000), qPrintable(env.info(id).statusText));
    const QString folder = incoming + QStringLiteral("/Dunes");
    const QString two = folder + QStringLiteral("/two.mkv");
    SharedFile sf;
    QVERIFY(QTest::qWaitFor([&] { return env.library->sharedFileAt(two, &sf) && sf.hashed; }, 60000));

    qputenv("MX_TEST_RENAME_HOLD_MS", "3000");
    QVERIFY(slowRehash(env, two));
    auto ans = std::make_shared<Answer>();
    QObject::connect(env.engine.get(), &TransferService::downloadRenamed, env.engine.get(), [ans, id](const QString &rid, bool ok, const QString &text) {
        if (rid != id) return;
        ans->got = true;
        ans->ok = ok;
        ans->text = text;
    });
    QVERIFY2(env.engine->renameDownload(id, QStringLiteral("Dunes 2026"), QString(), &err), qPrintable(err));
    QVERIFY(background::heldFile(two));
    b->ev->blockSignals(true);   // BitTorrent's answers (the rename's among them) do not reach the engine
    QElapsedTimer t;
    t.start();
    const bool released = QTest::qWaitFor([&] { return !background::heldFile(two) && !background::heldFile(folder); }, 20000);
    qunsetenv("MX_TEST_RENAME_HOLD_MS");
    b->ev->blockSignals(false);
    qInfo("no answer of BitTorrent to the rename: hold ended %d after %lld ms; answer %d %s", int(released), t.elapsed(), int(ans->got), qPrintable(ans->text));
    QVERIFY2(released, "the rename's hold never ended: the hashing under the folder stands still");
    env.library->hashGate()->setLimit(0);
    QVERIFY2(QTest::qWaitFor([&] { return env.library->hashingNow() == 0; }, 30000), "the library's read did not go on");
    QVERIFY(QFileInfo::exists(two) || QFileInfo::exists(incoming + QStringLiteral("/Dunes 2026/two.mkv")));
}

int main(int argc, char **argv)
{
    if (argc >= 3 && std::strcmp(argv[1], "--child") == 0) {
        QCoreApplication app(argc, argv);
        registerMetaTypes();
        return runChild(QString::fromLocal8Bit(argv[2]));
    }
    QCoreApplication app(argc, argv);
    TstEngineRename tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "tst_engine_rename.moc"

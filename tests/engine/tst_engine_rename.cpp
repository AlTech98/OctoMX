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

#include <QtCore/QProcess>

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

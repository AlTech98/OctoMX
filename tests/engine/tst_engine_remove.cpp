// SPDX-License-Identifier: GPL-3.0-or-later
// [ui-j] Removing a download from the list: "keep the file" (a finished file stays; partial data
// stays and the same download continues from it: downloading it again, resumeDownload on its data,
// Load Incomplete's list, a restart in between) and "delete the file" (only what the download
// created goes, [del-611] for good, file by file, nothing to the trash; nothing else in the folders is touched; folder
// torrents; files that were there before; a library file a row only points to). Fake plugins and an
// in-memory torrent backend; every file is created by the test below its own folder.
#include <QtCore/QDir>
#include <QtCore/QDirIterator>
#include <QtCore/QJsonDocument>
#include <QtTest/QTest>

#include "core/engine/disposer.h"
#include "core/engine/withheld_samples.h"
#include "engine_env.h"
#include "mx/file_fate.h"
#include "mx/trash.h"
#include "mxhash/ed2k.h"
#include "mxhash/links.h"

using namespace mx;
using namespace mx::etest;

namespace {
constexpr qint64 P = hash::Ed2kHasher::PartSize;

DownloadRequest req(const QString &name, const QByteArray &data, const FileHashes &h, const QList<SearchSource> &src)
{
    DownloadRequest r;
    r.name = name;
    r.size = data.size();
    r.hashes = h;
    r.sources = src;
    return r;
}

QString magnetFor(const QString &id, const QString &name)
{
    return QStringLiteral("magnet:?xt=urn:btih:%1&dn=%2").arg(id, name);
}

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(data);
}

QStringList listing(const QString &dir)
{
    QStringList out;
    QDirIterator it(dir, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) out << QDir(dir).relativeFilePath(it.next());
    out.sort();
    return out;
}

QString seamFiles()
{
    return QDir(trash::seamDir()).filePath(QStringLiteral("files"));
}
} // namespace

class TstEngineRemove : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void partKeepThenDownloadAgain();
    void partKeepResumeFromItsFile();
    void partDeleteGoesForGood();
    void finishedKeepAndDeleteNothingElse();
    void finishedChangedOrAdoptedIsKept();
    void torrentKeepThenDownloadAgain();
    void torrentDeleteFileAndPartsFile();
    void folderTorrentDelete();
    void preexistingTorrentFileKept();
    void trashModesOf610Keep();   // [del-611]
    void recordsOfGoneFiles();    // [del-611]
    void withheldByIdentity();    // [del-611]
    void withheldWeakIdentity();  // [net-611] B1
    void withheldFirstScan();     // [net-611] B1b
    void withheldBySamples_data();   // [net-611] B2
    void withheldBySamples();
    void withheldListDamaged_data();   // [net-611] the third review's damagedList
    void withheldListDamaged();
    void fateWithoutNote_data();  // [del-611]
    void fateWithoutNote();
    void keptLinksAsBefore();
};

void TstEngineRemove::initTestCase()
{
    // the trash seam of this test, inside its data folder (never the real trash)
    const QString root = testRoot() + QStringLiteral("/remove-os-root");
    QDir(root).removeRecursively();
    qputenv("MX_OS_ROOT", root.toUtf8());
    qunsetenv("MX_TRASH");
    QVERIFY(trash::redirected());
    QVERIFY(trash::seamDir().startsWith(testRoot()));
}

void TstEngineRemove::partKeepThenDownloadAgain()
{
    Env env(QStringLiteral("rm-keep"));
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(3 * P + 4321, 81);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig c;
    c.data = data;
    c.bytesPerSec = 8 << 20;
    const SearchSource s = ed->addSource(QStringLiteral("ed2k://keep"), c, QStringLiteral("6.6.6.6:4662"));
    env.engineUp();
    const QString id = env.engine->download(req(QStringLiteral("keep.bin"), data, hashesOf(data, 2), {s}));
    QVERIFY(QTest::qWaitFor([&] { return env.info(id).done >= P; }, 20000));
    const DownloadDiskInfo di = env.engine->diskInfo(id);
    QVERIFY(di.known && !di.finished && !di.torrent);
    const QString part = env.engine->incompleteDir() + QLatin1Char('/') + id + QStringLiteral(".part");
    QCOMPARE(di.paths, QStringList{part});
    QVERIFY(di.bytes >= P && di.inPlaceFile.isEmpty());
    // "keep": the row goes (running: stopped first), the part file stays, the engine remembers it
    QSignalSpy removed(env.engine.get(), &TransferService::transferRemoved);
    QSignalSpy deleted(env.engine.get(), &TransferService::downloadFilesDeleted);
    env.engine->removeDownload(id, FileRemoval::Keep);
    QCOMPARE(removed.count(), 1);
    QVERIFY(env.engine->downloads().isEmpty());
    QVERIFY(QFileInfo::exists(part));
    QVERIFY(QFileInfo::exists(env.root + QStringLiteral("/kept-downloads.json")));
    QCOMPARE(env.engine->keptDownloads().size(), 1);
    const qint64 kept = env.engine->keptDownloads().first().done;
    QVERIFY(kept >= P);
    // Load Incomplete lists it with its name, what it holds and the link that continues it
    bool listed = false;
    for (const PartialFile &pf : env.engine->partialFiles())
        if (pf.kept && pf.path == part) {
            listed = true;
            QCOMPARE(pf.name, QStringLiteral("keep.bin"));
            QVERIFY(pf.link.startsWith(QStringLiteral("ed2k://")));
            QCOMPARE(pf.held, kept);
            QVERIFY(pf.downloadId.isEmpty());
        }
    QVERIFY(listed);
    // the Search mark: a hit of the same file "matches incomplete local file" (by hash, or name and size)
    SearchHit hit;
    hit.fileName = QStringLiteral("keep.bin");
    hit.size = data.size();
    hit.hashes.ed2k = hashesOf(data, 2).ed2k;
    QVERIFY(env.engine->matchesKept(hit));
    hit.hashes = FileHashes();
    QVERIFY(env.engine->matchesKept(hit));   // same name and size, no hash known
    hit.hashes.ed2k = hashesOf(randomBytes(64, 3), 2).ed2k;
    QVERIFY(!env.engine->matchesKept(hit));  // another file of that name
    // across a restart too
    env.engineDown(true);
    env.engineUp();
    QCOMPARE(env.engine->keptDownloads().size(), 1);
    QVERIFY(env.engine->downloads().isEmpty());
    // downloading the same file again (Search: "matches incomplete local file") continues it
    const int opened = ed->stats.size();
    const QString again = env.engine->download(req(QStringLiteral("keep.bin"), data, hashesOf(data, 2), {s}));
    QCOMPARE(again, id);   // the same download comes back
    QVERIFY(env.engine->keptDownloads().isEmpty());
    QVERIFY(env.info(again).done >= kept - P);   // what was verified counts at once
    QVERIFY2(env.waitDone(again, 30000), qPrintable(env.info(again).statusText));
    QCOMPARE(readFile(env.info(again).savePath), data);
    for (int i = opened; i < ed->stats.size(); ++i)
        for (const auto &r : ed->stats[i]->requests)
            QVERIFY2(r.first >= kept / P * P, "data that was kept was fetched again");
    QCOMPARE(deleted.count(), 0);
    QVERIFY(!QFileInfo::exists(env.root + QStringLiteral("/kept-downloads.json")));
}

void TstEngineRemove::partKeepResumeFromItsFile()
{
    Env env(QStringLiteral("rm-keep-file"));
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(2 * P + 99, 82);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig c;
    c.data = data;
    c.bytesPerSec = 6 << 20;
    const SearchSource s = ed->addSource(QStringLiteral("ed2k://keepfile"), c, QStringLiteral("7.7.7.7:4662"));
    ed->onFind << s;
    env.engineUp();
    const QString id = env.engine->download(req(QStringLiteral("file.bin"), data, hashesOf(data, 2), {s}));
    QVERIFY(QTest::qWaitFor([&] { return env.info(id).done >= P; }, 20000));
    env.engine->removeDownload(id, FileRemoval::Keep);
    PartialFile kept;
    for (const PartialFile &pf : env.engine->partialFiles())
        if (pf.kept) kept = pf;
    QVERIFY(!kept.path.isEmpty());
    // Load Incomplete: the chosen file + its link (TransfersPage::loadIncomplete)
    DownloadRequest r;
    r.uri = kept.link;
    r.name = kept.name;
    const QString back = env.engine->resumeDownload(r, kept.path);
    QCOMPARE(back, id);
    QVERIFY(env.info(back).done >= P);
    QVERIFY2(env.waitDone(back, 30000), qPrintable(env.info(back).statusText));
    QCOMPARE(readFile(env.info(back).savePath), data);
    // the kept data of one file is never continued with the link of another
    const QByteArray other = randomBytes(2 * P, 83);
    SourceConfig c3;
    c3.data = other;
    c3.bytesPerSec = 4 << 20;
    const SearchSource s3 = ed->addSource(QStringLiteral("ed2k://three"), c3, QStringLiteral("7.7.7.9:4662"));
    const QString id3 = env.engine->download(req(QStringLiteral("three.bin"), other, hashesOf(other, 2), {s3}));
    QVERIFY(QTest::qWaitFor([&] { return env.engine->diskInfo(id3).bytes > 0; }, 20000));
    env.engine->removeDownload(id3, FileRemoval::Keep);
    QString keptPath;
    for (const PartialFile &pf : env.engine->partialFiles())
        if (pf.kept && pf.name == QLatin1String("three.bin")) keptPath = pf.path;
    QVERIFY(!keptPath.isEmpty());
    QSignalSpy refused(env.engine.get(), &TransferService::downloadNotStarted);
    DownloadRequest wrong;
    wrong.uri = hash::formatEd2kLink(QStringLiteral("file.bin"), data.size(), hashesOf(data, 2));
    QVERIFY(env.engine->resumeDownload(wrong, keptPath).isEmpty());
    QCOMPARE(refused.count(), 1);
    QVERIFY(QFileInfo::exists(keptPath));
    QCOMPARE(env.engine->keptDownloads().size(), 1);
}

void TstEngineRemove::partDeleteGoesForGood()
{
    Env env(QStringLiteral("rm-del"));
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(3 * P, 84);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig c;
    c.data = data;
    c.bytesPerSec = 6 << 20;
    const SearchSource s = ed->addSource(QStringLiteral("ed2k://del"), c, QStringLiteral("8.8.8.8:4662"));
    env.engineUp();
    const QString inc = env.engine->incompleteDir();
    writeFile(inc + QStringLiteral("/someone else.part"), "not ours");
    const QString id = env.engine->download(req(QStringLiteral("del.bin"), data, hashesOf(data, 2), {s}));
    QVERIFY(QTest::qWaitFor([&] { return env.info(id).done >= P; }, 20000));
    const QString part = inc + QLatin1Char('/') + id + QStringLiteral(".part");
    QSignalSpy deleted(env.engine.get(), &TransferService::downloadFilesDeleted);
    env.engine->removeDownload(id, FileRemoval::Delete);
    QVERIFY(env.engine->downloads().isEmpty());
    QTRY_COMPARE_WITH_TIMEOUT(deleted.count(), 1, 5000);
    QCOMPARE(deleted.first().at(0).toString(), id);
    QVERIFY(deleted.first().at(2).toStringList().isEmpty());             // [del-611] nothing to the trash
    QCOMPARE(deleted.first().at(3).toStringList(), QStringList{part});   // deleted for good
    QVERIFY(deleted.first().at(4).toStringList().isEmpty());             // nothing failed
    QVERIFY(!QFileInfo::exists(part));
    QVERIFY(!QFileInfo::exists(seamFiles() + QLatin1Char('/') + id + QStringLiteral(".part")));
    QVERIFY(QFileInfo::exists(inc + QStringLiteral("/someone else.part")));
    QVERIFY(env.engine->keptDownloads().isEmpty());
    // no trace in the profile: the record is gone after a restart
    env.engineDown(true);
    env.engineUp();
    QVERIFY(env.engine->downloads().isEmpty());
    QVERIFY(env.engine->keptDownloads().isEmpty());
}

void TstEngineRemove::finishedKeepAndDeleteNothingElse()
{
    Env env(QStringLiteral("rm-fin"));
    auto *http = env.addPlugin(Net::Http, NetworkPlugin::CanFetchRanges);
    const QByteArray data = randomBytes(1 << 20, 85);
    SourceConfig c;
    c.data = data;
    const SearchSource s = http->addSource(QStringLiteral("http://a/same.bin"), c);
    env.engineUp();
    const QString in = env.engine->incomingDir();
    // a file of the same name that this download did not create, and another file
    writeFile(in + QStringLiteral("/same.bin"), "the user's own file");
    writeFile(in + QStringLiteral("/other.txt"), "other");
    const QString id = env.engine->download(req(QStringLiteral("same.bin"), data, hashesOf(data, 1), {s}));
    QVERIFY2(env.waitDone(id, 20000), qPrintable(env.info(id).statusText));
    const QString done = env.info(id).savePath;
    QCOMPARE(QFileInfo(done).fileName(), QStringLiteral("same (1).bin"));
    const DownloadDiskInfo di = env.engine->diskInfo(id);
    QVERIFY(di.finished);
    QCOMPARE(di.paths, QStringList{done});
    QVERIFY(di.bytes >= qint64(data.size()));   // [del-611] what it takes on the disk (whole blocks)
    const QStringList before = listing(in);
    QSignalSpy deleted(env.engine.get(), &TransferService::downloadFilesDeleted);
    env.engine->removeDownload(id, FileRemoval::Delete);
    QTRY_COMPARE_WITH_TIMEOUT(deleted.count(), 1, 5000);
    QVERIFY(!QFileInfo::exists(done));
    QCOMPARE(readFile(in + QStringLiteral("/same.bin")), QByteArray("the user's own file"));
    QStringList rest = before;
    rest.removeAll(QStringLiteral("same (1).bin"));
    QCOMPARE(listing(in), rest);
    QVERIFY(!QFileInfo::exists(seamFiles() + QStringLiteral("/same (1).bin")));   // [del-611] for good
    // keep: the finished file stays where it is
    const QString id2 = env.engine->download(req(QStringLiteral("same.bin"), data, hashesOf(data, 1), {s}));
    QVERIFY2(env.waitDone(id2, 20000), qPrintable(env.info(id2).statusText));
    const QString done2 = env.info(id2).savePath;
    env.engine->removeDownload(id2, FileRemoval::Keep);
    QTest::qWait(400);
    QCOMPARE(readFile(done2), data);
    QVERIFY(env.engine->keptDownloads().isEmpty());   // a finished file is no partial download
}

void TstEngineRemove::finishedChangedOrAdoptedIsKept()
{
    Env env(QStringLiteral("rm-changed"), true);
    auto *http = env.addPlugin(Net::Http, NetworkPlugin::CanFetchRanges);
    const QByteArray data = randomBytes(1 << 20, 86);
    SourceConfig c;
    c.data = data;
    const SearchSource s = http->addSource(QStringLiteral("http://a/changed.bin"), c);
    env.engineUp();
    const QString id = env.engine->download(req(QStringLiteral("changed.bin"), data, hashesOf(data, 1), {s}));
    QVERIFY2(env.waitDone(id, 20000), qPrintable(env.info(id).statusText));
    const QString path = env.info(id).savePath;
    // the user replaced the file since: it is not the download's any more
    writeFile(path, "something else now");
    DownloadDiskInfo di = env.engine->diskInfo(id);
    QVERIFY(di.paths.isEmpty());
    QCOMPARE(di.kept, QStringList{path});
    QVERIFY(di.keptWhy.contains(QStringLiteral("size changed")));
    QSignalSpy deleted(env.engine.get(), &TransferService::downloadFilesDeleted);
    env.engine->removeDownload(id, FileRemoval::Delete);
    QTRY_COMPARE_WITH_TIMEOUT(deleted.count(), 1, 5000);
    QVERIFY(deleted.first().at(2).toStringList().isEmpty() && deleted.first().at(3).toStringList().isEmpty());
    QCOMPARE(readFile(path), QByteArray("something else now"));
    // a row that only points to a file of the library ("already in your library"): never deleted
    const QString shared = env.root + QStringLiteral("/shared");
    const QByteArray mine = randomBytes(300000, 87);
    writeFile(shared + QStringLiteral("/mine.bin"), mine);
    env.library->addFolder(shared, true);
    QVERIFY(QTest::qWaitFor([&] {
        for (const SharedFile &f : env.library->files()) if (f.hashed && f.name == QLatin1String("mine.bin")) return true;
        return false;
    }, 20000));
    const QString row = env.engine->download(req(QStringLiteral("mine.bin"), mine, hashesOf(mine, 2), {}));
    QCOMPARE(env.info(row).state, TransferState::Completed);
    di = env.engine->diskInfo(row);
    QVERIFY(di.paths.isEmpty());
    QVERIFY(di.keptWhy.contains(QStringLiteral("library")));
    env.engine->removeDownload(row, FileRemoval::Delete);
    QTest::qWait(400);
    QCOMPARE(readFile(shared + QStringLiteral("/mine.bin")), mine);
}

void TstEngineRemove::torrentKeepThenDownloadAgain()
{
    Env env(QStringLiteral("rm-t-keep"));
    FakeTorrentBackend be;
    be.checkOnAdd = true;
    const QByteArray data = randomBytes(2 * 1024 * 1024, 88);
    const QString tid = be.makeTorrent(QStringLiteral("tkeep.bin"), {{QStringLiteral("tkeep.bin"), data}}, 64 * 1024);
    be.known[tid].peerPiecesPerTick = 1;
    be.known[tid].peers = 1;
    env.engineUp(&be);
    const QString id = env.engine->downloadUri(magnetFor(tid, QStringLiteral("tkeep.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(env.info(id).done >= 6 * 64 * 1024, 10000);
    be.known[tid].peerPiecesPerTick = 0;   // the swarm goes quiet
    be.active[tid].peerPiecesPerTick = 0;
    const QString file = env.engine->incomingDir() + QStringLiteral("/tkeep.bin");
    const DownloadDiskInfo di = env.engine->diskInfo(id);
    QVERIFY(di.torrent && !di.finished);
    QCOMPARE(di.paths, QStringList{file});
    env.engine->removeDownload(id, FileRemoval::Keep);
    QVERIFY(!be.active.contains(tid));
    QVERIFY(QFileInfo::exists(file));
    QCOMPARE(env.engine->keptDownloads().size(), 1);
    const qint64 had = env.engine->keptDownloads().first().done;
    QVERIFY(had > 0);
    bool listed = false;
    for (const PartialFile &pf : env.engine->partialFiles())
        listed = listed || (pf.kept && pf.path == file && pf.link.contains(tid, Qt::CaseInsensitive));
    QVERIFY(listed);
    // the same magnet again: the download comes back and continues from the data on disk
    be.known[tid].peerPiecesPerTick = 2;
    const QString again = env.engine->downloadUri(magnetFor(tid, QStringLiteral("tkeep.bin")));
    QCOMPARE(again, id);
    QTRY_VERIFY_WITH_TIMEOUT(env.info(again).done >= had, 5000);
    QVERIFY2(env.waitDone(again, 30000), qPrintable(env.info(again).statusText));
    QCOMPARE(readFile(file), data);
}

void TstEngineRemove::torrentDeleteFileAndPartsFile()
{
    Env env(QStringLiteral("rm-t-del"));
    FakeTorrentBackend be;
    const QByteArray data = randomBytes(2 * 1024 * 1024, 89);
    const QString tid = be.makeTorrent(QStringLiteral("tdel.bin"), {{QStringLiteral("tdel.bin"), data}}, 64 * 1024);
    be.known[tid].peerPiecesPerTick = 1;
    be.known[tid].peers = 1;
    env.engineUp(&be);
    const QString in = env.engine->incomingDir();
    writeFile(in + QStringLiteral("/unrelated.iso"), "unrelated");
    const QString id = env.engine->downloadUri(magnetFor(tid, QStringLiteral("tdel.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(env.info(id).done > 0, 10000);
    // libtorrent's file of the pieces of unwanted files belongs to the download too
    writeFile(in + QStringLiteral("/.") + tid + QStringLiteral(".parts"), "parts");
    const DownloadDiskInfo di = env.engine->diskInfo(id);
    QCOMPARE(di.paths.size(), 2);
    QSignalSpy deleted(env.engine.get(), &TransferService::downloadFilesDeleted);
    env.engine->removeDownload(id, FileRemoval::Delete);
    QTRY_COMPARE_WITH_TIMEOUT(deleted.count(), 1, 15000);   // after the backend let the torrent go
    QCOMPARE(deleted.first().at(3).toStringList().size(), 2);
    QVERIFY(!QFileInfo::exists(in + QStringLiteral("/tdel.bin")));
    QVERIFY(!QFileInfo::exists(in + QStringLiteral("/.") + tid + QStringLiteral(".parts")));
    QCOMPARE(listing(in), QStringList{QStringLiteral("unrelated.iso")});
    QVERIFY(env.engine->keptDownloads().isEmpty());
}

void TstEngineRemove::folderTorrentDelete()
{
    Env env(QStringLiteral("rm-t-folder"));
    FakeTorrentBackend be;
    const QByteArray a = randomBytes(600 * 1024, 90), b = randomBytes(700 * 1024, 91);
    const QString tid = be.makeTorrent(QStringLiteral("Album"), {{QStringLiteral("cd1/a.flac"), a}, {QStringLiteral("b.flac"), b}}, 64 * 1024);
    be.known[tid].peerPiecesPerTick = 2;
    be.known[tid].peers = 1;
    const QString tid2 = be.makeTorrent(QStringLiteral("Album2"), {{QStringLiteral("a.flac"), a}, {QStringLiteral("b.flac"), b}}, 64 * 1024);
    be.known[tid2].peerPiecesPerTick = 2;
    be.known[tid2].peers = 1;
    env.engineUp(&be);
    const QString in = env.engine->incomingDir();
    // 1. the folder the download created, only its files in it: [del-611] its files go one by one (never the folder as
    //    one), then its folders, which are empty then
    const QString id = env.engine->downloadUri(magnetFor(tid, QStringLiteral("Album")));
    QVERIFY2(env.waitDone(id, 30000), qPrintable(env.info(id).statusText));
    DownloadDiskInfo di = env.engine->diskInfo(id);
    QVERIFY(di.finished && di.torrent);
    QCOMPARE(di.paths, (QStringList{in + QStringLiteral("/Album/cd1/a.flac"), in + QStringLiteral("/Album/b.flac")}));
    QSignalSpy deleted(env.engine.get(), &TransferService::downloadFilesDeleted);
    env.engine->removeDownload(id, FileRemoval::Delete);
    QTRY_COMPARE_WITH_TIMEOUT(deleted.count(), 1, 15000);
    QVERIFY(!QFileInfo::exists(in + QStringLiteral("/Album")));
    QCOMPARE(deleted.first().at(3).toStringList().size(), 2);
    QVERIFY(!QFileInfo::exists(seamFiles() + QStringLiteral("/Album")));
    // 2. the user put a file of their own into the folder: the torrent's files go one by one, the
    //    folder and the user's file stay
    const QString id2 = env.engine->downloadUri(magnetFor(tid2, QStringLiteral("Album2")));
    QTRY_VERIFY_WITH_TIMEOUT(env.info(id2).done > 0, 10000);
    writeFile(in + QStringLiteral("/Album2/cover.jpg"), "the user's picture");
    di = env.engine->diskInfo(id2);
    QVERIFY(!di.paths.contains(in + QStringLiteral("/Album2")));
    for (const QString &p : di.paths) QVERIFY(p.startsWith(in + QStringLiteral("/Album2/")) && !p.endsWith(QStringLiteral("cover.jpg")));
    env.engine->removeDownload(id2, FileRemoval::Delete);
    QTRY_COMPARE_WITH_TIMEOUT(deleted.count(), 2, 15000);
    QCOMPARE(listing(in + QStringLiteral("/Album2")), QStringList{QStringLiteral("cover.jpg")});
    // 3. the same, and the user's file removed later: nothing of the torrent is left anyway
    QCOMPARE(readFile(in + QStringLiteral("/Album2/cover.jpg")), QByteArray("the user's picture"));
}

void TstEngineRemove::preexistingTorrentFileKept()
{
    Env env(QStringLiteral("rm-t-pre"));
    FakeTorrentBackend be;
    const QByteArray data = randomBytes(1024 * 1024, 92);
    const QString tid = be.makeTorrent(QStringLiteral("pre.bin"), {{QStringLiteral("pre.bin"), data}}, 64 * 1024);
    be.known[tid].peerPiecesPerTick = 1;
    be.known[tid].peers = 1;
    env.engineUp(&be);
    const QString in = env.engine->incomingDir();
    // a file at the torrent's place before the download started (not created by it)
    writeFile(in + QStringLiteral("/pre.bin"), QByteArray(1024 * 1024, 'u'));
    const QString id = env.engine->downloadUri(magnetFor(tid, QStringLiteral("pre.bin")));
    QTRY_VERIFY_WITH_TIMEOUT(env.engine->diskInfo(id).kept.size() == 1, 10000);
    const DownloadDiskInfo di = env.engine->diskInfo(id);
    QVERIFY(di.paths.isEmpty());
    QVERIFY(di.keptWhy.contains(QStringLiteral("before this download")));
    QSignalSpy deleted(env.engine.get(), &TransferService::downloadFilesDeleted);
    env.engine->removeDownload(id, FileRemoval::Delete);
    QTRY_COMPARE_WITH_TIMEOUT(deleted.count(), 1, 15000);
    QVERIFY(QFileInfo::exists(in + QStringLiteral("/pre.bin")));
}

// [del-611] every delete is for good; a removal with a trash mode (6.10 left it in a record, waiting for a move) keeps
// the files: nothing goes for good that the user was told would go to the trash
void TstEngineRemove::trashModesOf610Keep()
{
    Env env(QStringLiteral("rm-forgood"));
    auto *http = env.addPlugin(Net::Http, NetworkPlugin::CanFetchRanges);
    const QByteArray data = randomBytes(512 * 1024, 93);
    SourceConfig c;
    c.data = data;
    const SearchSource s = http->addSource(QStringLiteral("http://a/fg.bin"), c);
    env.engineUp();
    const QString id = env.engine->download(req(QStringLiteral("fg.bin"), data, hashesOf(data, 1), {s}));
    QVERIFY2(env.waitDone(id, 20000), qPrintable(env.info(id).statusText));
    const QString path = env.info(id).savePath;
    QSignalSpy deleted(env.engine.get(), &TransferService::downloadFilesDeleted);
    QSignalSpy removed(env.engine.get(), &TransferService::transferRemoved);
    for (const FileRemoval mode : {FileRemoval::Trash, FileRemoval::TrashOrDelete}) {
        const QString x = mode == FileRemoval::Trash ? id
                                                     : env.engine->download(req(QStringLiteral("fg.bin"), data, hashesOf(data, 1), {s}));
        if (x != id) QVERIFY2(env.waitDone(x, 20000), qPrintable(env.info(x).statusText));
        const QString p = env.info(x).savePath;
        env.engine->removeDownload(x, mode);
        QTRY_VERIFY_WITH_TIMEOUT(!removed.isEmpty() && removed.last().at(0).toString() == x, 5000);
        QTest::qWait(400);
        QCOMPARE(readFile(p), data);
    }
    QVERIFY(deleted.isEmpty());
    QCOMPARE(readFile(path), data);
    // Delete: for good, and nothing goes to the trash
    const QByteArray data2 = randomBytes(256 * 1024, 94);
    SourceConfig c2;
    c2.data = data2;
    const SearchSource s2 = http->addSource(QStringLiteral("http://a/fg2.bin"), c2);
    const QString id2 = env.engine->download(req(QStringLiteral("fg2.bin"), data2, hashesOf(data2, 1), {s2}));
    QVERIFY2(env.waitDone(id2, 20000), qPrintable(env.info(id2).statusText));
    const QString path2 = env.info(id2).savePath;
    env.engine->removeDownload(id2, FileRemoval::Delete);
    QTRY_COMPARE_WITH_TIMEOUT(deleted.count(), 1, 5000);
    QCOMPARE(deleted.at(0).at(3).toStringList(), QStringList{path2});   // deleted for good
    QVERIFY(!QFileInfo::exists(path2));
    QVERIFY(!QFileInfo::exists(seamFiles() + QStringLiteral("/fg2.bin")));
}

// [del-611] the records about files (withheld incomplete files, kept downloads), 6.10's too: looked at off the main
// thread at the start. Deleted with their folder (the drive is there): the record ends. On a drive that is not there:
// a withheld file stays withheld, a kept download stays until it was away for 90 days. The drive is noted while the
// file is there. No file is touched: only the records
void TstEngineRemove::recordsOfGoneFiles()
{
    Env env(QStringLiteral("rm-records"));
    const QString data = env.root + QStringLiteral("/data");
    writeFile(data + QStringLiteral("/there/withheld.part"), QByteArray(1000, 'w'));
    writeFile(data + QStringLiteral("/there/kept.part"), QByteArray(1000, 'k'));
    const QString here = storageRootOf(data + QStringLiteral("/there/withheld.part"));
    QVERIFY(!here.isEmpty());
#ifdef Q_OS_WIN
    const QString awayRoot = QStringLiteral("Q:/");   // a drive letter wine and the test machine do not have
    const QString awayDir = QStringLiteral("Q:/OctoMX/incoming");
    const QString awayUnnoted = QStringLiteral("Q:/OctoMX/incoming/Old Pack/b.bin");
#else
    const QString awayRoot = QStringLiteral("/nonexistent-drive-611");
    const QString awayDir = QStringLiteral("/nonexistent-drive-611/OctoMX/incoming");
    const QString awayUnnoted = QStringLiteral("/media/nonexistent-drive-611/OctoMX/incoming/Old Pack/b.bin");
#endif
    QVERIFY(!QFileInfo::exists(awayDir));
    const QFileInfo there(data + QStringLiteral("/there/withheld.part"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto w = [](const QString &path, qint64 size, qint64 mtime, const QString &root, qint64 gone = 0) {
        QVariantMap m{{QStringLiteral("path"), path}, {QStringLiteral("size"), size}, {QStringLiteral("mtime"), mtime},
                      {QStringLiteral("torrent"), QStringLiteral("0123456789abcdef0123456789abcdef01234567")}};
        if (!root.isEmpty()) m.insert(QStringLiteral("root"), root);
        if (gone > 0) m.insert(QStringLiteral("gone"), gone);
        return m;
    };
    // [del-611] a withheld file that is gone while its drive is there stays withheld 30 days (a folder renamed away and
    // back, moved and moved back): the time it was first seen gone is noted, the entry ends 30 days later
    const QVariantList files{
        w(there.absoluteFilePath(), there.size(), there.lastModified().toMSecsSinceEpoch(), QString()),   // there: its drive is noted
        w(data + QStringLiteral("/gone/a.bin"), 10, 1, here),                    // its folder deleted, the drive there: noted
        w(data + QStringLiteral("/b.bin"), 10, 1, QString()),                    // 6.10, its folder there without it: noted
        w(awayDir + QStringLiteral("/Pack/c.bin"), 10, 1, awayRoot),             // its drive is not there: stays
        w(awayUnnoted, 10, 1, QString()),                                        // 6.10, in doubt: stays
        w(data + QStringLiteral("/gone3/d.bin"), 10, 1, here, now - 31LL * 24 * 3600 * 1000),   // gone for 31 days: ends
        w(data + QStringLiteral("/gone4/e.bin"), 10, 1, here, now - 29LL * 24 * 3600 * 1000),   // gone for 29 days: stays
    };
    writeFile(env.root + QStringLiteral("/withheld-files.json"),
              QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 1}, {QStringLiteral("files"), files}}).toJson());
    const auto k = [](const QString &id, const QString &path, const QString &root, qint64 awaySince) {
        QVariantMap m{{QStringLiteral("record"), QVariantMap{{QStringLiteral("id"), id}, {QStringLiteral("name"), id + QStringLiteral(".bin")},
                                                              {QStringLiteral("size"), 5000}}},
                      {QStringLiteral("paths"), QStringList{path}}, {QStringLiteral("held"), 1000}};
        if (!root.isEmpty()) m.insert(QStringLiteral("root"), root);
        if (awaySince > 0) m.insert(QStringLiteral("awaySince"), awaySince);
        return m;
    };
    const QVariantList keptList{
        k(QStringLiteral("k1there"), data + QStringLiteral("/there/kept.part"), QString(), 0),
        k(QStringLiteral("k2deleted"), data + QStringLiteral("/gone2/k2.part"), here, 0),
        k(QStringLiteral("k3away"), awayDir + QStringLiteral("/k3.part"), awayRoot, 0),
        k(QStringLiteral("k4awaylong"), awayDir + QStringLiteral("/k4.part"), awayRoot, now - 91LL * 24 * 3600 * 1000),   // 90 days is the limit
    };
    writeFile(env.root + QStringLiteral("/kept-downloads.json"),
              QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 1}, {QStringLiteral("kept"), keptList}}).toJson());
    env.engineUp();
    const auto withheldPaths = [&] {
        QStringList out;
        for (const QVariant &v : QJsonDocument::fromJson(readFile(env.root + QStringLiteral("/withheld-files.json"))).toVariant().toMap()
                                     .value(QStringLiteral("files")).toList())
            out << v.toMap().value(QStringLiteral("path")).toString();
        return out;
    };
    const auto keptIds = [&] {
        QStringList out;
        for (const TransferInfo &t : env.engine->keptDownloads()) out << t.id;
        out.sort();
        return out;
    };
    const auto goneOf = [&](const QString &path) {
        for (const QVariant &v : QJsonDocument::fromJson(readFile(env.root + QStringLiteral("/withheld-files.json"))).toVariant().toMap()
                                     .value(QStringLiteral("files")).toList())
            if (v.toMap().value(QStringLiteral("path")).toString() == path) return v.toMap().value(QStringLiteral("gone")).toLongLong();
        return qint64(-1);
    };
    QTRY_VERIFY_WITH_TIMEOUT(withheldPaths().size() == 6 && keptIds().size() == 2 && goneOf(data + QStringLiteral("/b.bin")) > 0, 10000);
    QVERIFY2(withheldPaths().contains(there.absoluteFilePath()), qPrintable(withheldPaths().join(QLatin1Char('|'))));
    QVERIFY(withheldPaths().contains(awayDir + QStringLiteral("/Pack/c.bin")));
    QVERIFY(withheldPaths().contains(awayUnnoted));
    QVERIFY(!withheldPaths().contains(data + QStringLiteral("/gone3/d.bin")));
    QVERIFY(goneOf(data + QStringLiteral("/gone/a.bin")) >= now);
    QVERIFY(goneOf(data + QStringLiteral("/b.bin")) >= now);
    QCOMPARE(goneOf(data + QStringLiteral("/gone4/e.bin")), now - 29LL * 24 * 3600 * 1000);   // the first time counts
    QCOMPARE(goneOf(awayDir + QStringLiteral("/Pack/c.bin")), qint64(0));   // away is not gone
    QCOMPARE(goneOf(there.absoluteFilePath()), qint64(0));
    QCOMPARE(keptIds(), (QStringList{QStringLiteral("k1there"), QStringLiteral("k3away")}));
    // the drives noted while the files are there; the time a kept download's drive went away
    const QByteArray wj = readFile(env.root + QStringLiteral("/withheld-files.json"));
    const QByteArray kj = readFile(env.root + QStringLiteral("/kept-downloads.json"));
    QString noted;
    for (const QVariant &v : QJsonDocument::fromJson(wj).toVariant().toMap().value(QStringLiteral("files")).toList())
        if (v.toMap().value(QStringLiteral("path")).toString() == there.absoluteFilePath()) noted = v.toMap().value(QStringLiteral("root")).toString();
    QVERIFY2(noted == here, wj.constData());
    QVERIFY2(kj.contains("\"awaySince\"") && kj.contains("\"root\""), kj.constData());
    // nothing on the disk was touched
    QVERIFY(QFileInfo::exists(data + QStringLiteral("/there/withheld.part")) && QFileInfo::exists(data + QStringLiteral("/there/kept.part")));
    // the next start sees the same; a file that is there again forgets the time it was gone
    writeFile(data + QStringLiteral("/gone/a.bin"), QByteArray(10, 'a'));
    env.engineDown(true);
    env.engineUp();
    QTRY_VERIFY_WITH_TIMEOUT(goneOf(data + QStringLiteral("/gone/a.bin")) == 0, 10000);
    QCOMPARE(keptIds(), (QStringList{QStringLiteral("k1there"), QStringLiteral("k3away")}));
    QCOMPARE(withheldPaths().size(), 6);
    QVERIFY(goneOf(data + QStringLiteral("/b.bin")) > 0);
}

// [del-611] A withheld incomplete file is told by its identity: under another name (its folder renamed or moved on the
// same drive) the library neither lists nor offers it; written to where it is (another size, the same file) it stays
// withheld; another file at its place (another identity and another size than it was withheld with) is the user's and
// is shared.
// [net-611] An entry of 6.10 (no samples) takes samples at first sight: the fragment copied back under another identity
// (a backup put back) stays withheld; another content of the same size at its place is the user's and is shared
void TstEngineRemove::withheldByIdentity()
{
    Env env(QStringLiteral("rm-identity"), true);
    const QString inc = env.root + QStringLiteral("/incoming");
    const QString frag = inc + QStringLiteral("/Pack/frag.bin"), other = inc + QStringLiteral("/Pack/plain.bin");
    writeFile(frag, randomBytes(70000, 91));
    writeFile(other, randomBytes(50000, 92));
    const QFileInfo fi(frag);
    const mx::FileIdentity id = mx::fileIdentityOf(frag);
    QVERIFY(id.known);
    const QVariantMap entry{{QStringLiteral("path"), fi.absoluteFilePath()}, {QStringLiteral("size"), fi.size()},
                            {QStringLiteral("mtime"), fi.lastModified().toMSecsSinceEpoch()},
                            {QStringLiteral("torrent"), QStringLiteral("0123456789abcdef0123456789abcdef01234567")},
                            {QStringLiteral("id"), id.toVariant()}};
    writeFile(env.root + QStringLiteral("/withheld-files.json"),
              QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 1}, {QStringLiteral("files"), QVariantList{entry}}}).toJson());
    env.tuning.withheldCheckMs = 200;
    env.engineUp();
    Library *lib = env.library.get();
    const auto listed = [&](const QString &p) {
        for (const SharedFile &f : lib->files())
            if (QDir::cleanPath(f.path) == QDir::cleanPath(p)) return true;
        return false;
    };
    const auto settle = [&] {
        QTest::qWait(1000);   // the engine's look at the list (every 200 ms here)
        lib->rescan();
        QVERIFY(QTest::qWaitFor([&] { return !lib->isScanning(); }, 30000));
        lib->waitIdle(30000);
    };
    settle();
    QVERIFY(listed(other));
    QVERIFY2(!listed(frag), "the withheld file is listed");
    // its folder renamed: the file under another name is not taken up
    QVERIFY(QDir().rename(inc + QStringLiteral("/Pack"), inc + QStringLiteral("/Pack 2")));
    settle();
    QVERIFY(listed(inc + QStringLiteral("/Pack 2/plain.bin")));
    QVERIFY2(!listed(inc + QStringLiteral("/Pack 2/frag.bin")), "the withheld file is listed under another name");
    QVERIFY(QDir().rename(inc + QStringLiteral("/Pack 2"), inc + QStringLiteral("/Pack")));
    // written to where it is (the same file, another size): still withheld
    {
        QFile f(frag);
        QVERIFY(f.open(QIODevice::Append));
        f.write(randomBytes(1000, 93));
    }
    if (!mx::fileIdentityOf(frag).sameFile(id))   // wine gives the time of the last change as the creation time
        QSKIP("a write in place changes the file's identity here (its creation time): the rest needs a real file system");
    settle();
    QVERIFY2(!listed(frag), "the withheld file written to in place is listed");
    // [net-611] the fragment copied away and back (another identity, the same content): withheld
    writeFile(frag + QStringLiteral(".new"), readFile(frag));
    QFile::remove(frag);
    QVERIFY(QFile::rename(frag + QStringLiteral(".new"), frag));
    QVERIFY(!mx::fileIdentityOf(frag).sameFile(id));
    settle();
    QVERIFY2(!listed(frag), "the fragment put back under another identity is listed");
    QVERIFY(readFile(env.root + QStringLiteral("/withheld-files.json")).contains("frag.bin"));
    // [net-611] another file of the size it was withheld with at its place: another content, the user's
    writeFile(frag + QStringLiteral(".new"), randomBytes(71000, 94));
    QFile::remove(frag);
    QVERIFY(QFile::rename(frag + QStringLiteral(".new"), frag));
    QTest::qWait(1000);
    QVERIFY(QTest::qWaitFor([&] { return !readFile(env.root + QStringLiteral("/withheld-files.json")).contains("frag.bin"); }, 10000));
    settle();
    QVERIFY2(listed(frag), "another file at the place stays withheld");
}

// [net-611] B1: an identity noted without a birth time (ext3, some ext4, NFS, FUSE; here: an entry written so) is kept as
// a weak one across restarts: it still holds the fragment back under another name, and it never proves a file (no delete)
void TstEngineRemove::withheldWeakIdentity()
{
#ifdef Q_OS_WIN
    QSKIP("Windows: the volume and the file ID are the identity, no birth time needed");
#endif
    mx::setTestNoBirthTimes(true);   // the file system gives none (ext3, NFS, FUSE)
    struct Reset {
        ~Reset() { mx::setTestNoBirthTimes(false); }
    } reset;
    Env env(QStringLiteral("rm-weak"), true);
    const QString inc = env.root + QStringLiteral("/incoming");
    const QString frag = inc + QStringLiteral("/Pack/frag.bin"), other = inc + QStringLiteral("/Pack/plain.bin");
    writeFile(frag, randomBytes(70000, 191));
    writeFile(other, randomBytes(50000, 192));
    const QFileInfo fi(frag);
    const mx::FileIdentity now = mx::fileIdentityOf(frag);
    QVERIFY(now.known);
    QCOMPARE(now.birth, qint64(0));
    const QVariantMap noBirth = now.toVariant();
    // what is read back: nothing for an origin or a delete, a weak identity for holding back
    QVERIFY(!mx::FileIdentity::fromVariant(noBirth).known);
    const mx::FileIdentity weak = mx::FileIdentity::restrictingFromVariant(noBirth);
    QVERIFY(weak.known && weak.weak);
    QVERIFY(!weak.proves());
    QVERIFY(!weak.sameFile(now) && !now.sameFile(weak));
    QVERIFY(weak.restricts(now));
    const QVariantMap entry{{QStringLiteral("path"), fi.absoluteFilePath()}, {QStringLiteral("size"), fi.size()},
                            {QStringLiteral("mtime"), fi.lastModified().toMSecsSinceEpoch()},
                            {QStringLiteral("torrent"), QStringLiteral("0123456789abcdef0123456789abcdef01234567")},
                            {QStringLiteral("id"), noBirth}};
    writeFile(env.root + QStringLiteral("/withheld-files.json"),
              QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 1}, {QStringLiteral("files"), QVariantList{entry}}}).toJson());
    env.tuning.withheldCheckMs = 200;
    env.engineUp();
    const auto listed = [&](const QString &p) {
        for (const SharedFile &f : env.library->files())
            if (QDir::cleanPath(f.path) == QDir::cleanPath(p)) return true;
        return false;
    };
    const auto settle = [&] {
        QTest::qWait(1000);
        env.library->rescan();
        QVERIFY(QTest::qWaitFor([&] { return !env.library->isScanning(); }, 30000));
        env.library->waitIdle(30000);
    };
    settle();
    QVERIFY(listed(other));
    QVERIFY2(!listed(frag), "the withheld file is listed");
    // its folder renamed while it runs
    QVERIFY(QDir().rename(inc + QStringLiteral("/Pack"), inc + QStringLiteral("/Pack 2")));
    settle();
    QVERIFY(listed(inc + QStringLiteral("/Pack 2/plain.bin")));
    QVERIFY2(!listed(inc + QStringLiteral("/Pack 2/frag.bin")), "the withheld file is listed under another name");
    QVERIFY(QDir().rename(inc + QStringLiteral("/Pack 2"), inc + QStringLiteral("/Pack")));
    settle();
    QVERIFY2(!listed(frag), "the withheld file is listed");
    const QByteArray j = readFile(env.root + QStringLiteral("/withheld-files.json"));
    QVERIFY2(j.contains("frag.bin") && j.contains("\"id\""), j.constData());
    // its folder renamed while the program is closed: at the next start only the weak identity knows it
    env.engineDown(true);
    env.library->stop(2000);
    env.library.reset();
    QVERIFY(QDir().rename(inc + QStringLiteral("/Pack"), inc + QStringLiteral("/Pack 3")));
    env.library = std::make_unique<Library>(&env.settings, env.db.get());
    env.libraryStarted = false;
    env.engineUp();
    settle();
    QVERIFY(listed(inc + QStringLiteral("/Pack 3/plain.bin")));
    QVERIFY2(!listed(inc + QStringLiteral("/Pack 3/frag.bin")), "after a restart the withheld file is listed under another name");
    QCOMPARE(readFile(inc + QStringLiteral("/Pack 3/frag.bin")).size(), 70000);   // never deleted, never written
}

// [net-611] B1b: the library's first scan comes after the engine gave it the withheld files: a withheld file is never
// hashed or listed, not even for a moment at the start
void TstEngineRemove::withheldFirstScan()
{
    Env env(QStringLiteral("rm-firstscan"), true);
    const QString inc = env.root + QStringLiteral("/incoming");
    const QString frag = inc + QStringLiteral("/Pack/frag.bin"), other = inc + QStringLiteral("/Pack/plain.bin");
    writeFile(frag, randomBytes(90000, 291));
    writeFile(other, randomBytes(50000, 292));
    const QFileInfo fi(frag);
    const QVariantMap entry{{QStringLiteral("path"), fi.absoluteFilePath()}, {QStringLiteral("size"), fi.size()},
                            {QStringLiteral("mtime"), fi.lastModified().toMSecsSinceEpoch()},
                            {QStringLiteral("torrent"), QStringLiteral("0123456789abcdef0123456789abcdef01234567")},
                            {QStringLiteral("id"), mx::fileIdentityOf(frag).toVariant()}};
    writeFile(env.root + QStringLiteral("/withheld-files.json"),
              QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 1}, {QStringLiteral("files"), QVariantList{entry}}}).toJson());
    QStringList seen;
    const auto note = [&](const QString &p) {
        if (QDir::cleanPath(p) == QDir::cleanPath(frag)) seen << p;
    };
    bool otherListed = false;
    // the listeners go before what they use: the library still reports while env ends (a late report wrote into `seen`
    // after it was gone: "double free" beside other load)
    QObject wire;
    connect(env.library.get(), &Library::fileHashed, &wire, [&](const SharedFile &f) { note(f.path); });
    connect(env.library.get(), &Library::sharedFilesUpdated, &wire, [&](const QList<SharedFile> &l) {
        for (const SharedFile &f : l) note(f.path);
    });
    connect(env.library.get(), &Library::fileHashed, &wire, [&](const SharedFile &f) {
        if (QDir::cleanPath(f.path) == QDir::cleanPath(other)) otherListed = true;
    });
    // a slow start: the library's first scan and its hashing end before the engine starts
    bool waited = false;
    env.afterLibraryStart = [&] {
        waited = QTest::qWaitFor([&] { return otherListed; }, 30000);
        env.library->waitIdle(30000);
    };
    env.engineUp();
    QVERIFY(waited);
    QVERIFY2(seen.isEmpty(), "the withheld file was hashed or listed by the first scan");
    QTest::qWait(500);
    QVERIFY2(seen.isEmpty(), "the withheld file was hashed or listed after the engine started");
    for (const SharedFile &f : env.library->files()) QVERIFY(QDir::cleanPath(f.path) != QDir::cleanPath(frag));
}

// [net-611] B2: a withheld file is told by samples of its content (withheld_samples.h). A fragment of 96 KiB whose middle
// 32 KiB the torrent did not have (zeros there); the entry notes where (the engine's gaps) and takes its samples at first
// sight. Then:
//   completed in place     another program writes the missing part in place: shared once it did not change for the
//                          settle time (10 minutes; 2 s here) and a read of all its missing places finds none empty
//   sampled places filled  another program filling it rarest first has written exactly the sampled places: the samples
//                          say "filled", the read of all missing places does not: withheld
//   partly filled          half of the missing part written: still a fragment, withheld
//   user's file, same size another content of the same size put at its place: shared
//   backup put back        the fragment copied away and back (another identity): withheld
//   touched                its time changed only: withheld
//   6.10, rewritten        an entry without gaps or samples (spread samples at first sight), then another content: shared
//   6.10, touched          the same, its time changed only: withheld
void TstEngineRemove::withheldBySamples_data()
{
    QTest::addColumn<QString>("what");
    QTest::addColumn<bool>("withGaps");
    QTest::addColumn<bool>("shared");
    QTest::newRow("completed in place") << QStringLiteral("complete") << true << true;
    QTest::newRow("sampled places filled") << QStringLiteral("sampledOnly") << true << false;
    QTest::newRow("partly filled") << QStringLiteral("half") << true << false;
    QTest::newRow("user's file, same size") << QStringLiteral("user") << true << true;
    QTest::newRow("backup put back") << QStringLiteral("backup") << true << false;
    QTest::newRow("touched") << QStringLiteral("touch") << true << false;
    QTest::newRow("6.10, rewritten") << QStringLiteral("user") << false << true;
    QTest::newRow("6.10, touched") << QStringLiteral("touch") << false << false;
}
void TstEngineRemove::withheldBySamples()
{
    QFETCH(QString, what);
    QFETCH(bool, withGaps);
    QFETCH(bool, shared);
    Env env(QStringLiteral("rm-samples-") + what + (withGaps ? QStringLiteral("-g") : QString()), true);
    const QString inc = env.root + QStringLiteral("/incoming");
    const QString frag = inc + QStringLiteral("/Pack/frag.bin"), other = inc + QStringLiteral("/Pack/plain.bin");
    // a hole of 64 blocks: the 32 missing samples cover half of it
    constexpr qint64 kSize = 352 * 1024, kHoleAt = 32 * 1024, kHole = 256 * 1024;
    QByteArray data = randomBytes(int(kSize), 391);
    const QByteArray real = data.mid(int(kHoleAt), int(kHole));   // what the torrent would have had there
    data.replace(int(kHoleAt), int(kHole), QByteArray(int(kHole), '\0'));
    writeFile(frag, data);
    writeFile(other, randomBytes(50000, 392));
    const QFileInfo fi(frag);
    QVariantMap entry{{QStringLiteral("path"), fi.absoluteFilePath()}, {QStringLiteral("size"), fi.size()},
                      {QStringLiteral("mtime"), fi.lastModified().toMSecsSinceEpoch()},
                      {QStringLiteral("torrent"), QStringLiteral("0123456789abcdef0123456789abcdef01234567")},
                      {QStringLiteral("id"), mx::fileIdentityOf(frag).toVariant()}};
    if (withGaps) {
        engine::FileGaps g;
        g.known = true;
        g.missing = {qMakePair(kHoleAt, kHole)};
        g.have = {qMakePair(qint64(0), kHoleAt), qMakePair(kHoleAt + kHole, kSize - kHoleAt - kHole)};
        entry.insert(QStringLiteral("gaps"), g.toVariant());
    }
    writeFile(env.root + QStringLiteral("/withheld-files.json"),
              QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), 1}, {QStringLiteral("files"), QVariantList{entry}}}).toJson());
    env.tuning.withheldCheckMs = 200;
    env.tuning.withheldFilledSettleMs = 4000;
    env.engineUp();
    const auto listed = [&](const QString &p) {
        for (const SharedFile &f : env.library->files())
            if (QDir::cleanPath(f.path) == QDir::cleanPath(p)) return true;
        return false;
    };
    const auto settle = [&] {
        QTest::qWait(1500);   // the engine's look (every 200 ms here) and its read off the main thread
        env.library->rescan();
        QVERIFY(QTest::qWaitFor([&] { return !env.library->isScanning(); }, 30000));
        env.library->waitIdle(30000);
    };
    const auto json = [&] { return readFile(env.root + QStringLiteral("/withheld-files.json")); };
    QVERIFY2(QTest::qWaitFor([&] { return json().contains("\"samples\""); }, 10000), json().constData());
    settle();
    QVERIFY(listed(other));
    QVERIFY2(!listed(frag), "the withheld file is listed");
    if (withGaps) {   // the missing samples are where the torrent had nothing
        const QVariantList l = QJsonDocument::fromJson(json()).toVariant().toMap().value(QStringLiteral("files")).toList();
        QCOMPARE(l.size(), 1);
        int missing = 0, have = 0;
        for (const engine::ContentSample &x : engine::samplesFromVariant(l.at(0).toMap().value(QStringLiteral("samples")).toList())) {
            if (x.kind == engine::ContentSample::Missing) {
                ++missing;
                QVERIFY(x.offset >= kHoleAt && x.offset + x.length <= kHoleAt + kHole);
            } else if (x.kind == engine::ContentSample::Have) {
                ++have;
            }
        }
        QCOMPARE(missing, engine::kMissingSamples);
        QCOMPARE(have, engine::kHaveSamples);
    }
    QList<qint64> sampledAt;   // the missing places the samples look at
    for (const engine::ContentSample &x : engine::samplesFromVariant(QJsonDocument::fromJson(json()).toVariant().toMap()
                                                                         .value(QStringLiteral("files")).toList().value(0).toMap()
                                                                         .value(QStringLiteral("samples")).toList()))
        if (x.kind == engine::ContentSample::Missing) sampledAt << x.offset;
    QTest::qWait(1100);   // a time that differs from the one noted, also on a coarse clock
    if (what == QLatin1String("complete") || what == QLatin1String("half")) {
        QFile f(frag);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.seek(kHoleAt));
        f.write(what == QLatin1String("complete") ? real : real.left(int(kHole / 2)));
    } else if (what == QLatin1String("sampledOnly")) {
        QFile f(frag);
        QVERIFY(f.open(QIODevice::ReadWrite));
        for (qint64 at : std::as_const(sampledAt)) {
            QVERIFY(f.seek(at));
            f.write(real.mid(int(at - kHoleAt), engine::kSampleBlock));
        }
    } else if (what == QLatin1String("user")) {
        writeFile(frag + QStringLiteral(".new"), randomBytes(int(kSize), 393));
        QFile::remove(frag);
        QVERIFY(QFile::rename(frag + QStringLiteral(".new"), frag));
    } else if (what == QLatin1String("backup")) {
        writeFile(frag + QStringLiteral(".new"), readFile(frag));
        QFile::remove(frag);
        QVERIFY(QFile::rename(frag + QStringLiteral(".new"), frag));
    } else if (what == QLatin1String("touch")) {
        QFile f(frag);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
    }
    QCOMPARE(QFileInfo(frag).size(), kSize);
    if (what == QLatin1String("complete") || what == QLatin1String("sampledOnly")) {   // "filled" by the samples: not at once
        QVERIFY2(QTest::qWaitFor([&] { return json().contains("\"filled\""); }, 5000), json().constData());
        QVERIFY2(!listed(frag), "taken as complete before it stood still");
        if (what == QLatin1String("sampledOnly"))   // the read of all missing places finds empty ones: "filled" ends
            QVERIFY2(QTest::qWaitFor([&] { return !json().contains("\"filled\""); }, 15000), json().constData());
    }
    if (shared) {
        QVERIFY2(QTest::qWaitFor([&] { return !json().contains("frag.bin"); }, 10000), json().constData());
        settle();
        QVERIFY2(listed(frag), "the file stays withheld");
    } else {
        settle();
        settle();
        QVERIFY2(json().contains("frag.bin"), "the entry ended");
        QVERIFY2(!listed(frag), "the fragment is listed");
        // under another name too (its identity follows the file it is now)
        QVERIFY(QDir().rename(inc + QStringLiteral("/Pack"), inc + QStringLiteral("/Pack 2")));
        settle();
        QVERIFY2(!listed(inc + QStringLiteral("/Pack 2/frag.bin")), "the fragment is listed under another name");
    }
}

// [net-611] The list of withheld files cut, rubbish or of a later version at a start (taken over from the third review,
// tst_rev2withheld damagedList). Each save keeps the list before as withheld-files.json.old; a list that cannot be read
// is kept aside (never written over) and the one before is read; one of a later version is read for what is known and
// kept aside before it is written. Rows:
//   intact, cut, rubbish (each with the list before as .old), later version: the fragment is never hashed or shared
//   both damaged: nothing tells of the fragment (it is shared, as it would be without a list); the damaged lists are
//                kept aside as they were, never written over
void TstEngineRemove::withheldListDamaged_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("intact (control)") << QStringLiteral("intact");
    QTest::newRow("cut") << QStringLiteral("cut");
    QTest::newRow("rubbish") << QStringLiteral("rubbish");
    QTest::newRow("later version") << QStringLiteral("newer");
    QTest::newRow("both damaged") << QStringLiteral("both");
}
void TstEngineRemove::withheldListDamaged()
{
    QFETCH(QString, kind);
    Env env(QStringLiteral("rm-list-") + kind, true);
    const QString inc = env.root + QStringLiteral("/incoming");
    const QString frag = inc + QStringLiteral("/Pack/frag.bin"), other = inc + QStringLiteral("/Pack/plain.bin");
    writeFile(frag, randomBytes(90000, 491));
    writeFile(other, randomBytes(50000, 492));
    const QFileInfo fi(frag);
    QVariantMap entry{{QStringLiteral("path"), fi.absoluteFilePath()}, {QStringLiteral("size"), fi.size()},
                      {QStringLiteral("mtime"), fi.lastModified().toMSecsSinceEpoch()},
                      {QStringLiteral("torrent"), QStringLiteral("0123456789abcdef0123456789abcdef01234567")},
                      {QStringLiteral("id"), mx::fileIdentityOf(frag).toVariant()}};
    const QByteArray good = QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("v"), kind == QLatin1String("newer") ? 2 : 1},
                                                                   {QStringLiteral("files"), QVariantList{entry}}}).toJson();
    QByteArray json = good;
    if (kind == QLatin1String("cut") || kind == QLatin1String("both")) json = good.left(good.size() / 2);
    else if (kind == QLatin1String("rubbish")) json = QByteArray("\x01\x02 not a list \xff", 16);
    const QString list = env.root + QStringLiteral("/withheld-files.json");
    writeFile(list, json);
    if (kind == QLatin1String("cut") || kind == QLatin1String("rubbish")) writeFile(list + QStringLiteral(".old"), good);   // the save before
    if (kind == QLatin1String("both")) writeFile(list + QStringLiteral(".old"), "{\"v\":1,\"files\":[{\"path\"");
    bool fragHashed = false, otherHashed = false;
    QObject wire;   // the listener goes before what it uses (see withheldFirstScan)
    connect(env.library.get(), &Library::fileHashed, &wire, [&](const SharedFile &f) {
        if (QDir::cleanPath(f.path) == QDir::cleanPath(frag)) fragHashed = true;
        if (QDir::cleanPath(f.path) == QDir::cleanPath(other)) otherHashed = true;
    });
    env.tuning.withheldCheckMs = 200;
    env.engineUp();
    QVERIFY(QTest::qWaitFor([&] { return otherHashed; }, 30000));
    env.library->waitIdle(30000);
    QTest::qWait(1500);   // a look at the list and a save
    bool shared = false;
    for (const SharedFile &f : env.library->files()) shared = shared || QDir::cleanPath(f.path) == QDir::cleanPath(frag);
    env.engineDown(true);
    // what is in the profile now: the list, the one before, what was kept aside
    QStringList aside;
    for (const QFileInfo &a : QDir(env.root).entryInfoList({QStringLiteral("withheld-files.json.*")}, QDir::Files))
        if (!a.fileName().endsWith(QLatin1String(".old"))) aside << a.fileName();
    qInfo() << kind << ": hashed" << fragHashed << "shared" << shared << "aside" << aside;
    if (kind == QLatin1String("both")) {
        QVERIFY(shared);   // nothing tells of it
        QCOMPARE(aside.size(), 2);
        bool keptCut = false, keptOld = false;
        for (const QString &a : std::as_const(aside)) {
            const QByteArray b = readFile(env.root + QLatin1Char('/') + a);
            keptCut = keptCut || b == json;
            keptOld = keptOld || b == "{\"v\":1,\"files\":[{\"path\"";
        }
        QVERIFY2(keptCut && keptOld, "a damaged list was written over");
        return;
    }
    QVERIFY2(!fragHashed && !shared, "the withheld fragment is hashed or shared");
    QVERIFY2(readFile(list).contains("frag.bin"), "the list does not hold the fragment after the close");
    if (kind == QLatin1String("intact")) QVERIFY(aside.isEmpty());
    if (kind == QLatin1String("cut") || kind == QLatin1String("rubbish") || kind == QLatin1String("newer")) {
        QCOMPARE(aside.size(), 1);
        QCOMPARE(readFile(env.root + QLatin1Char('/') + aside.first()), json);   // kept as it was
    }
}

// [del-611] what became of a path of a record that has no drive noted (6.10's): Deleted only where it is certain. A
// record that keeps files from being offered (restricts) ends on "its folder is there" only on the profile's drive: on
// another drive the folder may be another stick's at the same letter
void TstEngineRemove::fateWithoutNote_data()
{
    QTest::addColumn<QString>("kind");
    QTest::addColumn<bool>("restricts");
    QTest::addColumn<int>("fate");
    for (const bool r : {false, true}) {
        const char *how = r ? "restricts" : "allows";
        QTest::addRow("there, %s", how) << QStringLiteral("there") << r << int(FileFate::Same);
        QTest::addRow("its folder there, the profile's drive, %s", how) << QStringLiteral("folder") << r << int(FileFate::Deleted);
        QTest::addRow("its folder there, another drive, %s", how) << QStringLiteral("folderOther") << r
                                                                   << int(r ? FileFate::Away : FileFate::Deleted);
        QTest::addRow("a folder above there, the profile's drive, %s", how) << QStringLiteral("above") << r << int(FileFate::Deleted);
        QTest::addRow("a folder above there, another drive, %s", how) << QStringLiteral("aboveOther") << r << int(FileFate::Away);
        QTest::addRow("the folder above empty, %s", how) << QStringLiteral("aboveEmpty") << r << int(FileFate::Away);
        QTest::addRow("no folder of it there, %s", how) << QStringLiteral("nothing") << r << int(FileFate::Away);
#ifndef Q_OS_WIN
        QTest::addRow("below a folder link to nothing, %s", how) << QStringLiteral("dangling") << r << int(FileFate::Away);
#endif
    }
}
void TstEngineRemove::fateWithoutNote()
{
    QFETCH(QString, kind);
    QFETCH(bool, restricts);
    QFETCH(int, fate);
    Env env(QStringLiteral("rm-fate-") + kind + (restricts ? QStringLiteral("-r") : QString()));
    const QString home = env.root + QStringLiteral("/profile");
    const QString data = env.root + QStringLiteral("/data");
    QDir().mkpath(home);
    writeFile(data + QStringLiteral("/there/a.part"), "a");
    writeFile(data + QStringLiteral("/other.txt"), "the user's");
    QDir().mkpath(data + QStringLiteral("/empty"));
    // a profile folder on another drive than the test's folder: what is on the test's folder is then on "another drive"
    QString otherHome;
#ifdef Q_OS_WIN
    const QStringList candidates{QStringLiteral("C:/Windows"), QStringLiteral("Z:/tmp"), QStringLiteral("D:/")};
#else
    const QStringList candidates{QStringLiteral("/dev"), QStringLiteral("/proc"), QStringLiteral("/sys"), QStringLiteral("/run")};
#endif
    const QString here = normalizedRoot(storageRootOf(data + QStringLiteral("/.")));
    for (const QString &c : candidates)
        if (QFileInfo(c).isDir() && !storageRootOf(c + QStringLiteral("/.")).isEmpty()
            && normalizedRoot(storageRootOf(c + QStringLiteral("/."))) != here) {
            otherHome = c;
            break;
        }
    const bool other = kind.endsWith(QLatin1String("Other"));
    if (other && otherHome.isEmpty()) QSKIP("no folder on another drive than the test's folder");
    QString path;
    if (kind == QLatin1String("there")) path = data + QStringLiteral("/there/a.part");
    else if (kind.startsWith(QLatin1String("folder"))) path = data + QStringLiteral("/there/gone.part");
    else if (kind.startsWith(QLatin1String("above"))) path = data + QStringLiteral("/gone/Pack/b.part");
    if (kind == QLatin1String("aboveEmpty")) path = data + QStringLiteral("/empty/Pack/b.part");
#ifdef Q_OS_WIN
    if (kind == QLatin1String("nothing")) path = QStringLiteral("Q:/OctoMX/incoming/b.part");
#else
    if (kind == QLatin1String("nothing")) path = QStringLiteral("/media/nonexistent-drive-611/OctoMX/b.part");
    if (kind == QLatin1String("dangling")) {
        QVERIFY(QFile::link(env.root + QStringLiteral("/no-such-folder"), data + QStringLiteral("/linked")));
        path = data + QStringLiteral("/linked/Pack/b.part");
    }
#endif
    const FileFate got = engine::fateWithoutNote(path, other ? otherHome : home, restricts);
    QVERIFY2(int(got) == fate, qPrintable(QStringLiteral("%1: %2 (home %3)").arg(path).arg(int(got)).arg(other ? otherHome : home)));
    QCOMPARE(readFile(data + QStringLiteral("/other.txt")), QByteArray("the user's"));   // nothing touched
    QVERIFY(QFileInfo::exists(data + QStringLiteral("/there/a.part")));
}

// [ed3k-1] Load Incomplete offers the link of before ed3k for a kept download with its hashes (a BLAKE3 root
// beside them changes nothing: sha1, aich and md5 stay in the magnet); only one known by its root alone, which
// had no link, gets the ed3k:file link
void TstEngineRemove::keptLinksAsBefore()
{
    Env env(QStringLiteral("rm-kept-links"));
    FileHashes both, root;
    both.sha1 = randomBytes(20, 91);
    both.aich = randomBytes(20, 92);
    both.md5 = randomBytes(16, 93);
    both.blake3 = randomBytes(32, 94);
    root.blake3 = randomBytes(32, 95);
    QVariantList kept;
    int n = 0;
    for (const FileHashes &h : {both, root}) {
        const QString path = env.root + QStringLiteral("/kept%1.part").arg(++n);
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArray(1000, 'k'));
        f.close();
        const QVariantMap rec{{QStringLiteral("id"), QStringLiteral("kept%1").arg(n)},
                              {QStringLiteral("name"), QStringLiteral("kept%1.bin").arg(n)},
                              {QStringLiteral("size"), 5000},
                              {QStringLiteral("hashes"), h.toVariant()}};
        kept << QVariantMap{{QStringLiteral("record"), rec}, {QStringLiteral("paths"), QStringList{path}}, {QStringLiteral("held"), 1000},
                            {QStringLiteral("keptAt"), QDateTime::currentDateTime().toString(Qt::ISODate)}};
    }
    QFile json(env.root + QStringLiteral("/kept-downloads.json"));
    QVERIFY(json.open(QIODevice::WriteOnly));
    json.write(QJsonDocument::fromVariant(QVariantMap{{QStringLiteral("kept"), kept}}).toJson());
    json.close();
    env.engineUp();
    QHash<QString, QString> links;
    for (const PartialFile &pf : env.engine->partialFiles())
        if (pf.kept) links.insert(pf.name, pf.link);
    QCOMPARE(links.size(), 2);
    const QString magnet = links.value(QStringLiteral("kept1.bin"));
    QCOMPARE(magnet, both.toMagnet(QStringLiteral("kept1.bin"), 5000));
    QVERIFY(magnet.contains(QStringLiteral("xt=urn:sha1:")) && magnet.contains(QStringLiteral("xt=urn:aich:"))
            && magnet.contains(QStringLiteral("xt=urn:md5:")));
    QCOMPARE(links.value(QStringLiteral("kept2.bin")), root.toEd3kLink(QStringLiteral("kept2.bin"), 5000));
}

QTEST_GUILESS_MAIN(TstEngineRemove)
#include "tst_engine_remove.moc"

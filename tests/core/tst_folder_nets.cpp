// SPDX-License-Identifier: GPL-3.0-or-later
// [net-611] networks switched off for a folder of Shared Files: the rule (mx/folder_nets.h), the library's part (stamps,
// the view each network gets, storage), when a choice goes (deleted against away), and what it costs.
#include <QtTest/QtTest>
#include <QtTest/QSignalSpy>

#include "core/database.h"
#include "core/dao.h"
#include "core/library.h"
#include "core/net_library.h"
#include "core/network_manager.h"
#include "fake_plugin.h"
#include "mx/file_fate.h"
#include "mx/folder_nets.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonDocument>
#include <QtCore/QRandomGenerator>
#include <QtCore/QScopeGuard>
#include <QtCore/QTemporaryDir>
#include <QtCore/QTimer>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif

using namespace mx;

namespace {

QByteArray randomBytes(qint64 n, quint32 seed)
{
    QByteArray b(n, Qt::Uninitialized);
    QRandomGenerator g(seed);
    g.fillRange(reinterpret_cast<quint32 *>(b.data()), int(n / 4));
    return b;
}

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QCOMPARE(f.write(data), qint64(data.size()));
}

QString abs(const QString &p) { return QDir::cleanPath(QFileInfo(p).absoluteFilePath()); }

const quint32 kSlsk = FolderNets::bit(Net::Soulseek);
const quint32 kEd2k = FolderNets::bit(Net::ED2K);

// A library over <tmp>/share with three folders of invented files: near/ (one file), far/ (one file and a copy of
// near's), far/deep/ (one file)
struct Fixture {
    QTemporaryDir dir;
    Database db;
    SimpleSettings settings;
    std::unique_ptr<Library> lib;
    QString root, near, far, deep;
    QByteArray a, b, c;
    bool open()
    {
        if (!dir.isValid()) return false;
        root = abs(dir.filePath(QStringLiteral("share")));
        near = root + QStringLiteral("/near");
        far = root + QStringLiteral("/far");
        deep = far + QStringLiteral("/deep");
        a = randomBytes(120000, 3);
        b = randomBytes(90000, 5);
        c = randomBytes(70000, 7);
        writeFile(near + QStringLiteral("/heron-song.bin"), a);
        writeFile(far + QStringLiteral("/heron-song-copy.bin"), a);
        writeFile(far + QStringLiteral("/otter-notes.bin"), b);
        writeFile(deep + QStringLiteral("/badger-map.bin"), c);
        if (!db.open(dir.filePath(QStringLiteral("octomx.db")))) return false;
        settings.setValue(keys::library::WatchFolders, false);
        return true;
    }
    void startLib()
    {
        lib = std::make_unique<Library>(&settings, &db);
        lib->addFolder(root, true);
        lib->start();
    }
    SharedFile file(const QString &path) const
    {
        for (const SharedFile &f : lib->files())
            if (f.path == path) return f;
        return {};
    }
};

} // namespace

class TestFolderNets : public QObject {
    Q_OBJECT
private slots:
    // ---------------------------------------------------------------- the rule alone
    void ruleInherits()
    {
        FolderNets n;
        QVERIFY(n.isEmpty());
        QCOMPARE(n.offAt(QStringLiteral("/m/a/b/c.bin")), 0u);
        QVERIFY(n.set(QStringLiteral("/m/a"), Net::Soulseek, false));
        QCOMPARE(n.offAt(QStringLiteral("/m/a")), kSlsk);
        QCOMPARE(n.offAt(QStringLiteral("/m/a/b/c.bin")), kSlsk);
        QCOMPARE(n.offAt(QStringLiteral("/m/ab/c.bin")), 0u);   // a name that only begins the same
        QCOMPARE(n.offAt(QStringLiteral("/m")), 0u);
        // a sub folder differs
        QVERIFY(n.set(QStringLiteral("/m/a/b"), Net::Soulseek, true));
        QCOMPARE(n.offAt(QStringLiteral("/m/a/b/c.bin")), 0u);
        QCOMPARE(n.offAt(QStringLiteral("/m/a/x.bin")), kSlsk);
        QCOMPARE(n.setAt(QStringLiteral("/m/a/b/c.bin"), Net::Soulseek), QStringLiteral("/m/a/b"));
        QCOMPARE(n.setAt(QStringLiteral("/m/a/x.bin"), Net::Soulseek), QStringLiteral("/m/a"));
        // what a folder inherits anyway is not stored
        QVERIFY(!n.set(QStringLiteral("/m/a/c"), Net::Soulseek, false));
        QCOMPARE(n.size(), 2);
        // the parent on again: the sub folder's "on" is no longer needed, but kept (it was chosen)
        QVERIFY(n.set(QStringLiteral("/m/a"), Net::Soulseek, true));
        QCOMPARE(n.offAt(QStringLiteral("/m/a/x.bin")), 0u);
        QVERIFY(n.choiceOf(QStringLiteral("/m/a")).isEmpty());
        // eD2k and Kad: one switch
        QCOMPARE(FolderNets::bit(Net::ED2K), FolderNets::bit(Net::Kad));
        QVERIFY(n.set(QStringLiteral("/m/k"), Net::Kad, false));
        QVERIFY(n.offAt(QStringLiteral("/m/k/f")) & FolderNets::bit(Net::ED2K));
        QVERIFY(!FolderNets::netsOf(FolderNets::allBits()).contains(Net::Kad));
        QCOMPARE(FolderNets::bit(Net::Rats), 0u);   // offers no files of the library
        // Windows drives
        FolderNets w;
        QVERIFY(w.set(QStringLiteral("C:/"), Net::Gnutella, false));
        QCOMPARE(w.offAt(QStringLiteral("C:/x/y.bin")), FolderNets::bit(Net::Gnutella));
        QCOMPARE(w.offAt(QStringLiteral("D:/x/y.bin")), 0u);
    }

    void ruleMovesAndStores()
    {
        FolderNets n;
        n.set(QStringLiteral("/m/a"), Net::Overlay, false);
        n.set(QStringLiteral("/m/a/b"), Net::Overlay, true);
        n.set(QStringLiteral("/m/ab"), Net::Ed3k, false);
        const auto moved = n.move(QStringLiteral("/m/a"), QStringLiteral("/n/z"));
        QCOMPARE(moved.size(), 2);
        QCOMPARE(n.offAt(QStringLiteral("/n/z/f")), FolderNets::bit(Net::Overlay));
        QCOMPARE(n.offAt(QStringLiteral("/n/z/b/f")), 0u);
        QCOMPARE(n.offAt(QStringLiteral("/m/ab/f")), FolderNets::bit(Net::Ed3k));   // not under the moved one
        QCOMPARE(n.removeAt(QStringLiteral("/n/z")), QStringList({QStringLiteral("/n/z"), QStringLiteral("/n/z/b")}));
        QCOMPARE(n.size(), 1);

        // stored by the names of the settings; a newer version's names are kept as they are
        FolderNets::Choice c;
        c.off = FolderNets::bit(Net::ED2K) | FolderNets::bit(Net::Soulseek);
        c.on = FolderNets::bit(Net::Gnutella);
        QJsonObject unknown;
        unknown.insert(QStringLiteral("off"), QJsonArray{QStringLiteral("futurenet")});
        const QJsonObject o = FolderNets::toJson(c, unknown);
        QVERIFY(o.value(QStringLiteral("off")).toArray().contains(QStringLiteral("futurenet")));
        QJsonObject back;
        QCOMPARE(FolderNets::fromJson(o, &back), c);
        QCOMPARE(back.value(QStringLiteral("off")).toArray(), QJsonArray{QStringLiteral("futurenet")});
        QJsonObject kad;
        kad.insert(QStringLiteral("off"), QJsonArray{settingsPrefixForNet(Net::Kad)});
        QCOMPARE(FolderNets::fromJson(kad).off, kEd2k);
    }

    // ---------------------------------------------------------------- the library
    void stampsAndViews()
    {
        Fixture fx;
        QVERIFY(fx.open());
        fx.startLib();
        Library &lib = *fx.lib;
        QVERIFY(lib.waitIdle(60000));
        QCOMPARE(lib.fileCount(), 4);
        QSignalSpy changed(&lib, &LibraryService::folderNetsChanged);
        lib.setFolderNet({fx.far}, Net::Soulseek, false);
        QCOMPARE(changed.count(), 1);
        lib.setFolderNet({fx.far}, Net::Soulseek, false);   // nothing new
        QCOMPARE(changed.count(), 1);
        lib.setFolderNet({fx.dir.filePath(QStringLiteral("elsewhere"))}, Net::Soulseek, false);   // not shared: ignored
        QCOMPARE(changed.count(), 1);

        const SharedFile copy = fx.file(fx.far + QStringLiteral("/heron-song-copy.bin"));
        const SharedFile orig = fx.file(fx.near + QStringLiteral("/heron-song.bin"));
        const SharedFile otter = fx.file(fx.far + QStringLiteral("/otter-notes.bin"));
        const SharedFile badger = fx.file(fx.deep + QStringLiteral("/badger-map.bin"));
        QCOMPARE(copy.netsOff, kSlsk);
        QCOMPARE(badger.netsOff, kSlsk);   // a sub folder inherits
        QCOMPARE(orig.netsOff, 0u);

        NetLibrary slsk(&lib, Net::Soulseek), gnut(&lib, Net::Gnutella);
        // G1 list and the fallback list
        QCOMPARE(NetworkManager::filesFor(Net::Soulseek, lib.sharedFiles()).size(), 1);
        QCOMPARE(NetworkManager::filesFor(Net::Gnutella, lib.sharedFiles()).size(), 4);
        QCOMPARE(slsk.sharedFiles().size(), 1);
        QCOMPARE(gnut.sharedFiles().size(), 4);
        // G2: by hash, a read, part hashes
        SharedFile out;
        QVERIFY(!slsk.findByHash(otter.hashes, &out));
        QVERIFY(slsk.read(otter.hashes, 0, 100).isEmpty());
        QVERIFY(slsk.ed2kPartHashes(otter.hashes).isEmpty());
        QVERIFY(gnut.findByHash(otter.hashes, &out));
        QCOMPARE(gnut.read(otter.hashes, 10, 20), fx.b.mid(10, 20));
        QVERIFY(slsk.offHere(otter.hashes));
        QVERIFY(!gnut.offHere(otter.hashes));
        // D4: the same content in a folder that is on: offered from there, never the off path
        QVERIFY(slsk.findByHash(copy.hashes, &out));
        QCOMPARE(out.path, orig.path);
        QCOMPARE(slsk.read(copy.hashes, 5, 50), fx.a.mid(5, 50));
        QVERIFY(!slsk.offHere(copy.hashes));

        // a sub folder on again for Soulseek
        lib.setFolderNet({fx.deep}, Net::Soulseek, true);
        QCOMPARE(fx.file(badger.path).netsOff, 0u);
        QVERIFY(slsk.findByHash(badger.hashes, &out));
        QCOMPARE(lib.netSetAt(badger.path, Net::Soulseek), fx.deep);

        // eD2k off is Kad off: one view for both
        lib.setFolderNet({fx.near}, Net::Kad, false);
        NetLibrary ed2k(&lib, Net::ED2K);
        QVERIFY(!ed2k.findByHash(orig.hashes, &out) || out.path != orig.path);
        QCOMPARE(NetworkManager::filesFor(Net::Kad, lib.sharedFiles()).size(), 3);
        QCOMPARE(NetworkManager::filesFor(Net::ED2K, lib.sharedFiles()).size(), 3);

        // the choices are kept over a restart
        const FolderNets before = lib.folderNets();
        lib.stop();
        fx.lib.reset();
        fx.startLib();
        QVERIFY(fx.lib->waitIdle(60000));
        QCOMPARE(fx.lib->folderNets(), before);
        QCOMPARE(fx.file(otter.path).netsOff, kSlsk);
        QCOMPARE(fx.file(orig.path).netsOff, kEd2k);
        fx.lib->stop();
    }

    // NetworkManager: each network that serves files gets its list without what is off for it (G1) and the library
    // through its own view (G2), eD2k and Kad the same one
    void managerGivesEachItsOwn()
    {
        Fixture fx;
        QVERIFY(fx.open());
        fx.startLib();
        Library &lib = *fx.lib;
        QVERIFY(lib.waitIdle(60000));
        lib.setFolderNet({fx.far}, Net::Soulseek, false);
        auto *sl = new test::FakePlugin(Net::Soulseek, NetworkPlugin::CanServe);
        auto *gn = new test::FakePlugin(Net::Gnutella, NetworkPlugin::CanServe);
        auto *ed = new test::FakePlugin(Net::ED2K, NetworkPlugin::CanServe);
        auto *kd = new test::FakePlugin(Net::Kad, NetworkPlugin::CanServe);
        NetworkManager net(&fx.settings, {sl, gn, ed, kd});
        net.initPlugins(fx.dir.filePath(QStringLiteral("profile")), &lib, nullptr);
        QVERIFY(sl->ctx.library && sl->ctx.library != &lib);
        QCOMPARE(ed->ctx.library, kd->ctx.library);
        const SharedFile otter = fx.file(fx.far + QStringLiteral("/otter-notes.bin"));
        QVERIFY(!sl->ctx.library->findByHash(otter.hashes, nullptr));
        QVERIFY(gn->ctx.library->findByHash(otter.hashes, nullptr));
        net.setSharedFiles(lib.sharedFiles());
        QCOMPARE(sl->sharedLists.last().size(), 1);
        QCOMPARE(gn->sharedLists.last().size(), 4);
        lib.stop();
    }

    // a running download: the folder it is downloaded into decides
    void partialFollowsItsTarget()
    {
        Fixture fx;
        QVERIFY(fx.open());
        fx.startLib();
        Library &lib = *fx.lib;
        QVERIFY(lib.waitIdle(60000));
        FileHashes h;
        h.sha1 = QByteArray(20, 'p');
        quint32 targetOff = 0;
        lib.setPartialProvider([&](const FileHashes &q, SharedFile *f) {
            if (q.sha1 != h.sha1) return false;
            if (f) {
                f->hashes = h;
                f->size = 4;
                f->name = QStringLiteral("lynx.part");
                f->netsOff = targetOff;
            }
            return true;
        }, [&](const FileHashes &, qint64, qint64) { return QByteArray("data"); });
        lib.setPartialDetails([&](const FileHashes &, QList<QPair<qint64, qint64>> *have, QList<QByteArray> *) {
            if (have) *have = {qMakePair(qint64(0), qint64(4))};
            return true;
        });
        lib.setPartialLister([&] {
            SharedFile f;
            f.hashes = h;
            f.size = 4;
            f.netsOff = targetOff;
            return QList<SharedFile>{f};
        });
        NetLibrary slsk(&lib, Net::Soulseek);
        QList<QPair<qint64, qint64>> have;
        QVERIFY(slsk.findByHash(h, nullptr));
        QCOMPARE(slsk.read(h, 0, 4), QByteArray("data"));
        QVERIFY(slsk.partialRanges(h, &have));
        QCOMPARE(slsk.partialShares().size(), 1);
        targetOff = kSlsk;
        QVERIFY(!slsk.findByHash(h, nullptr));
        QVERIFY(slsk.read(h, 0, 4).isEmpty());
        QVERIFY(!slsk.partialRanges(h, &have));
        QVERIFY(slsk.partialShares().isEmpty());
        QVERIFY(slsk.offHere(h));
        QVERIFY(NetLibrary(&lib, Net::Gnutella).findByHash(h, nullptr));
        lib.stop();
    }

    // ---------------------------------------------------------------- when a choice goes: deleted, not away
    void deletedOnADriveThatIsThere()
    {
        Fixture fx;
        QVERIFY(fx.open());
        fx.startLib();
        Library &lib = *fx.lib;
        QVERIFY(lib.waitIdle(60000));
        lib.setFolderNet({fx.deep}, Net::Overlay, false);
        lib.unshareFile(fx.near + QStringLiteral("/heron-song.bin"));
        QVERIFY(lib.waitIdle(30000));
        QSignalSpy forgotten(&lib, &LibraryService::folderNetsForgotten);
        // deleted outside OctoMX, its folder above is there and holds something
        QVERIFY(QDir(fx.deep).removeRecursively());
        QVERIFY(QFile::remove(fx.near + QStringLiteral("/heron-song.bin")));
        writeFile(fx.near + QStringLiteral("/stays.bin"), randomBytes(1000, 9));
        lib.rescan();
        QVERIFY(lib.waitIdle(30000));
        QVERIFY(lib.folderNets().isEmpty());
        QCOMPARE(forgotten.count(), 1);
        QCOMPARE(forgotten.first().first().toString(), fx.deep);
        QVERIFY(lib.excludedFolders().isEmpty());   // D5
        QVERIFY(KvStore(&fx.db).keys(QStringLiteral("folderNets")).isEmpty());
        lib.stop();
    }

    void awayIsKept_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("shared folder not there") << 0;
        QTest::newRow("shared folder answers empty") << 1;
        QTest::newRow("folder above cannot be read") << 2;
        QTest::newRow("shared folder still in the settings, restart") << 3;
    }
    void awayIsKept()
    {
        QFETCH(int, how);
#ifndef Q_OS_WIN
        if (how == 2 && ::geteuid() == 0) QSKIP("root reads every folder");
#else
        if (how == 2) QSKIP("no mode bits on Windows");
#endif
        Fixture fx;
        QVERIFY(fx.open());
        fx.startLib();
        Library &lib = *fx.lib;
        QVERIFY(lib.waitIdle(60000));
        lib.setFolderNet({fx.deep}, Net::Ed3k, false);
        lib.unshareFile(fx.far + QStringLiteral("/otter-notes.bin"));
        QVERIFY(lib.waitIdle(30000));
        const FolderNets before = lib.folderNets();
        const QString moved = fx.dir.filePath(QStringLiteral("unplugged"));
        const auto unlock = qScopeGuard([&] {   // (also when a check fails: the temporary folder can go)
            if (how == 2) QFile::setPermissions(fx.far, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        });
        if (how == 0 || how == 3) {   // the whole drive is gone (unmounted)
            QVERIFY(QDir().rename(fx.root, moved));
        } else if (how == 1) {        // a network drive that is not connected and shows an empty folder
            QVERIFY(QDir().rename(fx.root, moved));
            QVERIFY(QDir().mkpath(fx.root));
        } else {
            QVERIFY(QFile::setPermissions(fx.far, QFileDevice::Permissions()));
        }
        lib.rescan();
        QVERIFY(lib.waitIdle(30000));
        if (how == 3) {
            lib.stop();
            fx.lib.reset();
            fx.startLib();
            QVERIFY(fx.lib->waitIdle(60000));
            fx.lib->rescan();
            QVERIFY(fx.lib->waitIdle(30000));
        }
        QCOMPARE(fx.lib->folderNets(), before);
        QCOMPARE(fx.lib->excludedFolders().size(), 1);
        // back: the files come with their choices as they were
        if (how == 2) {
            QVERIFY(QFile::setPermissions(fx.far, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        } else {
            QVERIFY(QDir(fx.root).removeRecursively() || !QFileInfo::exists(fx.root));
            QVERIFY(QDir().rename(moved, fx.root));
        }
        fx.lib->rescan();
        QVERIFY(fx.lib->waitIdle(30000));
        QCOMPARE(fx.file(fx.deep + QStringLiteral("/badger-map.bin")).netsOff, FolderNets::bit(Net::Ed3k));
        QCOMPARE(fx.lib->fileCount(), 3);
        fx.lib->stop();
    }

    void sharedFolderLeaves()
    {
        Fixture fx;
        QVERIFY(fx.open());
        fx.startLib();
        Library &lib = *fx.lib;
        QVERIFY(lib.waitIdle(60000));
        lib.setFolderNet({fx.far}, Net::Gnutella, false);
        lib.excludeFolder(fx.near, true);
        QVERIFY(lib.waitIdle(30000));
        // switched to "without sub folders" and back: kept
        lib.addFolder(fx.root, false);
        QVERIFY(lib.waitIdle(30000));
        lib.addFolder(fx.root, true);
        QVERIFY(lib.waitIdle(30000));
        QCOMPARE(lib.folderNets().size(), 1);
        QCOMPARE(lib.excludedFolders().size(), 1);
        QVERIFY(KvStore(&fx.db).keys(QStringLiteral("folderDrives")).contains(fx.root));   // its drive is noted
        // out of the settings: they go with it (its drive's note too), and are not back when it is added again
        lib.removeFolder(fx.root);
        QVERIFY(lib.waitIdle(30000));
        QVERIFY(lib.folderNets().isEmpty());
        QVERIFY(lib.excludedFolders().isEmpty());
        QVERIFY(KvStore(&fx.db).keys(QStringLiteral("folderDrives")).isEmpty());
        lib.addFolder(fx.root, true);
        QVERIFY(lib.waitIdle(30000));
        QCOMPARE(lib.fileCount(), 4);
        for (const SharedFile &f : lib.files()) QCOMPARE(f.netsOff, 0u);
        lib.stop();
    }

    // D2: renamed or moved outside OctoMX on the same volume: the choice follows; OctoMX's own delete and rename
    void followsOrGoes()
    {
        Fixture fx;
        QVERIFY(fx.open());
        fx.startLib();
        Library &lib = *fx.lib;
        QVERIFY(lib.waitIdle(60000));
        lib.setFolderNet({fx.far}, Net::Soulseek, false);
        lib.setFolderNet({fx.deep}, Net::Soulseek, true);
        lib.rescan();   // its identity is noted
        QVERIFY(lib.waitIdle(30000));
        QSignalSpy forgotten(&lib, &LibraryService::folderNetsForgotten);
        const QString renamed = fx.root + QStringLiteral("/far-renamed");
        QVERIFY(QDir().rename(fx.far, renamed));
        lib.rescan();
        QVERIFY(lib.waitIdle(30000));
        QCOMPARE(forgotten.count(), 0);
        QCOMPARE(lib.folderNets().folders(), QStringList({renamed, renamed + QStringLiteral("/deep")}));
        QCOMPARE(fx.file(renamed + QStringLiteral("/otter-notes.bin")).netsOff, kSlsk);
        QCOMPARE(fx.file(renamed + QStringLiteral("/deep/badger-map.bin")).netsOff, 0u);
        // renamed in OctoMX
        const QString again = fx.root + QStringLiteral("/far-again");
        QVERIFY(QDir().rename(renamed, again));
        lib.renamePaths(renamed, again);
        QCOMPARE(lib.folderNets().folders(), QStringList({again, again + QStringLiteral("/deep")}));
        QCOMPARE(fx.file(again + QStringLiteral("/otter-notes.bin")).netsOff, kSlsk);
        // deleted in OctoMX (Shared Files > Delete)
        QVERIFY(QDir(again).removeRecursively());
        lib.forgetPaths({again});
        QVERIFY(lib.folderNets().isEmpty());
        lib.stop();
    }

    // D5 and the owner's clean-up after the update: a profile of 6.10, whose library_excluded kept every unshared file
    // and folder for ever. The database is written with the statements of 6.10 (LibraryDao::addFolder and setExcluded
    // are unchanged since f94a325, and so is the schema): 1,500 entries of deleted files below a shared folder that is
    // there, 1,500 below a folder that was shared once and left the settings, and four that must stay: a file that is
    // there, one below a shared folder that is away, one below a folder that cannot be read, one below a shared folder
    // that answers empty. The first complete scan of 6.11 removes the 3,000, in batches, the window never held long
    void leftoversOfOlderVersions()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString root = abs(dir.filePath(QStringLiteral("share"))), old = abs(dir.filePath(QStringLiteral("once-shared")));
        const QString away = abs(dir.filePath(QStringLiteral("unplugged"))), empty = abs(dir.filePath(QStringLiteral("hollow")));
        writeFile(root + QStringLiteral("/kept-plover.bin"), randomBytes(5000, 11));
        writeFile(root + QStringLiteral("/shared-plover.bin"), randomBytes(6000, 12));
        writeFile(root + QStringLiteral("/locked/inner/stint.bin"), randomBytes(4000, 13));   // (readable: tern is deleted)
        QVERIFY(QDir().mkpath(empty));
        const QStringList stay{root + QStringLiteral("/kept-plover.bin"), away + QStringLiteral("/gull.bin"),
                               root + QStringLiteral("/locked/inner/tern.bin"), empty + QStringLiteral("/sub/skua.bin")};
#ifndef Q_OS_WIN
        const bool locks = ::geteuid() != 0;
#else
        const bool locks = false;
#endif
        {   // as 6.10 left it
            Database db;
            QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
            LibraryDao dao(&db);
            for (const QString &f : {root, away, empty}) QVERIFY(dao.addFolder(f, true));
            for (int i = 0; i < 1500; ++i) {
                QVERIFY(dao.setExcluded(root + QStringLiteral("/gone/dunlin-%1.bin").arg(i), true));
                QVERIFY(dao.setExcluded(old + QStringLiteral("/d%1/knot-%2.bin").arg(i % 30).arg(i), true));
            }
            for (const QString &s : stay) QVERIFY(dao.setExcluded(s, true));
            db.close();
        }
        if (locks) QVERIFY(QFile::setPermissions(root + QStringLiteral("/locked"), QFileDevice::Permissions()));
        const auto unlock = qScopeGuard([&] {   // (also when a check fails: the temporary folder can go)
            if (locks) QFile::setPermissions(root + QStringLiteral("/locked"), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        });
        Database db;
        QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        Library lib(&settings, &db);
        // the longest time the event loop did not turn while it ran
        QElapsedTimer turn;
        qint64 longest = 0;
        QTimer probe;
        probe.setInterval(0);
        QObject::connect(&probe, &QTimer::timeout, &probe, [&] {
            const qint64 gap = turn.restart();
            if (gap > 300) qInfo("the event loop did not turn for %lld ms", gap);
            longest = qMax(longest, gap);
        });
        turn.start();
        probe.start();
        lib.start();
        QCOMPARE(lib.excludedFolders().size(), 3003);   // loaded (a file that is there is not listed as a folder)
        QVERIFY(lib.waitIdle(60000));
        QTRY_COMPARE_WITH_TIMEOUT(LibraryDao(&db).excluded().size(), locks ? 4 : 3, 20000);
        probe.stop();
        QStringList left = LibraryDao(&db).excluded();
        left.sort();
        QStringList want = stay;
        if (!locks) want.removeAll(root + QStringLiteral("/locked/inner/tern.bin"));
        want.sort();
        QCOMPARE(left, want);
        qInfo("3,000 entries of an older version removed; the event loop waited at most %lld ms", longest);
        QVERIFY2(longest < 1000, "the clean-up held the window");
        lib.stop();
    }

    // Two drives at one place (through the seam of mx::fileFate): a stick at <tmp>/stick, the profile elsewhere. A
    // profile of 6.10 with an unshared file that is deleted: kept in the first session (the drive is noted then),
    // removed in the second. Then another stick at the same place, without the ruled folder and the unshared file:
    // both kept, the note unchanged, at a restart too. The first stick back: its folder is off for Soulseek again.
    // Row "profile on the stick": the drive the profile is on is the right one, so the first session decides at once
    void twoDrivesAtOnePlace_data()
    {
        QTest::addColumn<bool>("profileOnStick");
        QTest::newRow("profile elsewhere") << false;
        QTest::newRow("profile on the stick") << true;
    }
    void twoDrivesAtOnePlace()
    {
        QFETCH(bool, profileOnStick);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString stick = abs(dir.filePath(QStringLiteral("stick"))), share = stick + QStringLiteral("/share");
        const QString ruled = share + QStringLiteral("/plovers"), kept = share + QStringLiteral("/kept-wren.bin");
        const QString old = share + QStringLiteral("/gone-wren.bin"), song = ruled + QStringLiteral("/plover-call.bin");
        const QString shelf = abs(dir.filePath(QStringLiteral("shelf")));   // the first stick's content while it is out
        writeFile(song, randomBytes(30000, 21));
        writeFile(kept, randomBytes(20000, 22));
        QVERIFY(QDir().mkpath(shelf));
        const QString profile = profileOnStick ? stick + QStringLiteral("/profile") : abs(dir.filePath(QStringLiteral("profile")));
        QVERIFY(QDir().mkpath(profile));
        QString current = QStringLiteral("uuid:A11CE");
        FateProbe probe;
        auto onStick = [stick](const QString &p) { return QDir::cleanPath(p) == stick || QDir::cleanPath(p).startsWith(stick + QLatin1Char('/')); };
        probe.root = [](const QString &) { return FateProbe::Root::Answers; };
        probe.identity = [&, stick](const QString &r) { return r == stick ? current : QStringLiteral("uuid:5Y5"); };
        probe.rootOf = [&, stick](const QString &p) {
            return onStick(p) ? stick + QStringLiteral("|") + current : QStringLiteral("/|uuid:5Y5");
        };
        {   // as 6.10 left it: the shared folder and an unshared file that is deleted since
            Database db;
            QVERIFY(db.open(profile + QStringLiteral("/octomx.db")));
            LibraryDao dao(&db);
            QVERIFY(dao.addFolder(share, true));
            QVERIFY(dao.setExcluded(old, true));
            db.close();
        }
        Database db;
        QVERIFY(db.open(profile + QStringLiteral("/octomx.db")));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        auto session = [&](auto &&body) {
            Library lib(&settings, &db);
            lib.setFateProbe(probe);
            lib.start();
            QVERIFY(lib.waitIdle(60000));
            body(lib);
            lib.stop();
        };
        auto rows = [&] { QStringList l = LibraryDao(&db).excluded(); l.sort(); return l; };
        auto note = [&] { return QJsonDocument::fromJson(KvStore(&db).get(QStringLiteral("folderDrives"), share)).object(); };
        const QStringList both = QStringList{old, kept};   // (sorted: "gone-" before "kept-")
        // 1: drive A, the first session of 6.11
        session([&](Library &lib) {
            lib.unshareFile(kept);
            lib.setFolderNet({ruled}, Net::Soulseek, false);
            lib.rescan();
            QVERIFY(lib.waitIdle(30000));
            QCOMPARE(note().value(QLatin1String("drive")).toString(), stick + QStringLiteral("|uuid:A11CE"));
            if (profileOnStick) QTRY_COMPARE(rows(), QStringList{kept});
            else {   // the note is of this session: nothing is removed yet (in memory at once, so asked there too)
                QVERIFY(lib.excludedFolders().contains(old));
                QTest::qWait(300);
                QCOMPARE(rows(), both);
            }
        });
        // 2: drive A again: the deleted file's entry goes
        session([&](Library &lib) {
            QTRY_COMPARE(rows(), QStringList{kept});
            QVERIFY(lib.folderNets().choiceOf(ruled).off & kSlsk);
        });
        // 3: another stick at the same place, without the ruled folder and the unshared file
        QVERIFY(QDir().rename(ruled, shelf + QStringLiteral("/plovers")));
        QVERIFY(QFile::rename(kept, shelf + QStringLiteral("/kept-wren.bin")));
        writeFile(share + QStringLiteral("/stranger.bin"), randomBytes(10000, 23));
        current = QStringLiteral("uuid:B0B");
        for (int restart = 0; restart < 2; ++restart)
            session([&](Library &lib) {
                QSignalSpy forgotten(&lib, &LibraryService::folderNetsForgotten);
                lib.rescan();
                QVERIFY(lib.waitIdle(30000));
                QTest::qWait(200);   // (a removal would be on its way now)
                QVERIFY(lib.folderNets().choiceOf(ruled).off & kSlsk);
                QCOMPARE(forgotten.count(), 0);
                QCOMPARE(rows(), QStringList{kept});
                QCOMPARE(note().value(QLatin1String("drive")).toString(), stick + QStringLiteral("|uuid:A11CE"));
            });
        // 4: the first stick back: its folder is off for Soulseek, the unshared file stays unshared
        QVERIFY(QFile::remove(share + QStringLiteral("/stranger.bin")));
        QVERIFY(QDir().rename(shelf + QStringLiteral("/plovers"), ruled));
        QVERIFY(QFile::rename(shelf + QStringLiteral("/kept-wren.bin"), kept));
        current = QStringLiteral("uuid:A11CE");
        session([&](Library &lib) {
            bool found = false;
            for (const SharedFile &f : lib.files()) {
                QVERIFY2(f.path != kept, "an unshared file is offered again");
                if (f.path == song) {
                    found = true;
                    QVERIFY(f.netsOff & kSlsk);
                    QVERIFY(!(f.netsOff & kEd2k));
                }
            }
            QVERIFY(found);
            QCOMPARE(rows(), QStringList{kept});
        });
    }

    // A path unshared again while the clean-up removes its old entry (here: at the moment the library says the entries
    // went, before the rows are deleted on the scan's thread, and with the new row already written): its entry stays
    void unsharedAgainDuringTheCleanUp()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString root = abs(dir.filePath(QStringLiteral("share")));
        writeFile(root + QStringLiteral("/kept-teal.bin"), randomBytes(5000, 31));
        QStringList gone;
        {
            Database db;
            QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
            LibraryDao dao(&db);
            QVERIFY(dao.addFolder(root, true));
            for (int i = 0; i < 1000; ++i) {
                gone << root + QStringLiteral("/gone/teal-%1.bin").arg(i);
                QVERIFY(dao.setExcluded(gone.last(), true));
            }
            db.close();
        }
        Database db;
        QVERIFY(db.open(dir.filePath(QStringLiteral("octomx.db"))));
        SimpleSettings settings;
        settings.setValue(keys::library::WatchFolders, false);
        Library lib(&settings, &db);
        QStringList again;
        QObject::connect(&lib, &LibraryService::foldersChanged, &lib, [&] {
            if (!again.isEmpty() || lib.excludedFolders().contains(gone.first())) return;
            again << gone.first() << gone.at(500) << gone.last();
            for (const QString &p : std::as_const(again)) lib.unshareFile(p);
            db.flush();   // the new rows are there before the old ones are deleted
        });
        lib.start();
        QVERIFY(lib.waitIdle(60000));
        QCOMPARE(again.size(), 3);
        again.sort();
        QTRY_COMPARE_WITH_TIMEOUT(LibraryDao(&db).excluded().size(), 3, 20000);
        QTest::qWait(300);
        QStringList rows = LibraryDao(&db).excluded();
        rows.sort();
        QCOMPARE(rows, again);
        for (const QString &p : std::as_const(again)) QVERIFY(lib.excludedFolders().contains(p));
        lib.stop();
    }

    // ---------------------------------------------------------------- cost
    // 10,000 files in 500 folders, 20 choices: what one change costs the library (every entry stamped again) and the
    // list each network gets
    void cost()
    {
        FolderNets n;
        QStringList dirs;
        for (int i = 0; i < 500; ++i) dirs << QStringLiteral("/m/share/g%1/d%2").arg(i / 25).arg(i);
        for (int i = 0; i < 20; ++i) n.set(dirs.at(i * 25), FolderNets::switches().at(i % 6), false);
        QList<SharedFile> files;
        for (int i = 0; i < 10000; ++i) {
            SharedFile f;
            f.path = dirs.at(i % 500) + QStringLiteral("/f%1.bin").arg(i);
            files << f;
        }
        QElapsedTimer t;
        t.start();
        QHash<QString, quint32> perFolder;
        for (SharedFile &f : files) {
            const QString d = f.path.left(f.path.lastIndexOf(QLatin1Char('/')));
            auto it = perFolder.constFind(d);
            if (it == perFolder.constEnd()) it = perFolder.insert(d, n.offAt(d));
            f.netsOff = *it;
        }
        const qint64 stamp = t.nsecsElapsed();
        t.restart();
        int kept = 0;
        for (Net net : FolderNets::switches()) kept += int(NetworkManager::filesFor(net, files).size());
        const qint64 lists = t.nsecsElapsed();
        t.restart();
        for (const SharedFile &f : files) kept += n.offAt(f.path) ? 1 : 0;   // without the per-folder cache
        const qint64 plain = t.nsecsElapsed();
        qInfo("stamp 10,000 files: %.2f ms; six lists: %.2f ms; offAt per file: %.2f ms (%d)", stamp / 1e6, lists / 1e6,
              plain / 1e6, kept);
        QVERIFY2(stamp < 200'000'000, "stamping 10,000 files must stay far below the 50 ms it is logged at, even here");
        QVERIFY(lists < 200'000'000);
    }
};

QTEST_GUILESS_MAIN(TestFolderNets)
#include "tst_folder_nets.moc"

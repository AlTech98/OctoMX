// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-10] issue #41: the Network column of the Transfers list, as the engine reports it (TransferInfo::networks)
// for every kind of download row:
//  * a download: the networks its sources are on, or were found on when none is usable any more; none before any
//    source is found (the list then says "None yet", tests/ui/tst_iss10.cpp);
//  * a finished download: the networks that offer its file now, never where it came from: those that serve files,
//    are on and connected, and have the file from Shared Files (eD2k and Kad only with its eD2k hash, the OctoMX
//    network not while it is only there over I2P); BitTorrent while its torrent seeds, or while the library seeds
//    the file as a torrent (bt/seedLibrary). Offered nowhere: none (the list says "Not shared").
//    [iss-15] eD2k and Kad only once the plugin says this file is offered there (NetworkPlugin::fileOffered).
// Round 2: the networks the file really came over come first (most bytes first), then the others in the usual order.
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QTimer>
#include <algorithm>
#include <memory>
#include <QtTest/QTest>

#include "core/library.h"
#include "engine_env.h"

using namespace mx;
using namespace mx::etest;

namespace {
DownloadRequest req(const QString &name, const QByteArray &data, const FileHashes &h, const QList<SearchSource> &src)
{
    DownloadRequest r;
    r.name = name;
    r.size = data.size();
    r.hashes = h;
    r.sources = src;
    return r;
}

QString names(const QList<Net> &l)
{
    QStringList out;
    for (Net n : l) out << netName(n);
    return out.join(QLatin1Char('+'));
}

constexpr int kServe = NetworkPlugin::CanServe;

// [iss-47] renames a torrent's files on the disk, as the BitTorrent plugin does (TorrentBackend::renameTorrentFiles)
class RenamingBackend : public FakeTorrentBackend {
public:
    QHash<QString, QMap<int, QString>> orig;   // id -> file index -> its name in the metadata
    bool renameTorrentFiles(const QString &id, const QMap<int, QString> &paths, QString *error) override
    {
        if (!active.contains(id)) {
            if (error) *error = QStringLiteral("unknown torrent");
            return false;
        }
        FakeTorrent &t = active[id];
        for (auto it = paths.cbegin(); it != paths.cend(); ++it) {
            if (it.key() < 0 || it.key() >= t.files.size()) continue;
            const QString from = QDir(t.savePath).filePath(t.files.at(it.key()).path), to = QDir(t.savePath).filePath(it.value());
            QDir().mkpath(QFileInfo(to).absolutePath());
            if (!QFile::rename(from, to)) {
                if (error) *error = QStringLiteral("cannot rename");
                return false;
            }
            if (!orig[id].contains(it.key())) orig[id].insert(it.key(), t.files.at(it.key()).path);
            t.files[it.key()].path = it.value();
        }
        QTimer::singleShot(0, this, [this, id] { emit events->torrentRenamed(id, true, QString()); });
        return true;
    }
    TorrentSnapshot snapshot(const QString &id) const override
    {
        TorrentSnapshot s = FakeTorrentBackend::snapshot(id);
        s.origPaths = orig.value(id);
        return s;
    }
};
} // namespace

class TstEngineNetCol : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { registerMetaTypes(); }
    void downloadRows();
    void finishedRows();
    void perFileOffer();   // [iss-15]
    void seedRows();
    void severalFilesAfterRestart();   // [iss-47]
    void rowAndApiAgree();             // [iss-47] round 3
};

// A download: no source yet, sources on two networks, and the only source removed by the user.
void TstEngineNetCol::downloadRows()
{
    Env env(QStringLiteral("netcol-dl"));
    auto *http = env.addPlugin(Net::Http, NetworkPlugin::CanFetchRanges);
    auto *gnut = env.addPlugin(Net::Gnutella, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(2 * 1024 * 1024 + 5, 41);
    SourceConfig slow;
    slow.data = data;
    slow.bytesPerSec = 20000;   // still running while the test looks
    env.engineUp();

    const QString none = env.engine->download(req(QStringLiteral("nothing-yet.bin"), data, hashesOf(data, 1), {}));
    QVERIFY(!none.isEmpty());
    QTest::qWait(300);
    QVERIFY2(env.info(none).networks.isEmpty(), qPrintable(names(env.info(none).networks)));

    const QByteArray other = randomBytes(1024 * 1024, 42);
    SourceConfig slow2 = slow;
    slow2.data = other;
    SourceConfig later = slow2;
    later.openDelayMs = 60000;   // still connecting while the test looks: nothing came over Gnutella
    const SearchSource a = http->addSource(QStringLiteral("http://198.51.100.7/other.bin"), slow2);
    const SearchSource b = gnut->addSource(QStringLiteral("gnut://192.0.2.9/other.bin"), later, QStringLiteral("quorbel"));
    const QString two = env.engine->download(req(QStringLiteral("two-networks.bin"), other, hashesOf(other, 1), {a, b}));
    // [iss-10] round 2: the network the bytes come over first, then the others in the usual order
    QTRY_COMPARE_WITH_TIMEOUT(env.info(two).networks, (QList<Net>{Net::Http, Net::Gnutella}), 5000);

    const QByteArray third = randomBytes(1024 * 1024, 43);
    SourceConfig slow3 = slow;
    slow3.data = third;
    const SearchSource c = http->addSource(QStringLiteral("http://198.51.100.8/third.bin"), slow3);
    const QString removed = env.engine->download(req(QStringLiteral("source-removed.bin"), third, hashesOf(third, 1), {c}));
    QTRY_COMPARE_WITH_TIMEOUT(env.info(removed).networks, QList<Net>{Net::Http}, 5000);
    QString sid;
    QTRY_VERIFY_WITH_TIMEOUT(!(sid = env.info(removed).sources.value(0).id).isEmpty(), 5000);
    env.engine->cancelSource(removed, sid);
    QTest::qWait(1200);
    // no usable source any more: the network it was found on, not an empty cell
    QCOMPARE(env.info(removed).networks, QList<Net>{Net::Http});
}

// A finished download (no torrent): where Shared Files offers it now, network by network.
void TstEngineNetCol::finishedRows()
{
    Env env(QStringLiteral("netcol-fin"), true);
    env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
    auto *http = env.addPlugin(Net::Http, NetworkPlugin::CanFetchRanges);
    env.addPlugin(Net::ED2K, kServe | NetworkPlugin::CanFindSources);
    env.addPlugin(Net::Kad, kServe);
    auto *gnut = env.addPlugin(Net::Gnutella, kServe | NetworkPlugin::CanFetchRanges);   // fetches: the last file comes over it
    env.addPlugin(Net::Overlay, kServe);
    env.addPlugin(Net::Soulseek, kServe);
    env.addPlugin(Net::Rats, NetworkPlugin::CanSearch);   // searches only: never offers anything
    const QByteArray data = randomBytes(1024 * 1024 + 9, 44);
    SourceConfig c;
    c.data = data;
    const SearchSource s = http->addSource(QStringLiteral("http://198.51.100.20/vintrask.bin"), c);
    env.engineUp();
    const QString id = env.engine->download(req(QStringLiteral("vintrask.bin"), data, hashesOf(data, 1), {s}));
    QVERIFY2(env.waitDone(id, 20000), qPrintable(env.info(id).statusText));
    const QString path = env.info(id).savePath;
    // came over HTTP, which serves nothing: once Shared Files has it hashed, the networks that serve files
    const QList<Net> all{Net::ED2K, Net::Kad, Net::Gnutella, Net::Overlay, Net::Soulseek};
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, all, 15000);

    gnut->stop();   // off line: offers nothing now
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, (QList<Net>{Net::ED2K, Net::Kad, Net::Overlay, Net::Soulseek}), 8000);
    env.settings.setValue(keys::enabledKey(Net::Soulseek), false);   // switched off in Settings
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, (QList<Net>{Net::ED2K, Net::Kad, Net::Overlay}), 8000);
    env.settings.setValue(QString(keys::i2p::OverlayMode), QStringLiteral("only"));   // the hidden identity shares nothing
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, (QList<Net>{Net::ED2K, Net::Kad}), 8000);
    gnut->start();
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, (QList<Net>{Net::ED2K, Net::Kad, Net::Gnutella}), 8000);
    // [net-611] Gnutella switched off for its folder in Shared Files, then on again; eD2k and Kad together
    const QString folder = QFileInfo(path).absolutePath();
    env.library->setFolderNet({folder}, Net::Gnutella, false);
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, (QList<Net>{Net::ED2K, Net::Kad}), 8000);
    env.library->setFolderNet({folder}, Net::Gnutella, true);
    env.library->setFolderNet({folder}, Net::Kad, false);
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, (QList<Net>{Net::Gnutella}), 8000);
    env.library->setFolderNet({folder}, Net::ED2K, true);
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, (QList<Net>{Net::ED2K, Net::Kad, Net::Gnutella}), 8000);

    env.library->unshareFile(path);   // out of Shared Files: offered nowhere
    QTRY_VERIFY_WITH_TIMEOUT(env.info(id).networks.isEmpty(), 15000);

    // [iss-10] round 2: a file that came over Gnutella: Gnutella first among the networks that offer it
    const QByteArray more = randomBytes(1024 * 1024 + 3, 45);
    SourceConfig g;
    g.data = more;
    const SearchSource gs = gnut->addSource(QStringLiteral("gnut://192.0.2.10/zibble.bin"), g, QStringLiteral("quorbel"));
    const QString came = env.engine->download(req(QStringLiteral("zibble.bin"), more, hashesOf(more, 1), {gs}));
    QVERIFY2(env.waitDone(came, 20000), qPrintable(env.info(came).statusText));
    QTRY_COMPARE_WITH_TIMEOUT(env.info(came).networks, (QList<Net>{Net::Gnutella, Net::ED2K, Net::Kad}), 15000);
}

// [iss-15] #41 eD2k and Kad list a finished file only once the plugin says this file is offered there (eD2k: to the
// server we are logged in to; Kad: its source publish acknowledged; tests/ed2k tst_ed2k_publish fileOfferedPerServer
// and tst_kad loopbackPlugins check the plugins): connected is not enough. A server change takes eD2k off until the
// file is offered there.
void TstEngineNetCol::perFileOffer()
{
    Env env(QStringLiteral("netcol-offer"), true);
    env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
    auto *http = env.addPlugin(Net::Http, NetworkPlugin::CanFetchRanges);
    auto *ed2k = env.addPlugin(Net::ED2K, kServe | NetworkPlugin::CanFindSources);
    auto *kad = env.addPlugin(Net::Kad, kServe);
    env.addPlugin(Net::Gnutella, kServe);
    // owned with the plugins: the engine may still ask while the test ends
    auto ed2kOffered = std::make_shared<bool>(false), kadPublished = std::make_shared<bool>(false);
    auto seen = std::make_shared<QByteArray>();   // the eD2k hash the plugin was asked about
    ed2k->offered = [ed2kOffered, seen](const SharedFile &f) { *seen = f.hashes.ed2k; return *ed2kOffered; };
    kad->offered = [kadPublished](const SharedFile &) { return *kadPublished; };
    const QByteArray data = randomBytes(1024 * 1024 + 11, 46);
    SourceConfig c;
    c.data = data;
    const SearchSource s = http->addSource(QStringLiteral("http://198.51.100.21/quandril.bin"), c);
    env.engineUp();
    const QString id = env.engine->download(req(QStringLiteral("quandril.bin"), data, hashesOf(data, 1), {s}));
    QVERIFY2(env.waitDone(id, 20000), qPrintable(env.info(id).statusText));
    // hashed and shared, eD2k and Kad connected: only Gnutella, until the file is offered / published
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, (QList<Net>{Net::Gnutella}), 15000);
    QTest::qWait(3000);   // a few checks later (every 2.5 s): still not
    QCOMPARE(env.info(id).networks, (QList<Net>{Net::Gnutella}));
    QCOMPARE(seen->size(), 16);
    *ed2kOffered = true;   // offered to the server
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, (QList<Net>{Net::ED2K, Net::Gnutella}), 8000);
    *kadPublished = true;   // its source publish acknowledged
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, (QList<Net>{Net::ED2K, Net::Kad, Net::Gnutella}), 8000);
    *ed2kOffered = false;   // another server, not offered there yet
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, (QList<Net>{Net::Kad, Net::Gnutella}), 8000);
    *ed2kOffered = true;
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, (QList<Net>{Net::ED2K, Net::Kad, Net::Gnutella}), 8000);
}

// Finished torrents: the download's own torrent while it seeds and not while its seeding is paused; a file
// the library seeds as a torrent.
void TstEngineNetCol::seedRows()
{
    Env env(QStringLiteral("netcol-seed"), true);
    FakeTorrentBackend be;
    auto *bt = new TestPlugin(Net::BitTorrent, kServe);   // the BitTorrent plugin, as the engine sees it
    bt->start();
    const QByteArray data = randomBytes(600 * 1024 + 3, 45);
    const QString tid = be.makeTorrent(QStringLiteral("mirelle.bin"), {{QStringLiteral("mirelle.bin"), data}}, 64 * 1024);
    be.known[tid].peerPiecesPerTick = 4;
    be.known[tid].peers = 1;
    env.engineUp(&be, bt);
    const QString id = env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:%1&dn=mirelle.bin").arg(tid));
    QVERIFY(!id.isEmpty());
    QVERIFY2(env.waitDone(id, 30000), qPrintable(env.info(id).statusText));
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, QList<Net>{Net::BitTorrent}, 8000);   // it seeds
    env.engine->pause(id);   // its seeding paused: offered nowhere (the file is not in Shared Files)
    QTRY_VERIFY_WITH_TIMEOUT(env.info(id).networks.isEmpty(), 8000);
    env.engine->resume(id);
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, QList<Net>{Net::BitTorrent}, 8000);
    bt->stop();
    env.settings.setValue(keys::enabledKey(Net::BitTorrent), false);   // BitTorrent switched off: not offered there
    QTRY_VERIFY_WITH_TIMEOUT(env.info(id).networks.isEmpty(), 8000);
    env.settings.setValue(keys::enabledKey(Net::BitTorrent), true);
    bt->start();

    // a finished download (over HTTP) whose file the library seeds as a torrent of its own
    auto *http = env.addPlugin(Net::Http, NetworkPlugin::CanFetchRanges);
    const QByteArray other = randomBytes(300 * 1024 + 1, 46);
    SourceConfig c;
    c.data = other;
    const SearchSource s = http->addSource(QStringLiteral("http://198.51.100.30/ostgard.bin"), c);
    env.engineDown(true);
    env.engineUp(&be, bt);
    const QString plain = env.engine->download(req(QStringLiteral("ostgard.bin"), other, hashesOf(other, 1), {s}));
    QVERIFY2(env.waitDone(plain, 20000), qPrintable(env.info(plain).statusText));
    QTest::qWait(3000);
    QVERIFY2(env.info(plain).networks.isEmpty(), qPrintable(names(env.info(plain).networks)));   // nothing shares it
    const QString seedId = be.makeTorrent(QStringLiteral("ostgard.bin"), {{QStringLiteral("ostgard.bin"), other}}, 64 * 1024);
    FakeTorrent t = be.known.value(seedId);
    t.savePath = QFileInfo(env.info(plain).savePath).absolutePath();
    t.metadata = true;
    t.paused = false;
    t.have = QBitArray(t.numPieces(), true);
    be.active.insert(seedId, t);
    QVERIFY(QMetaObject::invokeMethod(env.engine.get(), "onSeedReady", Q_ARG(QString, env.info(plain).savePath), Q_ARG(QString, seedId)));
    QTRY_COMPARE_WITH_TIMEOUT(env.info(plain).networks, QList<Net>{Net::BitTorrent}, 8000);
    be.active.remove(seedId);   // the library no longer seeds it (bt/seedLibrary off, the file left the shares)
    QTRY_VERIFY_WITH_TIMEOUT(env.info(plain).networks.isEmpty(), 8000);
    env.engineDown(true);
    delete bt;
}

// [iss-47] A torrent of several files that finished before the last start: its row knows no files of its own after
// the start (the download is not loaded with its torrent then), so the networks came from nowhere but its seeding
// and the column said BitTorrent only, while Shared Files offered its files everywhere. After the start the row
// must name the same networks as before it. The files it knows are kept, not read again every 2.5 s: a rename of one
// of them afterwards is followed (Shared Files has it under the new name only, and the other file is unshared, so a
// list of the old names would say BitTorrent only).
void TstEngineNetCol::severalFilesAfterRestart()
{
    Env env(QStringLiteral("netcol-several"), true);
    env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
    RenamingBackend be;
    auto *bt = new TestPlugin(Net::BitTorrent, kServe);
    bt->start();
    env.addPlugin(Net::ED2K, kServe);
    env.addPlugin(Net::Gnutella, kServe);
    env.addPlugin(Net::Soulseek, kServe);
    const QByteArray one = randomBytes(300 * 1024 + 7, 47), two = randomBytes(200 * 1024 + 3, 48);
    const QString tid = be.makeTorrent(QStringLiteral("Sample Show"), {{QStringLiteral("Sample Show 01.mkv"), one},
                                                                       {QStringLiteral("Sample Show 02.mkv"), two}}, 64 * 1024);
    be.known[tid].peerPiecesPerTick = 4;
    be.known[tid].peers = 1;
    env.engineUp(&be, bt);
    const QString id = env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Sample+Show").arg(tid));
    QVERIFY(!id.isEmpty());
    QVERIFY2(env.waitDone(id, 30000), qPrintable(env.info(id).statusText));
    QVERIFY(env.info(id).isBundle);
    const auto sorted = [](QList<Net> l) {
        std::sort(l.begin(), l.end(), [](Net a, Net b) { return int(a) < int(b); });
        return l;
    };
    const QList<Net> all{Net::ED2K, Net::Gnutella, Net::Soulseek, Net::BitTorrent};
    // in the session it finished in: its seeding and Shared Files (both files hashed)
    QTRY_COMPARE_WITH_TIMEOUT(sorted(env.info(id).networks), sorted(all), 15000);

    env.engineDown(true);
    env.engineUp(&be, bt);
    QTRY_COMPARE_WITH_TIMEOUT(sorted(env.info(id).networks), sorted(all), 8000);
    QTest::qWait(3000);   // a few checks later (every 2.5 s): still
    QCOMPARE(sorted(env.info(id).networks), sorted(all));

    // one file out of Shared Files: the other one still offers it everywhere
    const QString folder = QDir(env.root + QStringLiteral("/incoming")).filePath(QStringLiteral("Sample Show"));
    env.library->unshareFile(QDir(folder).filePath(QStringLiteral("Sample Show 01.mkv")));
    QTest::qWait(3000);
    QCOMPARE(sorted(env.info(id).networks), sorted(all));
    // the other one renamed: Shared Files has it under its new name, and so must the row
    QString err;
    QVERIFY2(env.engine->renameDownload(id, QStringLiteral("Sample Show 02 (kept).mkv"), QStringLiteral("Sample Show/Sample Show 02.mkv"), &err),
             qPrintable(err));
    const QString renamed = QDir(folder).filePath(QStringLiteral("Sample Show 02 (kept).mkv"));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(renamed) && env.library->sharedFileAt(renamed, nullptr), 8000);
    QTest::qWait(3000);   // a check after the rename
    QCOMPARE(sorted(env.info(id).networks), sorted(all));
    env.library->reshareFile(QDir(folder).filePath(QStringLiteral("Sample Show 01.mkv")));

    // out of Shared Files: only its seeding, the next check says so (the list of its files is kept, not what they offer)
    env.library->unshareFile(folder);
    QTRY_COMPARE_WITH_TIMEOUT(env.info(id).networks, QList<Net>{Net::BitTorrent}, 8000);
    env.library->reshareFile(folder);
    QTRY_COMPARE_WITH_TIMEOUT(sorted(env.info(id).networks), sorted(all), 15000);
    env.engineDown(true);
    delete bt;
}

// [iss-47] round 3 (seen on the public instance, 6.01): for a while after a download completed, the row's Network
// column (and its tool tip: the same row) and the local API disagreed about where the file is offered. The row comes
// from transferChanged, the local API reads DownloadEngine::transfer(); while networks take the file one after the
// other, every read of the API must say what the last row said.
void TstEngineNetCol::rowAndApiAgree()
{
    Env env(QStringLiteral("netcol-agree"), true);
    env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
    auto *http = env.addPlugin(Net::Http, NetworkPlugin::CanFetchRanges);
    auto *ed2k = env.addPlugin(Net::ED2K, kServe | NetworkPlugin::CanFindSources);
    auto *kad = env.addPlugin(Net::Kad, kServe);
    env.addPlugin(Net::Gnutella, kServe);
    auto ed2kOffered = std::make_shared<bool>(false), kadPublished = std::make_shared<bool>(false);
    ed2k->offered = [ed2kOffered](const SharedFile &) { return *ed2kOffered; };
    kad->offered = [kadPublished](const SharedFile &) { return *kadPublished; };
    const QByteArray data = randomBytes(1024 * 1024 + 5, 47);
    SourceConfig c;
    c.data = data;
    const SearchSource s = http->addSource(QStringLiteral("http://198.51.100.22/brannick.bin"), c);
    env.engineUp();
    QHash<QString, QList<Net>> row;   // what the list shows: the last row of each download
    connect(env.engine.get(), &TransferService::transferChanged, this, [&row](const TransferInfo &t) { row.insert(t.id, t.networks); });
    const QString id = env.engine->download(req(QStringLiteral("brannick.bin"), data, hashesOf(data, 1), {s}));
    QVERIFY2(env.waitDone(id, 20000), qPrintable(env.info(id).statusText));
    int reads = 0, differ = 0;
    QStringList seen;
    auto watch = [&](int ms) {   // the API asked every 20 ms, as a script polling it would
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) {
            QTest::qWait(20);
            const QList<Net> api = env.engine->transfer(id).networks;
            ++reads;
            if (api != row.value(id)) {
                if (++differ <= 5) seen << QStringLiteral("API %1, row %2").arg(names(api), names(row.value(id)));
            }
        }
    };
    watch(4000);           // hashed and shared: Gnutella
    *ed2kOffered = true;   // offered to the server
    watch(4000);
    *kadPublished = true;  // its source publish acknowledged
    watch(4000);
    *ed2kOffered = false;  // another server
    watch(4000);
    qInfo("%d reads of the API, %d of them unlike the row %s", reads, differ, qPrintable(seen.join(QStringLiteral("; "))));
    QCOMPARE(row.value(id), (QList<Net>{Net::Kad, Net::Gnutella}));
    QCOMPARE(differ, 0);
}

QTEST_GUILESS_MAIN(TstEngineNetCol)
#include "tst_engine_netcol.moc"

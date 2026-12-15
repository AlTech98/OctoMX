// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: a big shared library seeded as torrents (bt/seedLibrary) must not keep downloads from finding
// peers and metadata, at the start of the program and while the library is added (issue #6).
#include "bt_test_util.h"
#include "bt_plugin_impl.h"   // [iss-9] the plugin's counts

#include "mx/durable_file.h"
#include "mx/offline_files.h"
#include "mx/hash_gate.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QRegularExpression>
#include <QtNetwork/QNetworkInterface>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QNetworkDatagram>
#include <QtNetwork/QUdpSocket>

#include <libtorrent/disabled_disk_io.hpp>
#include <libtorrent/ip_filter.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/peer_info.hpp>
#include <libtorrent/read_resume_data.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/session_params.hpp>
#include <libtorrent/write_resume_data.hpp>

using namespace bttest;

namespace {

mx::bt::BtPlugin::Counts countsOf(const Node &n)
{
    return static_cast<const mx::bt::BtPlugin *>(n.plugin.get())->counts();
}

// n small files, every one different
// salt: makes the info hashes this run's own (librarySeedsQuietOnTheLan)
QList<mx::SharedFile> makeLibrary(const QString &dir, int n, const QByteArray &salt = {})
{
    QDir().mkpath(dir);
    QList<mx::SharedFile> out;
    for (int i = 0; i < n; ++i) {
        const QString path = QStringLiteral("%1/file%2.bin").arg(dir).arg(i, 5, 10, QLatin1Char('0'));
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return {};
        f.write(QByteArray(8000, char(i & 0xff)) + QByteArray::number(i) + salt);
        f.close();
        mx::SharedFile s;
        s.path = path;
        s.name = QFileInfo(path).fileName();
        s.size = QFileInfo(path).size();
        out << s;
    }
    return out;
}

// a magnet link of something `seeder` has: how long until its metadata is here (ms, -1: never)
qint64 metadataMs(Node &a, Node &seeder, const QString &id, const QString &dir)
{
    QString err;
    QElapsedTimer t;
    t.start();
    const QString got = a.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1").arg(id), QByteArray(), dir, false, {}, &err);
    if (got != id) return -1;
    a.ctl->addPeer(id, seeder.endpoint());
    if (!QTest::qWaitFor([&] { return a.metadata.contains(id); }, 180000)) return -1;
    return t.elapsed();
}

} // namespace

class TstBtLibrary : public QObject {
    Q_OBJECT
private slots:
    void downloadsFindPeersWhileALibraryIsSeeded();
    void changedLibraryFileIsNeverWrittenTo();
    void hashingKeepsToTheLibrarysGate();
    void uploadsAreCountedOverRestarts();
    void refusedPortIsReplaced();
    void magnetLinkAsksTheDhtFirst();
    void addingALibraryDoesNotGoThroughItPerFile();
    void libraryComesAfterTheStart();
    void restoredSeedsAreToldAndShown();   // [pubview] B2 and the Published column's BitTorrent entry
    void thirtySeedsAllRunWithTheDefaults();
    void librarySeedsRunOutsideTheQueue();
    void librarySeedsQuietOnTheLan();
    void offlineLibrarySeedKept();   // [iss-47] round 2, audit B6
};

void TstBtLibrary::downloadsFindPeersWhileALibraryIsSeeded()
{
    const int n = qEnvironmentVariableIntValue("MX_BT_LIBRARY_FILES") > 0 ? qEnvironmentVariableIntValue("MX_BT_LIBRARY_FILES") : 400;
    const QString root = freshDir(QStringLiteral("library"));
    Node s(root + QStringLiteral("/s"));
    s.create();
    QVERIFY(s.start());
    QStringList ids;
    for (int i = 0; i < 3; ++i) {
        const QString f = QStringLiteral("%1/s-files/movie%2.bin").arg(root).arg(i);
        makeFile(f, 300000 + i, quint32(100 + i));
        QString err;
        QVERIFY2(s.be->seedLocalFile(f, &err), qPrintable(err));
        QVERIFY(QTest::qWaitFor([&] { return s.seeded.contains(QFileInfo(f).canonicalFilePath()); }, 20000));
        ids << s.seeded.value(QFileInfo(f).canonicalFilePath());
    }

    const QList<mx::SharedFile> lib = makeLibrary(root + QStringLiteral("/lib"), n);
    QCOMPARE(int(lib.size()), n);
    qint64 whileAdding = -1;
    {
        Node a(root + QStringLiteral("/a"));
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        a.create();
        QVERIFY(a.start());
        a.plugin->setSharedFiles(lib);
        QTest::qWait(300);
        whileAdding = metadataMs(a, s, ids.at(0), root + QStringLiteral("/dl0"));
        QElapsedTimer t;
        t.start();
        QVERIFY(QTest::qWaitFor([&] { return a.seeded.size() >= n; }, 600000));
        qInfo("%d library files: all seeded after %lld ms more", n, static_cast<long long>(t.elapsed()));
        a.plugin->stop();
        t.restart();
        a.destroy();
        qInfo("closed in %lld ms", static_cast<long long>(t.elapsed()));
    }
    Node a(root + QStringLiteral("/a"));
    a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
    QElapsedTimer t;
    t.start();
    a.create();
    qInfo("restart: init %lld ms", static_cast<long long>(t.elapsed()));
    a.plugin->start();
    const qint64 atStart = metadataMs(a, s, ids.at(1), root + QStringLiteral("/dl1"));
    QTest::qWait(3000);
    const qint64 later = metadataMs(a, s, ids.at(2), root + QStringLiteral("/dl2"));
    qInfo("metadata of a magnet link: %lld ms while the library is added, %lld ms right after a start, %lld ms a little later",
          static_cast<long long>(whileAdding), static_cast<long long>(atStart), static_cast<long long>(later));
    QVERIFY(whileAdding >= 0 && whileAdding < 15000);
    QVERIFY(atStart >= 0 && atStart < 15000);
    QVERIFY(later >= 0 && later < 15000);
}

// A library file that changed after it was hashed is not a seed any more: the old content must not come
// back from other people over it, the torrent goes
void TstBtLibrary::changedLibraryFileIsNeverWrittenTo()
{
    const QString root = freshDir(QStringLiteral("changed"));
    const QString mine = root + QStringLiteral("/lib/notes.bin"), other = root + QStringLiteral("/other/notes.bin");
    makeFile(mine, 2000000, 9);
    makeFile(other, 2000000, 9);
    QString err, id;
    Node s(root + QStringLiteral("/s"));
    s.create();
    QVERIFY(s.start());
    QVERIFY2(s.be->seedLocalFile(other, &err), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return !s.seeded.isEmpty(); }, 20000));
    id = s.seeded.begin().value();
    {
        Node a(root + QStringLiteral("/a"));
        a.create();
        QVERIFY(a.start());
        QVERIFY2(a.be->seedLocalFile(mine, &err), qPrintable(err));
        QVERIFY(QTest::qWaitFor([&] { return a.seeded.size() == 1; }, 20000));
        QCOMPARE(a.seeded.begin().value(), id);
        a.plugin->stop();
    }
    makeFile(mine, 1500000, 10);   // the user's new version
    const QByteArray sha = sha1File(mine);
    Node a(root + QStringLiteral("/a"));
    a.create();
    a.plugin->start();
    a.ctl->addPeer(id, s.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return a.removed.contains(id); }, 30000));
    QTest::qWait(500);
    QCOMPARE(sha1File(mine), sha);
}

// The shared files are read to make torrents of them under the gate of the library's own hashing: they
// wait for its pause and until it has read all of its own, and go on (slower) while downloads run
void TstBtLibrary::hashingKeepsToTheLibrarysGate()
{
    struct Lib : mx::LibraryAccess {
        std::shared_ptr<mx::HashGate> gate = std::make_shared<mx::HashGate>();
        QList<mx::SharedFile> sharedFiles() const override { return {}; }
        bool findByHash(const mx::FileHashes &, mx::SharedFile *) const override { return false; }
        QByteArray read(const mx::FileHashes &, qint64, qint64) override { return {}; }
        QList<QByteArray> ed2kPartHashes(const mx::FileHashes &) const override { return {}; }
        std::shared_ptr<mx::HashGate> hashGate() const override { return gate; }
    } lib;
    const QString root = freshDir(QStringLiteral("gate"));
    const QList<mx::SharedFile> files = makeLibrary(root + QStringLiteral("/lib"), 12);
    lib.gate->setLoad(mx::HashGate::Load::Downloads);
    lib.gate->setPaused(true);
    {
        Node a(root + QStringLiteral("/a"));
        a.library = &lib;
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        a.create();
        a.plugin->setSharedFiles(files.mid(0, 4));
        QTest::qWait(1000);
        QCOMPARE(a.seeded.size(), 0);
        lib.gate->setPaused(false);   // downloads still run
        QVERIFY(QTest::qWaitFor([&] { return a.seeded.size() == 4; }, 20000));
        lib.gate->setBulkJobs(3);     // the library hashes
        a.plugin->setSharedFiles(files.mid(0, 8));
        QTest::qWait(1000);
        QCOMPARE(a.seeded.size(), 4);
        lib.gate->setBulkJobs(0);
        QVERIFY(QTest::qWaitFor([&] { return a.seeded.size() == 8; }, 20000));
        lib.gate->setPaused(true);
        a.plugin->setSharedFiles(files);
        QTest::qWait(300);
    }   // closing does not wait for a paused file (else this test never ends)
}

// What a shared file uploaded is kept without resume data for every seed: over a clean end, after a crash
// that took the seed's record, and not counted twice when it is removed and seeded again
void TstBtLibrary::uploadsAreCountedOverRestarts()
{
    const QString root = freshDir(QStringLiteral("uploads"));
    const QString src = root + QStringLiteral("/lib/movie.bin");
    makeFile(src, 1500000, 12);
    const QString rec = root + QStringLiteral("/a/bt/torrents/");
    QString id, err;
    qint64 sent = 0;
    auto seed = [&](Node &a) {
        a.seeded.clear();
        return a.be->seedLocalFile(src, &err) && QTest::qWaitFor([&] { return !a.seeded.isEmpty(); }, 20000);
    };
    {
        Node a(root + QStringLiteral("/a")), b(root + QStringLiteral("/b"));
        a.create();
        b.create();
        QVERIFY(a.start() && b.start());
        QVERIFY(seed(a));
        id = a.seeded.begin().value();
        QVERIFY(metadataMs(b, a, id, root + QStringLiteral("/dl")) >= 0);
        QVERIFY(QTest::qWaitFor([&] { return b.snap(id).finished; }, 30000));
        QVERIFY(QTest::qWaitFor([&] { return a.snap(id).uploadedBytes >= 1500000; }, 10000));
        QTest::qWait(1500);
        sent = a.snap(id).uploadedBytes;
        a.plugin->stop();
    }
    {
        Node a(root + QStringLiteral("/a"));
        a.create();
        QCOMPARE(a.snap(id).uploadedBytes, sent);
        QCOMPARE(a.snap(id).uploadedSession, qint64(0));
    }
    QFile f(rec + id + QStringLiteral(".json"));   // as a power cut leaves a file written without a sync
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.close();
    Node a(root + QStringLiteral("/a"));
    a.create();
    QVERIFY(a.start());
    QVERIFY(!a.be->torrents().contains(id));
    QVERIFY(seed(a));
    QVERIFY(QTest::qWaitFor([&] { return a.snap(id).uploadedBytes == sent; }, 5000));
    QCOMPARE(a.snap(id).uploadedSession, qint64(0));
    // removed: whoever is told keeps the count, the next one starts at 0
    a.be->removeTorrent(id, false);
    QVERIFY(QTest::qWaitFor([&] { return a.removed.contains(id); }, 10000));
    QVERIFY(seed(a));
    QTest::qWait(1500);
    QCOMPARE(a.snap(id).uploadedBytes, qint64(0));
}

// The system refuses the port (Windows: the ranges Hyper-V and WSL reserve; here: a port below 1024):
// libtorrent gives up listening for good, which leaves no DHT and no tracker announces until the next
// start. The plugin listens on another port instead.
void TstBtLibrary::refusedPortIsReplaced()
{
    int refused = 0;
    for (int p = 81; p < 100 && !refused; ++p) {
        QTcpServer probe;
        if (!probe.listen(QHostAddress::LocalHost, quint16(p)) && probe.serverError() == QAbstractSocket::SocketAccessError)
            refused = p;
    }
    if (!refused)
        QSKIP("this system lets everybody listen on every port");
    Node s(freshDir(QStringLiteral("refused")) + QStringLiteral("/s"));
    s.create();
    s.settings.setValue(QString(mx::keys::bt::ListenPort), refused);
    QStringList log;
    connect(s.plugin.get(), &mx::NetworkPlugin::logMessage, this, [&](const QString &t) { log << t; });
    QVERIFY(s.start(20000));
    QVERIFY(s.plugin->status().listenPort >= 1024);
    QVERIFY2(!log.filter(QStringLiteral("cannot listen on port %1").arg(refused)).isEmpty(), qPrintable(log.join(QLatin1Char('\n'))));
}

// A magnet link without trackers has only the DHT to find its metadata. libtorrent asks the DHT for one
// torrent after the other, 15 minutes for all of them: behind a library of seeds a new link waited for many
// minutes. Needs a network address with a route (a DHT node does not run on 127.0.0.1) and answers on it, so
// only by hand: MX_BT_TEST_DHT=1. Nothing leaves this machine.
void TstBtLibrary::magnetLinkAsksTheDhtFirst()
{
    if (!qEnvironmentVariableIntValue("MX_BT_TEST_DHT"))
        QSKIP("set MX_BT_TEST_DHT=1 (a private DHT on this machine's own network address)");
    QString lan;
    for (const QHostAddress &a : QNetworkInterface::allAddresses())
        if (lan.isEmpty() && a.protocol() == QAbstractSocket::IPv4Protocol && !a.isLoopback() && !a.isLinkLocal())
            lan = a.toString();
    QVERIFY(!lan.isEmpty());
    lt::session_params sp;   // the one other DHT node
    sp.settings.set_str(lt::settings_pack::listen_interfaces, (lan + QStringLiteral(":0")).toStdString());
    sp.settings.set_str(lt::settings_pack::dht_bootstrap_nodes, "");
    sp.settings.set_bool(lt::settings_pack::enable_upnp, false);
    sp.settings.set_bool(lt::settings_pack::enable_natpmp, false);
    sp.settings.set_bool(lt::settings_pack::enable_lsd, false);
    lt::session router(std::move(sp));
    QVERIFY(QTest::qWaitFor([&] { return router.listen_port() > 0; }, 10000));
    const QString node = QStringLiteral("%1:%2").arg(lan).arg(router.listen_port());
    auto onDht = [&](Node &n) {
        n.settings.setValue(QString(mx::keys::connection::BindInterface), lan);
        n.settings.setValue(QString(mx::keys::bt::Dht), true);
        n.settings.setValue(QString(mx::keys::bt::DhtBootstrapNodes), QStringList{node});
    };

    const int n = qEnvironmentVariableIntValue("MX_BT_LIBRARY_FILES") > 0 ? qEnvironmentVariableIntValue("MX_BT_LIBRARY_FILES") : 400;
    const QString root = freshDir(QStringLiteral("dht"));
    const QString src = root + QStringLiteral("/s-files/movie.bin");
    makeFile(src, 300000, 5);
    Node s(root + QStringLiteral("/s")), a(root + QStringLiteral("/a"));
    s.create();
    onDht(s);
    QVERIFY(s.start());
    QString err;
    QVERIFY2(s.be->seedLocalFile(src, &err), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return !s.seeded.isEmpty(); }, 20000));
    const QString id = s.seeded.begin().value();

    a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
    a.create();
    onDht(a);
    QVERIFY(a.start());
    a.plugin->setSharedFiles(makeLibrary(root + QStringLiteral("/lib"), n));
    QVERIFY(QTest::qWaitFor([&] { return a.seeded.size() >= n; }, 60000));
    QVERIFY(QTest::qWaitFor([&] { return a.plugin->status().peers > 0 && s.plugin->status().peers > 0; }, 30000));
    QTest::qWait(3000);
    s.be->reannounce(id);
    QTest::qWait(1000);
    QElapsedTimer t;
    t.start();
    QCOMPARE(a.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:%1").arg(id), QByteArray(), root + QStringLiteral("/dl"), false, {}, &err), id);
    const bool ok = QTest::qWaitFor([&] { return a.metadata.contains(id); }, 60000);
    qInfo("%d library seeds: metadata of a magnet link through the DHT after %lld ms", n, static_cast<long long>(t.elapsed()));
    QVERIFY(ok);
}

// [iss-9] Adding N shared files as torrents: every file is read once, and the index of the seeded files is
// gone through once per shared list, with a few lookups per file, never once per file (a list of every
// seeded id for every new torrent made the adding cost N * N: 45,000 entries here)
void TstBtLibrary::addingALibraryDoesNotGoThroughItPerFile()
{
    const int n = 300;
    const QString root = freshDir(QStringLiteral("linear"));
    const QList<mx::SharedFile> lib = makeLibrary(root + QStringLiteral("/lib"), n);
    QCOMPARE(int(lib.size()), n);
    Node a(root + QStringLiteral("/a"));
    a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
    a.create();
    QVERIFY(a.start());
    a.plugin->setSharedFiles(lib);
    QVERIFY(QTest::qWaitFor([&] { return a.seeded.size() >= n; }, 120000));
    a.plugin->setSharedFiles(lib);   // the next list: nothing is read again
    QTest::qWait(300);
    const mx::bt::BtPlugin::Counts c = countsOf(a);
    qInfo("%d files: %d read, %lld entries of the seeded-file index looked at", n, c.seedHashes, static_cast<long long>(c.seedIndexSteps));
    QCOMPARE(c.seedHashes, n);
    QVERIFY2(c.seedIndexSteps <= 10 * n, qPrintable(QString::number(c.seedIndexSteps)));
    QCOMPARE(a.be->torrents().size(), n);
    // idle: the alerts come ten times a second, and each time only torrents with piece events are looked at
    // (every torrent each time: 20 * n here)
    const qint64 before = countsOf(a).pieceFlushSteps;
    QTest::qWait(2000);
    const qint64 idle = countsOf(a).pieceFlushSteps - before;
    qInfo("idle for 2 s: %lld torrents looked at for piece events", static_cast<long long>(idle));
    QVERIFY2(idle < n, qPrintable(QString::number(idle)));
}

// [iss-9] After a restart the library seeds are not part of init(): it hands the user's own torrents to
// libtorrent and returns; the library seeds are in torrents() at once (with what they uploaded) and come to
// libtorrent afterwards. Nothing is read again, a file unshared meanwhile goes, and a close in the middle
// loses nothing
void TstBtLibrary::libraryComesAfterTheStart()
{
    const int n = 150;   // three batches
    const QString root = freshDir(QStringLiteral("after"));
    const QList<mx::SharedFile> lib = makeLibrary(root + QStringLiteral("/lib"), n);
    const QString mine = root + QStringLiteral("/dl/notes.bin");
    makeFile(mine, 200000, 3);
    const QByteArray torrent = makeTorrent(mine, 16384);
    QString err, own;
    QHash<QString, QString> seeded;
    {
        Node a(root + QStringLiteral("/a"));
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        a.create();
        QVERIFY(a.start());
        own = a.be->addTorrent(QString(), torrent, root + QStringLiteral("/dl"), false, {}, &err);
        QVERIFY2(!own.isEmpty(), qPrintable(err));
        a.plugin->setSharedFiles(lib);
        QVERIFY(QTest::qWaitFor([&] { return a.seeded.size() >= n; }, 120000));
        QVERIFY(QTest::qWaitFor([&] { return a.snap(own).finished; }, 30000));
        seeded = a.seeded;
        a.plugin->stop();
    }
    const QString first = lib.first().path, firstId = seeded.value(QFileInfo(first).canonicalFilePath());
    QVERIFY(!firstId.isEmpty());
    auto ids = [](const Node &x) {
        const QStringList l = x.be->torrents();
        return QSet<QString>(l.cbegin(), l.cend());
    };
    QSet<QString> all(seeded.cbegin(), seeded.cend());
    all.insert(own);
    {
        Node b(root + QStringLiteral("/a"));
        b.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        b.create();
        QCOMPARE(countsOf(b).addedInInit, 1);   // the user's torrent only; was 1 + n
        QCOMPARE(ids(b), all);                  // every one of them is known at once
        QVERIFY(b.snap(own).hasMetadata);
        b.plugin->setSharedFiles(lib);          // the library's first list comes before they are all there
        QVERIFY(b.start());
        QVERIFY(QTest::qWaitFor([&] { return countsOf(b).libraryArrived == n; }, 60000));
        QCOMPARE(ids(b), all);
        QCOMPARE(countsOf(b).seedHashes, 0);
        QVERIFY(b.snap(firstId).hasMetadata);
        QFile f(first);   // its piece hash, from libtorrent's own copy
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(b.be->pieceHash(firstId, 0), QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha1));
        b.plugin->stop();
    }
    {   // closed at once: what did not come yet is still there the next time
        Node c(root + QStringLiteral("/a"));
        c.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        c.create();
        c.plugin->start();
    }
    Node d(root + QStringLiteral("/a"));
    d.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
    d.create();
    QCOMPARE(ids(d), all);
    d.plugin->setSharedFiles(lib.mid(1));   // the first file is not shared any more: it goes, also before it came
    QVERIFY(d.start());
    QVERIFY(QTest::qWaitFor([&] { return d.removed.contains(firstId); }, 30000));
    QVERIFY(QTest::qWaitFor([&] { return countsOf(d).libraryArrived >= n - 1; }, 60000));
    QTest::qWait(500);
    all.remove(firstId);
    QCOMPARE(ids(d), all);
    QCOMPARE(countsOf(d).seedHashes, 0);
    QVERIFY(!QFile::exists(root + QStringLiteral("/a/bt/torrents/") + firstId + QStringLiteral(".json")));
}

// [pubview] after a restart every library seed of the earlier run is told to the engine (seedRestored: its set of
// library seeds, so a finished download's BitTorrent mark survives the restart, B2), and Shared Files tells a
// library seed from the user's own torrent: with the DHT off and no tracker neither is "confirmed" or "sent"; a
// library seed is in the list only OctoMX users know of, the own torrent's state is not known; a file that is not
// shared is not known either
void TstBtLibrary::restoredSeedsAreToldAndShown()
{
    using mx::PublishReason;
    using mx::PublishState;
    const QString root = freshDir(QStringLiteral("restored"));
    const QList<mx::SharedFile> lib = makeLibrary(root + QStringLiteral("/lib"), 3);
    const QString mine = root + QStringLiteral("/dl/notes.bin");
    makeFile(mine, 200000, 4);
    const QByteArray torrent = makeTorrent(mine, 16384);
    QString err, own;
    QHash<QString, QString> seeded;
    {
        Node a(root + QStringLiteral("/a"));
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        a.create();
        QVERIFY(a.start());
        own = a.be->addTorrent(QString(), torrent, root + QStringLiteral("/dl"), false, {}, &err);
        QVERIFY2(!own.isEmpty(), qPrintable(err));
        a.plugin->setSharedFiles(lib);
        QVERIFY(QTest::qWaitFor([&] { return a.seeded.size() >= 3; }, 60000));
        QVERIFY(QTest::qWaitFor([&] { return a.snap(own).finished; }, 30000));
        seeded = a.seeded;
        a.plugin->stop();
    }
    Node b(root + QStringLiteral("/a"));
    b.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
    b.create();
    static_cast<mx::bt::BtPlugin *>(b.plugin.get())->setOwnIndexAgeForTests(0);
    QHash<QString, QString> restored;
    QObject::connect(b.ev, &mx::BitTorrentEvents::seedRestored, b.ev,
                     [&](const QString &path, const QString &id) { restored.insert(path, id); });
    mx::SharedFile mineFile;
    mineFile.path = mine;
    mineFile.name = QFileInfo(mine).fileName();
    mineFile.size = QFileInfo(mine).size();
    QList<mx::SharedFile> shared = lib;
    shared << mineFile;
    b.plugin->setSharedFiles(shared);
    QVERIFY(b.start());
    QVERIFY(QTest::qWaitFor([&] { return restored.size() >= 3; }, 60000));
    QTest::qWait(300);
    QCOMPARE(restored.size(), 3);   // the library seeds, not the user's own torrent
    for (auto it = seeded.cbegin(); it != seeded.cend(); ++it)
        QCOMPARE(restored.value(it.key()), it.value());
    for (const mx::SharedFile &f : lib) {
        QTRY_COMPARE_WITH_TIMEOUT(b.plugin->publishInfo(f).state, PublishState::InOurList, 20000);
        QCOMPARE(b.plugin->publishInfo(f).reason, PublishReason::BtLibrarySeed);
    }
    QTRY_COMPARE_WITH_TIMEOUT(b.plugin->publishInfo(mineFile).reason, PublishReason::BtOwnTorrent, 20000);
    // [pubview] part 4: the user's own torrent seeds in the session without a tracker reply or DHT nodes: whoever
    // has its hash connects, so it is in the list ("seeding, no announce answered yet"), as Transfers shows it
    QTRY_COMPARE_WITH_TIMEOUT(b.plugin->publishInfo(mineFile).state, PublishState::InOurList, 20000);
    mx::SharedFile other = mineFile;
    other.path = root + QStringLiteral("/elsewhere.bin");
    QCOMPARE(b.plugin->publishInfo(other).state, PublishState::NotKnown);
    QCOMPARE(b.plugin->publishInfo(other).reason, PublishReason::None);
    // paused by the user: not seeding, said so
    b.be->pauseTorrent(own);
    QTRY_COMPARE_WITH_TIMEOUT(b.plugin->publishInfo(mineFile).reason, PublishReason::BtTorrentPaused, 20000);
    QCOMPARE(b.plugin->publishInfo(mineFile).state, PublishState::NotPossible);
    b.plugin->stop();
}

// [bt-defaults] issue #46: people seed 30 to 50 of their own torrents at once. With the defaults
// (bt/maxActiveSeeds 50, bt/maxUploads 40) 30 seeding torrents that each have a downloader all run, and every
// downloader is unchoked at the same time. Up to 6.00 (10 and 16) only 10 ran: a queued torrent takes no
// peers, and a running one that uploads more than 2 KiB/s counts against the limit for as long as it does
// (dont_count_slow_torrents), so the downloader here keeps each torrent at about 8 KiB/s. The torrents are the
// user's own (added with their data, auto-managed): shared files offered as torrents are not in the queue
// (librarySeedsRunOutsideTheQueue)
void TstBtLibrary::thirtySeedsAllRunWithTheDefaults()
{
    const int n = 30;
    const QString root = freshDir(QStringLiteral("thirty"));
    Node s(root + QStringLiteral("/s"));
    s.create();
    QVERIFY(s.start());
    QStringList ids;
    for (int i = 0; i < n; ++i) {
        const QString f = QStringLiteral("%1/files/seed%2.bin").arg(root).arg(i, 2, 10, QLatin1Char('0'));
        makeFile(f, 2 * 1024 * 1024, quint32(500 + i));
        // on the disk before it is added: the first resume data of a torrent added with its data syncs its files
        // ([safe-1]), and 60 MiB just written made that wait minutes on a busy disk (a full ctest beside other builds)
        QVERIFY(mx::durable::syncPath(f));
        QString err;
        const QString id = s.be->addTorrent(QString(), makeTorrent(f, 0), root + QStringLiteral("/files"), false, {}, &err);
        QVERIFY2(!id.isEmpty(), qPrintable(err));
        ids << id;
    }
    QElapsedTimer added;
    added.start();
    QVERIFY(QTest::qWaitFor([&] { for (const QString &id : std::as_const(ids)) if (!s.snap(id).finished) return false; return true; }, 120000));
    qInfo("%d torrents checked and finished %lld ms after the last was added", n, added.elapsed());

    // one downloader of all 30 (plain libtorrent, data not kept), limited so that no torrent finishes in the test
    lt::settings_pack p;
    p.set_str(lt::settings_pack::listen_interfaces, "127.0.0.1:0");
    p.set_bool(lt::settings_pack::enable_dht, false);
    p.set_bool(lt::settings_pack::enable_lsd, false);
    p.set_bool(lt::settings_pack::enable_upnp, false);
    p.set_bool(lt::settings_pack::enable_natpmp, false);
    p.set_bool(lt::settings_pack::disable_hash_checks, true);
    p.set_int(lt::settings_pack::download_rate_limit, n * 8 * 1024);
    p.set_int(lt::settings_pack::active_downloads, -1);
    p.set_int(lt::settings_pack::active_limit, -1);
    lt::session_params sp(p);
    sp.disk_io_constructor = lt::disabled_disk_io_constructor;
    lt::session leecher(std::move(sp));
    lt::ip_filter all;   // 127.0.0.1 in the global class: the download limit holds on the loopback
    all.add_rule(lt::make_address("0.0.0.0"), lt::make_address("255.255.255.255"),
                 1u << static_cast<std::uint32_t>(lt::session::global_peer_class_id));
    leecher.set_peer_class_filter(all);
    const lt::tcp::endpoint seedEp(lt::make_address("127.0.0.1"), std::uint16_t(s.plugin->status().listenPort));
    QList<lt::torrent_handle> handles;
    for (const QString &id : std::as_const(ids)) {
        lt::add_torrent_params atp = lt::parse_magnet_uri(QStringLiteral("magnet:?xt=urn:btih:%1").arg(id).toStdString());
        atp.save_path = (root + QStringLiteral("/leech")).toStdString();
        lt::torrent_handle h = leecher.add_torrent(std::move(atp));
        h.connect_peer(seedEp);
        handles << h;
    }
    int seeding = 0, unchoked = 0;
    auto look = [&] {
        seeding = 0;
        unchoked = 0;
        for (const QString &id : std::as_const(ids))
            if (s.snap(id).state == mx::TransferState::Seeding)
                ++seeding;
        for (const lt::torrent_handle &h : std::as_const(handles)) {
            std::vector<lt::peer_info> peers;
            h.get_peer_info(peers);
            for (const lt::peer_info &pi : peers)
                if (pi.remote_endpoint() == seedEp && !(pi.flags & (lt::peer_info::connecting | lt::peer_info::handshake))
                    && !(pi.flags & lt::peer_info::remote_choked))
                    ++unchoked;
        }
        return seeding == n && unchoked == n;
    };
    const bool together = QTest::qWaitFor(look, 90000);
    qInfo("%d torrents seeding, %d downloaders unchoked at the same time", seeding, unchoked);
    QVERIFY2(together, qPrintable(QStringLiteral("seeding %1 of %2, unchoked %3").arg(seeding).arg(n).arg(unchoked)));
    // and they stay so: no torrent is queued again while its downloader takes data
    QTest::qWait(3000);
    look();
    QCOMPARE(seeding, n);
}

// [bt-defaults] issue #46: shared files offered as torrents (bt/seedLibrary) are not in libtorrent's queue. In it
// they counted against active_limit (500) with the user's torrents, and a queued one refuses every peer: with
// about 1,200 of them most were never reachable. Here no seed may run in the queue at all (Active seeds 0): the
// user's own finished torrent waits, every shared file seeds, also after a restart (when the resume data of 6.00
// says auto-managed or queued, see Worker::restore), and after a pause and resume by the user
void TstBtLibrary::librarySeedsRunOutsideTheQueue()
{
    const int n = 40;
    const QString root = freshDir(QStringLiteral("outside"));
    const QList<mx::SharedFile> lib = makeLibrary(root + QStringLiteral("/lib"), n);
    QCOMPARE(int(lib.size()), n);
    const QString mine = root + QStringLiteral("/dl/mine.bin");
    makeFile(mine, 300000, 11);
    QString own;
    QHash<QString, QString> seeded;
    auto running = [](const Node &x, const QList<QString> &ids) {
        int r = 0;
        for (const QString &id : ids)
            r += x.snap(id).state == mx::TransferState::Seeding;
        return r;
    };
    for (int round = 0; round < 2; ++round) {   // the second time from what the first one saved
        Node a(root + QStringLiteral("/a"));
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        a.settings.setValue(QString(mx::keys::bt::MaxActiveSeeds), 0);
        a.create();
        QVERIFY(a.start());
        if (round == 0) {
            QString err;
            own = a.be->addTorrent(QString(), makeTorrent(mine, 0), root + QStringLiteral("/dl"), false, {}, &err);
            QVERIFY2(!own.isEmpty(), qPrintable(err));
        }
        a.plugin->setSharedFiles(lib);
        if (round == 0) {
            QVERIFY(QTest::qWaitFor([&] { return a.seeded.size() >= n; }, 120000));
            seeded = a.seeded;
        }
        const QList<QString> ids = seeded.values();
        QVERIFY(QTest::qWaitFor([&] { return a.snap(own).finished && running(a, ids) == n; }, 60000));
        QTest::qWait(3000);   // libtorrent's queue has looked at them (at once when a torrent is added or finishes)
        QCOMPARE(running(a, ids), n);
        QVERIFY2(a.snap(own).state != mx::TransferState::Seeding, qPrintable(a.snap(own).statusText));   // the user's: queued
        if (round == 1) {   // paused and resumed by the user: it runs again, still outside the queue
            const QString one = ids.first();
            a.be->setSeedingPaused(one, true);
            QVERIFY(QTest::qWaitFor([&] { return a.snap(one).state != mx::TransferState::Seeding; }, 10000));
            a.be->setSeedingPaused(one, false);
            QVERIFY(QTest::qWaitFor([&] { return a.snap(one).state == mx::TransferState::Seeding; }, 10000));
            QTest::qWait(3000);
            QCOMPARE(a.snap(one).state, mx::TransferState::Seeding);
        }
        a.plugin->stop();
    }
}

// [bt-2] Local Service Discovery: a shared file offered as a torrent is not announced on the LAN (5,000 of them sent
// 17 multicast packets a second to every machine of the LAN), the user's own torrents are. What the session sends
// to the LSD group is counted here on the loopback (the seed is bound to 127.0.0.1, its announces go out there);
// the announces of a torrent that starts come first, about one a second with 300 torrents (libtorrent's interval:
// 5 minutes divided by the number of torrents). A LAN peer that downloads a shared file still finds the seed:
// its own announce reaches the seed's session, which connects to it. After a restart the same holds for seeds
// saved without the flag (6.00 and older).
// [bt-3] Both halves need multicast that comes back on the loopback: checked first, by one datagram to the LSD
// group; where it does not come back the test is skipped and says what was not proven (a count of 0 would prove
// nothing there). The LAN peer's announce is sent by the test from 127.0.0.1, in the form libtorrent's lsd.cpp
// sends (render_lsd_packet): with the peer's own LSD at 127.0.0.2 the macOS runner never got the file (most
// likely the source address: the seed connects to the address an announce comes from, and macOS need not send
// from the address given as the multicast interface, 127.0.0.2, but from the first one of lo0, 127.0.0.1)
void TstBtLibrary::librarySeedsQuietOnTheLan()
{
    QNetworkInterface lo;
    for (const QNetworkInterface &i : QNetworkInterface::allInterfaces())
        if (i.flags() & QNetworkInterface::IsLoopBack) lo = i;
    const QHostAddress lsdGroup(QStringLiteral("239.192.152.143"));
    QUdpSocket group;
    QVERIFY(group.bind(QHostAddress::AnyIPv4, 6771, QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint));
    QVERIFY(group.joinMulticastGroup(lsdGroup, lo));
    QUdpSocket out;   // what a LAN peer sends, from 127.0.0.1
    QVERIFY(out.bind(QHostAddress::LocalHost, 0));
    out.setMulticastInterface(lo);
    out.setSocketOption(QAbstractSocket::MulticastLoopbackOption, 1);
    {
        const QByteArray probe = QByteArrayLiteral("OctoMX multicast probe ") + QByteArray::number(QRandomGenerator::global()->generate64(), 16);
        bool back = false;
        if (out.writeDatagram(probe, lsdGroup, 6771) == probe.size())
            back = QTest::qWaitFor([&] {
                while (group.hasPendingDatagrams())
                    if (group.receiveDatagram().data() == probe) return true;
                return false;
            }, 3000);
        if (!back)
            QSKIP("multicast on the loopback does not come back on this machine (a datagram to 239.192.152.143:6771 "
                  "was not received in 3 s): not proven here that shared files are not announced on the LAN, nor "
                  "that a LAN peer still finds their seed");
    }
    // Loopback multicast is shared by the whole machine: another program that seeds the same torrents (this test in
    // another build or ctest at the same time) would answer the LAN peer's announce too, and the peer keeps one
    // connection from 127.0.0.1: measured, the other test's seed connected to this test's peer in the same
    // millisecond and was refused only because it came second. So this run's files, and their info hashes, are
    // its own; the announces are counted by the seed's port, and the file must come from this seed (below)
    const QByteArray salt = QByteArray::number(QRandomGenerator::global()->generate64(), 16);
    const int n = 300;
    const QString root = freshDir(QStringLiteral("lsd"));
    const QList<mx::SharedFile> lib = makeLibrary(root + QStringLiteral("/lib"), n, salt);
    QCOMPARE(int(lib.size()), n);
    const QString mine = root + QStringLiteral("/dl/mine.bin");
    makeFile(mine, 300000, quint32(QRandomGenerator::global()->generate()));
    QHash<QString, int> heard;   // info hash -> announces of the seed
    int seedPort = 0;
    auto listen = [&] {
        while (group.hasPendingDatagrams()) {
            const QByteArray d = group.receiveDatagram().data();
            const QRegularExpressionMatch port = QRegularExpression(QStringLiteral("Port: (\\d+)")).match(QString::fromLatin1(d));
            if (!port.hasMatch() || port.captured(1).toInt() != seedPort) continue;
            auto it = QRegularExpression(QStringLiteral("Infohash: ([0-9a-fA-F]{40})")).globalMatch(QString::fromLatin1(d));
            while (it.hasNext()) heard[it.next().captured(1).toLower()]++;
        }
    };
    QString own;
    QHash<QString, QString> seeded;
    for (int round = 0; round < 2; ++round) {   // the second time from what the first one saved, without the flag
        heard.clear();
        Node a(root + QStringLiteral("/a"));
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        a.create();
        a.settings.setValue(QString(mx::keys::bt::Lsd), true);
        QVERIFY(a.start());
        seedPort = a.plugin->status().listenPort;
        if (round == 0) {
            QString err;
            own = a.be->addTorrent(QString(), makeTorrent(mine, 0), root + QStringLiteral("/dl"), false, {}, &err);
            QVERIFY2(!own.isEmpty(), qPrintable(err));
        }
        a.plugin->setSharedFiles(lib);
        if (round == 0) {
            QVERIFY(QTest::qWaitFor([&] { return a.seeded.size() >= n; }, 120000));
            seeded = a.seeded;
        }
        int running = 0;
        QVERIFY(QTest::qWaitFor([&] {
            running = 0;
            for (const QString &id : std::as_const(seeded)) running += a.snap(id).state == mx::TransferState::Seeding;
            return running == n && a.snap(own).state == mx::TransferState::Seeding;
        }, 60000));
        // 15 s of announces: with the library announced that would be about 15 of shared files
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 15000) {
            QTest::qWait(100);
            listen();
        }
        int library = 0;
        for (const QString &id : std::as_const(seeded)) library += heard.value(id);
        qInfo("round %d: announces on the LAN: own torrent %d, shared files %d (%d info hashes heard)", round, heard.value(own), library, int(heard.size()));
        // multicast comes back here (the probe above): the session's own announces must arrive, else a count of 0
        // for the shared files would say nothing
        QVERIFY2(heard.value(own) > 0, "the own torrent was not announced on the LAN");
        QCOMPARE(library, 0);
        if (round == 0) {
            // a LAN peer that downloads a shared file announces it itself: the seed connects to it. The peer has
            // no LSD of its own (the announce is the test's, above), nobody gives it the seed's address
            lt::settings_pack p;
            p.set_str(lt::settings_pack::listen_interfaces, "127.0.0.1:0");
            p.set_str(lt::settings_pack::outgoing_interfaces, "127.0.0.1");
            p.set_bool(lt::settings_pack::enable_dht, false);
            p.set_bool(lt::settings_pack::enable_lsd, false);
            p.set_bool(lt::settings_pack::enable_upnp, false);
            p.set_bool(lt::settings_pack::enable_natpmp, false);
            p.set_bool(lt::settings_pack::disable_hash_checks, true);   // it keeps no data
            lt::session_params sp(p);
            sp.disk_io_constructor = lt::disabled_disk_io_constructor;
            lt::session peer(std::move(sp));
            QVERIFY(QTest::qWaitFor([&] { return peer.listen_port() != 0; }, 10000));
            const QString want = seeded.value(QFileInfo(lib.first().path).canonicalFilePath());
            QVERIFY(!want.isEmpty());
            lt::add_torrent_params atp = lt::parse_magnet_uri(QStringLiteral("magnet:?xt=urn:btih:%1").arg(want).toStdString());
            atp.save_path = (root + QStringLiteral("/peer")).toStdString();
            // started at once: an announce made while the torrent waits for the queue (paused, auto managed: half
            // a second) brings the seed's connection to a session that refuses it ("no active torrents"), and the
            // seed tries again only about 15 s later (measured here)
            atp.flags &= ~(lt::torrent_flags::paused | lt::torrent_flags::auto_managed);
            lt::torrent_handle h = peer.add_torrent(std::move(atp));
            // as libtorrent's lsd.cpp writes it, again every 5 s as long as the file has not come (libtorrent
            // repeats its own announce too)
            const QByteArray search = QStringLiteral("BT-SEARCH * HTTP/1.1\r\nHost: 239.192.152.143:6771\r\nPort: %1\r\n"
                                                     "Infohash: %2\r\n\r\n\r\n").arg(peer.listen_port()).arg(want).toLatin1();
            int sent = 0;
            QElapsedTimer w;
            w.start();
            const bool got = QTest::qWaitFor([&] {
                if (h.status().is_seeding) return true;
                if (w.elapsed() >= sent * 5000) {
                    if (out.writeDatagram(search, lsdGroup, 6771) != search.size())
                        qWarning("the LAN peer's announce was not sent: %s", qPrintable(out.errorString()));
                    ++sent;
                }
                return false;
            }, 30000);
            const lt::torrent_status st = h.status();
            QVERIFY2(got, qPrintable(QStringLiteral("the LAN peer did not get the shared file (%1 announces from 127.0.0.1:%2, "
                                                    "%3 peers connected, %4 bytes)")
                                         .arg(sent).arg(peer.listen_port()).arg(st.num_peers).arg(st.total_wanted_done)));
            qInfo("the LAN peer got the shared file after %d announces, %lld ms", sent, qint64(w.elapsed()));
            // and from this seed (any other seed of the same torrent on this machine would have answered as well)
            QVERIFY2(QTest::qWaitFor([&] { return a.snap(want).uploadedBytes >= lib.first().size; }, 10000),
                     qPrintable(QStringLiteral("the seed sent %1 of %2 bytes").arg(a.snap(want).uploadedBytes).arg(lib.first().size)));
        } else {
            QCOMPARE(a.snap(own).state, mx::TransferState::Seeding);
        }
        a.plugin->stop();
        a.destroy();
        if (round == 0) {
            // as 6.00 and older saved them: no "disable_lsd" in the resume data of the shared files
            int rewritten = 0;
            for (const QString &id : std::as_const(seeded)) {
                QFile f(root + QStringLiteral("/a/bt/torrents/") + id + QStringLiteral(".fastresume"));
                QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(f.fileName()));
                const QByteArray b = f.readAll();
                f.close();
                lt::error_code ec;
                lt::add_torrent_params r = lt::read_resume_data(lt::span<char const>(b.constData(), b.size()), ec);
                QVERIFY2(!ec, ec.message().c_str());
                QVERIFY(r.flags & lt::torrent_flags::disable_lsd);   // as this version saves them
                r.flags &= ~lt::torrent_flags::disable_lsd;
                const std::vector<char> out = lt::write_resume_data_buf(r);
                QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
                QCOMPARE(f.write(out.data(), qint64(out.size())), qint64(out.size()));
                ++rewritten;
            }
            QCOMPARE(rewritten, n);
        }
    }
}

QTEST_GUILESS_MAIN(TstBtLibrary)

// [iss-47] round 2, audit B6: a shared file seeded as a torrent whose folder is offline (a disk that is not connected)
// keeps its torrent: nothing of it is offered (paused) and it seeds again as soon as the folder is back, without
// hashing the file again, also after a restart while the folder was missing. Unshared, it goes as before.
void TstBtLibrary::offlineLibrarySeedKept()
{
    const QString root = freshDir(QStringLiteral("offline"));
    const QString disk = root + QStringLiteral("/disk"), away = root + QStringLiteral("/disk-away");
    const QList<mx::SharedFile> lib = makeLibrary(disk, 2, QByteArrayLiteral("offline"));
    QCOMPARE(lib.size(), 2);
    const QString path = lib.first().path;
    const QString canon = QFileInfo(path).canonicalFilePath();
    const QStringList both{lib.at(0).path, lib.at(1).path};
    auto sinkOf = [](Node &n) { return dynamic_cast<mx::OfflineFilesSink *>(n.plugin.get()); };
    QString id;
    {
        Node a(root + QStringLiteral("/a"));
        a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
        a.create();
        QVERIFY(a.start());
        a.plugin->setSharedFiles(lib);
        QVERIFY(QTest::qWaitFor([&] { return a.seeded.size() == 2; }, 30000));
        id = a.seeded.value(canon);
        QVERIFY(!id.isEmpty());
        QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished && !a.snap(id).paused; }, 10000));
        mx::OfflineFilesSink *sink = sinkOf(a);
        QVERIFY2(sink, "the plugin does not hear of offline files");
        QVERIFY(QDir().rename(disk, away));
        sink->setOfflineFiles(both);
        a.plugin->setSharedFiles({});
        QVERIFY(QTest::qWaitFor([&] { return a.snap(id).paused; }, 10000));
        QTest::qWait(1000);
        QVERIFY(!a.removed.contains(id));
        QVERIFY(a.be->torrents().contains(id));
        a.plugin->stop();
    }
    Node a(root + QStringLiteral("/a"));   // started while the folder is missing
    a.settings.setValue(QString(mx::keys::bt::SeedLibrary), true);
    a.create();
    mx::OfflineFilesSink *sink = sinkOf(a);
    QVERIFY(sink);
    sink->setOfflineFiles(both);
    a.plugin->setSharedFiles({});   // the library's first list leaves them out
    QVERIFY(a.start());
    QVERIFY(QTest::qWaitFor([&] { return countsOf(a).libraryArrived == 2; }, 30000));
    QTest::qWait(2000);
    QVERIFY(a.be->torrents().contains(id));
    QVERIFY(a.snap(id).paused);
    qInfo("while missing after the start: \"%s\"", qPrintable(a.snap(id).statusText));
    QVERIFY(!a.snap(id).statusText.startsWith(QStringLiteral("Checking")));   // nothing to check: its pieces are known

    // the folder is back: it seeds again, nothing is hashed, a downloader gets the file
    QVERIFY(QDir().rename(away, disk));
    sink->setOfflineFiles({});
    a.plugin->setSharedFiles(lib);
    QVERIFY2(QTest::qWaitFor([&] { return !a.snap(id).paused && a.snap(id).finished; }, 30000), qPrintable(a.snap(id).statusText));
    QCOMPARE(countsOf(a).seedHashes, 0);
    QCOMPARE(a.snap(id).have.count(true), a.snap(id).have.size());
    Node b(root + QStringLiteral("/b"));
    b.create();
    QVERIFY(b.start());
    QVERIFY(metadataMs(b, a, id, root + QStringLiteral("/dl")) >= 0);
    QVERIFY2(QTest::qWaitFor([&] { return b.snap(id).finished; }, 30000), qPrintable(a.snap(id).statusText + QStringLiteral(" / ") + b.snap(id).statusText));

    // no longer shared (and not offline): it goes, as before
    a.plugin->setSharedFiles(lib.mid(1));
    QVERIFY(QTest::qWaitFor([&] { return a.removed.contains(id); }, 10000));
}

#include "tst_bt_library.moc"

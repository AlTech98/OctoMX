// SPDX-License-Identifier: GPL-3.0-or-later
// [del-611] A finished torrent whose folder lies below <incomplete>/Streams (here Streams/d0123456789abcdef, a name of the
// form of a stream cache, without OctoMX's note), shared, its row removed with the files kept: it goes on without its row
// (seed-611, TorrentSnapshot::noRow). The clean-up of the stream caches at the next start must leave it and its files
// alone: before 6.11 it took it for a stream's torrent and libtorrent deleted both files. The reviewer's proof
// (rev2-611 tst_rev2streamrow.cpp), taken over as it was. With the real libtorrent, offline on 127.0.0.1: node A seeds.
// keptStreamCompletesInItsCache: a stream kept as a download whose torrent cannot leave its cache folder (another torrent
// has a file of that name in the incoming folder) completes there; the folder is no stream cache from then on.
#include <QtTest/QTest>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>

#include "bt_node.h"
#include "bt_plugin.h"
#include "stream_support.h"
#include "core/engine/own_note.h"

using namespace mx;
using namespace mx::stest;

namespace {

constexpr qint64 MiB = 1024 * 1024;

// the files of the folder `root` in the order given: lt::add_files takes the order the file system
// lists them in, which is not the same on every system (and the test names a file by its index)
QByteArray makeTorrent(const QString &root, int pieceSize, const QStringList &names)
{
    std::vector<lt::create_file_entry> files;
    const QString top = QFileInfo(root).fileName();
    for (const QString &n : names)
        files.emplace_back(QDir::toNativeSeparators(top + QLatin1Char('/') + n).toStdString(), QFileInfo(root + QLatin1Char('/') + n).size());
    lt::create_torrent ct(std::move(files), pieceSize, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(root).absolutePath()).toStdString());
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    return QByteArray(out.data(), int(out.size()));
}

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(data);
}

void localBt(Settings *s)
{
    namespace k = keys;
    s->setValue(QString(k::bt::Dht), false);
    s->setValue(QString(k::bt::Lsd), false);
    s->setValue(QString(k::connection::Upnp), false);
    s->setValue(QString(k::connection::NatPmp), false);
    s->setValue(QString(k::connection::Ipv6), false);
    // no adapter choice: the connection policy would restart the session once it has resolved it (the
    // core's own node; nothing is announced anywhere: no DHT, LSD, trackers, port mapping)
    s->setValue(QString(k::bt::ListenPort), 0);
    s->setValue(QString(k::bt::ExtraTrackers), QStringList());
    s->setValue(QString(k::bt::SeedRatioLimit), 0.0);
    s->setValue(QStringLiteral("bt/allowMultipleConnectionsPerIp"), true);
}
} // namespace
class TstStreamRowless : public QObject {
    Q_OBJECT
private slots:
    void rowlessBelowStreams();
    void keptStreamCompletesInItsCache();
};

void TstStreamRowless::rowlessBelowStreams()
{
    StreamEnv env(QStringLiteral("streamrowless"));
    const QByteArray f0 = randomBytes(2 * MiB + 1111, 400), f1 = randomBytes(3 * MiB + 2222, 401);
    const QString folder = env.root + QStringLiteral("/seed/Sample Pack");
    writeFile(folder + QStringLiteral("/one.bin"), f0);
    writeFile(folder + QStringLiteral("/two.bin"), f1);
    const QByteArray torrent = makeTorrent(folder, 256 * 1024, {QStringLiteral("one.bin"), QStringLiteral("two.bin")});
    writeFile(env.root + QStringLiteral("/pack.torrent"), torrent);
    etest::BtNode a(env.root + QStringLiteral("/nodeA"), true);
    QVERIFY(a.start());
    QString err;
    const QString tid = a.be->addTorrent(QString(), torrent, env.root + QStringLiteral("/seed"), false, {}, &err);
    QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 60000));
    env.configure = [](Settings *s) { localBt(s); };
    NetworkPlugin *bt = createBitTorrentPlugin();
    auto *btBe = dynamic_cast<TorrentBackend *>(bt);
    auto *btCtl = dynamic_cast<BitTorrentControl *>(bt);
    env.up({bt});
    const QString cache = QDir(env.core->engine()->streamCacheRoot()).filePath(QStringLiteral("d0123456789abcdef"));
    // its data is there already (as a finished download would have it): no peer needed
    writeFile(cache + QStringLiteral("/Sample Pack/one.bin"), f0);
    writeFile(cache + QStringLiteral("/Sample Pack/two.bin"), f1);
    env.core->library()->addFolder(cache, true);   // the user shares that folder (or a folder above it)
    DownloadRequest r;
    r.uri = env.root + QStringLiteral("/pack.torrent");
    r.saveDir = cache;
    r.wantedFiles = {0, 1};
    const QString id = env.core->engine()->download(r);
    int tick = 0;
    QVERIFY(QTest::qWaitFor([&] {
        if (tick++ % 100 == 0 && !btBe->snapshot(tid).id.isEmpty()) {
            btCtl->addPeer(tid, a.endpoint());
            const TorrentSnapshot sn = btBe->snapshot(tid);
            qInfo() << "row" << env.core->engine()->downloads().value(0).statusText << "torrent" << sn.statusText << sn.paused << sn.peers << sn.seeds;
        }
        return btBe->snapshot(tid).finished;
    }, 120000));
    const QString p0 = cache + QStringLiteral("/Sample Pack/one.bin"), p1 = cache + QStringLiteral("/Sample Pack/two.bin");
    QVERIFY(QTest::qWaitFor([&] {
        int n = 0;
        for (const SharedFile &f : env.core->library()->files())
            if (f.path == p0 || f.path == p1) ++n;
        return n == 2;
    }, 60000));
    QTest::qWait(2000);
    env.core->engine()->removeDownload(id, FileRemoval::Keep);
    qInfo() << "after Remove: in the session" << btBe->torrents().contains(tid) << "noRow" << btBe->snapshot(tid).noRow;
    QTest::qWait(1500);
    env.down();
    QVERIFY(QFileInfo::exists(p0) && QFileInfo::exists(p1));
    NetworkPlugin *bt2 = createBitTorrentPlugin();
    auto *be2 = dynamic_cast<TorrentBackend *>(bt2);
    env.up({bt2});
    qInfo() << "after a restart: rows" << env.core->engine()->downloads().size() << "in the session" << be2->torrents().contains(tid)
            << "noRow" << be2->snapshot(tid).noRow;
    QTest::qWait(20000);   // the clean-up at the start and its second pass after 15 s
    qInfo() << "20 s later: in the session" << be2->torrents().contains(tid) << "files there" << QFileInfo::exists(p0) << QFileInfo::exists(p1);
    QVERIFY2(QFileInfo::exists(p0) && QFileInfo::exists(p1), "the files of the torrent without its row were deleted by the stream clean-up");
}

void TstStreamRowless::keptStreamCompletesInItsCache()
{
    StreamEnv env(QStringLiteral("streamkept"));
    const QByteArray f0 = randomBytes(2 * MiB + 1111, 410), f1 = randomBytes(3 * MiB + 2222, 411), other = randomBytes(MiB + 333, 412);
    const QString folder = env.root + QStringLiteral("/seed/Sample Pack");
    writeFile(folder + QStringLiteral("/one.mkv"), f0);
    writeFile(folder + QStringLiteral("/two.mp4"), f1);
    const QByteArray torrent = makeTorrent(folder, 256 * 1024, {QStringLiteral("one.mkv"), QStringLiteral("two.mp4")});
    // another torrent with a file of the same name, seeded from the incoming folder (no row of the core)
    writeFile(env.root + QStringLiteral("/other/Sample Pack/one.mkv"), other);
    const QByteArray torrent2 = makeTorrent(env.root + QStringLiteral("/other/Sample Pack"), 256 * 1024, {QStringLiteral("one.mkv")});
    writeFile(env.root + QStringLiteral("/incoming/Sample Pack/one.mkv"), other);
    etest::BtNode a(env.root + QStringLiteral("/nodeA"), true);
    QVERIFY(a.start());
    QString err;
    const QString tid = a.be->addTorrent(QString(), torrent, env.root + QStringLiteral("/seed"), false, {}, &err);
    QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 60000));
    TestPlugin *search = env.addPlugin(Net::Web, 0);
    SearchHit hit;
    hit.fileName = QStringLiteral("Sample Pack");
    hit.size = f0.size() + f1.size();
    hit.isBundle = true;
    hit.hashes.btih = QByteArray::fromHex(tid.toLatin1());
    SearchSource src;
    src.net = Net::BitTorrent;
    src.uri = QStringLiteral("magnet:?xt=urn:btih:%1&dn=Sample+Pack").arg(tid);
    hit.sources << src;
    hit.files = {BundleFile{QStringLiteral("Sample Pack/one.mkv"), f0.size(), 0}, BundleFile{QStringLiteral("Sample Pack/two.mp4"), f1.size(), 1}};
    search->cannedHits << hit;
    env.configure = [](Settings *s) {
        localBt(s);
        s->setValue(QString(keys::api::KeepStreams), true);   // a stream stopped through the API is kept as a download
    };
    NetworkPlugin *bt = createBitTorrentPlugin();
    auto *btBe = dynamic_cast<TorrentBackend *>(bt);
    auto *btCtl = dynamic_cast<BitTorrentControl *>(bt);
    env.up({bt});
    QVERIFY(QTest::qWaitFor([&] { return bt->status().listenPort > 0; }, 10000));
    {   // the connection policy may restart the session once after the start (see tst_stream_bt)
        const int firstPort = bt->status().listenPort;
        (void)QTest::qWaitFor([&] { const int p = bt->status().listenPort; return p > 0 && p != firstPort; }, 5000);
        QVERIFY(QTest::qWaitFor([&] { return bt->status().listenPort > 0; }, 10000));
    }
    const QString tid2 = btBe->addTorrent(QString(), torrent2, env.root + QStringLiteral("/incoming"), false, {}, &err);
    QVERIFY2(!tid2.isEmpty(), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return btBe->snapshot(tid2).finished; }, 30000));
    int status = 0;
    const QJsonObject so = env.streamOf(QStringLiteral("sample"), QStringLiteral("Sample Pack"), 1, false, &status);
    QCOMPARE(status, 201);
    QVERIFY(QTest::qWaitFor([&] { return btBe->torrents().contains(tid) && !btBe->snapshot(tid).savePath.isEmpty(); }, 10000));
    const QString cache = QDir::cleanPath(btBe->snapshot(tid).savePath);
    QVERIFY2(cache.startsWith(env.root + QStringLiteral("/incomplete/Streams/d")), qPrintable(cache));
    QCOMPARE(engine::ownnote::read(cache).kind, engine::ownnote::kindStream());
    // its file list first (without it the move is not refused: the names are decided where it is then)
    int hint = 0;
    QVERIFY(QTest::qWaitFor([&] {
        if (hint++ % 100 == 0 && btBe->snapshot(tid).peers + btBe->snapshot(tid).seeds == 0) btCtl->addPeer(tid, a.endpoint());
        const TorrentSnapshot sn = btBe->snapshot(tid);
        return sn.hasMetadata && sn.files.size() == 2;
    }, 60000));
    QTest::qWait(1000);   // (its names decided in its cache)
    // kept: the torrent cannot move to the incoming folder (one.mkv is the other torrent's there)
    QCOMPARE(env.api("DELETE", "/api/v1/streams/" + so.value(QStringLiteral("id")).toString().toLatin1()).status, 200);
    QVERIFY(QTest::qWaitFor([&] { return engine::ownnote::read(cache).kind == engine::ownnote::kindKept(); }, 5000));
    QCOMPARE(env.core->engine()->downloads().size(), 1);
    const QString id = env.core->engine()->downloads().value(0).id;
    int tick = 0;
    QVERIFY(QTest::qWaitFor([&] {
        if (tick++ % 100 == 0 && btBe->snapshot(tid).peers + btBe->snapshot(tid).seeds == 0) btCtl->addPeer(tid, a.endpoint());
        engine::Download *d = env.core->engine()->downloadObject(id);
        return d && d->isFinished();
    }, 120000));
    QCOMPARE(QDir::cleanPath(btBe->snapshot(tid).savePath), cache);   // it completed in the folder that was its cache
    const QString p0 = cache + QStringLiteral("/Sample Pack/one.mkv"), p1 = cache + QStringLiteral("/Sample Pack/two.mp4");
    QVERIFY(QFileInfo::exists(p1));   // the stream's file; one.mkv was never wanted (libtorrent may have begun it)
    const bool begun = QFileInfo::exists(p0);
    for (const SharedFile &f : env.core->library()->files())   // not shared: only the folder's own judgement keeps it
        QVERIFY2(!f.path.startsWith(cache + QLatin1Char('/')), qPrintable(f.path));
    // the row removed with its files kept, and its torrent and the other one out of the session
    env.core->engine()->removeDownload(id, FileRemoval::Keep);
    QTest::qWait(1500);
    for (const QString &t : {tid, tid2})
        if (btBe->torrents().contains(t)) btBe->removeTorrent(t, false);
    QVERIFY(QTest::qWaitFor([&] { return !btBe->torrents().contains(tid) && !btBe->torrents().contains(tid2); }, 10000));
    env.down();
    QVERIFY(QFileInfo::exists(p1) && QFileInfo::exists(p0) == begun);
    NetworkPlugin *bt2 = createBitTorrentPlugin();
    env.up({bt2});
    QTest::qWait(20000);   // the clean-up at the start and its second pass after 15 s
    QVERIFY2(QFileInfo::exists(p1) && QFileInfo::exists(p0) == begun, "the files of a kept stream were deleted by the stream clean-up");
    QFile c1(p1);
    QVERIFY(c1.open(QIODevice::ReadOnly));
    QVERIFY(c1.readAll() == f1);
    QCOMPARE(engine::ownnote::read(cache).kind, engine::ownnote::kindKept());
}

QTEST_MAIN(TstStreamRowless)
#include "tst_stream_rowless.moc"

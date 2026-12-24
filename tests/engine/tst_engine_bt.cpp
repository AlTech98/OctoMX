// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine: integration with the REAL BitTorrent plugin (libtorrent), offline on 127.0.0.1:
// node A seeds a file; the engine (node B) downloads the same torrent from A AND from a fake HTTP
// mirror at the same time; pieces from the mirror go through reservePieces + injectPiece.
#include <QtCore/QElapsedTimer>
#include <QtTest/QTest>

#include "bt_plugin.h"
#include "core/engine/download.h"
#include "core/library.h"
#include "engine_env.h"
#include "mxhash/ed2k.h"
#include "mx/download_order.h"
#include "mx/trash.h"

using namespace mx;
using namespace mx::etest;

namespace {
struct BtNode {
    SimpleSettings settings;
    std::unique_ptr<NetworkPlugin> plugin;
    TorrentBackend *be = nullptr;
    BitTorrentControl *ctl = nullptr;
    BitTorrentEvents *ev = nullptr;
    QString profile;

    explicit BtNode(const QString &prof, bool limitLan = false) : profile(prof)
    {
        namespace k = keys;
        settings.setValue(QString(k::bt::Dht), false);
        settings.setValue(QString(k::bt::Lsd), false);
        settings.setValue(QString(k::connection::Upnp), false);
        settings.setValue(QString(k::connection::NatPmp), false);
        settings.setValue(QString(k::connection::Ipv6), false);
        settings.setValue(QString(k::connection::BindInterface), QStringLiteral("127.0.0.1"));
        settings.setValue(QString(k::bt::ListenPort), 0);
        settings.setValue(QString(k::bt::ExtraTrackers), QStringList());
        settings.setValue(QString(k::bt::SeedRatioLimit), 0.0);
        settings.setValue(QString(k::bandwidth::LimitLan), limitLan);
        settings.setValue(QStringLiteral("bt/allowMultipleConnectionsPerIp"), true);
        plugin.reset(createBitTorrentPlugin());
        be = dynamic_cast<TorrentBackend *>(plugin.get());
        ctl = dynamic_cast<BitTorrentControl *>(plugin.get());
        ev = qobject_cast<BitTorrentEvents *>(be->torrentEvents());
        PluginContext ctx;
        ctx.settings = &settings;
        ctx.profileDir = profile;
        ctx.dataDir = profile + QStringLiteral("/bt");
        ctx.clientName = QStringLiteral("OctoMX");
        ctx.clientVersion = QStringLiteral(MX_VERSION_STRING);
        plugin->init(ctx);
    }
    bool start()
    {
        plugin->start();
        return QTest::qWaitFor([this] { return plugin->status().listenPort > 0; }, 10000);
    }
    QString endpoint() const { return QStringLiteral("127.0.0.1:%1").arg(plugin->status().listenPort); }
};

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(data);
}

// [trk-1] the tracker list as Edit Trackers shows it
QStringList trackersOf(Env &env, const QString &id)
{
    QSignalSpy spy(env.engine.get(), &TransferService::downloadTrackers);
    env.engine->requestTrackers(id);
    // [rare-604] a wait for the answer, as ask() in tst_bt_trackers: the worker answers after the synced writes before it
    // (each up to 1.5 s on a busy machine; with every sync made 500 ms long, 10 s were not enough)
    if (!QTest::qWaitFor([&] { return !spy.isEmpty(); }, 60000)) return {QStringLiteral("no answer")};
    QStringList out;
    for (const Tracker &t : spy.last().at(1).value<TorrentTrackers>().list) out << t.url;
    return out;
}
} // namespace

class TstEngineBt : public QObject {
    Q_OBJECT
private slots:
    void btPlusHttpMirror();
    void httpOnlyInjection();
    void uploadedEverAndInThisSession();
    void promotionWithRealLibtorrent();
    void promotedFileStaysBusy();   // [mine-612]
    void moveTorrentStorage();   // [engine-3]
    void sequentialWithRealLibtorrent();   // [dl-1]
    void firstLastWithRealLibtorrent();    // [dl-1]
    void removeKeepResumeAndDelete();      // [ui-j]
    void verifyAndRestartWithRealLibtorrent();   // [ver-1]
    void editedTrackers();                       // [trk-1]
    void repairOfASharedTorrent();               // [iss-47] round 2

private:
    void run(bool withPeer);
    void order(bool sequential);
};

void TstEngineBt::run(bool withPeer)
{
    const QString name = withPeer ? QStringLiteral("bt-mixed") : QStringLiteral("bt-inject");
    Env env(name);
    const QByteArray data = randomBytes(24 * 1024 * 1024 + 4321, withPeer ? 51 : 52);
    const QString src = env.root + QStringLiteral("/seed/payload.bin");
    writeFile(src, data);

    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QSignalSpy ready(a.ev, &BitTorrentEvents::seedReady);
    QString err;
    QVERIFY2(a.be->seedLocalFile(src, &err), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return !ready.isEmpty(); }, 60000));
    const QString tid = ready.first().at(1).toString();
    const QString torrentFile = env.root + QStringLiteral("/nodeA/bt/torrents/") + tid + QStringLiteral(".torrent");
    QVERIFY2(QTest::qWaitFor([&] { return QFile::exists(torrentFile) && QFileInfo(torrentFile).size() > 0; }, 10000), qPrintable(torrentFile));

    BtNode b(env.root + QStringLiteral("/nodeB"), /*limitLan*/ true);
    QVERIFY(b.start());
    if (withPeer) b.ctl->setRateLimits(1536 * 1024, 0);   // slow BitTorrent peer, so the mirror matters
    auto *http = env.addPlugin(Net::Http, NetworkPlugin::CanFetchRanges);
    SourceConfig mirror;
    mirror.data = data;
    mirror.bytesPerSec = withPeer ? (2 << 20) : (16 << 20);
    mirror.maxPending = 4;
    mirror.pref = 256 * 1024;
    const SearchSource ms = http->addSource(QStringLiteral("https://mirror.example/payload.bin"), mirror);
    env.engineUp(b.be, b.plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};   // before the nodes go away

    DownloadRequest r;
    r.uri = torrentFile;
    r.sources = {ms};
    const QString id = env.engine->download(r);
    QVERIFY(!id.isEmpty());
    if (withPeer) {
        QVERIFY(QTest::qWaitFor([&] { return !b.be->snapshot(tid).id.isEmpty(); }, 10000));
        b.ctl->addPeer(tid, a.endpoint());
    }
    QVERIFY2(env.waitDone(id, 180000), qPrintable(env.info(id).statusText));
    const QVariantMap dbg = env.engine->debugInfo(id);
    const TorrentSnapshot s = b.be->snapshot(tid);
    const int injected = dbg.value(QStringLiteral("injectedPieces")).toInt();
    qInfo("%s: %d pieces of %d bytes; injected from HTTP: %d pieces (%lld bytes); from BitTorrent: %d pieces; preverify failures %d",
          qPrintable(name), s.numPieces, s.pieceLength, injected, dbg.value(QStringLiteral("injectedBytes")).toLongLong(),
          s.numPieces - injected, dbg.value(QStringLiteral("piecePreverifyFailures")).toInt());
    QCOMPARE(readFile(env.info(id).savePath), data);
    // [up-615] C1: the last write of the torrent's file against the completion the record keeps (a library file written
    // later than the completion plus Download::kCompletedSlackSec is not taken as the torrent's)
    const QDateTime completed = env.engine->downloadObject(id)->record().completed;
    const QDateTime written = QFileInfo(env.info(id).savePath).lastModified();
    qInfo("%s: the file was last written %lld ms after the completion", qPrintable(name), static_cast<long long>(completed.msecsTo(written)));
    QVERIFY(completed.isValid() && written <= completed.addSecs(engine::Download::kCompletedSlackSec));
    QVERIFY(injected > 0);
    if (withPeer) {
        QVERIFY2(injected < s.numPieces, "nothing came from the BitTorrent peer");
        QVERIFY(a.be->snapshot(tid).uploadedBytes > 0);
    } else {
        QCOMPARE(injected, s.numPieces);
    }
}

void TstEngineBt::btPlusHttpMirror() { run(true); }
// [ui-l] what a torrent uploaded: ever (kept over a restart) and since the program started
void TstEngineBt::uploadedEverAndInThisSession()
{
    Env env(QStringLiteral("bt-uploaded"));
    const QByteArray data = randomBytes(3 * 1024 * 1024, 77);
    const QString src = env.root + QStringLiteral("/seed/up.bin");
    writeFile(src, data);
    QString tid;
    qint64 sent = 0;
    {
        BtNode a(env.root + QStringLiteral("/nodeA")), b(env.root + QStringLiteral("/nodeB"));
        QVERIFY(a.start() && b.start());
        QSignalSpy ready(a.ev, &BitTorrentEvents::seedReady);
        QString err;
        QVERIFY2(a.be->seedLocalFile(src, &err), qPrintable(err));
        QVERIFY(QTest::qWaitFor([&] { return !ready.isEmpty(); }, 60000));
        tid = ready.first().at(1).toString();
        QCOMPARE(a.be->snapshot(tid).uploadedBytes, qint64(0));
        QCOMPARE(b.be->addTorrent(QStringLiteral("magnet:?xt=urn:btih:") + tid, {}, env.root + QStringLiteral("/got"), false, {}, &err), tid);
        b.ctl->addPeer(tid, a.endpoint());
        QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).finished; }, 60000));
        QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).uploadedBytes >= data.size(); }, 10000));
        QTest::qWait(1500);   // the last status
        sent = a.be->snapshot(tid).uploadedBytes;
        QCOMPARE(a.be->snapshot(tid).uploadedSession, sent);
        a.plugin->stop();
        b.plugin->stop();
    }
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(QTest::qWaitFor([&] { return a.be->torrents().contains(tid); }, 10000));
    QCOMPARE(a.be->snapshot(tid).uploadedBytes, sent);   // before the network is even started
    QVERIFY(a.start());
    QTest::qWait(2500);
    QCOMPARE(a.be->snapshot(tid).uploadedBytes, sent);
    QCOMPARE(a.be->snapshot(tid).uploadedSession, qint64(0));
}

void TstEngineBt::httpOnlyInjection() { run(false); }

// part-file download (eD2k-like source + part hashes) learns the btih from a hash-link plugin
// mid-way, promotes itself to a real libtorrent torrent and finishes from the BT peer
void TstEngineBt::promotionWithRealLibtorrent()
{
    constexpr qint64 P = hash::Ed2kHasher::PartSize;
    Env env(QStringLiteral("bt-promote"));
    const QByteArray data = randomBytes(3 * P + 777, 53);
    const QString src = env.root + QStringLiteral("/seed/promo.bin");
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
    c.stallAfterBytes = true;            // goes silent after the first part: the BT peer must finish
    c.stallAt = P + 2 * 1024 * 1024;
    const SearchSource s = ed->addSource(QStringLiteral("ed2k://promo"), c, QStringLiteral("30.0.0.1:4662"));
    env.engineUp(b.be, b.plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};

    DownloadRequest r;
    r.name = QStringLiteral("promo.bin");
    r.size = data.size();
    r.hashes = hashesOf(data, 2);
    r.sources = {s};
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return env.info(id).done >= P; }, 30000));
    QCOMPARE(env.engine->debugInfo(id).value(QStringLiteral("store")).toString(), QStringLiteral("part"));
    const qint64 verifiedBefore = env.info(id).done;
    // the hash-link registry tells us the torrent of this file (a hint: checked against a piece)
    FileHashes all = r.hashes;
    all.btih = QByteArray::fromHex(tid.toLatin1());
    links->emitHashLinks(r.hashes, all, data.size());
    QVERIFY(QTest::qWaitFor([&] { return b.be->torrents().contains(tid); }, 10000));
    // [trk-1] the torrent among the sources of a download from several networks has trackers to edit
    const QString tracker = QStringLiteral("udp://127.0.0.1:9/mine");
    QVERIFY(env.engine->canEditTrackers(id));
    QVERIFY(env.engine->editTrackers(id, trackerEdit({}, {Tracker(tracker)})));
    b.ctl->addPeer(tid, a.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return env.engine->debugInfo(id).value(QStringLiteral("store")).toString() == QLatin1String("torrent"); }, 30000));
    {   // [own-612] the file the promotion moved there is the download's own: a delete takes it, nothing is kept
        const DownloadDiskInfo di = env.engine->diskInfo(id);
        QVERIFY2(di.kept.isEmpty(), qPrintable(di.kept.join(QLatin1Char('|')) + QStringLiteral(" / ") + di.keptWhy));
        QVERIFY2(di.paths.contains(env.info(id).savePath), qPrintable(di.paths.join(QLatin1Char('|')) + QStringLiteral(" / ") + env.info(id).savePath));
    }
    QVERIFY2(env.waitDone(id, 120000), qPrintable(env.info(id).statusText));
    {
        const DownloadDiskInfo di = env.engine->diskInfo(id);
        QVERIFY2(di.kept.isEmpty() && di.paths.contains(env.info(id).savePath), qPrintable(di.paths.join(QLatin1Char('|'))));
    }
    {
        const QByteArray got = readFile(env.info(id).savePath);
        qint64 diff = -1;
        for (qint64 i = 0; i < qMin(got.size(), data.size()); ++i)
            if (got.at(i) != data.at(i)) { diff = i; break; }
        QVERIFY2(got == data, qPrintable(QStringLiteral("%1 of %2 bytes, first difference at %3").arg(got.size()).arg(data.size()).arg(diff)));
    }
    QTest::qWait(1500);
    const qint64 fromPeer = a.be->snapshot(tid).uploadedBytes;
    const int L = b.be->snapshot(tid).pieceLength;
    qInfo("promoted after %lld verified bytes; BT peer uploaded %lld of %lld bytes; injected %d pieces",
          verifiedBefore, fromPeer, qint64(data.size()), env.engine->debugInfo(id).value(QStringLiteral("injectedPieces")).toInt());
    QVERIFY2(fromPeer > 0, "nothing came from the BitTorrent peer");
    QVERIFY2(fromPeer <= data.size() - verifiedBefore + 4LL * L, "verified data was downloaded again");
    QVERIFY(QFileInfo(env.info(id).savePath).absolutePath() == QFileInfo(env.root + QStringLiteral("/incoming/x")).absolutePath());
    QCOMPARE(trackersOf(env, id), QStringList{tracker});   // [trk-1]
}

// [mine-612] (the review's row) a download of another network promoted to a torrent writes its file in the shared
// incoming folder through libtorrent. Until it completes, the library must not read or offer that file (busy): the
// download was armed for a look at its folder when it was added (every new download is) and never looked, the
// promotion added its torrent itself. A minute of the library's rescan is 6 s here (it finds the file without a push)
void TstEngineBt::promotedFileStaysBusy()
{
    constexpr qint64 P = hash::Ed2kHasher::PartSize;
    const QByteArray minuteWas = qgetenv("MX_TEST_MINUTE_MS");
    qputenv("MX_TEST_MINUTE_MS", "6000");
    struct Minute { QByteArray was; ~Minute() { if (was.isEmpty()) qunsetenv("MX_TEST_MINUTE_MS"); else qputenv("MX_TEST_MINUTE_MS", was); } } minute{minuteWas};
    Env env(QStringLiteral("bt-mine-promote"), true);
    env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
    const QByteArray data = randomBytes(3 * P + 777, 59);
    const QString src = env.root + QStringLiteral("/seed/promo.bin");
    writeFile(src, data);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QSignalSpy ready(a.ev, &BitTorrentEvents::seedReady);
    QString err;
    QVERIFY2(a.be->seedLocalFile(src, &err), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return !ready.isEmpty(); }, 60000));
    const QString tid = ready.first().at(1).toString();
    BtNode b(env.root + QStringLiteral("/nodeB"), true);
    QVERIFY(b.start());
    b.ctl->setRateLimits(1024 * 1024, 0);   // the torrent part takes a while
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    auto *links = env.addPlugin(Net::Overlay, NetworkPlugin::CanHashLinks);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig c;
    c.data = data;
    c.bytesPerSec = 3 << 20;
    c.stallAfterBytes = true;
    c.stallAt = P + 2 * 1024 * 1024;
    const SearchSource s = ed->addSource(QStringLiteral("ed2k://promo"), c, QStringLiteral("30.0.0.1:4662"));
    env.engineUp(b.be, b.plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
    DownloadRequest r;
    r.name = QStringLiteral("promo.bin");
    r.size = data.size();
    r.hashes = hashesOf(data, 2);
    r.sources = {s};
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return env.info(id).done >= P; }, 30000));
    FileHashes all = r.hashes;
    all.btih = QByteArray::fromHex(tid.toLatin1());
    links->emitHashLinks(r.hashes, all, data.size());
    QVERIFY(QTest::qWaitFor([&] { return b.be->torrents().contains(tid); }, 10000));
    b.ctl->addPeer(tid, a.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return env.engine->debugInfo(id).value(QStringLiteral("store")).toString() == QLatin1String("torrent"); }, 30000));
    Library *lib = env.library.get();
    QString notBusyAt, sharedAt, hashedAt;
    QSignalSpy hashed(lib, &Library::fileHashed);
    QElapsedTimer clock;
    clock.start();
    const QString target = QFileInfo(env.info(id).savePath).absoluteFilePath();
    qInfo("promoted: the torrent writes %s; armed: %s", qPrintable(target),
          qPrintable(env.engine->debugInfo(id).value(QStringLiteral("exist")).toString()));
    // the seed goes away in the middle: the file stays as it is, incomplete (a torrent without peers for a while)
    QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).totalDone > 2 * P; }, 60000));
    a.be->removeTorrent(tid, false);
    qInfo("the seed left at %lld of %lld bytes", b.be->snapshot(tid).totalDone, qint64(data.size()));
    while (env.info(id).state != TransferState::Completed && clock.elapsed() < 40000) {
        const qint64 done = b.be->snapshot(tid).totalDone;
        if (done < data.size()) {
            if (notBusyAt.isEmpty() && QFileInfo::exists(target) && !lib->isBusy(target))
                notBusyAt = QStringLiteral("%1 ms (%2 of %3 bytes)").arg(clock.elapsed()).arg(done).arg(data.size());
            for (const SharedFile &sf : lib->sharedFiles())
                if (sharedAt.isEmpty() && QFileInfo(sf.path).absoluteFilePath() == target)
                    sharedAt = QStringLiteral("%1 ms (%2 of %3 bytes)").arg(clock.elapsed()).arg(done).arg(data.size());
            for (const QList<QVariant> &h : std::as_const(hashed))
                if (hashedAt.isEmpty() && QFileInfo(h.at(0).value<SharedFile>().path).absoluteFilePath() == target)
                    hashedAt = QStringLiteral("%1 ms (%2 of %3 bytes)").arg(clock.elapsed()).arg(done).arg(data.size());
        }
        QTest::qWait(20);
    }
    qInfo("the incomplete promoted file: not busy at %s; shared at %s; hashed at %s", qPrintable(notBusyAt), qPrintable(sharedAt), qPrintable(hashedAt));
    qInfo("at the end of the look: %s, %lld of %lld bytes", qPrintable(env.info(id).statusText), b.be->snapshot(tid).totalDone, qint64(data.size()));
    QVERIFY2(notBusyAt.isEmpty(), qPrintable(QStringLiteral("the promoted file was not busy while the torrent wrote it: ") + notBusyAt));
    QVERIFY2(sharedAt.isEmpty(), qPrintable(QStringLiteral("the incomplete promoted file was shared: ") + sharedAt));
}

// [engine-3] TransferService::setDownloadTarget on a running torrent: libtorrent move_storage with a
// real session. A target that already holds a file of that name is refused by libtorrent (nothing
// overwritten, the download carries on where it was); a free target moves the data mid-download
// and the torrent completes there.
void TstEngineBt::moveTorrentStorage()
{
    Env env(QStringLiteral("bt-move"));
    const QByteArray data = randomBytes(12 * 1024 * 1024 + 99, 54);
    const QString src = env.root + QStringLiteral("/seed/move.bin");
    writeFile(src, data);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QSignalSpy ready(a.ev, &BitTorrentEvents::seedReady);
    QString err;
    QVERIFY2(a.be->seedLocalFile(src, &err), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return !ready.isEmpty(); }, 60000));
    const QString tid = ready.first().at(1).toString();
    const QString torrentFile = env.root + QStringLiteral("/nodeA/bt/torrents/") + tid + QStringLiteral(".torrent");
    QVERIFY(QTest::qWaitFor([&] { return QFile::exists(torrentFile) && QFileInfo(torrentFile).size() > 0; }, 10000));

    BtNode b(env.root + QStringLiteral("/nodeB"), /*limitLan*/ true);
    QVERIFY(b.start());
    b.ctl->setRateLimits(1024 * 1024, 0);   // ~12 s: time to move in the middle
    env.engineUp(b.be, b.plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
    QSignalSpy moved(b.ev, &TorrentEvents::torrentStorageMoved);
    DownloadRequest r;
    r.uri = torrentFile;
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !b.be->snapshot(tid).id.isEmpty(); }, 10000));
    b.ctl->addPeer(tid, a.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).totalDone > 2 * 1024 * 1024; }, 30000));

    // 1) the target already has a "move.bin": refused, nothing overwritten
    const QString busy = env.root + QStringLiteral("/busy");
    writeFile(busy + QStringLiteral("/move.bin"), QByteArrayLiteral("keep me"));
    QVERIFY(env.engine->setDownloadTarget(id, busy, QString()));
    QVERIFY(QTest::qWaitFor([&] { return moved.count() == 1; }, 20000));
    QCOMPARE(moved.first().at(2).toBool(), false);
    QCOMPARE(readFile(busy + QStringLiteral("/move.bin")), QByteArrayLiteral("keep me"));
    const QVariantMap d1 = env.engine->debugInfo(id);
    qInfo("refused move: %s", qPrintable(d1.value(QStringLiteral("moveError")).toString()));
    QVERIFY(!d1.value(QStringLiteral("moveError")).toString().isEmpty());
    // a torrent keeps its own file names
    QVERIFY(!env.engine->setDownloadTarget(id, busy, QStringLiteral("other-name.bin")));

    // 2) a free target, mid-download
    const qint64 doneAtMove = b.be->snapshot(tid).totalDone;
    const QString target = env.root + QStringLiteral("/moved here");
    QVERIFY(env.engine->setDownloadTarget(id, target, QString()));
    QVERIFY(QTest::qWaitFor([&] { return moved.count() == 2; }, 30000));
    QCOMPARE(moved.at(1).at(2).toBool(), true);
    QCOMPARE(QDir::cleanPath(moved.at(1).at(1).toString()), QDir::cleanPath(target));
    QCOMPARE(QDir::cleanPath(env.engine->debugInfo(id).value(QStringLiteral("saveDir")).toString()), QDir::cleanPath(target));
    QVERIFY2(env.waitDone(id, 120000), qPrintable(env.info(id).statusText));
    const QString path = env.info(id).savePath;
    qInfo("moved at %lld of %lld bytes; completed at %s", doneAtMove, qint64(data.size()), qPrintable(path));
    QVERIFY(doneAtMove < data.size());
    QCOMPARE(QDir::cleanPath(QFileInfo(path).absolutePath()), QDir::cleanPath(target));
    QCOMPARE(readFile(path), data);
    QVERIFY(!QFile::exists(env.root + QStringLiteral("/incoming/move.bin")));
    QCOMPARE(b.be->snapshot(tid).savePath.isEmpty() ? target : QDir::cleanPath(b.be->snapshot(tid).savePath), QDir::cleanPath(target));
}

// [dl-1] libtorrent follows the engine's order flags: one peer seeds, node B downloads slowly; the
// engine's block map (debugInfo "heldRanges", complete pieces) shows the order
namespace {
QList<QPair<qint64, qint64>> heldRanges(DownloadEngine *e, const QString &id)
{
    QList<QPair<qint64, qint64>> out;
    for (const QVariant &v : e->debugInfo(id).value(QStringLiteral("heldRanges")).toList())
        out << qMakePair(v.toList().value(0).toLongLong(), v.toList().value(1).toLongLong());
    return out;
}
qint64 covered(const QList<QPair<qint64, qint64>> &r, qint64 s, qint64 e)
{
    qint64 n = 0;
    for (const auto &x : r) n += qMax<qint64>(0, qMin(e, x.second) - qMax(s, x.first));
    return n;
}
} // namespace

void TstEngineBt::order(bool sequential)
{
    const QString name = sequential ? QStringLiteral("bt-seq") : QStringLiteral("bt-fl");
    Env env(name);
    env.settings.setValue(QString(keys::transfers::SequentialDefault), sequential);
    env.settings.setValue(QString(keys::transfers::FirstLastDefault), !sequential);
    // [eng-1] first and last: libtorrent's whole-piece preference (whole_pieces_threshold, 20 s) makes
    // a peer that is fast enough request runs of contiguous pieces, payload rate x 20 s capped at 8 MiB,
    // and the expansion ignores priorities: a band piece near a band edge drags up to 8 MiB of its
    // neighbours along (seen: held 0 to 5.75 and 17.81 to 24 MB when both 4 MiB bands were complete).
    // With 24 MiB the middle (16 MiB) was no larger than that spill on both edges, so whether the middle
    // stayed under its bound was luck (about 1 run in 30 failed, with or without the eng-1 change).
    // 96 MiB keeps the bands at 4 MiB and makes the middle (88 MiB) 5.5 times the largest spill.
    const qint64 size = (sequential ? 24 : 96) * 1024 * 1024;
    const QByteArray data = randomBytes(size, sequential ? 61 : 62);
    const QString src = env.root + QStringLiteral("/seed/clip.mkv");
    writeFile(src, data);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QSignalSpy ready(a.ev, &BitTorrentEvents::seedReady);
    QString err;
    QVERIFY2(a.be->seedLocalFile(src, &err), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return !ready.isEmpty(); }, 60000));
    const QString tid = ready.first().at(1).toString();
    const QString torrentFile = env.root + QStringLiteral("/nodeA/bt/torrents/") + tid + QStringLiteral(".torrent");
    QVERIFY(QTest::qWaitFor([&] { return QFile::exists(torrentFile) && QFileInfo(torrentFile).size() > 0; }, 10000));
    BtNode b(env.root + QStringLiteral("/nodeB"), /*limitLan*/ true);
    QVERIFY(b.start());
    b.ctl->setRateLimits((sequential ? 1 : 2) * 1024 * 1024, 0);
    env.engineUp(b.be, b.plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
    DownloadRequest r;
    r.uri = torrentFile;
    const QString id = env.engine->download(r);
    QVERIFY(!id.isEmpty());
    QVERIFY(QTest::qWaitFor([&] { return !b.be->snapshot(tid).id.isEmpty(); }, 10000));
    b.ctl->addPeer(tid, a.endpoint());
    const qint64 band = order::headBandBytes(size);   // 4 MiB
    if (sequential) {
        QVERIFY(QTest::qWaitFor([&] { return covered(heldRanges(env.engine.get(), id), 0, size) >= 6 * 1024 * 1024; }, 60000));
        const auto h = heldRanges(env.engine.get(), id);
        const qint64 have = covered(h, 0, size);
        const qint64 L = b.be->snapshot(tid).pieceLength;
        qInfo("libtorrent sequential: %lld bytes in %d ranges, first [%lld, %lld), piece %lld", have, int(h.size()),
              h.value(0).first, h.value(0).second, L);
        QCOMPARE(h.value(0).first, qint64(0));
        // complete pieces form a prefix, up to the pieces libtorrent has in flight. [net-3] The seed's upload
        // slots count peers of this computer now (LAN peers used to be unchoked at once): until the seed's
        // first unchoke round the downloader is choked and may fetch its "allowed fast" pieces (BEP 6, a
        // fixed set chosen by address, anywhere in the file). So: what lies outside the prefix stays small
        QString ranges;
        for (const auto &x : h) ranges += QStringLiteral(" [%1, %2)").arg(x.first).arg(x.second);
        QVERIFY2(have - h.first().second <= 24 * L, qPrintable(QStringLiteral("too much outside the prefix:") + ranges));
    } else {
        // [eng-1] when the order reached libtorrent (bytes already there) and when the bands were done
        QElapsedTimer clock;
        clock.start();
        qint64 orderMs = -1, doneAtOrder = -1, lastSample = -1000;
        QStringList series;   // every second: head / tail / middle MB held
        QVERIFY(QTest::qWaitFor([&] {
            if (orderMs < 0 && env.engine->debugInfo(id).value(QStringLiteral("orderBackend")).toBool()) {
                orderMs = clock.elapsed();
                doneAtOrder = b.be->snapshot(tid).totalDone;
            }
            const auto h = heldRanges(env.engine.get(), id);
            if (clock.elapsed() - lastSample >= 1000) {
                lastSample = clock.elapsed();
                series << QStringLiteral("%1s %2/%3/%4").arg(lastSample / 1000)
                              .arg(covered(h, 0, band) / 1048576.0, 0, 'f', 1).arg(covered(h, size - band, size) / 1048576.0, 0, 'f', 1)
                              .arg(covered(h, band, size - band) / 1048576.0, 0, 'f', 1);
            }
            return covered(h, 0, band) == band && covered(h, size - band, size) == band;
        }, 60000));
        qInfo("head/tail/middle MB: %s", qPrintable(series.join(QStringLiteral("  "))));
        const auto h = heldRanges(env.engine.get(), id);
        const qint64 middle = covered(h, band, size - band);
        QStringList rs;   // where the held ranges are (MB): the spill is contiguous with the bands
        for (const auto &x : h) rs << QStringLiteral("%1-%2").arg(x.first / 1048576.0, 0, 'f', 2).arg(x.second / 1048576.0, 0, 'f', 2);
        qInfo("held ranges MB: %s", qPrintable(rs.join(QLatin1Char(' '))));
        QStringList conns;   // the connections to the seed: transport and bytes received on each
        for (const TransferSource &p : b.be->snapshot(tid).sources) conns << QStringLiteral("%1 %2").arg(p.connection).arg(p.bytes);
        qInfo("libtorrent first and last: head and tail bands complete, middle %lld of %lld bytes; order in force after %lld ms"
              " with %lld bytes done, bands complete after %lld ms; connections: %s",
              middle, size - 2 * band, orderMs, doneAtOrder, clock.elapsed(), qPrintable(conns.join(QStringLiteral(", "))));
        // libtorrent's picker honours the priorities but still fetches some other pieces (allowed-fast
        // pieces of a choking seed, partial pieces, the contiguous expansion above, at most 8 MiB per
        // picked run): the bands are complete well before the middle. Without the order the bands would
        // complete only near the end, with almost all of the middle there.
        QVERIFY2(middle <= (size - 2 * band) * 4 / 10, "the middle came before the head and tail bands");
    }
    QVERIFY(env.engine->debugInfo(id).value(QStringLiteral("orderBackend")).toBool());
    env.engine->cancel(id, true);
}

void TstEngineBt::sequentialWithRealLibtorrent() { order(true); }
void TstEngineBt::firstLastWithRealLibtorrent() { order(false); }

// [ui-j] removing a torrent download with the real libtorrent: "keep the file" leaves the data in
// the incoming folder and the same torrent continues from it (libtorrent checks what it finds);
// "delete the file" deletes the data for good ([del-611] nothing goes to the trash seam) once libtorrent let it go, and
// the resume data in the profile goes too.
void TstEngineBt::removeKeepResumeAndDelete()
{
    Env env(QStringLiteral("bt-remove"));
    const QString osRoot = env.root + QStringLiteral("/os-root");
    const QByteArray savedRoot = qgetenv("MX_OS_ROOT");
    qputenv("MX_OS_ROOT", osRoot.toUtf8());
    qunsetenv("MX_TRASH");
    struct Restore { QByteArray v; ~Restore() { if (v.isNull()) qunsetenv("MX_OS_ROOT"); else qputenv("MX_OS_ROOT", v); } } restore{savedRoot};
    QVERIFY(trash::redirected() && trash::seamDir().startsWith(env.root));
    const QByteArray data = randomBytes(24 * 1024 * 1024 + 77, 61), data2 = randomBytes(6 * 1024 * 1024 + 5, 62);
    writeFile(env.root + QStringLiteral("/seed/keep.bin"), data);
    writeFile(env.root + QStringLiteral("/seed/gone.bin"), data2);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QSignalSpy ready(a.ev, &BitTorrentEvents::seedReady);
    QString err;
    QVERIFY2(a.be->seedLocalFile(env.root + QStringLiteral("/seed/keep.bin"), &err), qPrintable(err));
    QVERIFY2(a.be->seedLocalFile(env.root + QStringLiteral("/seed/gone.bin"), &err), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return ready.size() == 2; }, 60000));
    QString tid, tid2;
    for (const QList<QVariant> &r : ready)
        (r.at(0).toString().endsWith(QStringLiteral("keep.bin")) ? tid : tid2) = r.at(1).toString();
    auto torrentOf = [&](const QString &id) { return env.root + QStringLiteral("/nodeA/bt/torrents/") + id + QStringLiteral(".torrent"); };
    QVERIFY(QTest::qWaitFor([&] { return QFileInfo(torrentOf(tid)).size() > 0 && QFileInfo(torrentOf(tid2)).size() > 0; }, 10000));

    BtNode b(env.root + QStringLiteral("/nodeB"), /*limitLan*/ true);
    QVERIFY(b.start());
    b.ctl->setRateLimits(512 * 1024, 0);   // ~48 s for the first file: time to remove it in the middle
    env.engineUp(b.be, b.plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
    const QString in = env.engine->incomingDir();
    const QString persisted = env.root + QStringLiteral("/nodeB/bt/torrents/");

    // ---- keep, then the same torrent again
    DownloadRequest r;
    r.uri = torrentOf(tid);
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !b.be->snapshot(tid).id.isEmpty(); }, 10000));
    b.ctl->addPeer(tid, a.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).totalDone > 2 * 1024 * 1024; }, 60000));
    const DownloadDiskInfo di = env.engine->diskInfo(id);
    QCOMPARE(di.paths, QStringList{in + QStringLiteral("/keep.bin")});
    env.engine->removeDownload(id, FileRemoval::Keep);
    QVERIFY(QTest::qWaitFor([&] { return !b.be->torrents().contains(tid); }, 15000));
    QVERIFY(QFile::exists(in + QStringLiteral("/keep.bin")));
    QCOMPARE(env.engine->keptDownloads().size(), 1);
    const qint64 had = env.engine->keptDownloads().first().done;
    qInfo("kept %lld of %lld bytes", had, qint64(data.size()));
    QVERIFY(had >= 1024 * 1024 && had < data.size());
    b.ctl->setRateLimits(0, 0);
    const QString again = env.engine->download(r);
    QCOMPARE(again, id);
    QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).hasMetadata; }, 20000));
    // libtorrent checked the data it found: what was kept counts before any peer sent anything
    QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).totalDone >= had - 512 * 1024; }, 30000));
    qInfo("after the check: %lld bytes", b.be->snapshot(tid).totalDone);
    b.ctl->addPeer(tid, a.endpoint());
    QVERIFY2(env.waitDone(again, 120000), qPrintable(env.info(again).statusText));
    QCOMPARE(readFile(in + QStringLiteral("/keep.bin")), data);

    // ---- delete: the data for good, the resume data out of the profile, nothing else touched
    writeFile(in + QStringLiteral("/someone else.txt"), "not ours");
    b.ctl->setRateLimits(512 * 1024, 0);
    DownloadRequest r2;
    r2.uri = torrentOf(tid2);
    const QString id2 = env.engine->download(r2);
    QVERIFY(QTest::qWaitFor([&] { return !b.be->snapshot(tid2).id.isEmpty(); }, 10000));
    b.ctl->addPeer(tid2, a.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid2).totalDone > 1024 * 1024; }, 60000));
    QVERIFY(QTest::qWaitFor([&] { return QFile::exists(persisted + tid2 + QStringLiteral(".fastresume")); }, 15000));
    QSignalSpy deleted(env.engine.get(), &TransferService::downloadFilesDeleted);
    env.engine->removeDownload(id2, FileRemoval::Delete);
    QVERIFY(QTest::qWaitFor([&] { return deleted.count() == 1; }, 20000));
    QCOMPARE(deleted.first().at(3).toStringList(), QStringList{in + QStringLiteral("/gone.bin")});
    QVERIFY(!QFile::exists(in + QStringLiteral("/gone.bin")));
    QVERIFY(!QFile::exists(osRoot + QStringLiteral("/trash/files/gone.bin")));
    for (const char *ext : {".fastresume", ".torrent", ".json"})
        QVERIFY2(!QFile::exists(persisted + tid2 + QLatin1String(ext)), ext);
    QTest::qWait(1500);   // nothing comes back once libtorrent's disk thread is done
    QVERIFY(!QFile::exists(in + QStringLiteral("/gone.bin")));
    QCOMPARE(readFile(in + QStringLiteral("/someone else.txt")), QByteArray("not ours"));
    QCOMPARE(readFile(in + QStringLiteral("/keep.bin")), data);
}

// [ver-1] Verify File and Restart Download with real libtorrent on 127.0.0.1: a damaged piece of the
// finished file is found by libtorrent's recheck and only it comes from the seed again; a paused
// download is checked and stays paused (nothing fetched) until it is resumed; Restart Download puts
// the old file in the trash and fetches every piece again with the same metadata
void TstEngineBt::verifyAndRestartWithRealLibtorrent()
{
    Env env(QStringLiteral("bt-verify"));
    const QString osRoot = env.root + QStringLiteral("/os-root");
    const QByteArray savedRoot = qgetenv("MX_OS_ROOT");
    qputenv("MX_OS_ROOT", osRoot.toUtf8());
    qunsetenv("MX_TRASH");
    struct Restore { QByteArray v; ~Restore() { if (v.isNull()) qunsetenv("MX_OS_ROOT"); else qputenv("MX_OS_ROOT", v); } } restore{savedRoot};
    QVERIFY(trash::redirected() && trash::seamDir().startsWith(env.root));
    const QByteArray data = randomBytes(8 * 1024 * 1024 + 4321, 71);
    writeFile(env.root + QStringLiteral("/seed/Lantern.mkv"), data);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QSignalSpy ready(a.ev, &BitTorrentEvents::seedReady);
    QString err;
    QVERIFY2(a.be->seedLocalFile(env.root + QStringLiteral("/seed/Lantern.mkv"), &err), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return ready.size() == 1; }, 60000));
    const QString tid = ready.first().at(1).toString();
    const QString torrentFile = env.root + QStringLiteral("/nodeA/bt/torrents/") + tid + QStringLiteral(".torrent");
    QVERIFY(QTest::qWaitFor([&] { return QFileInfo(torrentFile).size() > 0; }, 10000));
    BtNode b(env.root + QStringLiteral("/nodeB"), /*limitLan*/ true);
    QVERIFY(b.start());
    env.engineUp(b.be, b.plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
    QSignalSpy notices(env.engine.get(), &TransferService::downloadNotice);
    DownloadRequest r;
    r.uri = torrentFile;
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !b.be->snapshot(tid).id.isEmpty(); }, 10000));
    b.ctl->addPeer(tid, a.endpoint());
    QVERIFY2(env.waitDone(id, 120000), qPrintable(env.info(id).statusText));
    const QString path = env.engine->incomingDir() + QStringLiteral("/Lantern.mkv");
    QCOMPARE(readFile(path), data);
    const qint64 pl = b.be->snapshot(tid).pieceLength;
    QVERIFY(pl > 0);
    // what the seed sent: its counter is refreshed with its status updates; wait until it shows at
    // least `atLeast`, then until it stays the same for two seconds
    auto uploaded = [&](qint64 atLeast) {
        (void)QTest::qWaitFor([&] { return a.be->snapshot(tid).uploadedBytes >= atLeast; }, 30000);
        qint64 now = a.be->snapshot(tid).uploadedBytes, last = -1;
        for (int i = 0; i < 15 && now != last; ++i) {
            QTest::qWait(2000);
            last = now;
            now = a.be->snapshot(tid).uploadedBytes;
        }
        return now;
    };
    // a seed does not keep a connection to another seed: the peer is named again while waiting
    auto doneWithSeed = [&] {
        int n = 0;
        return QTest::qWaitFor([&] {
            if (n++ % 40 == 0) {
                b.ctl->addPeer(tid, a.endpoint());
            }
            return env.info(id).state == TransferState::Completed;
        }, 120000);
    };
    const qint64 sent0 = uploaded(data.size());
    QVERIFY(sent0 >= data.size());

    // ---- a finished file with one damaged piece
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadWrite) && f.seek(5 * pl + 33));
        f.write("XYZ");
    }
    // the damaged piece arrives slowly until the result is read: on a slow machine it was fetched again
    // before that, and the result (taken from the pieces held at that moment) then said "intact". (The seed
    // was paused here before: a connection tried then is refused, and libtorrent tries again after two
    // minutes, longer than this test waits)
    b.ctl->setRateLimits(1024, 0);
    QVERIFY(env.engine->verifyDownload(id));
    QVERIFY(QTest::qWaitFor([&] { return !notices.isEmpty(); }, 60000));
    QString text = notices.last().at(1).toString();
    b.ctl->setRateLimits(0, 0);
    QVERIFY2(text.contains(QStringLiteral("1 piece of 'Lantern.mkv'")) && text.contains(QStringLiteral("being downloaded again")), qPrintable(text));
    QVERIFY2(doneWithSeed(), qPrintable(env.info(id).statusText));
    QCOMPARE(readFile(path), data);
    const qint64 sent1 = uploaded(sent0 + pl);
    qInfo("the seed sent %lld bytes again (piece length %lld)", sent1 - sent0, pl);
    QVERIFY2(sent1 - sent0 >= pl && sent1 - sent0 <= 2 * pl, qPrintable(QString::number(sent1 - sent0)));   // that piece, not the file

    // ---- Restart Download: the file deleted for good, every piece again (same metadata, no magnet fetch)
    b.ctl->setRateLimits(400 * 1024, 0);   // slow enough to pause it in the middle below
    notices.clear();
    QVERIFY(env.engine->restartDownload(id));
    QVERIFY(QTest::qWaitFor([&] { return !notices.isEmpty(); }, 20000));
    QVERIFY2(notices.last().at(1).toString().contains(QStringLiteral("starts again from zero")), qPrintable(notices.last().at(1).toString()));
    QVERIFY2(notices.last().at(1).toString().contains(QStringLiteral("deleted for good")), qPrintable(notices.last().at(1).toString()));
    QVERIFY(!QFile::exists(osRoot + QStringLiteral("/trash/files/Lantern.mkv")));   // [del-611]
    // the backend's figures show the restart once its status after the recheck arrived
    QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).totalDone < 2 * 1024 * 1024; }, 20000));
    int tick = 0;
    QVERIFY(QTest::qWaitFor([&] {
        if (tick++ % 40 == 0) b.ctl->addPeer(tid, a.endpoint());
        return b.be->snapshot(tid).totalDone > 2 * 1024 * 1024;
    }, 60000));

    // ---- a paused download is checked and stays paused: the damaged piece is missing, nothing comes
    env.engine->pause(id);
    QVERIFY(QTest::qWaitFor([&] { return b.be->snapshot(tid).paused; }, 10000));
    int had = -1;   // a piece it has
    for (int p = 0; p < b.be->snapshot(tid).have.size() && had < 0; ++p)
        if (b.be->snapshot(tid).have.testBit(p)) had = p;
    QVERIFY(had >= 0);
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadWrite) && f.seek(had * pl + 100));
        f.write("XYZ");
    }
    notices.clear();
    QVERIFY(env.engine->verifyDownload(id));
    QVERIFY(QTest::qWaitFor([&] { return !notices.isEmpty(); }, 60000));
    text = notices.last().at(1).toString();
    QVERIFY2(text.contains(QStringLiteral("1 piece of 'Lantern.mkv'")) && text.contains(QStringLiteral("when you resume it")), qPrintable(text));
    QCOMPARE(env.info(id).state, TransferState::Paused);
    QTest::qWait(2500);
    const TorrentSnapshot sn = b.be->snapshot(tid);
    QVERIFY(sn.paused);
    QVERIFY(!sn.have.testBit(had));
    const qint64 doneWhilePaused = sn.totalDone;
    QTest::qWait(2000);
    QCOMPARE(b.be->snapshot(tid).totalDone, doneWhilePaused);   // nothing fetched while paused
    b.ctl->setRateLimits(0, 0);
    env.engine->resume(id);
    QVERIFY2(doneWithSeed(), qPrintable(env.info(id).statusText));
    QCOMPARE(readFile(path), data);
    const qint64 sent2 = uploaded(sent1 + data.size());
    qInfo("the seed sent %lld bytes for the restart", sent2 - sent1);
    QVERIFY(sent2 - sent1 >= qint64(data.size()));   // every byte again
}

// [iss-47] round 2 (audit, the "no longer shared" of issue 50): a finished torrent whose file lies in Shared Files and is
// found damaged by Verify File downloads the damaged piece again. While it does, the file is busy and leaves the
// library's list, and the BitTorrent worker took that for "no longer shared" and paused the torrent: the repair could
// never end, and the file never came back to the list that would have let it run again. Here the library's list
// reaches the plugin as in OctoMX (RealCore).
void TstEngineBt::repairOfASharedTorrent()
{
    Env env(QStringLiteral("bt-repair-shared"), true);
    env.settings.setValue(QString(keys::transfers::ShareCompleted), true);
    const QByteArray data = randomBytes(6 * 1024 * 1024 + 99, 4747);
    writeFile(env.root + QStringLiteral("/seed/Sample Show 07.mkv"), data);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QSignalSpy ready(a.ev, &BitTorrentEvents::seedReady);
    QString err;
    QVERIFY2(a.be->seedLocalFile(env.root + QStringLiteral("/seed/Sample Show 07.mkv"), &err), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return ready.size() == 1; }, 60000));
    const QString tid = ready.first().at(1).toString();
    const QString torrentFile = env.root + QStringLiteral("/nodeA/bt/torrents/") + tid + QStringLiteral(".torrent");
    QVERIFY(QTest::qWaitFor([&] { return QFileInfo(torrentFile).size() > 0; }, 10000));
    BtNode b(env.root + QStringLiteral("/nodeB"), /*limitLan*/ true);
    QVERIFY(b.start());
    env.engineUp(b.be, b.plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
    QObject wire;
    QObject::connect(env.library.get(), &Library::sharedFilesUpdated, &wire, [&](const QList<SharedFile> &f) { b.plugin->setSharedFiles(f); });
    b.plugin->setSharedFiles(env.library->sharedFiles());
    QSignalSpy notices(env.engine.get(), &TransferService::downloadNotice);
    DownloadRequest r;
    r.uri = torrentFile;
    const QString id = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return !b.be->snapshot(tid).id.isEmpty(); }, 10000));
    b.ctl->addPeer(tid, a.endpoint());
    QVERIFY2(env.waitDone(id, 120000), qPrintable(env.info(id).statusText));
    const QString path = env.engine->incomingDir() + QStringLiteral("/Sample Show 07.mkv");
    SharedFile sf;
    QVERIFY(QTest::qWaitFor([&] { return env.library->sharedFileAt(path, &sf) && sf.hashed; }, 30000));
    QTest::qWait(4000);   // the list with it reached the plugin (pushed at most every 2 s), its worker noted it as shared
    QCOMPARE(env.info(id).sharing, 1);
    const qint64 pl = b.be->snapshot(tid).pieceLength;

    // ---- one damaged piece, found by Verify File: it is fetched again and the torrent seeds on
    {
        const QDateTime mtime = QFileInfo(path).lastModified();
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadWrite) && f.seek(3 * pl + 21));
        f.write("XYZ");
        f.setFileTime(mtime, QFileDevice::FileModificationTime);   // the library has no reason to read it again
    }
    // the damaged piece comes slowly until the file has left the list (the worker hears that at once)
    b.ctl->setRateLimits(1024, 0);
    QVERIFY(env.engine->verifyDownload(id));
    QVERIFY(QTest::qWaitFor([&] { return !notices.isEmpty(); }, 60000));
    const QString text = notices.last().at(1).toString();
    QVERIFY2(text.contains(QStringLiteral("being downloaded again")), qPrintable(text));
    QVERIFY(QTest::qWaitFor([&] { return !env.library->sharedFileAt(path, nullptr); }, 10000));   // busy: out of the list
    QTest::qWait(3000);
    b.ctl->setRateLimits(0, 0);
    int n = 0;
    const bool repaired = QTest::qWaitFor([&] {
        if (n++ % 40 == 0) b.ctl->addPeer(tid, a.endpoint());
        return env.info(id).state == TransferState::Completed;
    }, 60000);
    const TorrentSnapshot sn = b.be->snapshot(tid);
    qInfo("after the repair began: row \"%s\"; torrent \"%s\", paused %d, %lld of %lld bytes", qPrintable(env.info(id).statusText),
          qPrintable(sn.statusText), int(sn.paused), sn.totalDone, sn.totalSize);
    QVERIFY2(repaired, "the repair of a shared file never ended");
    QCOMPARE(readFile(path), data);
    // shared again once hashed, and it seeds
    QVERIFY2(QTest::qWaitFor([&] { return env.info(id).sharing == 1 && !b.be->snapshot(tid).paused; }, 30000),
             qPrintable(env.info(id).statusText + QStringLiteral(" / ") + b.be->snapshot(tid).statusText));

    QVERIFY(QTest::qWaitFor([&] { return env.library->sharedFileAt(path, &sf) && sf.hashed; }, 30000));   // hashed after the repair
    QTest::qWait(4000);   // that list reached the plugin

    // ---- its time stamp changes: the library reads it again, it is out of the list meanwhile ("no longer shared",
    // the torrent stops), and when it is back the torrent seeds again by itself
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(QDateTime::currentDateTime().addSecs(-7200), QFileDevice::FileModificationTime));
    }
    env.settings.setValue(QString(keys::library::HashLimit), 1);   // 1 MB/s: 6 s, as a large file takes long
    env.library->rescan();
    QVERIFY2(QTest::qWaitFor([&] { return env.info(id).statusText.contains(QStringLiteral("not seeding: no longer shared")); }, 30000),
             qPrintable(env.info(id).statusText));
    QElapsedTimer away;
    away.start();
    QVERIFY2(QTest::qWaitFor([&] { return env.info(id).sharing == 1 && env.info(id).statusText == QStringLiteral("Complete, seeding") && !b.be->snapshot(tid).paused; }, 60000),
             qPrintable(env.info(id).statusText + QStringLiteral(" / ") + b.be->snapshot(tid).statusText));
    qInfo("read again after a new time stamp: \"no longer shared\" for %lld ms, then it seeds again by itself", away.elapsed());
}

// [trk-1] a changed tracker list holds for a download that has not started yet, over Restart Download
// and over a restart of the program
void TstEngineBt::editedTrackers()
{
    Env env(QStringLiteral("bt-trackers"));
    env.settings.setValue(QString(keys::transfers::MaxDownloads), 1);
    const QString t1 = QStringLiteral("udp://127.0.0.1:9/one"), t2 = QStringLiteral("udp://127.0.0.1:9/two"), t3 = QStringLiteral("udp://127.0.0.1:9/three");
    const QString first(40, QLatin1Char('a')), second(40, QLatin1Char('b'));
    auto link = [&](const QString &btih) { return QStringLiteral("magnet:?xt=urn:btih:%1&dn=Big+Buck+Bunny&tr=%2&tr=%3").arg(btih, t1, t2); };
    auto edit = [&](const QString &id, const QStringList &list) {
        QSignalSpy spy(env.engine.get(), &TransferService::downloadTrackers);
        env.engine->requestTrackers(id);
        if (!QTest::qWaitFor([&] { return !spy.isEmpty(); }, 60000)) return false;   // [rare-604] see trackersOf()
        QList<Tracker> l;
        for (const QString &u : list) l << Tracker(u);
        return env.engine->editTrackers(id, trackerEdit(spy.last().at(1).value<TorrentTrackers>(), l));
    };
    BtNode b(env.root + QStringLiteral("/nodeB"));
    QVERIFY(b.start());
    env.engineUp(b.be, b.plugin.get());
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
    DownloadRequest r;
    r.uri = link(first);
    const QString id = env.engine->download(r);
    r.uri = link(second);
    const QString queued = env.engine->download(r);
    QVERIFY(QTest::qWaitFor([&] { return b.be->torrents().contains(first); }, 10000));
    QVERIFY(!b.be->torrents().contains(second));
    QCOMPARE(trackersOf(env, queued), (QStringList{t1, t2}));
    QVERIFY(edit(queued, {t2, t3}));
    QCOMPARE(trackersOf(env, queued), (QStringList{t2, t3}));

    QVERIFY(edit(id, {t3}));
    QCOMPARE(trackersOf(env, id), QStringList{t3});
    // [rare-604] the restarted torrent, not the old one that is still leaving: it left (torrentRemoved) and is in the session
    // again (torrentAdded: libtorrent has it, after the synced writes of its record). Asked before, the answer waits for it
    QSignalSpy left(b.ev, &TorrentEvents::torrentRemoved), back(b.ev, &TorrentEvents::torrentAdded);
    QVERIFY(env.engine->restartDownload(id));
    QVERIFY(QTest::qWaitFor([&] { return left.contains(QVariantList{first}) && back.contains(QVariantList{first}); }, 60000));
    QCOMPARE(trackersOf(env, id), QStringList{t3});

    env.engineDown(false);
    env.engineUp(b.be, b.plugin.get());
    QCOMPARE(trackersOf(env, id), QStringList{t3});
    QCOMPARE(trackersOf(env, queued), (QStringList{t2, t3}));
    env.engine->pause(id);
    QVERIFY(QTest::qWaitFor([&] { return b.be->torrents().contains(second); }, 10000));   // its turn
    QCOMPARE(trackersOf(env, queued), (QStringList{t2, t3}));
}

QTEST_GUILESS_MAIN(TstEngineBt)
#include "tst_engine_bt.moc"

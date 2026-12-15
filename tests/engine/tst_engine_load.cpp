// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine test [load-604]: what the engine's tick costs the window's thread with a large profile. 10,000 shared
// files seeded as torrents (bt/seedLibrary), 300 rows: finished downloads of other networks, finished torrents of one
// file, finished and running torrents of 2,000 files. Each job of the tick (DownloadEngine::jobCosts) by itself: its
// worst single run and its time per second. A measurement: it runs only with MX_LOAD_MEASURE=1 (seconds to set up,
// and its numbers depend on the machine); MX_LOAD_SECONDS sets the window (default 30).
//
// The backend keeps a snapshot per torrent and gives copies of it, refreshed every second, as the BitTorrent plugin
// does (BtPlugin::snapshot is a copy out of m_snap; FakeTorrentBackend computes one at every call).
#include <QtTest/QtTest>

#include "core/library.h"
#include "engine_env.h"
#include "mx/torrent_walk.h"

using namespace mx;
using namespace mx::etest;

namespace {
// snapshots kept per torrent, given as copies (FakeTorrentBackend's own are made again every second)
struct SeedBackend : FakeTorrentBackend {
    QHash<QString, TorrentSnapshot> seeds;   // library seeds: id -> snapshot
    QStringList seedOrder;
    mutable QHash<QString, QPair<qint64, TorrentSnapshot>> cache;
    QElapsedTimer clock;
    SeedBackend() { clock.start(); }
    TorrentSnapshot snapshot(const QString &id) const override
    {
        if (auto it = seeds.constFind(id); it != seeds.constEnd()) return *it;
        const qint64 now = clock.elapsed();
        auto it = cache.find(id);
        if (it == cache.end() || now - it->first >= 1000) it = cache.insert(id, {now, FakeTorrentBackend::snapshot(id)});
        return it->second;
    }
    QStringList torrents() const override { return seedOrder + FakeTorrentBackend::torrents(); }
    TorrentSnapshot &seed(const QString &path, qint64 sent)
    {
        TorrentSnapshot s;
        s.id = QString::fromLatin1(QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha1).toHex());
        s.name = QFileInfo(path).fileName();
        s.savePath = QFileInfo(path).absolutePath();
        s.seededPath = path;
        s.hasMetadata = true;
        s.finished = true;
        s.state = TransferState::Seeding;
        s.pieceLength = 256 * 1024;
        s.numPieces = 40;
        s.have = QBitArray(40, true);
        TorrentFile f;
        f.path = s.name;
        f.size = 10LL << 20;
        f.done = f.size;
        f.priority = 4;
        s.files = {f};
        s.uploadedBytes = s.uploadedSession = sent;
        if (!seeds.contains(s.id)) seedOrder << s.id;
        return seeds[s.id] = s;
    }
    void drop(const QString &id)
    {
        seeds.remove(id);
        seedOrder.removeAll(id);
    }
};
// as BtPlugin::forEachTorrent: the kept snapshots in place
struct LoadBackend : SeedBackend, TorrentWalker {
    void forEachTorrent(const std::function<void(const TorrentSnapshot &)> &fn) const override
    {
        for (const QString &id : seedOrder) fn(*seeds.constFind(id));
        for (const QString &id : FakeTorrentBackend::torrents()) fn(snapshot(id));
    }
};

double ms(qint64 ns) { return double(ns) / 1e6; }
} // namespace

class TstEngineLoad : public QObject {
    Q_OBJECT
private slots:
    void onePassOverTorrents_data();
    void onePassOverTorrents();
    void tickCosts();
};

void TstEngineLoad::onePassOverTorrents_data()
{
    QTest::addColumn<bool>("walk");
    QTest::newRow("snapshots in place") << true;
    QTest::newRow("copies") << false;
}

// [load-604] the engine's two-second look at every torrent, one pass for two things: the bytes BitTorrent sent (the
// uploads per network) and the library seeds that run (librarySeedsChanged, librarySeedOf), told only when they change;
// with a backend that lets the engine read its snapshots in place and with one that gives copies
void TstEngineLoad::onePassOverTorrents()
{
    QFETCH(bool, walk);
    std::unique_ptr<SeedBackend> owned(walk ? new LoadBackend : new SeedBackend);
    SeedBackend &be = *owned;
    QCOMPARE(dynamic_cast<TorrentWalker *>(&be) != nullptr, walk);
    Env env(QStringLiteral("pass-%1").arg(walk));
    env.settings.setValue(QString(keys::bt::SeedLibrary), true);
    auto *bt = env.addPlugin(Net::BitTorrent, NetworkPlugin::CanServe);
    const QString dir = env.root + QStringLiteral("/library/");
    const QString pa = dir + QStringLiteral("Sample Show 1.mkv"), pb = dir + QStringLiteral("Sample Show 2.mkv"),
                  pc = dir + QStringLiteral("Sample Show 3.mkv");
    const QString a = be.seed(pa, 1000).id, b = be.seed(pb, 500).id;
    env.engineUp(&be, bt);
    QSignalSpy told(env.engine.get(), &DownloadEngine::librarySeedsChanged);
    auto sent = [&] { return env.uploads->uploadTotals().value(Net::BitTorrent).bytesThisRun; };
    auto seedOf = [&](const QString &p) { return QString::fromLatin1(env.engine->librarySeedOf(p).toHex()); };
    auto restored = [&](const QString &p, const QString &id) {
        QVERIFY(QMetaObject::invokeMethod(env.engine.get(), "onSeedRestored", Q_ARG(QString, p), Q_ARG(QString, id)));
    };
    restored(pa, a);
    restored(pb, b);
    QVERIFY(QTest::qWaitFor([&] { return sent() == 1500 && seedOf(pa) == a && seedOf(pb) == b; }, 10000));
    QCOMPARE(told.size(), 1);
    // a seed whose torrent ran already when its file became known: told in the next look
    const QString c = be.seed(pc, 0).id;
    QTest::qWait(3500);   // one look with c running and not yet known as a library seed
    QVERIFY(seedOf(pc).isEmpty());
    QCOMPARE(told.size(), 1);
    restored(pc, c);
    QVERIFY(QTest::qWaitFor([&] { return seedOf(pc) == c; }, 10000));
    QCOMPARE(told.size(), 2);
    // the bytes as they grow; a torrent that left and came back counts from 0
    be.seeds[a].uploadedSession = 1500;
    QVERIFY(QTest::qWaitFor([&] { return sent() == 2000; }, 10000));
    be.drop(b);
    QVERIFY(QTest::qWaitFor([&] { return seedOf(pb).isEmpty(); }, 10000));
    QCOMPARE(told.size(), 3);
    QCOMPARE(sent(), 2000);
    be.seed(pb, 700);
    QVERIFY(QTest::qWaitFor([&] { return seedOf(pb) == b; }, 10000));
    QCOMPARE(sent(), 2700);
    QCOMPARE(told.size(), 4);
    // nothing changed: nothing told, nothing counted
    QTest::qWait(6000);
    QCOMPARE(told.size(), 4);
    QCOMPARE(sent(), 2700);
    // paused, then library seeding off: not there
    be.seeds[a].paused = true;
    QVERIFY(QTest::qWaitFor([&] { return seedOf(pa).isEmpty(); }, 10000));
    QCOMPARE(seedOf(pb), b);
    env.settings.setValue(QString(keys::bt::SeedLibrary), false);
    QVERIFY(QTest::qWaitFor([&] { return seedOf(pb).isEmpty() && seedOf(pc).isEmpty(); }, 10000));
    using Seeds = QHash<QString, QByteArray>;
    QVERIFY(told.last().at(0).value<Seeds>().isEmpty());
    be.seeds[b].uploadedSession = 750;   // sent bytes count without library seeding too
    QVERIFY(QTest::qWaitFor([&] { return sent() == 2750; }, 10000));
    env.engineDown(true);
}

void TstEngineLoad::tickCosts()
{
    if (qEnvironmentVariableIntValue("MX_LOAD_MEASURE") != 1) QSKIP("a measurement: MX_LOAD_MEASURE=1");
    const int seconds = qEnvironmentVariableIsSet("MX_LOAD_SECONDS") ? qEnvironmentVariableIntValue("MX_LOAD_SECONDS") : 30;
    LoadBackend be;
    Env env(QStringLiteral("load"), true);
    env.settings.setValue(QString(keys::bt::SeedLibrary), true);
    env.settings.setValue(QString(keys::transfers::MaxDownloads), 1000);
    env.settings.setValue(QString(keys::bt::MaxActiveDownloads), 1000);
    auto *gnut = env.addPlugin(Net::Gnutella, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanServe);
    auto *bt = env.addPlugin(Net::BitTorrent, NetworkPlugin::CanServe);
    env.addPlugin(Net::ED2K, NetworkPlugin::CanServe);
    env.addPlugin(Net::Kad, NetworkPlugin::CanServe);
    env.addPlugin(Net::Overlay, NetworkPlugin::CanServe);
    env.engineUp(&be, bt);

    QElapsedTimer setup;
    setup.start();
    // 240 finished downloads of another network
    QStringList ids;
    for (int i = 0; i < 240; ++i) {
        SourceConfig c;
        c.data = randomBytes(4096 + i, 1000 + i);
        const SearchSource s = gnut->addSource(QStringLiteral("gnut://f%1").arg(i), c);
        DownloadRequest r;
        r.name = QStringLiteral("Sample Show %1.bin").arg(i, 3, 10, QLatin1Char('0'));
        r.size = c.data.size();
        r.hashes = hashesOf(c.data, 2);
        r.sources = {s};
        ids << env.engine->download(r);
    }
    // 52 torrents of one file (finished) and 8 of 2,000 files (5 finished, 3 running)
    QStringList torrents;
    for (int i = 0; i < 60; ++i) {
        QList<QPair<QString, QByteArray>> files;
        const bool many = i >= 52;
        const QString name = many ? QStringLiteral("Big Buck Bunny %1").arg(i) : QStringLiteral("debian-%1.iso").arg(i);
        if (many)
            for (int f = 0; f < 2000; ++f) files << qMakePair(QStringLiteral("part %1.bin").arg(f, 4, 10, QLatin1Char('0')), randomBytes(1024, i * 7919 + f));
        else
            files << qMakePair(name, randomBytes(64 * 1024, 5000 + i));
        const QString tid = be.makeTorrent(name, files, 16 * 1024);
        be.known[tid].peerPiecesPerTick = i >= 57 ? 0 : 1000;
        be.known[tid].peers = i >= 57 ? 0 : 1;
        torrents << tid;
        ids << env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:%1&dn=%2").arg(tid, QString::fromLatin1(QUrl::toPercentEncoding(name))));
    }
    QCOMPARE(ids.size(), 300);
    QVERIFY(QTest::qWaitFor([&] {
        int done = 0;
        for (const QString &id : std::as_const(ids)) done += env.info(id).state == TransferState::Completed;
        return done >= 297;
    }, 300000));
    // the 10,000 library seeds: the files of the finished rows first, then files of a shared folder
    QStringList paths;
    for (const QString &id : std::as_const(ids)) {
        const TransferInfo t = env.info(id);
        if (t.state == TransferState::Completed && !t.isBundle) paths << t.savePath;
    }
    for (int i = paths.size(); i < 10000; ++i) paths << env.root + QStringLiteral("/library/Sample Show %1.mkv").arg(i, 5, 10, QLatin1Char('0'));
    for (int i = 0; i < paths.size(); ++i) {
        const TorrentSnapshot &s = be.seed(paths.at(i), i);
        QVERIFY(QMetaObject::invokeMethod(env.engine.get(), "onSeedRestored", Q_ARG(QString, paths.at(i)), Q_ARG(QString, s.id)));
    }
    qInfo("set up in %lld ms: %lld rows, %lld library seeds", static_cast<long long>(setup.elapsed()), static_cast<long long>(ids.size()),
          static_cast<long long>(be.seeds.size()));
    QTest::qWait(5000);   // the first rounds after the seeds came

    env.engine->jobCosts(true);
    QElapsedTimer window;
    window.start();
    QTest::qWait(seconds * 1000);
    const double secs = double(window.elapsed()) / 1000.0;
    const QVariantMap costs = env.engine->jobCosts();
    double sum = 0;
    for (auto it = costs.cbegin(); it != costs.cend(); ++it) {
        const QVariantMap c = it.value().toMap();
        const qint64 runs = c.value(QStringLiteral("runs")).toLongLong(), total = c.value(QStringLiteral("totalNs")).toLongLong(),
                     worst = c.value(QStringLiteral("maxNs")).toLongLong();
        if (it.key() != QLatin1String("tick") && (!it.key().startsWith(QLatin1String("row")) || it.key() == QLatin1String("rows"))) sum += ms(total) / secs;
        qInfo("%-15s runs %5lld  worst %8.2f ms  mean %7.3f ms  per second %7.2f ms (%.2f %% of a core)", qPrintable(it.key()),
              static_cast<long long>(runs), ms(worst), runs ? ms(total) / double(runs) : 0.0, ms(total) / secs, ms(total) / secs / 10.0);
    }
    qInfo("all jobs: %.2f ms per second (%.2f %% of a core) over %.1f s", sum, sum / 10.0, secs);
    env.engineDown(true);
}

QTEST_GUILESS_MAIN(TstEngineLoad)
#include "tst_engine_load.moc"

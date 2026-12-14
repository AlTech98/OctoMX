// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] A torrent that is "only over I2P" in the download engine: no other network hears of it.
#include <QtTest/QTest>

#include "engine_env.h"
#include "mx/i2p.h"

using namespace mx;
using namespace mx::etest;

namespace {
struct I2pBackend : FakeTorrentBackend {
    QHash<QString, I2pMode> modes;
    QStringList openAdds;   // what was added without "only"
    QString addTorrentI2p(const QString &uri, const QByteArray &file, const QString &dir, bool paused, const QList<int> &wanted, I2pMode mode, QString *error) override
    {
        const QString id = FakeTorrentBackend::addTorrent(uri, file, dir, paused, wanted, error);
        modes.insert(id, mode);
        if (mode != I2pMode::Only) openAdds << id;
        return id;
    }
    QString addTorrent(const QString &uri, const QByteArray &file, const QString &dir, bool paused, const QList<int> &wanted, QString *error) override
    { return addTorrentI2p(uri, file, dir, paused, wanted, I2pMode::Off, error); }
    I2pMode torrentI2pMode(const QString &id) const override { return modes.value(id); }
    bool setTorrentI2pMode(const QString &id, I2pMode m) override { modes.insert(id, m); return true; }
    QSet<QString> ran;   // ran openly
    TorrentSnapshot snapshot(const QString &id) const override
    {
        TorrentSnapshot s = FakeTorrentBackend::snapshot(id);
        s.ranOpenly = ran.contains(id);
        return s;
    }
};
} // namespace

class TstEngineI2p : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { registerMetaTypes(); }
    void defaultModeAndNoOtherNetwork();
    void refusesTheWeb();
    void changingTheMode();
};

void TstEngineI2p::defaultModeAndNoOtherNetwork()
{
    Env env(QStringLiteral("i2p-only"), true);
    const QByteArray data = randomBytes(600000, 11);
    TestPlugin *ed2k = env.addPlugin(Net::ED2K, NetworkPlugin::CanFindSources | NetworkPlugin::CanFetchRanges | NetworkPlugin::CanSearch | NetworkPlugin::CanHashLinks);
    TestPlugin *http = env.addPlugin(Net::Http, NetworkPlugin::CanFetchRanges);
    // [ed3k-12] ed3k, on by default from 6.02: a clear-net network like the others, so nothing of it either
    TestPlugin *ed3k = env.addPlugin(Net::Ed3k, NetworkPlugin::CanFindSources | NetworkPlugin::CanFetchRanges | NetworkPlugin::CanSearch);
    SourceConfig c;
    c.data = data;
    ed2k->onFind = {ed2k->addSource(QStringLiteral("ed2k-peer"), c)};
    ed3k->onFind = {ed3k->addSource(QStringLiteral("ed3k-peer"), c)};
    I2pBackend be;
    const QString tid = be.makeTorrent(QStringLiteral("big_buck_bunny.bin"), {{QStringLiteral("big_buck_bunny.bin"), data}}, 32768);
    env.settings.setValue(QString(keys::i2p::TorrentMode), QStringLiteral("only"));
    env.engineUp(&be);

    // the request knows other hashes, a web seed and sources of other networks
    DownloadRequest req;
    req.uri = QStringLiteral("magnet:?xt=urn:btih:") + tid + QStringLiteral("&ws=http://mirror.example.test/f&xs=http://x.example.test/f.torrent");
    req.hashes = hashesOf(data, 7);
    req.size = data.size();
    req.sources = {http->addSource(QStringLiteral("http://mirror.example.test/f"), c)};
    const QString id = env.engine->download(req);
    QVERIFY(!id.isEmpty());
    QTRY_COMPARE(env.info(id).i2pMode, int(I2pMode::Only));
    QTRY_VERIFY(be.active.value(tid).metadata);
    // everything that brings sources or links later
    ed2k->emitSources(id, ed2k->onFind);
    ed3k->emitSources(id, ed3k->onFind);
    ed2k->emitHashLinks(req.hashes, req.hashes, data.size());
    env.engine->findMoreSources(id);
    env.engine->retry(id);
    QTest::qWait(1500);
    auto nothing = [&] {
        QCOMPARE(ed2k->findCalls.size() + ed3k->findCalls.size(), 0);
        QCOMPARE(ed2k->stats.size() + http->stats.size() + ed3k->stats.size(), 0);
        QCOMPARE(be.openAdds, QStringList());
        QVERIFY(env.info(id).sources.isEmpty() || env.info(id).sources.first().net == Net::BitTorrent);
    };
    nothing();
    // a restart of OctoMX and Restart Download keep it so
    env.engineDown(true);
    be.active.remove(tid);
    env.engineUp(&be);
    QTRY_VERIFY(be.active.contains(tid));
    QCOMPARE(be.modes.value(tid), I2pMode::Only);
    QVERIFY(env.engine->restartDownload(id));
    QTRY_VERIFY(be.active.contains(tid));
    QCOMPARE(env.info(id).i2pMode, int(I2pMode::Only));
    // complete: its file lies in the shared incoming folder and is not shared
    env.library->addFolder(env.root + QStringLiteral("/incoming"));
    be.active[tid].peerPiecesPerTick = 20;
    QVERIFY(env.waitDone(id, 20000));
    env.library->rescan();
    QTest::qWait(2500);
    QCOMPARE(env.library->sharedFiles().size(), 0);
    nothing();
}

void TstEngineI2p::refusesTheWeb()
{
    Env env(QStringLiteral("i2p-web"));
    I2pBackend be;
    env.engineUp(&be);
    QSignalSpy why(env.engine.get(), &TransferService::downloadNotStarted);
    DownloadRequest req;
    req.uri = QStringLiteral("http://site.example.test/ubuntu.torrent");
    req.i2pMode = int(I2pMode::Only);
    QVERIFY(env.engine->download(req).isEmpty());
    QCOMPARE(why.size(), 1);
    QVERIFY(be.modes.isEmpty());
}

void TstEngineI2p::changingTheMode()
{
    Env env(QStringLiteral("i2p-change"), true);
    const QByteArray data = randomBytes(300000, 12);
    TestPlugin *ed2k = env.addPlugin(Net::ED2K, NetworkPlugin::CanFindSources | NetworkPlugin::CanFetchRanges);
    I2pBackend be;
    const QString tid = be.makeTorrent(QStringLiteral("a.bin"), {{QStringLiteral("a.bin"), data}}, 32768);
    env.engineUp(&be);
    const QString id = env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:") + tid);
    QTRY_VERIFY(ed2k->findCalls.size() > 0);
    QCOMPARE(env.info(id).i2pMode, int(I2pMode::Off));
    QVERIFY(env.engine->setI2pMode(id, int(I2pMode::Only)));
    QCOMPARE(be.modes.value(tid), I2pMode::Only);
    const int before = int(ed2k->findCalls.size());
    env.engine->findMoreSources(id);
    QTest::qWait(500);
    QCOMPARE(ed2k->findCalls.size(), before);
    QVERIFY(env.engine->setI2pMode(id, int(I2pMode::Off)));
    QTRY_VERIFY(ed2k->findCalls.size() > before);
    // third round, T1: once it ran openly it does not become "only" again, and the row says so
    QVERIFY(!env.info(id).i2pOnlyClosed);
    be.ran << tid;
    QVERIFY(!env.engine->setI2pMode(id, int(I2pMode::Only)));
    QCOMPARE(be.modes.value(tid), I2pMode::Off);
    QTRY_VERIFY(env.info(id).i2pOnlyClosed);
    QVERIFY(!env.engine->setI2pMode(QStringLiteral("nothing"), 1));
}

QTEST_GUILESS_MAIN(TstEngineI2p)
#include "tst_engine_i2p.moc"

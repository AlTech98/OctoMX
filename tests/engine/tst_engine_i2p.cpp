// SPDX-License-Identifier: GPL-3.0-or-later
// [i2p-1] A torrent that is "only over I2P" in the download engine: no other network hears of it.
#include <QtTest/QTest>
#include <QtCore/QDir>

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
    bool setTorrentI2pMode(const QString &id, I2pMode m) override
    {
        if (refuse) return false;   // [i2p-616] the session says no (a rename, its record not written)
        modes.insert(id, m);
        ++switches;
        return true;
    }
    bool refuse = false;
    int switches = 0;
    // [net-612] a move of its files: taken, its end told only by moveDone() (a move that runs, or that the session put off)
    QStringList moves;
    bool moveStorage(const QString &id, const QString &dir) override
    {
        if (!active.contains(id)) return false;
        moves << dir;
        return true;
    }
    void moveDone(const QString &id, const QString &dir)
    {
        active[id].savePath = dir;
        emit events->torrentStorageMoved(id, dir, true, QString());
    }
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
    void refusedOnlySharesAgain();   // [i2p-616]
    void noSwitchWhileItsFilesMove();
    void moveAskedAgainAfterAStop();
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
    // third round, T1: once it ran openly the row says so. [i2p-616] issue #70: it becomes "only" all the same (the
    // window asks first), its other networks stopped as for any other, and the row keeps saying that it ran openly
    // only while it is not "only"
    QVERIFY(!env.info(id).i2pOnlyClosed);
    be.ran << tid;
    QTRY_VERIFY(env.info(id).i2pOnlyClosed);
    const int open = int(ed2k->findCalls.size());
    QVERIFY(env.engine->setI2pMode(id, int(I2pMode::Only)));
    QCOMPARE(be.modes.value(tid), I2pMode::Only);
    QCOMPARE(env.info(id).i2pMode, int(I2pMode::Only));
    QTRY_VERIFY(!env.info(id).i2pOnlyClosed);
    env.engine->findMoreSources(id);
    QTest::qWait(500);
    QCOMPARE(int(ed2k->findCalls.size()), open);
    QVERIFY(!env.engine->setI2pMode(QStringLiteral("nothing"), 1));
}

// [i2p-616] round 3: a change to "only" that the session refuses: the files it took out of the shared files are shared
// again; an exclusion that was there before it stays
void TstEngineI2p::refusedOnlySharesAgain()
{
    Env env(QStringLiteral("i2p-refused"), true);
    const QByteArray data = randomBytes(300000, 14);
    I2pBackend be;
    const QString tid = be.makeTorrent(QStringLiteral("c.bin"), {{QStringLiteral("c.bin"), data}}, 32768);
    env.library->addFolder(env.root + QStringLiteral("/incoming"));
    env.engineUp(&be);
    const QString id = env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:") + tid);
    QTRY_VERIFY(be.active.value(tid).metadata);
    be.active[tid].peerPiecesPerTick = 20;
    QVERIFY(env.waitDone(id, 20000));
    const QString file = QDir::cleanPath(env.root + QStringLiteral("/incoming/c.bin"));
    env.library->rescan();
    QTRY_COMPARE_WITH_TIMEOUT(env.library->sharedFiles().size(), 1, 20000);
    be.refuse = true;
    QVERIFY(!env.engine->setI2pMode(id, int(I2pMode::Only)));
    QCOMPARE(be.modes.value(tid), I2pMode::Off);
    QCOMPARE(env.library->excludedPaths(), QStringList());   // the exclusion it made is gone again
    QTRY_COMPARE_WITH_TIMEOUT(env.library->sharedFiles().size(), 1, 20000);   // and the file is shared again
    // unshared by the user before: it stays so
    env.library->unshareFile(file);
    QTRY_COMPARE(env.library->sharedFiles().size(), 0);
    QVERIFY(!env.engine->setI2pMode(id, int(I2pMode::Only)));
    QCOMPARE(env.library->excludedPaths(), QStringList{file});
    // and when the session takes it: the files stay out
    env.library->reshareFile(file);
    QTRY_COMPARE_WITH_TIMEOUT(env.library->sharedFiles().size(), 1, 20000);
    be.refuse = false;
    QVERIFY(env.engine->setI2pMode(id, int(I2pMode::Only)));
    QCOMPARE(env.library->excludedPaths(), QStringList{file});
}

// [net-612] a move of its files that runs, or that its session put off (a drop, its names, an add that waits): the torrent
// does not go to the other session meanwhile (the move would be lost there, or run on files that session uses); after the
// move it may
void TstEngineI2p::noSwitchWhileItsFilesMove()
{
    Env env(QStringLiteral("i2p-moving"), true);
    const QByteArray data = randomBytes(300000, 13);
    I2pBackend be;
    const QString tid = be.makeTorrent(QStringLiteral("b.bin"), {{QStringLiteral("b.bin"), data}}, 32768);
    env.engineUp(&be);
    const QString id = env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:") + tid);
    QTRY_VERIFY(be.active.value(tid).metadata);
    QTRY_VERIFY(!env.info(id).savePath.isEmpty());
    const QString to = env.root + QStringLiteral("/elsewhere");
    QVERIFY(env.engine->setDownloadTarget(id, to, QString()));
    QCOMPARE(be.moves, QStringList{QDir::cleanPath(to)});
    QVERIFY(!env.engine->setI2pMode(id, int(I2pMode::Only)));
    QVERIFY(!env.engine->setI2pMode(id, int(I2pMode::Also)));
    QCOMPARE(be.switches, 0);
    QCOMPARE(be.modes.value(tid), I2pMode::Off);
    be.moveDone(tid, QDir::cleanPath(to));
    QTRY_COMPARE(QDir::cleanPath(env.engine->debugInfo(id).value(QStringLiteral("saveDir")).toString()), QDir::cleanPath(to));
    QVERIFY(env.engine->setI2pMode(id, int(I2pMode::Only)));
    QCOMPARE(be.modes.value(tid), I2pMode::Only);
}

// [net-612] Change Destination that the session put off (it carries it out later) and then OctoMX is stopped: the session
// forgot it, the row knows where it was to go. The next start asks for the move again, and the files go there
void TstEngineI2p::moveAskedAgainAfterAStop()
{
    Env env(QStringLiteral("move-put-off"), true);
    const QByteArray data = randomBytes(300000, 14);
    I2pBackend be;
    const QString tid = be.makeTorrent(QStringLiteral("c.bin"), {{QStringLiteral("c.bin"), data}}, 32768);
    env.engineUp(&be);
    const QString id = env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:") + tid);
    QTRY_VERIFY(be.active.value(tid).metadata);
    QTRY_VERIFY(!env.info(id).savePath.isEmpty());
    const QString from = QDir::cleanPath(be.active.value(tid).savePath);
    const QString to = QDir::cleanPath(env.root + QStringLiteral("/elsewhere"));
    QVERIFY(env.engine->setDownloadTarget(id, to, QString()));
    QCOMPARE(be.moves, QStringList{to});
    env.engineDown(true);                                     // the session's put-off move goes with the stop
    be.moves.clear();
    QCOMPARE(QDir::cleanPath(be.active.value(tid).savePath), from);
    env.engineUp(&be);
    QTRY_COMPARE(be.moves, QStringList{to});
    be.moveDone(tid, to);
    QTRY_COMPARE(QDir::cleanPath(env.engine->debugInfo(id).value(QStringLiteral("saveDir")).toString()), to);
    QVERIFY(env.engine->debugInfo(id).value(QStringLiteral("moveError")).toString().isEmpty());
}

QTEST_GUILESS_MAIN(TstEngineI2p)
#include "tst_engine_i2p.moc"

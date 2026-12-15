// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-47] round 3, the sharing audit's R2.6 step 2: a shared file that is also seeded as a torrent (bt/seedLibrary) is
// one file in two places. The OctoMX network's answers about it (a name search, a source lookup by its hashes, a hash
// link lookup) name that torrent while it is seeded, so that another OctoMX user who finds the file gets the torrent as
// one more source of the same download; while it is not seeded (library seeding off, its seeding paused, its folder
// away) nothing names it.
//
// Two nodes, each a real OctoMX network node and a real BitTorrent session; the second one has the download engine. The
// owner's OctoMX network serves nobody (uploads to the hotlist only), so every byte the second node gets comes over
// BitTorrent. Its torrent finds the owner's seed on a DHT of this test's own (tests/bt/fake_dht.h): the owner's library
// seed is announced there in its turn, as on the internet. Everything runs in a network namespace of its own.
#include <QtCore/QDir>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include "bt_node.h"
#include "core/download_request.h"
#include "engine_env.h"
#include "fake_dht.h"
#include "mxhash/links.h"
#include "ovl_test_support.h"

using namespace mx;
using namespace mx::etest;

namespace {

constexpr char kOwnerAddr[] = "10.99.0.1";
constexpr char kAskerAddr[] = "10.99.0.2";
const QString kName = QStringLiteral("Sample Show Pilot.mkv");

// the asker's view, through a node of its own made for this look (a node keeps what it was told: a fresh one each time)
struct Seen {
    bool found = false;           // the name search found the file
    QByteArray hitBt;             // the torrent its hit named (a BitTorrent source with "hint")
    QByteArray srcBt;             // the torrent a source lookup by the file's hashes named
    QByteArray linkBt;            // the btih a hash link lookup by the file's SHA-1 gave
    bool linkAnswered = false;
};

QByteArray btihOf(const SearchSource &s)
{
    if (s.net != Net::BitTorrent || !s.extra.value(QStringLiteral("hint")).toBool()) return {};
    return hash::parseMagnet(s.uri).hashes.btih;
}

Seen look(ovltest::Instance &owner, const SharedFile &f, const QString &tag)
{
    Seen out;
    ovltest::Instance asker(QStringLiteral("LinkLook%1").arg(tag));
    asker.start();
    if (!ovltest::link(asker, owner)) return out;
    {
        QSignalSpy hits(asker.plugin, &NetworkPlugin::searchHits);
        QSignalSpy done(asker.plugin, &NetworkPlugin::searchDone);
        SearchQuery q;
        q.id = 7;
        q.text = QStringLiteral("sample show pilot");
        asker.plugin->search(q);
        (void)QTest::qWaitFor([&] { return !done.isEmpty(); }, 20000);
        for (const auto &a : hits)
            for (const SearchHit &h : a.at(1).value<QList<SearchHit>>()) {
                if (h.fileName != kName) continue;
                out.found = true;
                for (const SearchSource &s : h.sources)
                    if (const QByteArray b = btihOf(s); !b.isEmpty()) out.hitBt = b;
            }
    }
    {
        QSignalSpy src(asker.plugin, &NetworkPlugin::sourcesFound);
        FileHashes h;
        h.sha1 = f.hashes.sha1;
        asker.plugin->findSources(QStringLiteral("look"), h, f.size, f.name);
        (void)QTest::qWaitFor([&] { return !src.isEmpty(); }, 8000);
        QTest::qWait(300);
        for (const auto &a : src)
            for (const SearchSource &s : a.at(1).value<QList<SearchSource>>())
                if (const QByteArray b = btihOf(s); !b.isEmpty()) out.srcBt = b;
        asker.plugin->stopFindSources(QStringLiteral("look"));
    }
    {
        QSignalSpy hl(asker.plugin, &NetworkPlugin::hashLinksFound);
        FileHashes h;
        h.sha1 = f.hashes.sha1;
        asker.plugin->lookupHashLinks(h, f.size);
        (void)QTest::qWaitFor([&] { return !hl.isEmpty(); }, 8000);
        for (const auto &a : hl) {
            out.linkAnswered = true;
            const FileHashes all = a.at(1).value<FileHashes>();
            if (!all.btih.isEmpty()) out.linkBt = all.btih;
        }
    }
    return out;
}

void bind(BtNode &n, const char *addr, const dhttest::FakeDht *dht)
{
    n.settings.setValue(QString(keys::connection::BindInterface), QString::fromLatin1(addr));
    if (dht) {
        n.settings.setValue(QString(keys::bt::Dht), true);
        n.settings.setValue(QString(keys::bt::DhtBootstrapNodes), dht->bootstrap(8));
    }
}

} // namespace

class TstEngineBtLink : public QObject {
    Q_OBJECT
private slots:
    void foundOnOctoMxDownloadedOverBitTorrent();
    void notNamedWhileNotSeeded();

private:
    bool here(const char *fn)   // true: run the function here (in the namespace); false: it ran there, or was skipped
    {
        if (dhttest::inNamespace()) return true;
        QString skip;
        int rc = -1;
        if (!dhttest::runInNamespace(fn, &skip, &rc)) {
            m_skip = skip;
            return false;
        }
        m_rc = rc;
        return false;
    }
    QString m_skip;
    int m_rc = 0;
};

void TstEngineBtLink::foundOnOctoMxDownloadedOverBitTorrent()
{
    if (!here("foundOnOctoMxDownloadedOverBitTorrent")) {
        if (!m_skip.isEmpty()) QSKIP(qPrintable(m_skip));
        QVERIFY2(m_rc == 0, "the run in its own network namespace failed (its lines above)");
        return;
    }
    dhttest::FakeDht dht;
    QVERIFY2(dht.start(64), "the DHT nodes could not bind their addresses");
    const QString root = testRoot() + QStringLiteral("/btlink-dl");
    QDir(root).removeRecursively();

    // the owner: a shared file, seeded as a torrent of the library; its OctoMX network node serves nobody
    ovltest::Instance owner(QStringLiteral("LinkOwner"));
    owner.settings.setValue(QString(keys::transfers::UploadsToHotlistOnly), true);
    QDir().mkpath(root + QStringLiteral("/owner-lib"));
    const SharedFile f = owner.library.addGenerated(root + QStringLiteral("/owner-lib"), kName, 6 * 1024 * 1024 + 4321, 4711);
    QVERIFY(f.size > 0);
    BtNode a(root + QStringLiteral("/owner-bt"));
    bind(a, kOwnerAddr, &dht);
    a.settings.setValue(QString(keys::bt::SeedLibrary), true);
    QHash<QString, QString> seeded;
    QObject::connect(a.ev, &BitTorrentEvents::seedReady, a.ev, [&](const QString &p, const QString &id) { seeded.insert(p, id); });
    QVERIFY(a.start());
    Env ea(QStringLiteral("btlink-owner"));
    ea.settings.setValue(QString(keys::bt::SeedLibrary), true);
    ea.engineUp(a.be, a.plugin.get());
    QSignalSpy told(ea.engine.get(), &DownloadEngine::librarySeedsChanged);
    QObject::connect(ea.engine.get(), &DownloadEngine::librarySeedsChanged, owner.plugin,
                     [&owner](const QHash<QString, QByteArray> &s) { owner.plugin->setLibrarySeeds(s); });
    owner.setShared();
    owner.start();
    QVERIFY2(QTest::qWaitFor([&] { return a.plugin->status().peers >= 4; }, 60000), "the owner's DHT found no nodes");
    a.plugin->setSharedFiles(owner.library.files);
    QVERIFY2(QTest::qWaitFor([&] { return !seeded.isEmpty(); }, 60000), "no library seed");
    const QByteArray btih = QByteArray::fromHex(seeded.value(f.path).toLatin1());
    QCOMPARE(btih.size(), 20);
    QVERIFY2(QTest::qWaitFor([&] { return !told.isEmpty() && told.last().at(0).value<QHash<QString, QByteArray>>().value(f.path) == btih; }, 30000),
             "the engine did not tell the seed");
    // the seed's turn on the DHT
    QVERIFY2(QTest::qWaitFor([&] { return dht.announcedTimes.value(btih) > 0; }, 30000), "the library seed was not announced");

    // the second node: an OctoMX network node and a BitTorrent session under one download engine
    BtNode b(root + QStringLiteral("/asker-bt"));
    bind(b, kAskerAddr, &dht);
    QVERIFY(b.start());
    ovltest::Instance asker(QStringLiteral("LinkAsker"));
    Env eb(QStringLiteral("btlink-asker"));
    eb.realPlugins << asker.plugin;
    asker.start();
    eb.engineUp(b.be, b.plugin.get());
    QVERIFY(ovltest::link(asker, owner));
    QVERIFY2(QTest::qWaitFor([&] { return b.plugin->status().peers >= 4; }, 60000), "the asker's DHT found no nodes");

    // found by name on the OctoMX network: the hit names the torrent
    SearchHit hit;
    {
        QSignalSpy hits(asker.plugin, &NetworkPlugin::searchHits);
        QSignalSpy done(asker.plugin, &NetworkPlugin::searchDone);
        SearchQuery q;
        q.id = 1;
        q.text = QStringLiteral("sample show pilot");
        asker.plugin->search(q);
        QVERIFY(QTest::qWaitFor([&] { return !done.isEmpty(); }, 20000));
        for (const auto &x : hits)
            for (const SearchHit &h : x.at(1).value<QList<SearchHit>>())
                if (h.fileName == kName) hit = h;
    }
    QCOMPARE(hit.fileName, kName);
    QByteArray named;
    for (const SearchSource &s : hit.sources)
        if (const QByteArray x = btihOf(s); !x.isEmpty()) named = x;
    QCOMPARE(named.toHex(), btih.toHex());
    QVERIFY2(hit.hashes.btih.isEmpty(), "the torrent is a source of the file, not its identity");

    // as the Search page downloads a hit
    const QString id = eb.engine->downloadHit(hit, root + QStringLiteral("/asker-in"));
    QVERIFY(!id.isEmpty());
    QElapsedTimer t;
    t.start();
    const bool done = eb.waitDone(id, 180000);
    const TransferInfo ti = eb.info(id);
    // the backend's snapshot of the seed is refreshed about once a second: wait for the bytes it sent
    const QString seedId = QString::fromLatin1(btih.toHex());
    (void)QTest::qWaitFor([&] { return a.be->snapshot(seedId).uploadedBytes >= f.size; }, 10000);   // checked below
    const TorrentSnapshot seed = a.be->snapshot(seedId);
    qInfo("the download: %s after %lld ms (%s); the owner's library seed sent %lld bytes over BitTorrent; "
          "the DHT nodes were told the seed %d times", done ? "complete" : "not complete", static_cast<long long>(t.elapsed()),
          qPrintable(ti.statusText), static_cast<long long>(seed.uploadedBytes), dht.announcedTimes.value(btih));
    QVERIFY2(done, qPrintable(ti.statusText));
    QCOMPARE(readFile(ti.savePath), readFile(f.path));
    // every byte came from the library seed (the owner's OctoMX network served nothing)
    QVERIFY2(seed.uploadedBytes >= f.size, qPrintable(QString::number(seed.uploadedBytes)));
    eb.engineDown(true);
    ea.engineDown(true);
}

void TstEngineBtLink::notNamedWhileNotSeeded()
{
    if (!here("notNamedWhileNotSeeded")) {
        if (!m_skip.isEmpty()) QSKIP(qPrintable(m_skip));
        QVERIFY2(m_rc == 0, "the run in its own network namespace failed (its lines above)");
        return;
    }
    const QString root = testRoot() + QStringLiteral("/btlink-quiet");
    QDir(root).removeRecursively();
    ovltest::Instance owner(QStringLiteral("QuietOwner"));
    const QString dir = root + QStringLiteral("/owner-lib");
    QDir().mkpath(dir);
    const SharedFile f = owner.library.addGenerated(dir, kName, 300 * 1024 + 17, 99);
    QVERIFY(f.size > 0);
    BtNode a(root + QStringLiteral("/owner-bt"));
    a.settings.setValue(QString(keys::bt::SeedLibrary), true);
    QHash<QString, QString> seeded;
    QObject::connect(a.ev, &BitTorrentEvents::seedReady, a.ev, [&](const QString &p, const QString &id) { seeded.insert(p, id); });
    QVERIFY(a.start());
    Env ea(QStringLiteral("btlink-quiet-owner"));
    ea.settings.setValue(QString(keys::bt::SeedLibrary), true);
    ea.engineUp(a.be, a.plugin.get());
    QHash<QString, QByteArray> last;
    QObject::connect(ea.engine.get(), &DownloadEngine::librarySeedsChanged, owner.plugin, [&](const QHash<QString, QByteArray> &s) {
        last = s;
        owner.plugin->setLibrarySeeds(s);
    });
    owner.setShared();
    owner.start();
    a.plugin->setSharedFiles(owner.library.files);
    QVERIFY(QTest::qWaitFor([&] { return seeded.contains(f.path); }, 60000));
    const QString seedId = seeded.value(f.path);
    const QByteArray btih = QByteArray::fromHex(seedId.toLatin1());
    QVERIFY(QTest::qWaitFor([&] { return last.value(f.path) == btih; }, 30000));
    // as the engine links a library seed (DownloadEngine linkSeed): a hash link with the torrent, published
    FileHashes all = f.hashes;
    all.btih = btih;
    all.btFileIndex = -1;
    owner.plugin->publishHashLinks(all, f.size, f.name);

    // seeded: every answer names it (the control)
    Seen s = look(owner, f, QStringLiteral("On"));
    QVERIFY(s.found);
    QCOMPARE(s.hitBt.toHex(), btih.toHex());
    QCOMPARE(s.srcBt.toHex(), btih.toHex());
    QCOMPARE(s.linkBt.toHex(), btih.toHex());

    // its seeding paused by the user
    QVERIFY(a.be->setSeedingPaused(seedId, true));
    QVERIFY2(QTest::qWaitFor([&] { return last.isEmpty(); }, 30000), "the paused seed is still told");
    s = look(owner, f, QStringLiteral("Paused"));
    QVERIFY(s.found);   // the file is still offered on the OctoMX network
    QVERIFY2(s.hitBt.isEmpty() && s.srcBt.isEmpty(), "a paused seed was named");
    QVERIFY2(s.linkAnswered && s.linkBt.isEmpty(), "the hash link of a paused seed named its torrent");
    QVERIFY(a.be->setSeedingPaused(seedId, false));
    QVERIFY2(QTest::qWaitFor([&] { return last.value(f.path) == btih; }, 30000), "the seed was not told again");

    // its folder away: the library offers it no more (as Library does for a folder that is not there); the hash link
    // stays with the other nodes, without the torrent
    QVERIFY(QDir(dir).rename(dir, dir + QStringLiteral("-away")));
    a.plugin->setSharedFiles({});
    owner.plugin->setSharedFiles({});
    QVERIFY2(QTest::qWaitFor([&] { return last.isEmpty(); }, 30000), "the seed of a folder that is away is still told");
    s = look(owner, f, QStringLiteral("Away"));
    QVERIFY(!s.found);
    QVERIFY2(s.linkAnswered && s.linkBt.isEmpty(), "the hash link of a seed whose folder is away named its torrent");
    QVERIFY(QDir(dir + QStringLiteral("-away")).rename(dir + QStringLiteral("-away"), dir));
    a.plugin->setSharedFiles(owner.library.files);
    owner.setShared();
    QVERIFY2(QTest::qWaitFor([&] { return last.value(f.path) == btih; }, 60000), "the seed was not told when its folder came back");

    // library seeding turned off
    a.settings.setValue(QString(keys::bt::SeedLibrary), false);
    ea.settings.setValue(QString(keys::bt::SeedLibrary), false);
    QVERIFY2(QTest::qWaitFor([&] { return last.isEmpty(); }, 30000), "a seed is told with library seeding off");
    s = look(owner, f, QStringLiteral("Off"));
    QVERIFY(s.found);
    QVERIFY2(s.hitBt.isEmpty() && s.srcBt.isEmpty(), "a torrent was named with library seeding off");
    QVERIFY2(s.linkAnswered && s.linkBt.isEmpty(), "the hash link named its torrent with library seeding off");
    ea.engineDown(true);
}

QTEST_GUILESS_MAIN(TstEngineBtLink)
#include "tst_engine_btlink.moc"

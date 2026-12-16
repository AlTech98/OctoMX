// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k with the real core: its settings, and the download engine fetching a file it knows only by its
// BLAKE3 root. Everything runs on this computer, in a named test network, with generated data.
#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include "ed3k_fake_up.h"
#include "ed3k_plugin_impl.h"
#include "engine_env.h"
#include "mxhash/blake3.h"
#include "mxhash/links.h"
#include "core/dao.h"
#include "core/download_request.h"
#include "core/network_manager.h"
#include "core/search_manager.h"   // [ed3k-avail]
#include "core/search_merge.h"

using namespace mx;
using namespace mx::ed3k;
using namespace mx::etest;

static const QString kNet = QStringLiteral("octomx test");
// the files of a start are published at once here (no spread over 4 h, 10.4)
[[maybe_unused]] static const bool kNoStartSpread = (Publisher::s_startSpread = 0, true);

static quint16 freePort()
{
    QUdpSocket s;
    return s.bind(QHostAddress::LocalHost, 0) ? s.localPort() : 0;
}

static std::unique_ptr<Node> indexNode(Contact *c)
{
    Node::Options o;
    o.network = kNet;
    o.indexNode = true;
    o.storeNeedsContacts = 1;
    auto n = std::make_unique<Node>(Identity::generate(), o);
    auto *s = new QUdpSocket;
    if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
    n->start(s);
    *c = {n->id(), n->adopted()};
    return n;
}

class MemoryLibrary : public LibraryAccess {
public:
    QByteArray data;
    QList<SharedFile> sharedFiles() const override { return {}; }
    bool findByHash(const FileHashes &, SharedFile *) const override { return false; }
    QByteArray read(const FileHashes &, qint64 off, qint64 len) override { return data.mid(off, len); }
    QList<QByteArray> ed2kPartHashes(const FileHashes &) const override { return {}; }
};

class TstEd3kCore : public QObject {
    Q_OBJECT
private slots:
    // [ed3k-avail] the plugin sends a row again when more publishers of the file come (tst_ed3k_avail
    // laterPageRaisesTheRow): the same key and link with higher counts. The search merges it into its row: one
    // row, one ed3k source, the new numbers in the row and in the Peers column
    void raisedRowMergesIntoItsRow()
    {
        FileHashes h;
        h.blake3 = randomBytes(32);
        const auto hit = [&](int seeds, int peers) {
            SearchHit x;
            x.fileName = "raised row sample.dat";
            x.size = 5000000;
            x.hashes = h;
            x.key = "blake3:" + QString::fromLatin1(h.blake3.toHex());
            SearchSource s;
            s.net = Net::Ed3k;
            s.uri = hash::formatEd3kLink(x.fileName, x.size, h);
            s.connection = "ed3k";
            s.seeds = seeds;
            s.peers = peers;
            x.sources << s;
            return x;
        };
        SearchMerger m;
        QVERIFY(m.add(hit(1, 1)).added);
        const SearchMerger::Result r = m.add(hit(3, 4));
        QVERIFY(!r.added);
        QCOMPARE(m.size(), 1);
        SearchHit row = m.hits().at(0);
        QCOMPARE(row.sources.size(), 1);
        QCOMPARE(row.sources[0].seeds, 3);
        SearchManager::fillHitNumbers(row);
        QCOMPARE(row.totalPeers, 4);
        QCOMPARE(row.seeds, 3);
    }
    void everySettingHasItsEffect()
    {
        SimpleSettings settings;
        QVERIFY(settings.b(keys::ed3k::Enabled));                       // [ed3k-12] a preview, on by default
        QCOMPARE(settings.i(keys::ed3k::Port), 0);                      // the number of the eD2k TCP port
        settings.setValue(keys::ed3k::Enabled, false);
        const quint16 port = freePort(), port2 = freePort(), port3 = freePort(), port4 = freePort();
        settings.setValue(keys::ed3k::Port, int(port));
        auto *p = new Ed3kPlugin(nullptr, kNet);
        QTemporaryDir dir;
        NetworkManager net(&settings, {p});
        net.initPlugins(dir.path(), nullptr, nullptr);
        net.startNetworks(true);
        QTest::qWait(200);
        QVERIFY(!net.isRunning(Net::Ed3k) && p->status().listenPort == 0);
        // ed3k/enabled
        settings.setValue(keys::ed3k::Enabled, true);
        QTRY_VERIFY_WITH_TIMEOUT(net.isRunning(Net::Ed3k), 5000);
        // ed3k/port
        QTRY_COMPARE_WITH_TIMEOUT(p->status().listenPort, int(port), 5000);
        settings.setValue(keys::ed3k::Port, int(port2));
        QTRY_COMPARE_WITH_TIMEOUT(p->status().listenPort, int(port2), 5000);
        // [ed3k-12] 0: the number of the eD2k TCP port (Protocol.md 14.1), followed when that changes
        settings.setValue(keys::ed2k::TcpPort, int(port3));
        settings.setValue(keys::ed3k::Port, 0);
        QTRY_COMPARE_WITH_TIMEOUT(p->status().listenPort, int(port3), 5000);
        settings.setValue(keys::ed2k::TcpPort, int(port4));
        QTRY_COMPARE_WITH_TIMEOUT(p->status().listenPort, int(port4), 5000);
        settings.setValue(keys::ed3k::Port, int(port2));
        QTRY_COMPARE_WITH_TIMEOUT(p->status().listenPort, int(port2), 5000);
        // ed3k/nodes
        Contact c;
        auto index = indexNode(&c);
        QCOMPARE(p->status().state, ConnState::Connecting);
        settings.setValue(keys::ed3k::Nodes, QStringList{nodeLink(c)});
        QTRY_COMPARE_WITH_TIMEOUT(p->status().state, ConnState::Connected, 10000);
        QCOMPARE(p->servers().size(), 1);
        // ed3k/indexNode: others find an index here
        const auto capsSeen = [&] {
            QuicConn *q = index->connectionTo(p->node()->id());
            const Node::Session *s = q ? index->session(q) : nullptr;
            return s ? s->hello.caps : quint64(99);
        };
        // ed3k/router: on by default; in the test network a local address counts as reachable from outside
        QVERIFY(settings.b(keys::ed3k::Router));
        QTRY_COMPARE_WITH_TIMEOUT(capsSeen(), quint64(CapRouter | CapRelay), 10000);
        // ed3k/declineKinds (hidden, operator setting): none by default, the kinds named are declined whole
        QVERIFY(p->node()->options().declineKinds.isEmpty());
        settings.setValue(keys::ed3k::DeclineKinds, QStringList{"13", " 4", "99", "x"});
        QTRY_COMPARE_WITH_TIMEOUT(p->node() ? p->node()->options().declineKinds : QSet<int>(), QSet<int>({4, 13}), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(capsSeen(), quint64(CapRouter | CapRelay), 10000);
        settings.setValue(keys::ed3k::Router, false);
        QTRY_COMPARE_WITH_TIMEOUT(capsSeen(), quint64(0), 20000);
        settings.setValue(keys::ed3k::IndexNode, true);
        QTRY_COMPARE_WITH_TIMEOUT(capsSeen(), quint64(CapIndex | CapRelay), 20000);
        settings.setValue(keys::ed3k::Enabled, false);
        QTRY_VERIFY_WITH_TIMEOUT(!net.isRunning(Net::Ed3k) && p->status().listenPort == 0, 5000);
    }

    void engineDownloadsByRoot()
    {
        Contact c;
        auto index = indexNode(&c);
        MemoryLibrary lib;
        lib.data = mx::ed3k::randomBytes(7 * 1000 * 1000);
        QTemporaryDir dirA, dirB;
        const auto plugin = [](QTemporaryDir &dir, LibraryAccess *l) {
            auto p = std::make_unique<Ed3kPlugin>(nullptr, kNet);
            PluginContext x;
            x.library = l;
            x.profileDir = dir.path();
            x.dataDir = dir.filePath("ed3k");
            p->init(x);
            p->start();
            return p;
        };
        auto sharer = plugin(dirA, &lib);
        SharedFile f;
        f.name = "Big Buck Bunny.mkv";
        f.size = lib.data.size();
        f.hashed = true;
        f.hashes = hashesOf(lib.data, 3);
        sharer->setSharedFiles({f});
        sharer->addServer(nodeLink(c), {});
        QTRY_COMPARE_WITH_TIMEOUT(index->kad()->records()->sources(), 1, 20000);

        auto mine = plugin(dirB, nullptr);                              // the engine goes first
        Env env(QStringLiteral("ed3k-root"));
        env.settings.setValue(keys::ed3k::Enabled, true);
        QSignalSpy found(mine.get(), &NetworkPlugin::sourcesFound);
        mine->addServer(nodeLink(c), {});
        QTRY_COMPARE_WITH_TIMEOUT(mine->status().state, ConnState::Connected, 10000);
        EngineContext ctx;
        ctx.settings = &env.settings;
        ctx.db = env.db.get();
        ctx.uploads = env.uploads.get();
        ctx.plugins << mine.get();
        ctx.profileDir = env.root;
        env.engine = std::make_unique<DownloadEngine>(ctx);
        env.engine->setTuning(env.tuning);
        env.engine->start();
        FileHashes root;
        root.blake3 = mx::hash::Blake3::hash(lib.data);
        DownloadRequest r;                                             // started from the file's ed3k:file link
        r.uri = mx::hash::formatEd3kLink(f.name, f.size, root);
        QString err;
        QVERIFY2(resolveDownloadRequest(r, &err), qPrintable(err));
        QCOMPARE(r.size, f.size);
        QCOMPARE(r.name, f.name);
        SearchSource hit;                                              // as a search result names it: no address
        hit.net = Net::Ed3k;
        hit.uri = r.uri;
        r.sources << hit;
        const QString id = env.engine->download(r);
        QVERIFY2(env.waitDone(id, 20000), qPrintable(env.info(id).statusText + QString(" found %1").arg(found.size())));
        QVERIFY(readFile(env.info(id).savePath) == lib.data);
        QCOMPARE(env.info(id).hashes.blake3, r.hashes.blake3);
        QCOMPARE(env.info(id).hashes.ed2k, f.hashes.ed2k);             // checked over the whole file by now
        env.engineDown(true);
    }

    // review of 446d319, 1: an uploader offers a slot for a source the engine closed after a failure and holds
    // back (its retry minutes away). The real engine opens that source again some seconds after it is told of
    // it once more (Download::addSources), so the offer waits for it and is taken; never NOT_FOUND, which
    // would cost the place in the uploader's queue
    void slotOfferForAFailedSource()
    {
        Contact c;
        auto index = indexNode(&c);
        mx::ed3k::test::FakeUp up(mx::ed3k::randomBytes(2 * int(kBlock)), kNet);
        int asked = 0;
        up.first = [&](Exchange *x, const FileRequestMsg &) {
            if (++asked == 1) return x->error(Err::Denied);        // the first time: refused, the source fails
            up.grant(x, true);
        };
        QTemporaryDir dir;
        auto mine = std::make_unique<Ed3kPlugin>(nullptr, kNet);
        PluginContext x;
        x.profileDir = dir.path();
        x.dataDir = dir.filePath("ed3k");
        mine->init(x);
        mine->start();
        mine->addServer(nodeLink(c), {});
        QTRY_COMPARE_WITH_TIMEOUT(mine->status().state, ConnState::Connected, 10000);
        Env env(QStringLiteral("ed3k-offer"));
        env.settings.setValue(keys::ed3k::Enabled, true);
        env.tuning.sourceRetryBaseMs = 120000;                         // a failed source waits minutes
        EngineContext ctx;
        ctx.settings = &env.settings;
        ctx.db = env.db.get();
        ctx.uploads = env.uploads.get();
        ctx.plugins << mine.get();
        ctx.profileDir = env.root;
        env.engine = std::make_unique<DownloadEngine>(ctx);
        env.engine->setTuning(env.tuning);
        env.engine->start();
        FileHashes root;
        root.blake3 = up.root;
        DownloadRequest r;
        r.uri = mx::hash::formatEd3kLink(QStringLiteral("debian-test.iso"), up.content.size(), root);
        QString err;
        QVERIFY2(resolveDownloadRequest(r, &err), qPrintable(err));
        const QString id = env.engine->download(r);
        SearchSource s = up.source();                                  // as the plugin names a source it found
        s.user.net = Net::Ed3k;
        s.user.id = QString::fromLatin1(up.n->id().toHex());
        s.user.name = s.user.id.left(12);
        s.user.address = up.n->adopted().toString();
        s.connection = QStringLiteral("ed3k");
        emit mine->sourcesFound(id, {s});
        QTRY_VERIFY2_WITH_TIMEOUT(asked == 1, qPrintable(env.info(id).statusText), 15000);
        QTest::qWait(1500);                                            // the engine has closed the source
        QVERIFY(up.conn && up.conn->isReady());
        QVERIFY(up.offer());
        QTRY_VERIFY_WITH_TIMEOUT(up.requests.size() >= 2 || !up.errors.isEmpty(), 25000);
        QVERIFY2(up.errors.isEmpty(), "the offer was refused");
        QVERIFY2(env.waitDone(id, 30000), qPrintable(env.info(id).statusText));
        QCOMPARE(readFile(env.info(id).savePath), up.content);
        env.engineDown(true);
    }

    // the authors' answer 3 (Protocol.md 12.3) over the real ed3k network. Review of b567f20: the reviewer's
    // experiment E, a right link and two sources that claim another size beside two honest ones (slower, as fast,
    // or found only after the switch): the download ends with the link's size. A wrong link with an honest
    // majority ends with their size, the final block proving it; two liars alone: back to the link's size after
    // the trial; one source alone changes nothing; a source of another network keeps the link's size
    void linkWithAnotherSize_data()
    {
        QTest::addColumn<QString>("row");
        for (const char *r : {"E liars first", "E honest first", "E as fast", "E honest after the switch", "a confirmer gone",
                              "one source alone", "the link is wrong", "liars alone", "another network", "a proven size stays",
                              "G a claim of proof", "queued past the trial"})
            QTest::newRow(r) << QString(r);
    }
    void linkWithAnotherSize()
    {
        QFETCH(QString, row);
        Contact c;
        auto index = indexNode(&c);
        const QByteArray data = mx::ed3k::randomBytes(2 * int(kBlock) + 4321);
        const QByteArray other = mx::ed3k::randomBytes(3 * int(kBlock) + 17);       // what the liars have
        const bool wrongLink = row == "the link is wrong" || row == "one source alone" || row == "a proven size stays"
                               || row == "queued past the trial";
        mx::ed3k::test::FakeUp h1(wrongLink ? data : other, kNet), h2(wrongLink ? data : other, kNet), u3(data, kNet), u4(data, kNet);
        if (row == "E liars first")   // their answers 1.5 s after the liars'

            for (auto *u : {&u3, &u4})
                u->first = [u](Exchange *x, const FileRequestMsg &) {
                    const QPointer<Exchange> px(x);
                    QTimer::singleShot(1500, [u, px] { if (px) u->grant(px, true); });
                };
        QTemporaryDir dir;
        auto mine = std::make_unique<Ed3kPlugin>(nullptr, kNet);
        PluginContext x;
        x.profileDir = dir.path();
        x.dataDir = dir.filePath("ed3k");
        mine->init(x);
        mine->start();
        mine->addServer(nodeLink(c), {});
        QTRY_COMPARE_WITH_TIMEOUT(mine->status().state, ConnState::Connected, 10000);
        Env env(QStringLiteral("ed3k-size"));
        env.settings.setValue(keys::ed3k::Enabled, true);
        env.settings.setValue(keys::gnutella::Enabled, true);
        env.tuning.sizeTrialMs = 6000;
        auto *g = env.addPlugin(Net::Gnutella, NetworkPlugin::CanFetchRanges);
        EngineContext ctx;
        ctx.settings = &env.settings;
        ctx.db = env.db.get();
        ctx.uploads = env.uploads.get();
        ctx.plugins << mine.get() << g;
        ctx.profileDir = env.root;
        env.engine = std::make_unique<DownloadEngine>(ctx);
        env.engine->setTuning(env.tuning);
        env.engine->start();
        QSignalSpy notices(env.engine.get(), &DownloadEngine::downloadNotice);
        FileHashes root;
        root.blake3 = mx::hash::Blake3::hash(data);
        const qint64 linkSize = wrongLink ? data.size() + 1000 : data.size();
        DownloadRequest r;
        r.uri = mx::hash::formatEd3kLink(QStringLiteral("debian-test.iso"), linkSize, root);
        QString err;
        QVERIFY2(resolveDownloadRequest(r, &err), qPrintable(err));
        if (row == "another network") r.hashes.sha1 = QCryptographicHash::hash(data, QCryptographicHash::Sha1);   // Gnutella's sources
        const QString id = env.engine->download(r);
        const auto named = [&](mx::ed3k::test::FakeUp &up) {
            SearchSource s = up.source();
            s.user.net = Net::Ed3k;
            s.user.id = QString::fromLatin1(up.n->id().toHex());
            s.user.name = s.user.id.left(12);
            s.user.address = up.n->adopted().toString();
            s.connection = QStringLiteral("ed3k");
            return s;
        };
        const QString forward = QStringLiteral("'debian-test.iso': the link says %1 bytes, the sources that answered have %2 bytes (2 of 2).")
                                    .arg(linkSize).arg(wrongLink ? data.size() : other.size());
        const auto texts = [&] {
            QStringList l;
            for (const auto &n : notices) l << n.at(1).toString();
            return l.join(" | ");
        };
        if (row == "a confirmer gone") {
            u3.first = [&u3](Exchange *x, const FileRequestMsg &) {   // has the link's size, then the file is gone
                u3.status(x, true, 0, 0);
                x->error(Err::NotFound);
            };
            emit mine->sourcesFound(id, {named(u3)});
            QTRY_VERIFY_WITH_TIMEOUT(!u3.requests.isEmpty(), 20000);
            QTest::qWait(500);
            emit mine->sourcesFound(id, {named(h1), named(h2)});
            QTRY_VERIFY_WITH_TIMEOUT(!h1.requests.isEmpty() && !h2.requests.isEmpty(), 20000);
            QTest::qWait(3000);
            QVERIFY2(notices.isEmpty(), qPrintable(texts()));
            QCOMPARE(env.info(id).size, linkSize);
        } else if (row == "one source alone") {
            emit mine->sourcesFound(id, {named(h1)});
            QTRY_VERIFY_WITH_TIMEOUT(!h1.requests.isEmpty(), 20000);
            QTest::qWait(3000);
            QVERIFY(notices.isEmpty());
            QCOMPARE(env.info(id).size, linkSize);
        } else if (row == "the link is wrong") {
            emit mine->sourcesFound(id, {named(h1), named(h2)});
            QVERIFY2(env.waitDone(id, 30000), qPrintable(env.info(id).statusText + " | " + texts()));
            QCOMPARE(notices.size(), 1);
            QVERIFY2(notices.first().at(1).toString().startsWith(forward), qPrintable(texts()));
            QCOMPARE(env.info(id).size, qint64(data.size()));
            QCOMPARE(readFile(env.info(id).savePath), data);
        } else if (row == "queued past the trial") {
            // [ed3k-avail] the ed3k authors' finding 1 on 6.02 (12.3): both sources keep us queued for longer than
            // the trial; time only queued at them is no time in which their size could be proven, so the trial goes
            // on and the download completes at their size once they give slots
            for (auto *h : {&h1, &h2}) h->first = [h](Exchange *x, const FileRequestMsg &) { h->status(x, true, 2, 0); };
            emit mine->sourcesFound(id, {named(h1), named(h2)});
            QTRY_VERIFY_WITH_TIMEOUT(notices.size() == 1 && env.info(id).size == data.size(), 20000);
            QVERIFY2(notices.first().at(1).toString().startsWith(forward), qPrintable(texts()));
            QTest::qWait(9000);                          // past the 6 s trial, queued all the time
            QVERIFY2(notices.size() == 1, qPrintable(texts()));
            QCOMPARE(env.info(id).size, qint64(data.size()));
            for (auto *h : {&h1, &h2}) {
                h->first = nullptr;
                QVERIFY(!h->streams.isEmpty() && h->streams.last());
                h->status(h->streams.last(), false, 0, 0);   // the slot
            }
            QVERIFY2(env.waitDone(id, 30000), qPrintable(env.info(id).statusText + " | " + texts()));
            QCOMPARE(readFile(env.info(id).savePath), data);
            QCOMPARE(notices.size(), 1);
        } else if (row == "a proven size stays") {
            // review of 1107f1a: the plugin checked the final block under the root with the sources' size; a source
            // with the link's size afterwards, and the end of the trial, change nothing
            h1.hold = h2.hold = true;
            emit mine->sourcesFound(id, {named(h1), named(h2)});
            QTRY_VERIFY_WITH_TIMEOUT(notices.size() == 1 && env.info(id).size == data.size(), 20000);
            const qint64 last = blockCount(data.size()) - 1;
            QTRY_VERIFY_WITH_TIMEOUT(h1.asked.contains(last) || h2.asked.contains(last), 20000);
            for (auto *h : {&h1, &h2}) {                // only the final block goes out
                const int i = int(h->asked.indexOf(last));
                if (i < 0) continue;
                h->asked.removeAt(i);
                h->held.takeAt(i)();
            }
            QTest::qWait(1500);                          // checked by the plugin; the engine asks from the start
            mx::ed3k::test::FakeUp x5(mx::ed3k::randomBytes(int(linkSize)), kNet);
            emit mine->sourcesFound(id, {named(x5)});
            QTRY_VERIFY_WITH_TIMEOUT(!x5.requests.isEmpty(), 20000);
            QTest::qWait(7000);                          // past the 6 s trial too
            QVERIFY2(notices.size() == 1, qPrintable(texts()));
            QCOMPARE(env.info(id).size, qint64(data.size()));
            h1.hold = h2.hold = false;
            h1.release();
            h2.release();
            QVERIFY2(env.waitDone(id, 30000), qPrintable(env.info(id).statusText + " | " + texts()));
            QCOMPARE(readFile(env.info(id).savePath), data);
        } else if (row == "G a claim of proof") {
            // our reviewer's experiment G: a source handed in with the key "sizeProven" already in its descriptor (a
            // stored or a forged one, not this plugin's check) proves nothing: the trial ends and it goes back
            SearchSource s1 = named(h1), s2 = named(h2);
            for (SearchSource *s : {&s1, &s2}) s->extra.insert(QStringLiteral("sizeProven"), qint64(other.size()));
            emit mine->sourcesFound(id, {s1, s2});
            QTRY_VERIFY_WITH_TIMEOUT(notices.size() == 1 && env.info(id).size == other.size(), 20000);
            QTRY_VERIFY2_WITH_TIMEOUT(notices.size() == 2 && env.info(id).size == data.size(), qPrintable(texts()), 20000);
            QVERIFY2(notices.at(1).at(1).toString().contains("nothing proved"), qPrintable(texts()));
        } else if (row == "liars alone") {
            emit mine->sourcesFound(id, {named(h1), named(h2)});
            QTRY_VERIFY_WITH_TIMEOUT(notices.size() == 1 && env.info(id).size == other.size(), 20000);
            QVERIFY2(notices.first().at(1).toString().startsWith(forward), qPrintable(texts()));
            QTRY_VERIFY_WITH_TIMEOUT(notices.size() == 2 && env.info(id).size == data.size(), 20000);   // after the 6 s trial
            QVERIFY2(notices.at(1).at(1).toString().contains("nothing proved"), qPrintable(texts()));
            emit mine->sourcesFound(id, {named(u3)});                 // found later: it completes
            QVERIFY2(env.waitDone(id, 30000), qPrintable(env.info(id).statusText + " | " + texts()));
            QCOMPARE(readFile(env.info(id).savePath), data);
            QCOMPARE(notices.size(), 2);
        } else if (row == "another network") {
            SourceConfig sc;
            sc.data = data;
            sc.bytesPerSec = 200 * 1000;
            emit mine->sourcesFound(id, {named(h1), named(h2)});
            emit g->sourcesFound(id, {g->addSource(QStringLiteral("gnut:x"), sc, QStringLiteral("192.0.2.30:6346"))});
            QVERIFY2(env.waitDone(id, 30000), qPrintable(env.info(id).statusText + " | " + texts()));
            QCOMPARE(readFile(env.info(id).savePath), data);
            QVERIFY2(notices.isEmpty(), qPrintable(texts()));
        } else {
            if (row == "E honest after the switch") {
                emit mine->sourcesFound(id, {named(h1), named(h2)});
                QTRY_VERIFY_WITH_TIMEOUT(notices.size() == 1, 20000);
                QVERIFY2(notices.first().at(1).toString().startsWith(forward), qPrintable(texts()));
                emit mine->sourcesFound(id, {named(u3), named(u4)});
            } else if (row == "E honest first") {
                emit mine->sourcesFound(id, {named(u3), named(u4)});
                QTRY_VERIFY_WITH_TIMEOUT(!u3.requests.isEmpty() && !u4.requests.isEmpty(), 20000);
                emit mine->sourcesFound(id, {named(h1), named(h2)});
            } else {
                emit mine->sourcesFound(id, {named(h1), named(h2), named(u3), named(u4)});
            }
            QVERIFY2(env.waitDone(id, 30000), qPrintable(env.info(id).statusText + " | " + texts()));
            QCOMPARE(env.info(id).size, qint64(data.size()));
            QCOMPARE(readFile(env.info(id).savePath), data);
            QVERIFY2(notices.size() <= 2, qPrintable(texts()));       // at worst there and back
            if (row == "E honest after the switch") QVERIFY2(notices.size() == 2 && notices.at(1).at(1).toString().contains("a source has the file at the link's size"), qPrintable(texts()));
            qInfo("%s: %s", qPrintable(row), qPrintable(texts()));
        }
        env.engineDown(true);
    }

    // review of b567f20 (answer 3, Protocol.md 12.3): the engine's rules for another size, with the engine's fake
    // sources of the ed3k network that say what size they have the file at (descriptor().extra "fileSize") and
    // fail, as an ed3k source does at another size. X is the link's size, Y and Z others
    void sizeVotes_data()
    {
        QTest::addColumn<QString>("row");
        for (const char *r : {"two for Y", "one for Y", "no majority", "the link's size first", "refused when it acts", "data held",
                              "another network", "a source in use", "back on the link's size", "back after the trial",
                              "held is no proof", "proven by the plugin", "Restart Download", "Restart Download, a link-size answer",
                              "program restart", "crash loop", "repair in place", "manually resumed", "Gnutella on trial", "Gnutella control",
                              "HTTP on trial", "HTTP control"})
            QTest::newRow(r) << QString(r);
    }
    void sizeVotes()
    {
        QFETCH(QString, row);
        Env env(QStringLiteral("ed3k-votes"));
        env.settings.setValue(keys::ed3k::Enabled, true);
        env.settings.setValue(keys::gnutella::Enabled, true);
        env.tuning.sizeTrialMs = row == QLatin1String("crash loop") ? 8000 : 4000;
        auto *p = env.addPlugin(Net::Ed3k, NetworkPlugin::CanFetchRanges);
        auto *g = env.addPlugin(Net::Gnutella, NetworkPlugin::CanFetchRanges);
        auto *web = env.addPlugin(Net::Http, NetworkPlugin::CanFetchRanges);
        const QByteArray data = etest::randomBytes(600 * 1000, 7);
        const qint64 X = data.size(), Y = X + 1000, Z = X + 2000;
        int named = 0;
        const auto voter = [&](TestPlugin *plugin, qint64 size) {
            SourceConfig sc;
            sc.failOpen = true;
            sc.extraWhenFailed = true;
            sc.extra.insert(QStringLiteral("fileSize"), size);
            ++named;
            return plugin->addSource(QStringLiteral("ed3k:v%1").arg(named), sc, QStringLiteral("192.0.2.%1:4680").arg(named));
        };
        env.engineUp();
        auto notices = std::make_unique<QSignalSpy>(env.engine.get(), &DownloadEngine::downloadNotice);
        DownloadRequest r;
        r.name = "x.bin";
        r.size = X;
        r.hashes.blake3 = mx::hash::Blake3::hash(data);
        r.hashes.sha1 = QCryptographicHash::hash(data, QCryptographicHash::Sha1);   // Gnutella's sources are found by it
        QString id = env.engine->download(r);
        const auto vote = [&](TestPlugin *plugin, const QList<qint64> &sizes) {
            QList<SearchSource> l;
            for (const qint64 v : sizes) l << voter(plugin, v);
            emit plugin->sourcesFound(id, l);
        };
        const auto none = [&](int ms) {
            QTest::qWait(ms);
            return notices->isEmpty() && env.info(id).size == X;
        };
        const auto switched = [&] {
            if (!QTest::qWaitFor([&] { return !notices->isEmpty() && env.info(id).size == Y; }, 5000)) return false;
            return notices->first().at(1).toString().contains(QStringLiteral("the link says %1 bytes, the sources that answered have %2 bytes (2 of 2)").arg(X).arg(Y));
        };
        if (row == "two for Y") {
            vote(p, {Y, Y});
            QVERIFY2(switched(), qPrintable(notices->isEmpty() ? QString() : notices->first().at(1).toString()));
            QCOMPARE(env.info(id).hashes.blake3, r.hashes.blake3);
        } else if (row == "one for Y") {
            vote(p, {Y});
            QVERIFY(none(2000));
        } else if (row == "no majority") {
            vote(p, {Y, Y, Z, Z});
            QVERIFY(none(2000));
        } else if (row == "the link's size first") {
            vote(p, {X});
            QTest::qWait(500);
            vote(p, {Y, Y});
            QVERIFY(none(2000));
        } else if (row == "refused when it acts") {
            vote(p, {Y, Y, X});                          // the third answer comes before the switch is made
            QVERIFY(none(2000));
        } else if (row == "data held") {
            SourceConfig sc;                             // its first block, then it is gone
            sc.data = data;
            sc.avail = {qMakePair(qint64(0), qint64(262144))};
            emit g->sourcesFound(id, {g->addSource(QStringLiteral("gnut:part"), sc, QStringLiteral("192.0.2.203:6346"))});
            QVERIFY(QTest::qWaitFor([&] { return env.info(id).done >= 262144; }, 8000));
            for (TestSource *t : std::as_const(g->sources))
                if (t) t->close();
            QTest::qWait(300);
            vote(p, {Y, Y});
            QVERIFY(none(2000));
            QVERIFY(env.info(id).done >= 262144);
        } else if (row == "another network") {
            vote(g, {Y});                                // the key means nothing from another plugin
            QTRY_VERIFY_WITH_TIMEOUT(g->source(QStringLiteral("ed3k:v1")), 5000);   // opened, failed, its key ignored
            vote(p, {Y});
            QVERIFY(none(2000));
        } else if (row == "a source in use") {
            SourceConfig sc;
            sc.data = data;
            sc.queuedMs = 60000;                         // in its uploader's queue
            emit g->sourcesFound(id, {g->addSource(QStringLiteral("gnut:ready"), sc, QStringLiteral("192.0.2.200:6346"))});
            QTest::qWait(500);
            QTRY_VERIFY_WITH_TIMEOUT(g->source(QStringLiteral("gnut:ready")), 5000);   // opened
            vote(p, {Y, Y});
            QVERIFY(none(2000));
        } else if (row == "back on the link's size" || row == "back after the trial") {
            vote(p, {Y, Y});
            QVERIFY(switched());
            if (row == "back on the link's size") vote(p, {X});
            QVERIFY(QTest::qWaitFor([&] { return notices->size() == 2 && env.info(id).size == X; }, 8000));
            const QString back = notices->at(1).at(1).toString();
            if (row == "back on the link's size")
                QCOMPARE(back, QStringLiteral("'x.bin': a source has the file at the link's size, %1 bytes. It starts again with that size and keeps it.").arg(X));
            else
                QCOMPARE(back, QStringLiteral("'x.bin': nothing proved %1 bytes within 4 s. It starts again with the link's size, %2 bytes, and keeps it.").arg(Y).arg(X));
            vote(p, {Y, Y, Y});                          // never another size again
            QTest::qWait(2000);
            QCOMPARE(notices->size(), 2);
            QCOMPARE(env.info(id).size, X);
            QCOMPARE(env.info(id).hashes.blake3, r.hashes.blake3);
        } else if (row == "held is no proof" || row == "proven by the plugin") {
            // review of 1107f1a: a final block held is not a proof; the plugin's word that it checked one is
            vote(p, {Y, Y});
            QVERIFY(switched());
            SourceConfig sc;                             // the end of a Y-byte file of garbage: its final block
            sc.data = etest::randomBytes(int(Y), 8);
            sc.avail = {qMakePair(Y - 1000, Y)};
            if (row == "proven by the plugin") sc.extra.insert(QStringLiteral("sizeProven"), Y);
            emit p->sourcesFound(id, {p->addSource(QStringLiteral("ed3k:end"), sc, QStringLiteral("192.0.2.201:4680"))});
            QVERIFY(QTest::qWaitFor([&] { return env.info(id).done > 0; }, 8000));
            vote(p, {X});
            if (row == "held is no proof") {
                QVERIFY(QTest::qWaitFor([&] { return notices->size() == 2 && env.info(id).size == X; }, 8000));
            } else {
                QTest::qWait(5000);                      // past the trial too
                QCOMPARE(notices->size(), 1);
                QCOMPARE(env.info(id).size, Y);
                p->configs[QStringLiteral("ed3k:end")].failOpen = true;   // gone: the proof is what was saved
                env.engineDown(true);
                env.engineUp();
                notices = std::make_unique<QSignalSpy>(env.engine.get(), &DownloadEngine::downloadNotice);
                vote(p, {X});
                QTest::qWait(5000);
                QVERIFY(notices->isEmpty());
                QCOMPARE(env.info(id).size, Y);
            }
        } else if (row == "Restart Download, a link-size answer") {
            vote(p, {X});                                // forbids another size for this start
            QTest::qWait(500);
            vote(p, {Y, Y});
            QVERIFY(none(1500));
            p->configs[QStringLiteral("ed3k:v1")].extraWhenFailed = false;   // that source answers no more
            QVERIFY(env.engine->restartDownload(id));   // the user's fresh start: its answer is forgotten
            QVERIFY(QTest::qWaitFor([&] { return !notices->isEmpty() && env.info(id).size == Y; }, 5000));
        } else if (row == "Restart Download") {
            vote(p, {Y, Y});
            QVERIFY(switched());
            QVERIFY(env.engine->restartDownload(id));
            QTRY_COMPARE_WITH_TIMEOUT(env.info(id).size, X, 5000);
            // [del-611] the restart says what went once its old data went (through the disposer, a moment later)
            QVERIFY(QTest::qWaitFor([&] { return notices->size() == 2 && notices->at(1).at(1).toString().contains(QStringLiteral("starts again from zero")); }, 5000));
            notices->clear();
            vote(p, {Y, Y});                             // the other size was not tried in this start
            QVERIFY(switched());
        } else if (row == "program restart") {
            vote(p, {Y, Y});
            QVERIFY(switched());
            env.engineDown(true);
            env.engineUp();
            notices = std::make_unique<QSignalSpy>(env.engine.get(), &DownloadEngine::downloadNotice);
            QCOMPARE(env.info(id).size, Y);
            QVERIFY(env.info(id).hashes.sha1.isEmpty());   // the root only, under Y
            // the link's size, its hashes and the trial were kept over the restart
            QVERIFY(QTest::qWaitFor([&] { return notices->size() == 1 && env.info(id).size == X; }, 8000));
            QVERIFY(notices->first().at(1).toString().contains(QStringLiteral("nothing proved %1 bytes").arg(Y)));
            QCOMPARE(env.info(id).hashes.sha1, r.hashes.sha1);
        } else if (row == "crash loop") {
            // [ed3k-12] review Low 2: restarts about every second for 5 s do not extend the trial of 8 s. Kept: the
            // way back comes 8 s after the switch (allowed up to 10.5 s on a loaded machine); re-armed at each
            // start it would come 8 s after the last restart, 13 s or later
            vote(p, {Y, Y});
            QVERIFY(switched());
            QElapsedTimer since;
            since.start();
            int restarts = 0;
            while (since.elapsed() < 5000) {
                QTest::qWait(1000);
                env.engineDown(true);
                env.engineUp();
                notices = std::make_unique<QSignalSpy>(env.engine.get(), &DownloadEngine::downloadNotice);
                ++restarts;
            }
            QVERIFY2(restarts >= 3, qPrintable(QString::number(restarts)));
            QCOMPARE(env.info(id).size, Y);                  // still on trial
            QVERIFY(QTest::qWaitFor([&] { return env.info(id).size == X; }, int(qMax<qint64>(0, 10500 - since.elapsed()))));
            QVERIFY(since.elapsed() >= 7500);
            // [del-611] said once the part file of the other size went (through the disposer, a moment after the switch)
            QVERIFY(QTest::qWaitFor([&] { return !notices->isEmpty(); }, 5000));
            QVERIFY(notices->size() == 1 && notices->first().at(1).toString().contains(QStringLiteral("nothing proved %1 bytes").arg(Y)));
        } else if (row == "repair in place") {
            SourceConfig sc;                             // the file from a source, then damaged in the library
            sc.data = data;
            const SearchSource good = p->addSource(QStringLiteral("ed3k:good"), sc, QStringLiteral("192.0.2.202:4680"));
            emit p->sourcesFound(id, {good});
            QVERIFY2(env.waitDone(id, 20000), qPrintable(env.info(id).statusText));
            const QString path = env.info(id).savePath;
            p->configs[good.uri].failOpen = true;        // gone now
            QByteArray bad = data;
            for (int i = 0; i < bad.size(); i += 4096) bad[i] = char(bad[i] ^ 0x5a);
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(bad);
            f.close();
            QVERIFY(env.engine->verifyDownload(id));
            QVERIFY(QTest::qWaitFor([&] { return env.info(id).state != TransferState::Completed && !env.info(id).statusText.contains("Verif"); }, 15000));
            notices->clear();
            vote(p, {Y, Y});
            QTest::qWait(2000);
            QVERIFY(p->source(QStringLiteral("ed3k:v2")));   // the votes were counted by a running download
            QVERIFY(QFileInfo::exists(path));             // the library file stays where it is
            QCOMPARE(QFileInfo(path).size(), X);
            QVERIFY2(notices->isEmpty(), qPrintable(notices->isEmpty() ? QString() : notices->first().at(1).toString()));
        } else if (row == "manually resumed") {
            const QString path = QDir(env.root).filePath(QStringLiteral("mine.bin"));   // the user's file, empty
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.close();
            DownloadRequest r2 = r;
            const QByteArray other = etest::randomBytes(X, 9);
            r2.hashes.blake3 = mx::hash::Blake3::hash(other);
            r2.hashes.sha1 = QCryptographicHash::hash(other, QCryptographicHash::Sha1);
            id = env.engine->resumeDownload(r2, path);
            QVERIFY(!id.isEmpty());
            vote(p, {Y, Y});
            QTest::qWait(2000);
            QVERIFY(p->source(QStringLiteral("ed3k:v2")));
            QVERIFY(QFileInfo::exists(path));             // the user's file stays
            QVERIFY2(notices->isEmpty(), qPrintable(notices->isEmpty() ? QString() : notices->first().at(1).toString()));
        } else if (row.endsWith(" on trial") || row.endsWith(" control")) {
            // review of 1107f1a, experiment F: a source of another network, found by the link's hashes and still
            // connecting at the switch, has a Y-byte file of garbage and serves its end (control: the right file).
            // While Y is on trial it is not used; an ed3k source with the link's size brings the download back
            TestPlugin *other = row.startsWith("HTTP") ? web : g;
            const QString uri = row.startsWith("HTTP") ? QStringLiteral("http://192.0.2.150/x.bin") : QStringLiteral("gnut:other");
            SourceConfig sc;
            sc.openDelayMs = 1500;
            if (row.endsWith(" on trial")) {
                sc.data = etest::randomBytes(int(Y), 8);
                sc.avail = {qMakePair(Y - 1000, Y)};
            } else {
                sc.data = data;
            }
            emit other->sourcesFound(id, {other->addSource(uri, sc, QStringLiteral("192.0.2.150:6346"))});
            QTest::qWait(100);
            vote(p, {Y, Y});
            QVERIFY(switched());
            QTest::qWait(3000);
            QCOMPARE(other->served(uri), 0);             // nothing of it while Y is on trial
            vote(p, {X});
            QVERIFY(QTest::qWaitFor([&] { return notices->size() == 2 && env.info(id).size == X; }, 8000));
            if (row.endsWith(" control")) {              // asked again at the link's size: it completes
                QVERIFY2(env.waitDone(id, 20000), qPrintable(env.info(id).statusText));
                QVERIFY(other->served(uri) > 0);
            }
        }
        env.engineDown(true);
    }

    void engineRefusesAnotherFile()
    {
        // bytes from anywhere that do not make the file of this root are never a finished download
        Env env(QStringLiteral("ed3k-wrong"));
        env.settings.setValue(keys::ed3k::Enabled, true);
        auto *p = env.addPlugin(Net::Ed3k, NetworkPlugin::CanFetchRanges);
        const QByteArray data = etest::randomBytes(2 * 1000 * 1000, 5);
        SourceConfig sc;
        sc.data = etest::randomBytes(2 * 1000 * 1000, 6);
        const SearchSource s = p->addSource(QStringLiteral("ed3k:x"), sc, QStringLiteral("192.0.2.9:4680"));
        env.engineUp();
        DownloadRequest r;
        r.name = "x.bin";
        r.size = data.size();
        r.hashes.blake3 = mx::hash::Blake3::hash(data);
        r.sources << s;
        const QString id = env.engine->download(r);
        QVERIFY(!env.waitDone(id, 8000));
        QVERIFY(env.info(id).hashes.blake3 == r.hashes.blake3);
        sc.data = data;
        const SearchSource good = p->addSource(QStringLiteral("ed3k:y"), sc, QStringLiteral("192.0.2.10:4680"));
        emit p->sourcesFound(id, {good});
        QVERIFY2(env.waitDone(id, 60000), qPrintable(env.info(id).statusText));
        QCOMPARE(readFile(env.info(id).savePath), data);
    }

    void storedSourceKeepsMergedExtras()
    {
        // our reviewer's Low 2 on f35c10b: the stored source is written only when something is not stored yet; what a
        // search merged into a known source while it works must still reach the database (and so a restart)
        Env env(QStringLiteral("ed3k-merged"));
        env.settings.setValue(keys::ed3k::Enabled, true);
        auto *p = env.addPlugin(Net::Ed3k, NetworkPlugin::CanFetchRanges);
        const QByteArray data = etest::randomBytes(1200 * 1000, 8);
        SourceConfig sc;
        sc.data = data;
        sc.bytesPerSec = 150 * 1000;
        sc.pref = 64 * 1024;
        sc.extra.insert(QStringLiteral("etag"), QStringLiteral("e1"));   // what the connection says once Ready
        const SearchSource s = p->addSource(QStringLiteral("ed3k:m"), sc, QStringLiteral("192.0.2.11:4680"));
        env.engineUp();
        DownloadRequest r;
        r.name = "m.bin";
        r.size = data.size();
        r.hashes.blake3 = mx::hash::Blake3::hash(data);
        r.sources << s;
        const QString id = env.engine->download(r);
        const auto stored = [&](const QString &key) {
            for (const SourceRecord &x : DownloadsDao(env.db.get()).sources(id))
                if (x.source.uri == s.uri && x.source.extra.contains(key)) return true;
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(stored(QStringLiteral("etag")), 10000);
        SearchSource again = s;                                       // the same source found again, with more said
        again.extra.insert(QStringLiteral("note"), QStringLiteral("found again"));
        emit p->sourcesFound(id, {again});
        QTRY_VERIFY_WITH_TIMEOUT(stored(QStringLiteral("note")), 6000);
        QVERIFY(env.info(id).state != TransferState::Completed);       // stored while the source worked
        QVERIFY2(env.waitDone(id, 60000), qPrintable(env.info(id).statusText));
    }
};

QTEST_GUILESS_MAIN(TstEd3kCore)
#include "tst_ed3k_core.moc"

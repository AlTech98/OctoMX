// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the BitTorrent DHT (bt_map.cpp, mx/maps/bittorrent_map.h): what a made state becomes; and with the
// program's session in a DHT of this test (fake_dht.h: a network namespace of its own, skipped where none can be made)
// that nothing is asked while nobody watches, that nodes and buckets agree, that a lookup for an own torrent has its
// name, and that reading the map puts nothing on the network.
#include <QtTest/QtTest>

#include "bt_map.h"
#include "bt_plugin_impl.h"
#include "bt_test_util.h"
#include "fake_dht.h"
#include "mx/maps/bittorrent_map.h"

using namespace bttest;
using namespace dhttest;
using namespace mx;

namespace {
QByteArray id20(const char *firstHex)
{
    QByteArray b = QByteArray::fromHex(firstHex);
    return b + QByteArray(20 - b.size(), '\0');
}
QString noName(const QByteArray &) { return {}; }

const MapNode *nodeAt(const NetworkMap &m, const QString &id)
{
    for (const MapNode &n : m.nodes)
        if (n.id == id) return &n;
    return nullptr;
}
int sum(const QVariant &l)
{
    int s = 0;
    for (const QVariant &v : l.toList()) s += v.toInt();
    return s;
}
qint64 counter(const NetworkPlugin &p, const QString &name)
{
    for (const MapCounter &c : p.mapCounters())
        if (c.name == name) return c.value;
    return -1;
}
}

class TstBtMap : public QObject {
    Q_OBJECT
private slots:
    void aMadeState();
    void limits();
    void inADhtOfItsOwn();
    void closingWhileAnAnswerIsOnItsWay();
};

void TstBtMap::aMadeState()
{
    bt::DhtTable v6;
    v6.ipv6 = true;
    v6.local = QStringLiteral("[2001:db8::1]:6881");
    v6.ownId = id20("ff");
    v6.inUse = {1};
    v6.spare = {0};
    v6.live = {{id20("00"), QStringLiteral("[2001:db8::7]:6881")}};
    v6.lookups = {{id20("ab"), "get_peers", 1, 2, 3, 4}};
    bt::DhtTable v4;
    v4.local = QStringLiteral("192.0.2.1:6881");
    v4.ownId = id20("f0");
    v4.inUse = {1, 0, 0, 0, 1};
    v4.spare = {2, 0, 0, 0, 0};
    v4.live = {{id20("70"), QStringLiteral("198.51.100.4:6881")}, {id20("f8"), QStringLiteral("198.51.100.5:1024")}};
    v4.lookups = {{id20("ab"), "get_peers", 3, 41, 6, 12}, {id20("ab"), "get_peers", 1, 0, 0, 9}, {id20("f1"), "bootstrap", 1, 0, 0, 0},
                  {id20("01"), "sample_infohashes", 0, 0, 0, 0}};
    bt::DhtTable second = v4;                  // another connection that knows one of the same nodes
    second.local = QStringLiteral("192.0.2.9:6881");
    second.live = {v4.live.first()};
    second.lookups.clear();

    bt::MapMemory memory;
    const auto name = [](const QByteArray &h) { return h == id20("ab") ? QStringLiteral("Sintel\n (2010)") : QString(); };
    const NetworkMap m = bt::dhtMap({v6, second, v4}, memory, name, 5, 1000);
    QCOMPARE(m.net, Net::BitTorrent);
    const QVariantList tables = m.figures.value(btmap::kTables).toList();
    QCOMPARE(tables.size(), 3);                // IPv4 first
    QCOMPARE(tables.at(0).toMap().value(btmap::kKey).toString(), v4.local);
    QCOMPARE(tables.at(0).toMap().value(btmap::kOwnId).toByteArray(), v4.ownId);
    QCOMPARE(tables.at(0).toMap().value(btmap::kInUse).toList(), (QVariantList{1, 0, 0, 0, 1}));
    QCOMPARE(tables.at(0).toMap().value(btmap::kSpare).toList(), (QVariantList{2, 0, 0, 0, 0}));
    QCOMPARE(tables.at(0).toMap().value(btmap::kRunning).toInt(), 4);
    QVERIFY(tables.at(2).toMap().value(btmap::kIpv6).toBool());
    QCOMPARE(m.figures.value(btmap::kStored).toInt(), 5);

    QCOMPARE(m.nodes.size(), 4);               // the node of both IPv4 tables once in each
    const MapNode *far = nodeAt(m, QStringLiteral("198.51.100.4:6881")), *near = nodeAt(m, QStringLiteral("198.51.100.5:1024"));
    QVERIFY(far && near);
    QCOMPARE(far->place, QByteArray::fromHex("8000000000000000"));   // XOR with the own ID of its table
    QCOMPARE(near->place, QByteArray::fromHex("0800000000000000"));
    QCOMPARE(far->extra.value(btmap::kTable).toString(), v4.local);
    QCOMPARE(near->extra.value(btmap::kNodeId).toByteArray(), id20("f8"));
    QCOMPARE(m.nodes.first().id, near->id);    // the closest first
    QCOMPARE(far->since, 1000);

    QCOMPARE(m.runs.size(), 5);
    int named = 0, refresh = 0, other = 0;
    QSet<QString> runIds;
    for (const MapRun &r : m.runs) {
        runIds << r.id;
        QCOMPARE(r.started, 1000);
        QVERIFY(r.steps.isEmpty());
        named += r.kind == btmap::FindPeers && r.subject == QStringLiteral("Sintel (2010)");
        refresh += r.kind == btmap::Refresh && r.subject.isEmpty();
        other += r.kind == btmap::OtherLookup;
        const QVariantMap l = m.figures.value(btmap::kLookups).toMap().value(r.id).toMap();
        QVERIFY(!l.isEmpty());
        QCOMPARE(r.asked, r.answered + l.value(btmap::kWaiting).toInt() + l.value(btmap::kTimeouts).toInt());
        if (r.answered == 41) QCOMPARE(l.value(btmap::kLeft).toInt(), 12);
    }
    QCOMPARE(runIds.size(), 5);
    QCOMPARE(named, 3);
    QCOMPARE(refresh, 1);
    QCOMPARE(other, 1);

    // later: what stayed keeps the time it was seen first, what left and came back is new, the same state is no change
    QVERIFY(bt::dhtMap({v4, second, v6}, memory, name, 5, 2000) == m);
    v4.live.removeFirst();
    bt::dhtMap({v4}, memory, name, 5, 3000);
    v4.live.prepend({id20("70"), QStringLiteral("198.51.100.4:6881")});
    const NetworkMap back = bt::dhtMap({v4}, memory, name, 5, 4000);
    QCOMPARE(nodeAt(back, QStringLiteral("198.51.100.4:6881"))->since, 4000);
    QCOMPARE(nodeAt(back, QStringLiteral("198.51.100.5:1024"))->since, 1000);
    QVERIFY(bt::dhtMap({}, memory, noName, 0, 5000).figures.isEmpty());
}

void TstBtMap::limits()
{
    bt::DhtTable t;
    t.ownId = QByteArray(20, '\0');
    t.local = QStringLiteral("192.0.2.1:6881");
    for (int i = 0; i < kMapMaxNodes + 50; ++i) {
        QByteArray id(20, '\0');
        id[0] = char(i >> 8);
        id[1] = char(i);
        id[2] = 1;
        t.live.prepend({id, QStringLiteral("10.%1.%2.1:6881").arg(i / 256).arg(i % 256)});
    }
    for (int i = 0; i < kMapOwnRuns + 7; ++i) t.lookups << bt::DhtTable::Lookup{QByteArray(20, char(i)), "get_peers", 1, 0, 0, 0};
    bt::MapMemory memory;
    const NetworkMap m = bt::dhtMap({t}, memory, noName, 0, 1);
    QCOMPARE(m.nodes.size(), kMapMaxNodes);
    QCOMPARE(m.nodesLeftOut, 50);
    QVERIFY(nodeAt(m, QStringLiteral("10.0.0.1:6881")));            // the closest ones stay
    QCOMPARE(m.runs.size(), kMapOwnRuns);
    QCOMPARE(m.figures.value(btmap::kLookups).toMap().size(), kMapOwnRuns);
    QCOMPARE(m.figures.value(btmap::kTables).toList().first().toMap().value(btmap::kRunning).toInt(), kMapOwnRuns + 7);
}

void TstBtMap::inADhtOfItsOwn()
{
    if (!inNamespace()) {
        QString skip;
        int rc = -1;
        if (!runInNamespace("inADhtOfItsOwn", &skip, &rc)) QSKIP(qPrintable(skip));
        QVERIFY2(rc == 0, "the run in its own network namespace failed (its lines above)");
        return;
    }
    FakeDht dht;
    QVERIFY2(dht.start(512), "the DHT nodes could not bind their addresses");
    const QString root = freshDir(QStringLiteral("map"));
    makeFile(root + QStringLiteral("/dl/Tears of Steel.bin"), 300000, 11);
    Node a(root + QStringLiteral("/a"));
    a.create();
    a.settings.setValue(QString(keys::connection::BindInterface), QStringLiteral("10.99.0.1"));
    a.settings.setValue(QString(keys::bt::Dht), true);
    a.settings.setValue(QString(keys::bt::DhtBootstrapNodes), dht.bootstrap(8));
    NetworkPlugin *p = a.plugin.get();
    QVERIFY(p->hasMap());
    QSignalSpy ready(p, &NetworkPlugin::mapReady);
    QVERIFY(a.start());
    QVERIFY2(QTest::qWaitFor([&] { return p->status().peers >= 60; }, 60000), qPrintable(QString::number(p->status().peers)));

    // nobody watches: no map; the counters count all the same
    QTest::qWait(2500);
    QCOMPARE(ready.count(), 0);
    QVERIFY(p->networkMap().nodes.isEmpty());
    QVERIFY(counter(*p, btmap::kNodes) >= 60);
    QVERIFY(counter(*p, btmap::kFindPeersOut) > 0);
    QCOMPARE(p->mapCounters().size(), 9);      // every name is one libtorrent has

    p->setMapWatched(true);
    QVERIFY(ready.wait(5000));
    const auto agrees = [&](const NetworkMap &m) {
        const QVariantList tables = m.figures.value(btmap::kTables).toList();
        if (tables.size() != 1) return false;
        const QVariantMap t = tables.first().toMap();
        QList<int> per(t.value(btmap::kInUse).toList().size());
        for (const MapNode &n : m.nodes) {
            const QByteArray id = n.extra.value(btmap::kNodeId).toByteArray();
            // the last bucket holds everything that is closer
            ++per[qMin(int(per.size()) - 1, prefixLen(id, t.value(btmap::kOwnId).toByteArray()))];
        }
        for (int i = 0; i < per.size(); ++i)
            if (per.at(i) != t.value(btmap::kInUse).toList().at(i).toInt()) return false;
        return m.nodes.size() >= 60 && sum(t.value(btmap::kInUse)) == m.nodes.size();
    };
    // the two answers are a moment apart: a node may come or go between them, so not every reading agrees
    QVERIFY(QTest::qWaitFor([&] { return agrees(p->networkMap()); }, 15000));
    const NetworkMap m = p->networkMap();
    for (const MapNode &n : m.nodes) {
        bool known = false;                    // a node of the DHT, with its own ID and address
        for (const FakeDht::N &x : dht.nodes)
            known = known || (n.address == x.addr.toString() + QStringLiteral(":6881") && n.extra.value(btmap::kNodeId).toByteArray() == x.id);
        QVERIFY2(known, qPrintable(n.address));
    }
    const QVariantList inUse = m.figures.value(btmap::kTables).toList().first().toMap().value(btmap::kInUse).toList();
    for (int i = 0; i < inUse.size(); ++i) QVERIFY2(inUse.at(i).toInt() <= btmap::bucketRoom(i), qPrintable(QString::number(i)));

    // reading sends nothing: 300 readings in a row, against what the DHT sends by itself in that time
    QTest::qWait(3000);
    const qint64 before = dht.raw;
    QElapsedTimer w;
    w.start();
    for (int i = 0; i < 300; ++i) {
        const int had = int(ready.count());
        static_cast<bt::BtPlugin *>(p)->askMapForTests();
        QVERIFY(QTest::qWaitFor([&] { return ready.count() > had; }, 5000));
        p->networkMap();
    }
    QTest::qWait(200);                         // a packet on its way
    const qint64 packets = dht.raw - before;
    qInfo("300 readings of %d nodes in %lld ms: %lld packets of the DHT itself", int(p->networkMap().nodes.size()),
          static_cast<long long>(w.elapsed()), static_cast<long long>(packets));
    QVERIFY2(packets < 60, qPrintable(QString::number(packets)));

    // a lookup for an own torrent has its name
    QString err;
    const QString id = a.be->addTorrent(QString(), makeTorrent(root + QStringLiteral("/dl/Tears of Steel.bin"), 0), root + QStringLiteral("/dl"), false, {}, &err);
    QVERIFY2(!id.isEmpty(), qPrintable(err));
    bool found = false;
    QElapsedTimer t;
    t.start();
    while (!found && t.elapsed() < 30000) {
        static_cast<bt::BtPlugin *>(p)->askMapForTests();
        QTest::qWait(2);
        for (const MapRun &r : p->networkMap().runs)
            if (r.target == QByteArray::fromHex(id.toLatin1())) {
                QCOMPARE(r.kind, int(btmap::FindPeers));
                QCOMPARE(r.subject, QStringLiteral("Tears of Steel.bin"));
                found = true;
            }
    }
    QVERIFY2(found, "the lookup for the torrent was never seen");

    // no longer watched: no more maps
    p->setMapWatched(false);
    QTest::qWait(300);
    ready.clear();
    QTest::qWait(2500);
    QCOMPARE(ready.count(), 0);
    // switched off for BitTorrent while watched: the map is empty
    p->setMapWatched(true);
    QVERIFY(ready.wait(5000));
    a.settings.setValue(QString(keys::bt::Dht), false);
    QVERIFY(QTest::qWaitFor([&] { return p->networkMap().figures.isEmpty() && p->networkMap().nodes.isEmpty(); }, 10000));
    p->stop();
    QVERIFY(p->networkMap().nodes.isEmpty());
}

void TstBtMap::closingWhileAnAnswerIsOnItsWay()
{
    const QString root = freshDir(QStringLiteral("map-close"));
    for (int i = 0; i < 6; ++i) {
        Node a(root + QStringLiteral("/n%1").arg(i));
        a.create();
        a.settings.setValue(QString(keys::bt::Dht), true);
        a.settings.setValue(QString(keys::bt::DhtBootstrapNodes), QStringList());
        QVERIFY(a.start());
        a.plugin->setMapWatched(true);
        for (int k = 0; k < 20; ++k) static_cast<bt::BtPlugin *>(a.plugin.get())->askMapForTests();
        if (i % 2) QTest::qWait(i);
        if (i > 3) a.plugin->stop();
        a.destroy();
    }
}

QTEST_GUILESS_MAIN(TstBtMap)
#include "tst_bt_map.moc"

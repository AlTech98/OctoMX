// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of ed3k (mx/maps/ed3k_map.h) as the real plugin gives it: what every connection is for, the routing
// table, how far the own files are published, and that reading it sends nothing. All on this computer in a named test
// network that cannot reach the public one. Only generated data.
#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include "ed3k_test_util.h"
#include "mx/maps/ed3k_map.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"

namespace m = mx::ed3kmap;

namespace {

struct Router {
    std::unique_ptr<Node> n;
    Contact contact;
    Router()
    {
        Node::Options o;
        o.network = kNet;
        o.agent = "router";
        o.router = true;                               // in the test network a local address is open
        o.storeNeedsContacts = 1;
        n = std::make_unique<Node>(Identity::generate(), o);
        auto *s = new QUdpSocket;
        if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
        n->start(s);
        contact = {n->id(), n->adopted()};
    }
};

QString hex(const QByteArray &id) { return QString::fromLatin1(id.toHex()); }

const MapNode *nodeOf(const NetworkMap &map, const QByteArray &id)
{
    for (const MapNode &n : map.nodes)
        if (n.id == hex(id)) return &n;
    return nullptr;
}

int openNodes(const NetworkMap &map, int kind)
{
    return int(std::count_if(map.nodes.cbegin(), map.nodes.cend(),
                             [kind](const MapNode &n) { return n.kind == kind && n.extra.value(m::Open).toBool(); }));
}

// the user's own node is behind a router that lets nobody in: it needs relays
void closedUser(User &u, const QList<Contact> &nodes)
{
    u.p->start();
    u.p->node()->setClosedForTests(true);
    for (const Contact &c : nodes) u.p->addServer(nodeLink(c), {});
}

SearchSource sourceThroughRelays(const User &u)
{
    PeerAddr a;
    a.id = u.p->node()->id();
    a.relays = u.p->node()->relays();
    SearchSource s;
    s.net = Net::Ed3k;
    s.uri = peerUri(a);
    return s;
}

} // namespace

class TstEd3kMap : public QObject {
    Q_OBJECT
private slots:
    void anOffNetworkHasNoMap()
    {
        User u;
        QVERIFY(u.p->hasMap());
        const NetworkMap map = u.p->networkMap();
        QCOMPARE(map.net, Net::Ed3k);
        QVERIFY(map.nodes.isEmpty());
        QVERIFY(map.figures.isEmpty());
    }

    // two relays, the index node, and a file that goes through a hole the relay helped to make
    void aLeafBehindAClosedRouter()
    {
        Router r1, r2;
        User a, b;
        const QByteArray content = randomBytes(3 * int(kBlock));
        const SharedFile f = a.lib.add("Big.Buck.Bunny.test.mkv", content);
        const QByteArray root = knownTree(a.dir.filePath("ed3k"), a.lib, f);
        a.p->setSharedFiles({f});
        closedUser(a, {r1.contact, r2.contact});
        QTRY_COMPARE_WITH_TIMEOUT(a.p->node()->relays().size(), 2, 20000);
        NetworkMap map = a.p->networkMap();
        QCOMPARE(openNodes(map, m::Relay), 2);
        for (const Router *r : {&r1, &r2}) {
            const MapNode *n = nodeOf(map, r->n->id());
            QVERIFY(n);
            QCOMPARE(n->kind, int(m::Relay));
            QCOMPARE(n->extra.value(m::Roles).toInt(), int(m::RoleRelay | m::RoleRouter));
            QCOMPARE(n->name, QStringLiteral("router"));
            QCOMPARE(n->address, r->contact.ep.toString());
            QVERIFY(!n->inbound);
            QVERIFY(n->via.isEmpty());
            QVERIFY(n->answerMs >= 0);                  // a Relay or a KadRequest was answered
            const qint64 age = map.taken - n->since;
            QVERIFY2(age >= -2000 && age < 60000, qPrintable(QString::number(age)));
        }
        QVERIFY(map.figures.value(m::ReachNow).toInt() == m::ReachNotConfirmed || map.figures.value(m::ReachNow).toInt() == m::ReachClosed);
        QVERIFY(map.figures.value(m::Reachable).toBool());
        QCOMPARE(map.figures.value(m::OwnId).toString(), hex(a.p->node()->id()));
        QVERIFY(!map.figures.value(m::Serves).toBool());
        QVERIFY(!map.figures.contains(m::Records));

        // b takes the file: both sides know who introduced them
        b.p->start();
        FileHashes h;
        h.blake3 = root;
        b.p->findSources("d1", h, content.size(), "Bunny as b calls it.mkv");
        Fetch get(b.p->openSource("d1", h, content.size(), sourceThroughRelays(a)), content.size(), kBlock);
        QTRY_VERIFY2_WITH_TIMEOUT(get.done > 0 || !get.error.isEmpty(), qPrintable(get.s->stateText()), 30000);
        QCOMPARE(get.error, QString());
        const QStringList relays{hex(r1.n->id()), hex(r2.n->id())};
        const NetworkMap at = b.p->networkMap(), from = a.p->networkMap();
        const MapNode *up = nodeOf(at, a.p->node()->id()), *down = nodeOf(from, b.p->node()->id());
        QVERIFY(up && down);
        QCOMPARE(up->kind, int(m::User));
        QVERIFY2(relays.contains(up->via), qPrintable(up->via));
        QCOMPARE((up->extra.value(m::Downloads).toStringList() + up->extra.value(m::WaitsFor).toStringList()),
                 QStringList{"Bunny as b calls it.mkv"});
        QCOMPARE(down->kind, int(m::User));
        QCOMPARE(down->via, up->via);
        QVERIFY(up->inbound != down->inbound);
        const QString file = down->extra.value(m::Upload).toString() + down->extra.value(m::UploadWaits).toString();
        QCOMPARE(file, f.name);
        // the relays are still relays, and the connection of the file does not count as one
        QCOMPARE(openNodes(from, m::Relay), 2);
        QTRY_VERIFY_WITH_TIMEOUT(get.done == content.size(), 20000);
        QVERIFY(get.got == content);
    }

    void reachableAndBack()
    {
        Router r;
        User u;
        closedUser(u, {r.contact});
        QTRY_COMPARE_WITH_TIMEOUT(u.p->node()->relays().size(), 1, 20000);
        QCOMPARE(openNodes(u.p->networkMap(), m::Relay), 1);
        u.p->node()->setClosedForTests(false);
        NetworkMap map = u.p->networkMap();
        QCOMPARE(map.figures.value(m::ReachNow).toInt(), int(m::ReachOpen));
        QVERIFY(map.figures.value(m::Reachable).toBool());
        u.p->node()->setClosedForTests(true);
        map = u.p->networkMap();
        QVERIFY(map.figures.value(m::ReachNow).toInt() != m::ReachOpen);
    }

    void anIndexNodeIsOneAndTheFilesAreCounted()
    {
        User u;
        const SharedFile f1 = u.lib.add("Lighthouse keeper.txt", "one"), f2 = u.lib.add("Lighthouse garden.txt", "two");
        for (const SharedFile &f : {f1, f2}) knownTree(u.dir.filePath("ed3k"), u.lib, f);
        u.p->setSharedFiles({f1, f2});
        u.p->start();
        NetworkMap map = u.p->networkMap();
        QVERIFY(!map.figures.value(m::CanStore).toBool());        // no node is known
        QCOMPARE(map.figures.value(m::PlacesDone).toInt(), 0);
        IndexNode index;
        u.p->addServer(nodeLink(index.contact), {});
        QTRY_COMPARE_WITH_TIMEOUT(u.p->networkMap().figures.value(m::PlacesDone).toInt(), 2, 30000);
        // lighthouse, keeper, garden (and what else the program makes of the names), all stored at the end
        QTRY_VERIFY_WITH_TIMEOUT(u.p->networkMap().figures.value(m::WordsDone).toInt() >= 3
                                     && u.p->networkMap().figures.value(m::WordsWaiting).toInt() == 0, 60000);
        map = u.p->networkMap();
        QCOMPARE(map.figures.value(m::FilesRead).toInt(), 2);
        QCOMPARE(map.figures.value(m::FilesWaiting).toInt(), 0);
        QCOMPARE(map.figures.value(m::PlacesWaiting).toInt(), 0);
        QCOMPARE(map.figures.value(m::PlacesFailed).toInt(), 0);
        QCOMPARE(map.figures.value(m::WordsFull).toInt(), 0);
        QCOMPARE(map.figures.value(m::WordsFailed).toInt(), 0);
        const MapNode *n = nodeOf(map, index.contact.id);
        QVERIFY(n);
        QCOMPARE(n->kind, int(m::IndexNode));
        QVERIFY(n->extra.value(m::Roles).toInt() & m::RoleIndex);
        // the same answer as the Shared Files page (sourceRecord): a clock set forward ends no record, a sleep does
        const auto back = qScopeGuard([] { Publisher::s_clockShift = 0; Kad::s_sleepForTests = 0; });
        Publisher::s_clockShift = 6 * 3600;
        QCOMPARE(u.p->networkMap().figures.value(m::PlacesDone).toInt(), 2);
        Kad::s_sleepForTests = 6 * 3600 * 1000;
        QCOMPARE(u.p->networkMap().figures.value(m::PlacesDone).toInt(), 0);
    }

    // a word nobody had room for counts as published for the protocol: the map says what became of it
    void aStoreAnsweredFull()
    {
        User u;
        const SharedFile f = u.lib.add("Lighthouse keeper.txt", "one");
        knownTree(u.dir.filePath("ed3k"), u.lib, f);
        IndexNode index;
        index.n->kad()->answerHookForTests = [](const KadRequestMsg &q, KadAnswerMsg *a) {
            if (!q.store) return;
            if (q.kind == int(Kind::Source)) a->results = {quint64(BusyResult)};
            else for (quint64 &x : a->results) x = quint64(Full);
        };
        u.p->setSharedFiles({f});
        u.p->start();
        u.p->addServer(nodeLink(index.contact), {});
        QTRY_VERIFY_WITH_TIMEOUT(u.p->networkMap().figures.value(m::WordsFull).toInt() >= 2, 60000);
        QTRY_COMPARE_WITH_TIMEOUT(u.p->networkMap().figures.value(m::PlacesFailed).toInt(), 1, 60000);
        QCOMPARE(u.p->networkMap().figures.value(m::WordsDone).toInt(), 0);
        QCOMPARE(u.p->networkMap().figures.value(m::PlacesDone).toInt(), 0);
    }

    // this computer works for others
    void aRouterThatKeepsRecords()
    {
        SimpleSettings s;
        s.setValue(keys::ed3k::Port, 0);
        s.setValue(keys::ed3k::Router, true);
        s.setValue(keys::ed3k::IndexNode, false);
        s.setValue(keys::ed3k::SeedFromEd2k, false);
        User r;
        r.settings = &s;
        r.make();
        r.p->start();
        QTRY_VERIFY_WITH_TIMEOUT(r.p->node()->actsAsRouter(), 5000);
        const Contact me{r.p->node()->id(), r.p->node()->adopted()};
        User leaf;
        const SharedFile f = leaf.lib.add("Lighthouse keeper.txt", "one");
        knownTree(leaf.dir.filePath("ed3k"), leaf.lib, f);
        leaf.p->setSharedFiles({f});
        closedUser(leaf, {me});
        QTRY_COMPARE_WITH_TIMEOUT(r.p->node()->relayedLeaves(), 1, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(r.p->networkMap().figures.value(m::Relayed).toInt() == 1, 5000);
        const NetworkMap map = r.p->networkMap();
        QVERIFY(map.figures.value(m::Serves).toBool());
        QVERIFY(map.figures.value(m::RelaySlots).toInt() >= 1);
        QVERIFY(map.figures.value(m::Answers).toInt() >= 1);
        const MapNode *n = nodeOf(map, leaf.p->node()->id());
        QVERIFY(n);
        QCOMPARE(n->kind, int(m::Leaf));
        QVERIFY(n->inbound);
        // the leaf's file is published here
        QTRY_VERIFY_WITH_TIMEOUT(r.p->networkMap().figures.value(m::Records).toInt() >= 1, 30000);
    }

    void theRoutingTable()
    {
        Node::setSecondForTests(1000);
        User u;
        u.p->start();
        Kad *kad = u.p->node()->kad();
        kad->setPassiveForTests();
        QTRY_VERIFY(u.p->node()->adopted().isValid());
        for (int i = 0; i < 60; ++i) {
            const Contact c{randomBytes(16), Endpoint::parse(QStringLiteral("127.0.%1.9:4680").arg(i + 1))};
            kad->insertForTests(c);
        }
        const QList<Contact> put = kad->tableForTests();
        QVERIFY2(put.size() >= 10, qPrintable(QString::number(put.size())));
        NetworkMap map = u.p->networkMap();
        QCOMPARE(map.nodes.size(), put.size());
        for (const Contact &c : put) {
            const MapNode *n = nodeOf(map, c.id);
            QVERIFY(n);
            QCOMPARE(n->kind, int(m::Router));
            QCOMPARE(n->state, int(m::Checked));
            QVERIFY(!n->extra.contains(m::Open));
            QCOMPARE(n->place.size(), 8);
            QVERIFY(qAbs(map.taken - n->heard) < 60000);
        }
        // one check failed; the others are due when an hour has passed
        kad->failed(put.first());
        QCOMPARE(nodeOf(u.p->networkMap(), put.first().id)->state, int(m::CheckFailed));
        QCOMPARE(nodeOf(u.p->networkMap(), put.last().id)->state, int(m::Checked));
        kad->ageForTests(61 * 60000);
        map = u.p->networkMap();
        QCOMPARE(nodeOf(map, put.first().id)->state, int(m::CheckFailed));
        QCOMPARE(nodeOf(map, put.last().id)->state, int(m::CheckDue));
        QVERIFY(map.taken - nodeOf(map, put.last().id)->heard >= 61 * 60000 - 2000);
        // a new address of our own: every node is placed again
        QHash<QString, QByteArray> before;
        for (const MapNode &n : std::as_const(map.nodes)) before.insert(n.id, n.place);
        const QByteArray routing = kad->ownRoutingForTests();
        // (one of a local network does not count for the routing ID)
        u.p->node()->adoptForTests(Endpoint::parse("198.18.77.1:4999"));
        QTRY_VERIFY(kad->ownRoutingForTests() != routing);
        const auto moved = [&] {
            const NetworkMap now = u.p->networkMap();
            return !now.nodes.isEmpty()
                && std::all_of(now.nodes.cbegin(), now.nodes.cend(), [&](const MapNode &n) { return n.place != before.value(n.id); });
        };
        QTRY_VERIFY_WITH_TIMEOUT(moved(), 5000);
    }

    // the core reads the map every second while the tab is shown
    void readingItSendsNothing()
    {
        Router r1, r2;
        User u;
        const SharedFile f = u.lib.add("Lighthouse keeper.txt", "one");
        knownTree(u.dir.filePath("ed3k"), u.lib, f);
        closedUser(u, {r1.contact, r2.contact});
        QTRY_COMPARE_WITH_TIMEOUT(u.p->node()->relays().size(), 2, 20000);
        u.p->setSharedFiles({f});                                  // now: a record made before the relays may wait 10 min
        QTRY_VERIFY_WITH_TIMEOUT(u.p->networkMap().figures.value(m::PlacesDone).toInt() == 1, 30000);
        u.p->node()->kad()->setPassiveForTests();
        int sent = 0;
        const auto back = qScopeGuard([] { QuicEndpoint::s_sentForTests = nullptr; });
        const QuicEndpoint *own = u.p->node()->quic();
        QuicEndpoint::s_sentForTests = [&](const QuicEndpoint *e, const Endpoint &, qint64) { sent += e == own; };
        QVERIFY(QTest::qWaitFor([&] {                              // no packet of its own business for a while
            sent = 0;
            QTest::qWait(400);
            return sent == 0;
        }, 40000));
        const int lookups = u.p->publisher()->lookupsForTests(), handshakes = u.p->node()->handshakesForTests();
        const NetworkMap first = u.p->networkMap();
        QVERIFY(!first.nodes.isEmpty());
        for (int i = 0; i < 300; ++i) QVERIFY(u.p->networkMap() == first);   // nothing changed: the same map, no jitter
        QCoreApplication::processEvents();                         // what a reading would have put off until now
        QCOMPARE(sent, 0);
        QCOMPARE(u.p->publisher()->lookupsForTests(), lookups);
        QCOMPARE(u.p->node()->handshakesForTests(), handshakes);
        QTest::qWait(150);
        QVERIFY(u.p->networkMap() == first);
    }

    // a node added by its link: its row is there at once, whether the network is on or off, and after a restart
    void anAddedNodeHasItsRowAtOnce()
    {
        SimpleSettings s;
        s.setValue(keys::ed3k::Port, 0);
        s.setValue(keys::ed3k::SeedFromEd2k, false);
        s.setValue(keys::ed3k::Nodes, QStringList());
        User u;
        u.settings = &s;
        u.make();
        const auto rows = [&u] {
            QStringList l;
            const QList<ServerEntry> have = u.p->servers();
            for (const ServerEntry &e : have) l << e.id;
            return l;
        };
        const Contact one{randomBytes(16), Endpoint::parse("127.0.0.1:9")}, two{randomBytes(16), Endpoint::parse("127.0.0.1:10")};
        QSignalSpy told(u.p.get(), &NetworkPlugin::serversChanged), log(u.p.get(), &NetworkPlugin::logMessage);
        u.p->addServer(nodeLink(one), {});                         // off
        QVERIFY(told.count() > 0);
        QCOMPARE(rows(), QStringList{hex(one.id)});
        u.p->start();
        QCOMPARE(rows(), QStringList{hex(one.id)});
        told.clear();
        u.p->addServer(nodeLink(two), {});
        QVERIFY(told.count() > 0);
        QCOMPARE(rows(), (QStringList{hex(one.id), hex(two.id)}));
        QVERIFY(u.p->servers().last().isStatic);
        QCOMPARE(s.sl(keys::ed3k::Nodes).size(), 2);
        // the same node at another address: its row, not a second one
        u.p->addServer(nodeLink({two.id, Endpoint::parse("127.0.0.1:11")}), {});
        QCOMPARE(rows().size(), 2);
        QCOMPARE(u.p->servers().last().address, QStringLiteral("127.0.0.1:11"));
        // no link: nothing but a line in the log
        told.clear();
        log.clear();
        u.p->addServer("192.0.2.1:4662", {});
        QCOMPARE(told.count(), 0);
        QCOMPARE(log.count(), 1);
        QCOMPARE(rows().size(), 2);
        told.clear();
        u.p->removeServer(hex(one.id));
        QVERIFY(told.count() > 0);
        QCOMPARE(rows(), QStringList{hex(two.id)});
        u.p.reset();                                               // the next start of the program
        u.make();
        QCOMPARE(rows(), QStringList{hex(two.id)});
        u.p->start();
        QCOMPARE(rows(), QStringList{hex(two.id)});
        // without settings (tests of other parts): in memory, and told as well
        User v;
        v.p->start();
        QSignalSpy again(v.p.get(), &NetworkPlugin::serversChanged);
        v.p->addServer(nodeLink(one), {});
        QCOMPARE(again.count(), 1);
        QCOMPARE(v.p->servers().size(), 1);
    }
};

QTEST_MAIN(TstEd3kMap)
#include "tst_ed3k_map.moc"

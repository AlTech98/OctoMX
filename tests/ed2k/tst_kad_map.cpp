// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the Kad tab (kad_map.cpp, docs/designs/network-maps/kad.md): the path of a lookup is exactly who
// named whom, only what is wanted is recorded, the zones after a split and a merge, the limits, and that reading the map
// sends no packet. One node with a virtual clock; the other nodes are answers this test writes itself.
#include "ed2k_core.h"
#include "ed2k_opcodes.h"
#include "ed2k_plugin_impl.h"
#include "ed2k_util.h"
#include "kad/kad_node.h"
#include "kad/kad_plugin.h"
#include "kad/kad_trace.h"
#include "mx/maps/kad_map.h"
#include "test_support.h"

#include <QtCore/QDir>
#include <QtCore/QTemporaryDir>
#include <QtCore/QtEndian>
#include <QtTest/QtTest>

using namespace mx::ed2k;
using namespace mx::ed2k::kad;
namespace km = mx::kadmap;

namespace {
constexpr quint8 kPlainVersion = 5;            // Kad packets to nodes before version 6 are not obfuscated: this test reads them
constexpr quint16 kPort = 4672;

struct Sent { quint32 ip; quint8 op; QByteArray payload; };

struct Host : KadHost {
    qint64 ms = 5000;
    QByteArray uh = md4("the user");
    QList<Sent> sent;
    int datagrams = 0;
    qint64 kadNowMs() const override { return ms; }
    qint64 kadNowSecs() const override { return 1700000000 + ms / 1000; }
    void kadSendDatagram(quint32 ed2kIp, quint16, const QByteArray &bytes) override
    {
        ++datagrams;
        Sent s{kadIpFromEd2k(ed2kIp), 0, {}};
        if (kadUnframe(bytes, &s.op, &s.payload)) sent << s;
    }
    QByteArray kadUserHash() const override { return uh; }
    quint16 kadTcpPort() const override { return 4662; }
    quint16 kadUdpPort() const override { return kPort; }
    quint8 kadCryptOptions() const override { return 0; }
};

KadPeer peer(int n, const KadId &id)           // each in a /24 of its own
{
    KadPeer p;
    p.id = id;
    p.ip = 0x14000001u + (quint32(n) << 8);    // 20.0.n.1
    p.udpPort = kPort;
    p.tcpPort = 4662;
    p.version = kPlainVersion;
    return p;
}
QString idOf(const KadPeer &p) { return QStringLiteral("%1:%2").arg(kadIpToString(p.ip)).arg(p.udpPort); }

struct Node {
    Host host;
    KadConfig cfg;
    std::unique_ptr<KadNode> node;
    Node()
    {
        cfg.firewallChecks = false;
        cfg.warmStartHellos = 0;
        cfg.maxPacketsPerSec = 1000;
        cfg.searchTolerance = 0xFFFFFFFFu;
        node = std::make_unique<KadNode>(&host, cfg);
        node->start();
    }
    bool know(const KadPeer &p)
    {
        bool verified = true;
        return node->routing()->add(p, 0, 0, verified, false, false, host.kadNowSecs());
    }
    void from(const KadPeer &p, quint8 op, const QByteArray &payload)
    {
        node->handleDatagram(kadIpToEd2k(p.ip), p.udpPort, kadFrame(op, payload), false, false, 0);
    }
    void names(const KadPeer &by, const KadId &target, const QList<KadPeer> &contacts) { from(by, KADEMLIA2_RES, encodeKadRes({target, contacts})); }
    void seconds(int n) { for (int i = 0; i < n; ++i) { host.ms += 1000; node->tick(); } }
    const mx::MapRun run(int kind) const
    {
        for (const mx::MapRun &r : node->networkMap().runs) if (r.kind == kind) return r;
        return {};
    }
    // whoever is asked answers at once: no other nodes, and yes to everything that is to be stored
    void answerAll(const QList<KadPeer> &peers)
    {
        while (!host.sent.isEmpty()) {
            const Sent s = host.sent.takeFirst();
            const auto p = std::find_if(peers.begin(), peers.end(), [&](const KadPeer &x) { return x.ip == s.ip; });
            if (p == peers.end()) continue;
            KadReq q;
            if (s.op == KADEMLIA2_REQ && decodeKadReq(s.payload, &q)) names(*p, q.target, {});
            else if (s.op == KADEMLIA2_PUBLISH_SOURCE_REQ || s.op == KADEMLIA2_PUBLISH_KEY_REQ)
                from(*p, KADEMLIA2_PUBLISH_RES, encodePublishRes({KadId::fromWire(s.payload.left(16)), 10}));
        }
    }
};

SearchResEntry fileCalled(const char *name)
{
    return {KadId::fromHash(md4(name)), {Tag::makeStr(TAG_FILENAME, QString::fromLatin1(name)), Tag::makeInt(TAG_FILESIZE, 1000)}};
}
mx::SearchQuery query(const char *words)
{
    mx::SearchQuery q;
    q.id = 7;
    q.text = QString::fromLatin1(words);
    return q;
}
} // namespace

class TstKadMap : public QObject {
    Q_OBJECT
private slots:
    void whoNamedWhom()
    {
        Node n;
        const KadId target = kadKeywordHash(QStringLiteral("sintel"));
        const auto at = [&](int i, quint32 distance) { return peer(i, target ^ KadId(distance, 1, 2, quint32(i))); };
        const KadPeer a = at(1, 0x08000000), b = at(2, 0x10000000), c = at(3, 0x20000000), d = at(4, 0x40000000);
        const KadPeer n1 = at(11, 0x00100000), n2 = at(12, 0x00200000), n3 = at(13, 0x00010000), stranger = at(14, 0x00000100);
        for (const KadPeer &p : {a, b, c, d}) QVERIFY(n.know(p));
        const qint64 started = n.host.kadNowSecs() * 1000;
        QVERIFY(n.node->search(query("sintel")));
        n.host.ms += 120;
        n.names(a, target, {n1, n2});
        n.host.ms += 80;
        n.names(b, target, {n1, n3});                                   // n1 is known already: a named it first
        n.names(stranger, target, {at(15, 0x00000200)});                // nobody asked it
        n.host.ms += 200;
        n.names(n1, target, {});

        const mx::MapRun early = n.run(km::Search);
        QCOMPARE(early.subject, QStringLiteral("sintel"));
        QCOMPARE(early.target, target.toHash());
        QCOMPARE(early.started, started);
        QCOMPARE(early.ended, 0);
        QCOMPARE(early.steps.size(), 6);
        const auto step = [&](const mx::MapRun &r, const KadPeer &p) {
            for (const mx::MapStep &s : r.steps) if (s.node == idOf(p)) return s;
            return mx::MapStep();
        };
        QCOMPARE(step(early, a).state, int(km::Answered));
        QCOMPARE(step(early, a).answered - step(early, a).asked, 120);
        QCOMPARE(step(early, a).from, QString());
        QCOMPARE(step(early, c).state, int(km::Asked));
        QCOMPARE(step(early, n1).from, idOf(a));
        QCOMPARE(step(early, n2).from, idOf(a));
        QCOMPARE(step(early, n3).from, idOf(b));
        QCOMPARE(step(early, n1).heardOf, started + 120);
        QCOMPARE(step(early, n1).answered, started + 400);
        QCOMPARE(qFromBigEndian<quint32>(step(early, n1).place.constData()), 0x00100000u);
        QVERIFY(step(early, stranger).node.isEmpty());
        QVERIFY(step(early, d).node.isEmpty());                         // in our own table, not asked: no step

        // the search goes on: n1 is asked for results and has two files of that name, and one that does not match
        for (int i = 0; i < 20 && !n.node->networkMap().runs.isEmpty() && !step(n.run(km::Search), n1).extra.contains(km::kReached); ++i) n.seconds(1);
        QVERIFY(step(n.run(km::Search), n1).extra.contains(km::kReached));
        n.from(n1, KADEMLIA2_SEARCH_RES, encodeSearchRes({n1.id, target, {fileCalled("Sintel 1.mkv"), fileCalled("Sintel 2.mkv"), fileCalled("other.mkv")}}));
        n.seconds(60);
        const mx::MapRun over = n.run(km::Search);                      // the user's search stays, the map was never opened
        QVERIFY(over.ended > over.started);
        QCOMPARE(over.results, 2);
        QCOMPARE(step(over, n1).state, int(km::GaveResults));
        QCOMPARE(step(over, n1).results, 2);
        QCOMPARE(step(over, a).state, int(km::Answered));
        QCOMPARE(step(over, a).results, 0);
        for (const KadPeer &p : {c, d, n2, n3}) QCOMPARE(step(over, p).state, int(km::Silent));
        QCOMPARE(step(over, d).from, QString());                        // asked when nobody closer was left
        QCOMPARE(over.steps.size(), 7);
        n.node->forgetMapRuns();
        QVERIFY(n.run(km::Search).id.isEmpty());
    }

    void onlyWhatIsWantedIsRecorded()
    {
        Node n;
        for (int i = 0; i < 6; ++i) QVERIFY(n.know(peer(i, KadId::random())));
        // the program's own lookups while nobody looks: a line of the list, no path, gone when they end
        n.seconds(12);
        QVERIFY(n.node->runningLookups() > 0);
        const mx::NetworkMap before = n.node->networkMap();
        QCOMPARE(before.runs.size(), n.node->runningLookups());
        QCOMPARE(before.figures.value(km::kLookups).toInt(), n.node->runningLookups());
        for (const mx::MapRun &r : before.runs) {
            QVERIFY(r.steps.isEmpty());
            QVERIFY(r.started > 0 && !r.ended);
        }
        // watched: with their path, and they stay when they end; no more than the limit
        n.node->setMapWatched(true);
        n.seconds(1200);
        const mx::NetworkMap watched = n.node->networkMap();
        QVERIFY(std::any_of(watched.runs.begin(), watched.runs.end(), [](const mx::MapRun &r) { return r.ended && !r.steps.isEmpty(); }));
        QVERIFY(watched.runs.size() <= mx::kMapOwnRuns);
        for (int i = 1; i < watched.runs.size(); ++i) QVERIFY(watched.runs.at(i - 1).id.toInt() > watched.runs.at(i).id.toInt());
        n.node->setMapWatched(false);
        const mx::NetworkMap closed = n.node->networkMap();
        QCOMPARE(closed.runs.size(), n.node->runningLookups());
        for (const mx::MapRun &r : closed.runs) QVERIFY(r.steps.isEmpty());
        // the user's searches: the last five. The contacts never answered and are gone by now
        for (int i = 20; i < 26; ++i) QVERIFY(n.know(peer(i, KadId::random())));
        for (const char *w : {"alpha", "bravo", "charlie", "delta", "echo", "foxtrot", "golf"}) QVERIFY(n.node->search(query(w)));
        n.seconds(70);
        QStringList words;
        for (const mx::MapRun &r : n.node->networkMap().runs) if (r.kind == km::Search) words << r.subject;
        QCOMPARE(words, (QStringList{QStringLiteral("golf"), QStringLiteral("foxtrot"), QStringLiteral("echo"), QStringLiteral("delta"), QStringLiteral("charlie")}));
        n.node->stop();
        QCOMPARE(n.node->networkMap(), mx::NetworkMap{mx::Net::Kad});
    }

    void aNodeThatStoredIsSeen()
    {
        Node n;
        QList<KadPeer> peers;
        for (int i = 0; i < 12; ++i) {
            peers << peer(i, KadId::random());
            QVERIFY(n.know(peers.last()));
        }
        n.node->setMapWatched(true);
        mx::SharedFile f;
        f.name = QStringLiteral("Big Buck Bunny.mkv");
        f.size = 5000;
        f.hashes.ed2k = md4("bunny");
        n.node->setSharedFiles({f});
        n.from(peers.first(), KADEMLIA2_PING, {});                      // connected
        for (int i = 0; i < 200; ++i) {
            n.seconds(1);
            n.answerAll(peers);
        }
        const mx::MapRun r = n.run(km::PublishFile);
        QCOMPARE(r.subject, f.name);
        int stored = 0;
        for (const mx::MapStep &s : r.steps) stored += s.state == km::GaveResults;
        QVERIFY(stored > 0);
        QCOMPARE(r.results, stored);
        QVERIFY(!n.run(km::PublishWord).id.isEmpty());
        QCOMPARE(n.run(km::LookAroundSelf).results, -1);
    }

    void theLimitOfSteps()
    {
        qint64 now = 1000;
        LookupTrace t(KadId(), [&now] { return now; });
        const KadPeer first = peer(0, KadId(1, 0, 0, 0));
        t.asked(first);
        for (int i = 1; i < 700; ++i) t.heard(peer(i, KadId(1, 0, 0, quint32(i))), first.id);
        t.heard(peer(5, KadId(1, 0, 0, 5)), KadId(1, 0, 0, 3));         // known already
        QCOMPARE(t.steps(false).size(), mx::kMapMaxSteps);
        QCOMPARE(t.leftOut(), 700 - mx::kMapMaxSteps);
        QCOMPARE(t.steps(false).at(5).from, idOf(first));
        QCOMPARE(t.steps(false).first().state, int(km::Asked));
        now += km::kSilentMs + 1;
        QCOMPARE(t.steps(false).first().state, int(km::Silent));
        t.answered(first.id);
        QCOMPARE(t.steps(true).first().state, int(km::Answered));
        QCOMPARE(t.steps(true).at(1).state, int(km::HeardOf));
    }

    void theZonesHoldEveryContact()
    {
        const KadId me = KadId::random();
        RoutingTable t(me);
        const auto check = [&] {
            const QList<RoutingTable::ZoneInfo> zones = t.zones();
            QCOMPARE(zones.size(), t.zoneCount());
            int all = 0;
            quint64 next = 0;                                           // the zones follow each other without a gap
            for (const RoutingTable::ZoneInfo &z : zones) {
                QCOMPARE(quint64(z.prefix), next);
                next += Q_UINT64_C(1) << (32 - z.level);
                all += int(z.contacts.size());
                for (const Contact *c : z.contacts) QCOMPARE(quint64(c->distance.chunk(0)) >> (32 - z.level), quint64(z.prefix) >> (32 - z.level));
            }
            QCOMPARE(next, Q_UINT64_C(1) << 32);
            QCOMPARE(all, t.count());
        };
        check();                                                        // one empty zone
        QList<KadId> ids;
        for (int i = 0; i < 3000; ++i) {
            const KadPeer p = peer(i, KadId::random());
            bool v = true;
            if (t.add(p, 0, 0, v, false, false, 1700000000)) ids << p.id;
        }
        check();
        const int split = t.zoneCount();
        QVERIFY(split > 16);
        for (int i = 0; i < ids.size(); ++i) if (i % 10) t.remove(ids.at(i));
        QVERIFY(t.consolidate() > 0);
        QVERIFY(t.zoneCount() < split);
        check();
    }

    void readingItSendsNothing()
    {
        Node n;
        n.node->setMapWatched(true);
        // contacts at every distance: more than a map shows
        for (int i = 0; i < 40000; ++i) n.know(peer(i, KadId::randomWithPrefix(n.node->id(), 1 + i % 60)));
        QVERIFY2(n.node->contacts() > mx::kMapMaxNodes, qPrintable(QString::number(n.node->contacts())));
        QVERIFY(n.node->search(query("sintel")));
        n.seconds(3);
        const int datagrams = n.host.datagrams;
        const KadCounters before = n.node->counters();
        QVERIFY(datagrams > 0);
        QElapsedTimer clock;
        clock.start();
        mx::NetworkMap map;
        for (int i = 0; i < 20; ++i) map = n.node->networkMap();
        qInfo("%d contacts, %d zones: %.1f ms a read", n.node->contacts(), n.node->routing()->zoneCount(), double(clock.elapsed()) / 20);
        QCOMPARE(n.host.datagrams, datagrams);
        QCOMPARE(n.node->counters().packetsOut, before.packetsOut);
        QCOMPARE(n.node->counters().droppedRate, before.droppedRate);
        QCOMPARE(n.node->counters().lookups, before.lookups);
        QCOMPARE(map, n.node->networkMap());                            // nothing happened: the same map

        QCOMPARE(map.nodes.size(), mx::kMapMaxNodes);
        QCOMPARE(map.nodesLeftOut, n.node->contacts() - mx::kMapMaxNodes);
        for (int i = 1; i < map.nodes.size(); ++i) QVERIFY(map.nodes.at(i - 1).place <= map.nodes.at(i).place);
        int counted = 0;
        for (const km::Zone &z : km::zonesFromVariant(map.figures.value(km::kZones))) counted += z.count();
        QCOMPARE(counted, n.node->contacts());                          // the zones are complete
        const mx::MapNode &c = map.nodes.first();
        const Contact *real = n.node->routing()->closestContacts(n.node->id(), 4, 1, false).first();
        QCOMPARE(c.extra.value(km::kId).toString(), real->id.toHex());
        QCOMPARE(c.state, int(km::NotChecked));
        QCOMPARE(c.since, real->created * 1000);
        QCOMPARE(c.heard, 0);                                           // others named it, it said nothing itself
    }

    void thePlugin()
    {
        QTemporaryDir dir;
        mxtest::MemSettings settings;
        mxtest::FileLibrary lib;
        mxtest::NullLimiter limiter;
        for (const char *k : {"ed2k/autoConnect", "ed2k/autoUpdateServerList", "ed2k/udpPing", "kad/firewallChecks", "kad/autoBootstrap"})
            settings.setValue(QLatin1String(k), false);
        for (const char *k : {"ed2k/allowLan", "kad/allowLan", "kad/allowSameIp"}) settings.setValue(QLatin1String(k), true);
        settings.setValue(QStringLiteral("ed2k/tcpPort"), 0);
        settings.setValue(QStringLiteral("ed2k/udpPort"), 0);
        KadPlugin kad(makeSharedCore());
        mx::PluginContext ctx = mxtest::makeContext(&settings, &lib, &limiter, dir.path());
        ctx.dataDir = QDir(dir.path()).filePath(QStringLiteral("kad"));
        kad.init(ctx);
        QVERIFY(kad.hasMap());
        kad.setMapWatched(true);                                        // before there is a node
        QVERIFY(kad.networkMap().nodes.isEmpty());
        kad.start();
        QVERIFY(kad.node());
        KadPeer p = peer(1, KadId::random());
        p.ip = 0x7F000001;
        p.udpPort = 9;
        bool verified = true;
        QVERIFY(kad.node()->routing()->add(p, 0, 0, verified, false, false, kad.kadNowSecs()));
        const quint64 out = kad.node()->counters().packetsOut;
        const mx::NetworkMap map = kad.networkMap();
        QCOMPARE(kad.node()->counters().packetsOut, out);
        QCOMPARE(map.nodes.size(), 1);
        QStringList ids;
        for (const mx::ServerEntry &e : kad.servers()) ids << e.id;
        QVERIFY(ids.contains(map.nodes.first().id));                    // a contact of servers() and of the map: one row
        kad.stop();
        QVERIFY(kad.networkMap().nodes.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TstKadMap)
#include "tst_kad_map.moc"

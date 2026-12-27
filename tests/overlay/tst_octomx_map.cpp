// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the OctoMX network from the real plugin (docs/designs/network-maps/octomx.md): links and users known
// through others, who called whom, relayed links, users who leave, messages by kind, the limit, what a hidden node shows,
// and that reading the map sends nothing.
#include "ovl_test_support.h"
#include "fake_sam.h"
#include "net_record.h"

#include "i2p_node.h"
#include "mx/i2p.h"
#include "mx/maps/octomx_map.h"

using namespace mx::ovl;
using namespace ovltest;
namespace om = mx::octomxmap;
using i2ptest::FakeSam;

namespace {
QVariant extra(const mx::MapNode &n, const char *key) { return n.extra.value(QLatin1String(key)); }

// the node of a user, or one without an id
mx::MapNode userIn(const mx::NetworkMap &m, const QString &userId)
{
    for (const mx::MapNode &n : m.nodes)
        if (n.kind == om::User && extra(n, om::kUser).toString() == userId) return n;
    return {};
}
QList<mx::MapNode> ofKind(const mx::NetworkMap &m, int kind)
{
    QList<mx::MapNode> l;
    for (const mx::MapNode &n : m.nodes)
        if (n.kind == kind) l << n;
    return l;
}
qint64 counted(const OverlayPlugin *p, int kind, bool sent, bool hidden = false)
{
    for (const mx::MapCounter &c : p->mapCounters())
        if (c.name == om::counterName(kind, sent, hidden)) return c.value;
    return -1;
}

// counts what the node is told to send
struct CountingLimiter : mx::RateLimiter {
    std::atomic<qint64> up{0};
    qint64 acquire(Dir, qint64 bytes) override { return bytes; }
    void account(Dir d, mx::Net, qint64 bytes) override { if (d == Up) up += bytes; }
    int limitBps(Dir) const override { return 0; }
};

// a user who is only a signature: what others bring of them through the mesh
struct Stranger {
    Identity id;
    qint64 ts = nowMs();
    bool make(const QString &dir)   // random keys, written without waiting for the disk
    {
        QDir().mkpath(dir);
        for (const char *f : {"/user_ed25519.key", "/user_x25519.key"}) {
            QByteArray key(32, Qt::Uninitialized);
            for (char &c : key) c = char(QRandomGenerator::global()->generate());
            QFile file(dir + QLatin1String(f));
            if (!file.open(QIODevice::WriteOnly) || file.write(key) != 32) return false;
        }
        return id.loadOrCreate(dir);
    }
    QByteArray envelope(const char *topic, QJsonObject b)
    {
        b.insert(QStringLiteral("v"), 1);
        b.insert(QStringLiteral("id"), randomId());
        b.insert(QStringLiteral("ts"), double(++ts));
        const QByteArray body = QJsonDocument(b).toJson(QJsonDocument::Compact);
        return QByteArray("S\x01", 2) + id.publicKey() + id.sign(QByteArray(kOverlayProtocol) + '\n' + topic + '\n' + body) + body;
    }
    QByteArray presence(const QString &name, int files, const QStringList &addrs, QJsonObject more = {})
    {
        more.insert(QStringLiteral("t"), QStringLiteral("presence"));
        more.insert(QStringLiteral("name"), name);
        more.insert(QStringLiteral("node"), QString::fromLatin1(QCryptographicHash::hash(id.publicKey(), QCryptographicHash::Sha256).toHex()));
        more.insert(QStringLiteral("files"), files);
        more.insert(QStringLiteral("conn"), QStringLiteral("DSL"));
        more.insert(QStringLiteral("client"), QStringLiteral("OctoMX"));
        more.insert(QStringLiteral("ver"), QStringLiteral("6.13"));
        more.insert(QStringLiteral("addrs"), QJsonArray::fromStringList(addrs));
        return envelope(kTopicPresence, more);
    }
};

std::unique_ptr<Instance> node(const QString &name, bool firewalled = false, const Instance::Prepare &prepare = {})
{
    auto i = std::make_unique<Instance>(name, QString(), 0, prepare);
    OverlayPlugin::TestOptions o;
    o.dht = o.mdns = o.reconnect = o.pex = false;
    o.listenPort = 0;
    o.firewalled = firewalled;
    o.advertise = !firewalled;
    i->plugin->setTestOptions(o);
    OverlayTimings t;                                // as tst_overlay_net
    t.presenceMs = 3000;
    t.presenceTimeoutMs = 8000;
    t.presenceGraceMs = 2000;
    t.pingWaitMs = 2000;
    t.heartbeatMs = 1000;
    t.memberTimeoutMs = 3500;
    t.directoryMs = 1000;
    t.historyDelayMs = 1200;
    t.dialWaitMs = 9000;
    i->plugin->setTimings(t);
    i->settings.setValue(QString(mx::keys::overlay::Relay), true);
    return i;
}
} // namespace

class TstOctomxMap : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { mx::registerMetaTypes(); }

    void nothingWhileItDoesNotRun()
    {
        auto A = node(QStringLiteral("Alice"));
        QVERIFY(A->plugin->hasMap());
        const mx::NetworkMap m = A->plugin->networkMap();
        QVERIFY(m.nodes.isEmpty() && m.figures.isEmpty());
        A->start();
        QVERIFY(A->plugin->networkMap().figures.contains(QLatin1String(om::kYou)));
        A->plugin->stop();
        QVERIFY(A->plugin->networkMap().nodes.isEmpty() && A->plugin->networkMap().figures.isEmpty());
    }

    // A - B - C: A is linked to B and knows C through B. B called A, C called B
    void threeInARow()
    {
        CountingLimiter sent;
        auto A = node(QStringLiteral("Alice"), false, [&](mx::PluginContext &c, mx::SimpleSettings &) { c.limiter = &sent; });
        auto B = node(QStringLiteral("Bob")), C = node(QStringLiteral("Carol"), true);
        for (int i = 0; i < 3; ++i) B->library.addGenerated(B->profile, QStringLiteral("song %1.mp3").arg(i), 1000, quint32(i + 1));
        A->start();
        B->start();
        C->start();
        B->setShared();
        A->plugin->setHotlist({C->me()});
        A->plugin->setIgnored({B->me()});
        const qint64 before = nowMs();
        QVERIFY(link(*A, *B));
        QVERIFY(link(*B, *C));
        QVERIFY2(waitFor([&] { return A->plugin->isUserOnline(C->me()); }, 15000), "presence did not come through");

        const mx::NetworkMap a = A->plugin->networkMap();
        QCOMPARE(a.net, mx::Net::Overlay);
        QCOMPARE(a.figures.value(QLatin1String(om::kYou)).toString(), A->me().name);
        QCOMPARE(a.figures.value(QLatin1String(om::kHidden)).toBool(), false);
        QCOMPARE(ofKind(a, om::User).size(), 2);
        QVERIFY(userIn(a, A->me().id).id.isEmpty());   // you are no node
        const mx::MapNode b = userIn(a, B->me().id);
        QCOMPARE(b.id, B->plugin->nodeId());
        QCOMPARE(b.id, A->plugin->servers().value(0).id);   // one row of the list
        QCOMPARE(b.state, int(om::Linked));
        QCOMPARE(b.name, B->me().name);
        QCOMPARE(b.inbound, true);                   // B called
        QVERIFY2(b.transport == QLatin1String("tcp") || b.transport == QLatin1String("udp"), qPrintable(b.transport));
        QVERIFY(b.address.startsWith(QLatin1String("127.0.0.1:")));
        QVERIFY(b.since >= before && b.since <= nowMs() && b.heard >= b.since);
        QVERIFY(b.via.isEmpty());
        QVERIFY(extra(b, om::kProgram).toString().startsWith(QLatin1String("OctoMX ")));
        QCOMPARE(extra(b, om::kIgnored).toBool(), true);
        QVERIFY(!b.extra.contains(QLatin1String(om::kHotlist)));
        const mx::MapNode c = userIn(a, C->me().id);
        QCOMPARE(c.id, QStringLiteral("user:") + C->me().id);
        QCOMPARE(c.state, int(om::Known));
        QCOMPARE(c.since, 0);
        QVERIFY(c.heard >= before && c.transport.isEmpty() && c.address.isEmpty());   // C announces none
        QCOMPARE(c.via, b.id);                       // what C says comes in through B
        const qint64 brought = extra(c, om::kViaHeard).toLongLong();
        QVERIFY(brought >= before && brought <= nowMs());
        QCOMPARE(extra(c, om::kHotlist).toBool(), true);
        QVERIFY(waitFor([&] { return userIn(A->plugin->networkMap(), B->me().id).size == 3; }));

        const mx::NetworkMap inTheMiddle = B->plugin->networkMap();
        QCOMPARE(userIn(inTheMiddle, A->me().id).inbound, false);
        QCOMPARE(userIn(inTheMiddle, C->me().id).inbound, true);
        for (const mx::MapNode &n : inTheMiddle.nodes) QVERIFY(n.via.isEmpty());   // its links are its own

        // a dot keeps its angle whether the user is linked or not
        QCOMPARE(c.place.size(), 8);
        QCOMPARE(userIn(inTheMiddle, C->me().id).place, c.place);

        // reading sends nothing: no message, no connection, no lookup. Nothing else runs meanwhile on this thread, which is
        // the one that sends
        netrecord::clear();
        const qint64 up = sent.up;
        const qint64 announced = counted(A->plugin, om::Presence, true);
        QVERIFY(up > 0 && announced > 0);            // the counting works
        QElapsedTimer t;
        t.start();
        for (int i = 0; i < 200; ++i) {
            A->plugin->networkMap();
            A->plugin->mapCounters();
        }
        qInfo("200 reads: %lld ms", t.elapsed());
        QCOMPARE(sent.up.load(), up);
        QCOMPARE(counted(A->plugin, om::Presence, true), announced);
#ifdef MX_NET_RECORD
        // librats keeps its links with datagrams of its own to the peers it has: nothing else may be in the record
        for (const QString &s : netrecord::all()) QVERIFY2(s.startsWith(QLatin1String("127.0.0.1:")), qPrintable(s));
#endif

        // C quits and says so; B just goes
        C->plugin->stop();
        QVERIFY2(waitFor([&] { return userIn(A->plugin->networkMap(), C->me().id).id.isEmpty(); }, 10000), "a user who quit is still in the map");
        B->plugin->stop();
        QVERIFY(waitFor([&] { return ofKind(A->plugin->networkMap(), om::User).isEmpty(); }, 15000));
    }

    // a user known through others who goes without a word stays until their presence is overdue
    void goneWithoutAWord()
    {
        auto A = node(QStringLiteral("Alice"));
        OverlayTimings t;
        t.presenceTimeoutMs = 60000;
        t.presenceGraceMs = 1000;
        A->plugin->setTimings(t);
        A->start();
        Stranger s;
        QVERIFY(s.make(A->profile + QStringLiteral("/stranger")));
        A->plugin->topicForTest(QString::fromLatin1(kTopicPresence), s.presence(QStringLiteral("Dora_00001"), 7, {QStringLiteral("192.0.2.5:6699")}, {{QStringLiteral("pi"), 1}}));
        const mx::MapNode n = userIn(A->plugin->networkMap(), s.id.userId());
        QCOMPARE(n.name, QStringLiteral("Dora_00001"));
        QCOMPARE(n.address, QStringLiteral("192.0.2.5:6699"));
        QCOMPARE(n.size, 7);
        QVERIFY(waitFor([&] { return userIn(A->plugin->networkMap(), s.id.userId()).id.isEmpty(); }, 10000));   // 2 x 1 s + 1 s
        // and with a word: at once
        A->plugin->topicForTest(QString::fromLatin1(kTopicPresence), s.presence(QStringLiteral("Do\nra") + QChar(1) + QStringLiteral("_00001"), 7, {}, {{QStringLiteral("pi"), 60}}));
        const QString odd = userIn(A->plugin->networkMap(), s.id.userId()).name;
        QVERIFY(odd.startsWith(QLatin1String("Do")) && !odd.contains(QChar(1)) && !odd.contains(QLatin1Char('\n')));   // from outside
        A->plugin->topicForTest(QString::fromLatin1(kTopicPresence), s.envelope(kTopicPresence, {{QStringLiteral("t"), QStringLiteral("bye")}}));
        QVERIFY(userIn(A->plugin->networkMap(), s.id.userId()).id.isEmpty());
    }

    void messagesByKind()
    {
        auto A = node(QStringLiteral("Alice")), B = node(QStringLiteral("Bob")), C = node(QStringLiteral("Carol"));
        A->start();
        QCOMPARE(A->plugin->mapCounters().size(), 12);
        // each kind once, and the same message from a second neighbour is not counted again
        Stranger s;
        QVERIFY(s.make(A->profile + QStringLiteral("/stranger")));
        const struct { int kind; const char *topic; } kinds[] = {{om::Presence, kTopicPresence}, {om::RoomList, kTopicRooms}, {om::Rooms, "mx/room/0011223344"},
                                                                {om::Searches, kTopicSearch}, {om::Relayed, kTopicRelay}, {om::HashLinks, kTopicHashLinks}};
        for (const auto &k : kinds) {
            const qint64 was = counted(A->plugin, k.kind, false);
            const QByteArray env = s.envelope(k.topic, {{QStringLiteral("t"), QStringLiteral("test")}});
            A->plugin->topicForTest(QString::fromLatin1(k.topic), env);
            A->plugin->topicForTest(QString::fromLatin1(k.topic), env);
            QCOMPARE(counted(A->plugin, k.kind, false), was + 1);
            QByteArray broken = s.envelope(k.topic, {{QStringLiteral("t"), QStringLiteral("test")}});
            broken[60] = char(broken[60] ^ 1);       // a wrong signature
            A->plugin->topicForTest(QString::fromLatin1(k.topic), broken);
            QCOMPARE(counted(A->plugin, k.kind, false), was + 1);
        }
        // alone: nothing is sent to anybody
        A->chat->joinRoom(QStringLiteral("Quiet Room"));
        QTest::qWait(2500);
        for (int k = 0; k < om::MessageKinds; ++k) QCOMPARE(counted(A->plugin, k, true), 0);

        // a triangle: what C says reaches A from C and from B and counts once for A
        B->start();
        C->start();
        QVERIFY(link(*A, *B));
        QVERIFY(link(*A, *C));
        QVERIFY(link(*B, *C));
        for (Instance *i : {A.get(), B.get(), C.get()}) i->chat->joinRoom(QStringLiteral("Lobby"));
        QVERIFY(waitFor([&] { return A->chat->roomUsers(QStringLiteral("lobby")).size() == 3; }, 15000));
        QVERIFY(waitFor([&] { return counted(A->plugin, om::Rooms, true) > 0; }));   // the join is said a little later
        // what A heard is at most what the two others said: a second copy counted would make it more
        QVERIFY(waitFor([&] { return counted(A->plugin, om::Presence, false) >= 5; }, 20000));
        const qint64 said = counted(B->plugin, om::Presence, true) + counted(C->plugin, om::Presence, true);
        QVERIFY2(counted(A->plugin, om::Presence, false) <= said + 1, qPrintable(QStringLiteral("%1 of %2").arg(counted(A->plugin, om::Presence, false)).arg(said)));
        const qint64 rooms = counted(A->plugin, om::Rooms, true);
        A->chat->sendRoomMessage(QStringLiteral("lobby"), QStringLiteral("hello"), mx::ChatKind::Message);
        QVERIFY(counted(A->plugin, om::Rooms, true) == rooms + 1);
        const qint64 searches = counted(A->plugin, om::Searches, true);
        mx::SearchQuery q;
        q.id = 5;
        q.text = QStringLiteral("big buck bunny");
        A->plugin->search(q);
        QCOMPARE(counted(A->plugin, om::Searches, true), searches + 1);

        // the room is in the map, joined, and no word of a search is
        const mx::NetworkMap m = B->plugin->networkMap();
        bool lobby = false;
        for (const mx::MapNode &n : ofKind(m, om::Room)) {
            lobby = lobby || (n.id == QLatin1String("room:lobby") && n.state == om::Joined && n.size == 3 && n.name == QLatin1String("Lobby"));
            if (n.id == QLatin1String("room:octomx lobby")) QCOMPARE(n.state, int(om::NotJoined));
        }
        QVERIFY(lobby);
        QVERIFY(m.runs.isEmpty() && A->plugin->networkMap().runs.isEmpty());
    }

    // two nodes nobody can call, linked through a third one
    void relayedLink()
    {
        auto A = node(QStringLiteral("Alice"), true), B = node(QStringLiteral("Bob"), true), C = node(QStringLiteral("Carol"));
        for (Instance *i : {A.get(), B.get(), C.get()}) i->start();
        QVERIFY(link(*C, *A));
        QVERIFY(link(*C, *B));
        QVERIFY(waitFor([&] { return A->plugin->isUserOnline(B->me()); }, 15000));
        QCOMPARE(userIn(A->plugin->networkMap(), B->me().id).state, int(om::Known));
        QCOMPARE(userIn(A->plugin->networkMap(), B->me().id).via, C->plugin->nodeId());
        const QByteArray place = userIn(A->plugin->networkMap(), B->me().id).place;
        A->plugin->browse(1, B->me());
        QVERIFY2(waitFor([&] { return userIn(A->plugin->networkMap(), B->me().id).state == om::Linked; }, 20000), "no link");
        const mx::MapNode b = userIn(A->plugin->networkMap(), B->me().id);
        QCOMPARE(b.transport, QStringLiteral("relay"));
        QCOMPARE(b.place, place);
        // both ends know who carries it, also the one that did not open it; C's own links are carried by nobody
        QCOMPARE(b.via, C->plugin->nodeId());
        QVERIFY(!b.extra.contains(QLatin1String(om::kViaHeard)));
        QVERIFY(waitFor([&] { return userIn(B->plugin->networkMap(), A->me().id).state == om::Linked; }));
        QCOMPARE(userIn(B->plugin->networkMap(), A->me().id).transport, QStringLiteral("relay"));
        QCOMPARE(userIn(B->plugin->networkMap(), A->me().id).via, C->plugin->nodeId());
        for (const mx::MapNode &n : C->plugin->networkMap().nodes) QVERIFY(n.via.isEmpty());
        QCOMPARE(ofKind(A->plugin->networkMap(), om::User).size(), 2);   // Bob is there once
    }

    // several links bring the same user: the one shown does not change with every message, but it does when it brings no more
    void lastHeardThrough()
    {
        auto A = node(QStringLiteral("Alice")), B = node(QStringLiteral("Bob")), C = node(QStringLiteral("Carol"));
        for (Instance *i : {A.get(), B.get(), C.get()}) i->start();
        QVERIFY(link(*A, *B));
        QVERIFY(link(*A, *C));
        const QString b = B->plugin->nodeId(), c = C->plugin->nodeId();
        Stranger s;
        QVERIFY(s.make(A->profile + QStringLiteral("/stranger")));
        auto says = [&](const QString &carrier) {
            A->plugin->topicForTest(QString::fromLatin1(kTopicPresence), s.presence(QStringLiteral("Dora_00001"), 7, {}, {{QStringLiteral("pi"), 1}}), carrier);
        };
        auto shown = [&] { return userIn(A->plugin->networkMap(), s.id.userId()); };
        says(QString(64, QLatin1Char('a')));         // no link of ours (it closed meanwhile): not known
        QVERIFY(!shown().id.isEmpty() && shown().via.isEmpty() && !shown().extra.contains(QLatin1String(om::kViaHeard)));
        says(b);
        QCOMPARE(shown().via, b);
        const qint64 heard = extra(shown(), om::kViaHeard).toLongLong();
        QElapsedTimer t;
        t.start();
        says(c);                                     // C was faster this time
        QCOMPARE(shown().via, b);
        QCOMPARE(extra(shown(), om::kViaHeard).toLongLong(), heard);   // when B did, not when anybody did
        QVERIFY(waitFor([&] { QTest::qWait(500); says(c); return shown().via == c; }, 15000));
        QVERIFY2(t.elapsed() >= 4000, qPrintable(QString::number(t.elapsed())));   // five times the second between two presences
        QVERIFY(extra(shown(), om::kViaHeard).toLongLong() > heard);
        // the link it came through closes: the next one to bring them, at once
        C->plugin->stop();
        QVERIFY(waitFor([&] { says(QString()); return !shown().id.isEmpty() && shown().via.isEmpty(); }, 15000));
        says(b);
        QCOMPARE(shown().via, b);
        // what a new link tells of the users online counts as well, with the time it was heard there
        Stranger old;
        QVERIFY(old.make(A->profile + QStringLiteral("/old")));
        const QByteArray env = old.presence(QStringLiteral("Emil_00002"), 1, {}, {{QStringLiteral("pi"), 60}});
        A->plugin->controlForTest(b, {{QStringLiteral("t"), QStringLiteral("pres_sync")}, {QStringLiteral("v"), 1},
                                      {QStringLiteral("items"), QJsonArray{QString::fromLatin1(env.toBase64())}}, {QStringLiteral("ages"), QJsonArray{3000}}});
        const mx::MapNode e = userIn(A->plugin->networkMap(), old.id.userId());
        QCOMPARE(e.via, b);
        QVERIFY(extra(e, om::kViaHeard).toLongLong() <= nowMs() - 3000);
    }

    // a link whose hello has not come: nobody knows who it is
    void linkWithoutAHello()
    {
        auto A = node(QStringLiteral("Alice"));
        A->start();
        FakePeer f;
        QVERIFY(f.start(A->profile + QStringLiteral("/fake")));
        f.node.connectTo(A->addr());
        QVERIFY(waitFor([&] { return ofKind(A->plugin->networkMap(), om::Connecting).size() == 1; }));
        const mx::MapNode n = ofKind(A->plugin->networkMap(), om::Connecting).first();
        QCOMPARE(n.id, f.node.nodeId());
        QCOMPARE(n.state, int(om::Waiting));
        QVERIFY(n.name.isEmpty() && n.size < 0 && n.inbound);
        f.hello(A->plugin->nodeId());
        QVERIFY(waitFor([&] { return !userIn(A->plugin->networkMap(), f.userId()).id.isEmpty(); }));
        QVERIFY(ofKind(A->plugin->networkMap(), om::Connecting).isEmpty());
        QCOMPARE(userIn(A->plugin->networkMap(), f.userId()).name, f.name);
        f.node.stop();
    }

    void moreThanTheLimit()
    {
        auto A = node(QStringLiteral("Alice"));
        A->start();
        const int extraUsers = 40;
        QStringList ids;
        for (int i = 0; i < mx::kMapMaxNodes + extraUsers; ++i) {
            Stranger s;
            QVERIFY(s.make(A->profile + QStringLiteral("/stranger")));
            A->plugin->topicForTest(QString::fromLatin1(kTopicPresence), s.presence(QStringLiteral("u%1_00000").arg(i), i + 1, {}, {{QStringLiteral("pi"), 3600}}));
            ids << s.id.userId();
        }
        mx::UserRef least;
        least.net = mx::Net::Overlay;
        least.id = ids.first();
        A->plugin->setHotlist({least});
        QElapsedTimer t;
        t.start();
        const mx::NetworkMap m = A->plugin->networkMap();
        const qint64 ms = t.elapsed();
        qInfo("a map of %lld nodes: %lld ms", qlonglong(m.nodes.size()), ms);
        QVERIFY(ms < 200);                           // the hub reads slower ones less often (20 ms); a busy machine
        QCOMPARE(m.nodes.size(), mx::kMapMaxNodes);
        QCOMPARE(m.nodesLeftOut, extraUsers + int(ofKind(m, om::Room).size()));
        QVERIFY(!userIn(m, ids.first()).id.isEmpty());        // the fewest files, but on the Hotlist
        QVERIFY(userIn(m, ids.at(1)).id.isEmpty());
        QVERIFY(!userIn(m, ids.last()).id.isEmpty());
        QCOMPARE(A->plugin->networkMap(), m);        // nothing changed: the same map
    }

    // hidden over I2P: the hidden identity, its links and what it hears; no open address and nothing of the open identity
    void hiddenShowsNothingOpen()
    {
        FakeSam sam;
        std::unique_ptr<mx::I2p> i2p;
        auto H = node(QStringLiteral("Alice"), false, [&](mx::PluginContext &ctx, mx::SimpleSettings &s) {
            s.setValue(QString(mx::keys::i2p::Enabled), true);
            s.setValue(QString(mx::keys::i2p::OwnRouter), sam.address());
            i2p = std::make_unique<mx::I2p>(&s, ctx.profileDir);
            i2p->setActive(true);
            ctx.i2p = i2p.get();
        });
        OverlayTimings t;
        t.identityGapMaxMs = 0;
        H->plugin->setTimings(t);
        H->start();                                  // openly first
        const mx::UserRef open = H->me();
        auto B = node(QStringLiteral("Bob"));
        B->start();
        QVERIFY(link(*H, *B));
        QVERIFY(waitFor([&] { return counted(H->plugin, om::Presence, true) > 0; }, 10000));
        H->settings.setValue(QString(mx::keys::i2p::OverlayMode), QStringLiteral("only"));
        QVERIFY(waitFor([&] { return H->me().id != open.id && H->plugin->node() && !H->plugin->node()->i2pAddress().isEmpty(); }, 20000));

        mx::NetworkMap m = H->plugin->networkMap();
        QCOMPARE(m.figures.value(QLatin1String(om::kHidden)).toBool(), true);
        QCOMPARE(m.figures.value(QLatin1String(om::kYou)).toString(), H->me().name);
        QVERIFY(!m.figures.value(QLatin1String(om::kYou)).toString().contains(QLatin1String("Alice")));
        QVERIFY(ofKind(m, om::User).isEmpty() && ofKind(m, om::Connecting).isEmpty());   // Bob was a link of the open one
        // its messages are counted apart, and there are no searches and no hash links
        const QList<mx::MapCounter> counters = H->plugin->mapCounters();
        QCOMPARE(counters.size(), 8);
        for (const mx::MapCounter &c : counters) {
            QVERIFY2(c.name.startsWith(QLatin1String("hidden_")), qPrintable(c.name));
            QVERIFY(!c.name.contains(QLatin1String("searches")) && !c.name.contains(QLatin1String("hashlinks")));
            QCOMPARE(c.value, 0);
        }
        // somebody who uses both tells an open address beside the I2P one; another one only an open one
        const QString inside = QString(52, QLatin1Char('a')) + QStringLiteral(".b32.i2p");
        Stranger both, only;
        QVERIFY(both.make(H->profile + QStringLiteral("/s1")) && only.make(H->profile + QStringLiteral("/s2")));
        H->plugin->topicForTest(QString::fromLatin1(kTopicPresence), both.presence(QStringLiteral("Both_00001"), 5, {QStringLiteral("192.0.2.5:6699"), inside}));
        H->plugin->topicForTest(QString::fromLatin1(kTopicPresence), only.presence(QStringLiteral("Open_00002"), 5, {QStringLiteral("192.0.2.6:6699")}));
        m = H->plugin->networkMap();
        QCOMPARE(userIn(m, both.id.userId()).address, inside);
        QCOMPARE(userIn(m, only.id.userId()).address, QString());
        QCOMPARE(counted(H->plugin, om::Presence, false, true), 2);
        for (const mx::MapNode &n : m.nodes) {
            QVERIFY2(n.address.isEmpty() || I2pNode::isI2pAddress(n.address), qPrintable(n.address));
            for (const QVariant &v : n.extra) QVERIFY2(!v.toString().contains(QLatin1String("192.0.2.")) && !v.toString().contains(open.id), qPrintable(v.toString()));
        }
        // a link inside I2P
        std::unique_ptr<mx::I2p> i2p2;
        auto G = node(QStringLiteral("Gina"), false, [&](mx::PluginContext &ctx, mx::SimpleSettings &s) {
            s.setValue(QString(mx::keys::i2p::Enabled), true);
            s.setValue(QString(mx::keys::i2p::OwnRouter), sam.address());
            s.setValue(QString(mx::keys::i2p::OverlayMode), QStringLiteral("only"));
            i2p2 = std::make_unique<mx::I2p>(&s, ctx.profileDir);
            i2p2->setActive(true);
            ctx.i2p = i2p2.get();
        });
        G->plugin->setTimings(t);
        G->plugin->start();
        QVERIFY(waitFor([&] { return !G->plugin->node()->i2pAddress().isEmpty(); }, 15000));
        G->plugin->connectPeer(H->plugin->node()->i2pAddress());
        QVERIFY(waitFor([&] { return userIn(H->plugin->networkMap(), G->me().id).state == om::Linked && !userIn(H->plugin->networkMap(), G->me().id).id.isEmpty(); }, 20000));
        const mx::MapNode g = userIn(H->plugin->networkMap(), G->me().id);
        QCOMPARE(g.transport, QStringLiteral("i2p"));
        QCOMPARE(g.inbound, true);
        QVERIFY2(I2pNode::isI2pAddress(g.address), qPrintable(g.address));
        QVERIFY(!g.extra.contains(QLatin1String(om::kOnline)));   // a hidden user does not tell it
        // and back: the open identity's map has nothing of the hidden one's
        H->settings.setValue(QString(mx::keys::i2p::OverlayMode), QStringLiteral("off"));
        QVERIFY(waitFor([&] { return H->me().id == open.id && H->plugin->networkMap().figures.contains(QLatin1String(om::kYou)); }, 20000));
        QVERIFY(userIn(H->plugin->networkMap(), G->me().id).id.isEmpty());
        QCOMPARE(H->plugin->mapCounters().size(), 12);
        G.reset();
        H.reset();
    }
};

QTEST_GUILESS_MAIN(TstOctomxMap)
#include "tst_octomx_map.moc"
